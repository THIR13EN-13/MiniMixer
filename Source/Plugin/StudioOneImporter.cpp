#include "StudioOneImporter.h"

#include <cstring>

namespace minimixer
{
namespace
{

juce::XmlElement* findChildWithXmlId (juce::XmlElement& parent, const juce::String& id)
{
    for (auto* child = parent.getFirstChildElement(); child != nullptr;
         child = child->getNextElement())
    {
        if (child->getStringAttribute ("x:id") == id)
            return child;
    }

    return nullptr;
}

bool readArchiveEntry (juce::ZipFile& archive, const juce::String& path,
                       juce::MemoryBlock& destination)
{
    auto* entry = archive.getEntry (path.replaceCharacters ("\\", "/"), true);

    if (entry == nullptr)
        return false;

    std::unique_ptr<juce::InputStream> input (archive.createStreamForEntry (*entry));

    if (input == nullptr)
        return false;

    destination.reset();
    input->readIntoMemoryBlock (destination);
    return destination.getSize() > 0;
}

std::unique_ptr<juce::XmlElement> readXmlEntry (juce::ZipFile& archive,
                                                const juce::String& path)
{
    auto* entry = archive.getEntry (path, true);

    if (entry == nullptr)
        return {};

    std::unique_ptr<juce::InputStream> input (archive.createStreamForEntry (*entry));

    if (input == nullptr)
        return {};

    return juce::XmlDocument::parse (input->readEntireStreamAsString());
}

juce::uint32 readInt32LE (const juce::uint8* data)
{
    return (juce::uint32) data[0]
           | ((juce::uint32) data[1] << 8)
           | ((juce::uint32) data[2] << 16)
           | ((juce::uint32) data[3] << 24);
}

juce::uint64 readInt64LE (const juce::uint8* data)
{
    return (juce::uint64) readInt32LE (data)
           | ((juce::uint64) readInt32LE (data + 4) << 32);
}

bool copyChunk (const juce::MemoryBlock& preset, juce::uint64 offset,
                juce::uint64 size, juce::MemoryBlock& destination)
{
    if (offset > preset.getSize() || size > preset.getSize() - (size_t) offset)
        return false;

    destination.reset();
    destination.append (static_cast<const juce::uint8*> (preset.getData()) + (size_t) offset,
                        (size_t) size);
    return true;
}

bool parseVst3Preset (const juce::MemoryBlock& preset,
                      juce::MemoryBlock& componentState,
                      juce::MemoryBlock& controllerState)
{
    // VST3 预设头：magic、版本、32 字符类 ID、Chunk List 的文件偏移。
    if (preset.getSize() < 48
        || std::memcmp (preset.getData(), "VST3", 4) != 0)
        return false;

    const auto* bytes = static_cast<const juce::uint8*> (preset.getData());
    const auto listOffset = readInt64LE (bytes + 40);

    if (listOffset > preset.getSize()
        || preset.getSize() - (size_t) listOffset < 8
        || std::memcmp (bytes + (size_t) listOffset, "List", 4) != 0)
        return false;

    const auto entryCount = readInt32LE (bytes + (size_t) listOffset + 4);

    // 每个条目为 4 字符 ID、8 字节偏移、8 字节长度。
    if (entryCount > (preset.getSize() - (size_t) listOffset - 8) / 20)
        return false;

    for (juce::uint32 i = 0; i < entryCount; ++i)
    {
        const auto entryOffset = (size_t) listOffset + 8 + (size_t) i * 20;
        const auto chunkOffset = readInt64LE (bytes + entryOffset + 4);
        const auto chunkSize = readInt64LE (bytes + entryOffset + 12);

        if (std::memcmp (bytes + entryOffset, "Comp", 4) == 0)
        {
            if (! copyChunk (preset, chunkOffset, chunkSize, componentState))
                return false;
        }
        else if (std::memcmp (bytes + entryOffset, "Cont", 4) == 0)
        {
            if (! copyChunk (preset, chunkOffset, chunkSize, controllerState))
                return false;
        }
    }

    return componentState.getSize() > 0;
}

juce::MemoryBlock makeJuceVst3State (const juce::MemoryBlock& componentState,
                                     const juce::MemoryBlock& controllerState)
{
    juce::XmlElement state ("VST3PluginState");
    state.createNewChildElement ("IComponent")->addTextElement (
        componentState.toBase64Encoding());

    if (controllerState.getSize() > 0)
        state.createNewChildElement ("IEditController")->addTextElement (
            controllerState.toBase64Encoding());

    juce::MemoryBlock result;
    juce::AudioProcessor::copyXmlToBinary (state, result);
    return result;
}

juce::String normaliseClassId (const juce::String& classId)
{
    return classId.trim().removeCharacters ("{}-").toUpperCase();
}

} // namespace

std::optional<int> getStudioOneVst3UniqueId (const juce::String& classId)
{
    const auto id = normaliseClassId (classId);

    if (id.length() != 32 || ! id.containsOnly ("0123456789ABCDEF"))
        return {};

    // JUCE 先把 Windows GUID 布局规范化为四个大端 uint32，再以 31 为乘数哈希。
    juce::uint32 hash = 0;

    for (int i = 0; i < 4; ++i)
        hash = hash * 31 + (juce::uint32) id.substring (i * 8, i * 8 + 8).getHexValue64();

    return (int) hash;
}

bool loadStudioOneSong (const juce::File& songFile, StudioOneSong& result,
                        juce::String& errorMessage)
{
    result = {};
    errorMessage.clear();

    if (! songFile.existsAsFile())
    {
        errorMessage = TRANS ("文件不存在。");
        return false;
    }

    juce::ZipFile archive (songFile);
    auto mixerXml = readXmlEntry (archive, "Devices/audiomixer.xml");

    if (mixerXml == nullptr || ! mixerXml->hasTagName ("AudioMixer"))
    {
        errorMessage = TRANS ("不是有效的 Studio One 工程，或缺少 Devices/audiomixer.xml。");
        return false;
    }

    auto* channelsXml = findChildWithXmlId (*mixerXml, "channels");

    if (channelsXml == nullptr)
    {
        errorMessage = TRANS ("Studio One 工程中没有混音器通道数据。");
        return false;
    }

    for (auto* groupXml = channelsXml->getFirstChildElement(); groupXml != nullptr;
         groupXml = groupXml->getNextElement())
    {
        if (! groupXml->hasTagName ("ChannelGroup"))
            continue;

        const auto groupName = groupXml->getStringAttribute ("name");
        const bool groupIsBus = groupName.containsIgnoreCase ("FX")
                                || groupName.containsIgnoreCase ("Bus")
                                || groupName.containsIgnoreCase ("Group");

        for (auto* channelXml = groupXml->getFirstChildElement(); channelXml != nullptr;
             channelXml = channelXml->getNextElement())
        {
            auto* insertsXml = findChildWithXmlId (*channelXml, "Inserts");

            if (insertsXml == nullptr)
                continue;

            StudioOneChannel channel;
            channel.name = channelXml->getStringAttribute ("label",
                           channelXml->getStringAttribute ("name")).trim();

            const auto channelType = channelXml->getTagName();
            channel.isBus = groupIsBus
                            || channelType.containsIgnoreCase ("FX")
                            || channelType.containsIgnoreCase ("Bus")
                            || channelType.containsIgnoreCase ("Group");

            for (auto* effectXml = insertsXml->getFirstChildElement(); effectXml != nullptr;
                 effectXml = effectXml->getNextElement())
            {
                auto* pathXml = findChildWithXmlId (*effectXml, "presetPath");

                if (pathXml == nullptr)
                    continue;

                StudioOneEffect effect;

                if (auto* deviceData = findChildWithXmlId (*effectXml, "deviceData"))
                    effect.name = deviceData->getStringAttribute ("name");

                if (auto* classIdXml = findChildWithXmlId (*effectXml, "deviceClassID"))
                    effect.classId = classIdXml->getStringAttribute ("uid");

                auto presetType = juce::String();
                if (auto* ghostData = findChildWithXmlId (*effectXml, "ghostData"))
                    presetType = ghostData->getStringAttribute ("presetType");

                const auto presetPath = pathXml->getStringAttribute ("text").trim();
                effect.isVst3 = presetType.equalsIgnoreCase ("vstpreset")
                                || presetPath.endsWithIgnoreCase (".vstpreset");

                if (! effect.isVst3)
                {
                    ++result.builtInEffectCount;
                    channel.effects.push_back (std::move (effect));
                    continue;
                }

                juce::MemoryBlock preset, componentState, controllerState;

                if (readArchiveEntry (archive, presetPath, preset)
                    && parseVst3Preset (preset, componentState, controllerState))
                {
                    effect.pluginState = makeJuceVst3State (componentState, controllerState);
                }
                else
                {
                    result.warnings.add (channel.name + " / " + effect.name
                                         + TRANS ("：VST3 预设读取失败"));
                }

                channel.effects.push_back (std::move (effect));
            }

            // 空效果链也保留，由导入流程创建对应的空轨道。
            result.channels.push_back (std::move (channel));
        }
    }

    if (result.channels.empty())
    {
        errorMessage = TRANS ("该工程没有可读取的混音器通道。");
        return false;
    }

    return true;
}

} // namespace minimixer
