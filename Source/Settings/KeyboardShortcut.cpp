#include "KeyboardShortcut.h"

namespace minimixer
{

namespace
{
    static constexpr int defaultRawFlags = 0;
}

//==============================================================================
std::unique_ptr<juce::XmlElement> SlotShortcut::toXml (const juce::String& tagName) const
{
    auto xml = std::make_unique<juce::XmlElement> (tagName);

    inputSource.writeToXml (*xml);
    xml->setAttribute ("defaultBypassed", defaultBypassed);
    xml->setAttribute ("mode",            ShortcutSettings::slotShortcutModeToString (mode));

    return xml;
}

//==============================================================================
bool SlotShortcut::fromXml (const juce::XmlElement& xml)
{
    defaultBypassed = xml.getBoolAttribute ("defaultBypassed", false);
    mode            = ShortcutSettings::stringToSlotShortcutMode (xml.getStringAttribute ("mode", "cycle"));

    // 优先读取新版 inputType 字段
    if (xml.hasAttribute ("inputType"))
        return inputSource.readFromXml (xml);

    // 兼容旧版：仅有 keyCode / modifiers / textCharacter
    if (xml.hasAttribute ("keyCode"))
        return inputSource.readLegacyKeyboardFromXml (xml);

    return false;
}

//==============================================================================
ShortcutSettings::ShortcutSettings()
{
    resetToDefaults();
}

//==============================================================================
void ShortcutSettings::resetToDefaults()
{
    globalShortcuts[static_cast<size_t> (GlobalShortcutAction::bringWindowToFront)] = juce::KeyPress ('m', juce::ModifierKeys::ctrlModifier | juce::ModifierKeys::shiftModifier, 0);

    for (auto& track : trackSlotShortcuts)
        for (auto& slot : track.second)
            slot.clear();

    trackSlotShortcuts.clear();
    trackMuteShortcuts.clear();
}

//==============================================================================
juce::KeyPress ShortcutSettings::getGlobalShortcut (GlobalShortcutAction action) const
{
    auto index = static_cast<size_t> (action);

    if (index < globalShortcuts.size())
        return globalShortcuts[index];

    return {};
}

//==============================================================================
void ShortcutSettings::setGlobalShortcut (GlobalShortcutAction action, const juce::KeyPress& key)
{
    auto index = static_cast<size_t> (action);

    if (index < globalShortcuts.size())
        globalShortcuts[index] = key;
}

//==============================================================================
const SlotShortcut& ShortcutSettings::getSlotShortcut (int trackIndex, int slotIndex) const
{
    static const SlotShortcut emptyShortcut;

    if (! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return emptyShortcut;

    auto it = trackSlotShortcuts.find (trackIndex);

    if (it == trackSlotShortcuts.end())
        return emptyShortcut;

    return it->second[static_cast<size_t> (slotIndex)];
}

//==============================================================================
void ShortcutSettings::setSlotShortcut (int trackIndex, int slotIndex, const SlotShortcut& shortcut)
{
    if (trackIndex < 0 || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    trackSlotShortcuts[trackIndex][static_cast<size_t> (slotIndex)] = shortcut;
}

//==============================================================================
juce::Array<TrackSlotMatch> ShortcutSettings::findSlotMatchesForInputSource (const ShortcutInputSource& source) const
{
    juce::Array<TrackSlotMatch> result;

    if (! source.isValid())
        return result;

    for (const auto& track : trackSlotShortcuts)
    {
        for (int i = 0; i < maxNumPluginSlots; ++i)
        {
            if (track.second[static_cast<size_t> (i)].inputSource.matches (source))
                result.add ({ track.first, i });
        }
    }

    return result;
}

//==============================================================================
juce::Array<TrackSlotMatch> ShortcutSettings::findSlotMatchesForKey (const juce::KeyPress& key) const
{
    if (! key.isValid())
        return {};

    return findSlotMatchesForInputSource (ShortcutInputSource (key));
}

//==============================================================================
const ShortcutInputSource& ShortcutSettings::getTrackMuteShortcut (int trackIndex) const
{
    static const ShortcutInputSource emptySource;

    auto it = trackMuteShortcuts.find (trackIndex);
    return it == trackMuteShortcuts.end() ? emptySource : it->second;
}

//==============================================================================
void ShortcutSettings::setTrackMuteShortcut (int trackIndex, const ShortcutInputSource& source)
{
    if (trackIndex < 0)
        return;

    if (source.isValid())
        trackMuteShortcuts[trackIndex] = source;
    else
        trackMuteShortcuts.erase (trackIndex);
}

//==============================================================================
juce::Array<int> ShortcutSettings::findTrackMuteMatches (const ShortcutInputSource& source) const
{
    juce::Array<int> result;

    if (! source.isValid())
        return result;

    for (const auto& entry : trackMuteShortcuts)
        if (entry.second.matches (source))
            result.add (entry.first);

    return result;
}

//==============================================================================
void ShortcutSettings::removeTrack (int trackIndex)
{
    if (trackIndex < 0)
        return;

    trackSlotShortcuts.erase (trackIndex);

    // 后续轨道的快捷键配置整体前移，保持与轨道索引一致
    std::map<int, std::array<SlotShortcut, maxNumPluginSlots>> shifted;

    for (auto& entry : trackSlotShortcuts)
        shifted[entry.first > trackIndex ? entry.first - 1 : entry.first] = entry.second;

    trackSlotShortcuts = std::move (shifted);

    trackMuteShortcuts.erase (trackIndex);

    std::map<int, ShortcutInputSource> shiftedMute;

    for (auto& entry : trackMuteShortcuts)
        shiftedMute[entry.first > trackIndex ? entry.first - 1 : entry.first] = entry.second;

    trackMuteShortcuts = std::move (shiftedMute);
}

//==============================================================================
template <typename ValueType, typename DefaultFactory>
static void reorderTrackMap (std::map<int, ValueType>& map, int fromIndex, int toIndex,
                             DefaultFactory&& makeDefault)
{
    if (fromIndex == toIndex || fromIndex < 0 || toIndex < 0)
        return;

    ValueType moving = makeDefault();

    if (auto it = map.find (fromIndex); it != map.end())
    {
        moving = std::move (it->second);
        map.erase (it);
    }

    std::map<int, ValueType> shifted;

    for (auto& entry : map)
    {
        int key = entry.first;

        if (fromIndex < toIndex)
        {
            if (key > fromIndex && key <= toIndex)
                --key;
        }
        else
        {
            if (key >= toIndex && key < fromIndex)
                ++key;
        }

        shifted[key] = std::move (entry.second);
    }

    shifted[toIndex] = std::move (moving);
    map = std::move (shifted);
}

//==============================================================================
void ShortcutSettings::moveTrack (int fromIndex, int toIndex)
{
    reorderTrackMap (trackSlotShortcuts, fromIndex, toIndex,
                     [] { return std::array<SlotShortcut, maxNumPluginSlots> {}; });

    reorderTrackMap (trackMuteShortcuts, fromIndex, toIndex,
                     [] { return ShortcutInputSource {}; });
}

//==============================================================================
std::unique_ptr<juce::XmlElement> ShortcutSettings::toXml() const
{
    auto xml = std::make_unique<juce::XmlElement> ("ShortcutSettings");
    xml->setAttribute ("version", 4);

    auto globalsXml = std::make_unique<juce::XmlElement> ("GlobalShortcuts");

    for (size_t i = 0; i < globalShortcuts.size(); ++i)
    {
        auto action = static_cast<GlobalShortcutAction> (i);
        auto keyXml = std::make_unique<juce::XmlElement> ("Shortcut");
        keyXml->setAttribute ("action", static_cast<int> (action));
        keyXml->setAttribute ("keyCode", globalShortcuts[i].getKeyCode());
        keyXml->setAttribute ("modifiers", static_cast<int> (globalShortcuts[i].getModifiers().getRawFlags()));
        keyXml->setAttribute ("textCharacter", juce::String::charToString (globalShortcuts[i].getTextCharacter()));
        globalsXml->addChildElement (keyXml.release());
    }

    xml->addChildElement (globalsXml.release());

    auto slotsXml = std::make_unique<juce::XmlElement> ("SlotShortcuts");

    for (const auto& track : trackSlotShortcuts)
    {
        for (int i = 0; i < maxNumPluginSlots; ++i)
        {
            const auto& shortcut = track.second[static_cast<size_t> (i)];

            if (! shortcut.isAssigned())
                continue;

            auto slotXml = shortcut.toXml ("Slot");
            slotXml->setAttribute ("track", track.first);
            slotXml->setAttribute ("index", i);
            slotsXml->addChildElement (slotXml.release());
        }
    }

    xml->addChildElement (slotsXml.release());

    auto muteXml = std::make_unique<juce::XmlElement> ("TrackMuteShortcuts");

    for (const auto& entry : trackMuteShortcuts)
    {
        if (! entry.second.isValid())
            continue;

        auto trackXml = std::make_unique<juce::XmlElement> ("Track");
        trackXml->setAttribute ("track", entry.first);
        entry.second.writeToXml (*trackXml);
        muteXml->addChildElement (trackXml.release());
    }

    xml->addChildElement (muteXml.release());

    return xml;
}

//==============================================================================
bool ShortcutSettings::fromXml (const juce::XmlElement& xml)
{
    if (! xml.hasTagName ("ShortcutSettings"))
        return false;

    if (auto* globalsXml = xml.getChildByName ("GlobalShortcuts"))
    {
        for (auto* child = globalsXml->getFirstChildElement(); child != nullptr; child = child->getNextElement())
        {
            if (child->hasTagName ("Shortcut"))
            {
                auto actionIndex = child->getIntAttribute ("action", -1);

                if (juce::isPositiveAndBelow (actionIndex, static_cast<int> (GlobalShortcutAction::numActions)))
                {
                    auto keyCode   = child->getIntAttribute ("keyCode");
                    auto modifiers = juce::ModifierKeys (child->getIntAttribute ("modifiers", 0));
                    auto textChar  = child->getStringAttribute ("textCharacter")[0];

                    globalShortcuts[static_cast<size_t> (actionIndex)] = juce::KeyPress (keyCode, modifiers, textChar);
                }
            }
        }
    }

    trackSlotShortcuts.clear();
    trackMuteShortcuts.clear();

    if (auto* slotsXml = xml.getChildByName ("SlotShortcuts"))
    {
        for (auto* child = slotsXml->getFirstChildElement(); child != nullptr; child = child->getNextElement())
        {
            if (child->hasTagName ("Slot"))
            {
                // 旧版（version < 3）没有 track 属性，默认归到第 0 轨
                auto trackIndex = child->getIntAttribute ("track", 0);
                auto index      = child->getIntAttribute ("index", -1);

                if (trackIndex >= 0 && juce::isPositiveAndBelow (index, maxNumPluginSlots))
                {
                    SlotShortcut slot;

                    if (slot.fromXml (*child))
                        setSlotShortcut (trackIndex, index, slot);
                }
            }
        }
    }

    if (auto* muteXml = xml.getChildByName ("TrackMuteShortcuts"))
    {
        for (auto* child = muteXml->getFirstChildElement(); child != nullptr; child = child->getNextElement())
        {
            if (! child->hasTagName ("Track"))
                continue;

            const int trackIndex = child->getIntAttribute ("track", -1);

            if (trackIndex < 0)
                continue;

            ShortcutInputSource source;

            if (source.readFromXml (*child) && source.isValid())
                trackMuteShortcuts[trackIndex] = source;
        }
    }

    return true;
}

//==============================================================================
juce::String ShortcutSettings::toXmlString() const
{
    auto xml = toXml();
    return xml->toString();
}

//==============================================================================
bool ShortcutSettings::fromXmlString (const juce::String& text)
{
    if (text.isEmpty())
        return false;

    auto xml = juce::XmlDocument::parse (text);

    if (xml == nullptr)
        return false;

    return fromXml (*xml);
}

//==============================================================================
juce::String ShortcutSettings::getGlobalShortcutActionName (GlobalShortcutAction action)
{
    switch (action)
    {
        case GlobalShortcutAction::bringWindowToFront:     return TRANS ("将窗口置于最前");
        default:                                           return TRANS ("未知");
    }
}

//==============================================================================
juce::String ShortcutSettings::getGlobalShortcutActionDescription (GlobalShortcutAction action)
{
    switch (action)
    {
        case GlobalShortcutAction::bringWindowToFront:     return TRANS ("显示并聚焦 MiniMixer 主窗口。");
        default:                                           return {};
    }
}

//==============================================================================
juce::String ShortcutSettings::slotShortcutModeToString (SlotShortcutMode mode)
{
    return mode == SlotShortcutMode::holdToggle ? "hold" : "cycle";
}

//==============================================================================
SlotShortcutMode ShortcutSettings::stringToSlotShortcutMode (const juce::String& text)
{
    return text.equalsIgnoreCase ("hold") ? SlotShortcutMode::holdToggle : SlotShortcutMode::cycleToggle;
}

} // namespace minimixer
