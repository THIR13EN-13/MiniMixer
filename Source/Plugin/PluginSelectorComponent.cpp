/*
  ==============================================================================

    PluginSelectorComponent.cpp
    按厂商分组（可折叠）的插件选择对话框内容组件。

  ==============================================================================
*/

#include "PluginSelectorComponent.h"
#include "LookAndFeel/MixerLookAndFeel.h"

#include <map>

namespace minimixer
{

//==============================================================================
namespace
{
    struct PluginNameComparator
    {
        static int compareElements (const juce::PluginDescription& a,
                                    const juce::PluginDescription& b)
        {
            return a.name.compareNatural (b.name);
        }
    };

    constexpr int groupIndent          = 10;
    constexpr int pluginIndent         = 26;
    constexpr int rowPadding           = 8;
    constexpr int arrowReserve         = 22;

    juce::String getVendorName (const juce::PluginDescription& desc)
    {
        auto vendor = desc.manufacturerName.trim();

        if (vendor.isEmpty())
            vendor = TRANS ("未知厂商");

        return vendor;
    }

    juce::String getPluginIdentifier (const juce::PluginDescription& desc)
    {
        return desc.pluginFormatName == "Internal" ? desc.fileOrIdentifier
                                                   : desc.createIdentifierString();
    }

    juce::String getCollapseArrow (bool expanded)
    {
        // ▾ / ▸
        return juce::String::fromUTF8 (expanded ? "\xE2\x96\xBE" : "\xE2\x96\xB8");
    }
}

//==============================================================================
class PluginSelectorComponent::CloseButton  : public juce::Button
{
public:
    CloseButton() : juce::Button ("closePluginSelector")
    {
        setTooltip (TRANS ("关闭"));
    }

    void paintButton (juce::Graphics& g, bool highlighted, bool down) override
    {
        auto bounds = getLocalBounds().toFloat().reduced (2.0f);

        g.setColour (down ? MixerLookAndFeel::getAccentColour()
                          : highlighted ? MixerLookAndFeel::getElevatedColour()
                                        : juce::Colours::transparentBlack);
        g.fillRoundedRectangle (bounds, 4.0f);

        g.setColour (highlighted ? MixerLookAndFeel::getTextColour()
                                 : MixerLookAndFeel::getMutedTextColour());

        const auto centre = bounds.getCentre();
        constexpr float extent = 5.0f;
        g.drawLine (centre.x - extent, centre.y - extent,
                    centre.x + extent, centre.y + extent, 1.4f);
        g.drawLine (centre.x + extent, centre.y - extent,
                    centre.x - extent, centre.y + extent, 1.4f);
    }
};

//==============================================================================
PluginSelectorComponent::PluginSelectorComponent (juce::Array<juce::PluginDescription> pluginTypes,
                                                  const juce::String& currentPluginIdentifier,
                                                  ResultCallback callback,
                                                  juce::LookAndFeel* lookAndFeelToUse)
    : allTypes (std::move (pluginTypes)),
      currentIdentifier (currentPluginIdentifier),
      onResult (std::move (callback))
{
    if (lookAndFeelToUse != nullptr)
        setLookAndFeel (lookAndFeelToUse);

    PluginNameComparator comparator;
    allTypes.sort (comparator);

    addAndMakeVisible (searchEditor);
    addAndMakeVisible (listBox);
    addChildComponent (emptyLabel);

    closeButton = std::make_unique<CloseButton>();
    closeButton->onClick = [this] { closeDialog(); };
    addAndMakeVisible (*closeButton);

    searchEditor.setTextToShowWhenEmpty (TRANS("搜索插件..."),
                                         MixerLookAndFeel::getMutedTextColour());
    searchEditor.setCaretVisible (true);
    searchEditor.setSelectAllWhenFocused (true);
    searchEditor.addListener (this);

    listBox.setRowHeight (28);
    listBox.setMultipleSelectionEnabled (false);
    listBox.setColour (juce::ListBox::backgroundColourId, MixerLookAndFeel::getSurfaceColour());
    listBox.setColour (juce::ListBox::outlineColourId,   juce::Colours::transparentBlack);
    listBox.setColour (juce::ListBox::textColourId,      MixerLookAndFeel::getTextColour());

    emptyLabel.setJustificationType (juce::Justification::centred);
    emptyLabel.setText (TRANS("没有匹配的插件"), juce::dontSendNotification);
    emptyLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getMutedTextColour());
    emptyLabel.setInterceptsMouseClicks (false, false);

    applyFilter();

    setSize (480, 600);
}

//==============================================================================
PluginSelectorComponent::~PluginSelectorComponent() = default;

//==============================================================================
void PluginSelectorComponent::resized()
{
    auto bounds = getLocalBounds().reduced (8);
    auto searchBar = bounds.removeFromTop (32);

    closeButton->setBounds (searchBar.removeFromRight (26).reduced (0, 3));
    searchBar.removeFromRight (6);

    searchEditor.setBounds (searchBar.reduced (0, 4));

    bounds.removeFromTop (4);
    listBox.setBounds (bounds);
    emptyLabel.setBounds (listBox.getBounds());
}

void PluginSelectorComponent::visibilityChanged()
{
    if (isVisible())
        searchEditor.grabKeyboardFocus();
}

//==============================================================================
void PluginSelectorComponent::paint (juce::Graphics& g)
{
    g.fillAll (MixerLookAndFeel::getBackgroundColour());
}

//==============================================================================
void PluginSelectorComponent::textEditorTextChanged (juce::TextEditor&)
{
    applyFilter();
}

//==============================================================================
int PluginSelectorComponent::getNumRows()
{
    return rows.size();
}

const juce::PluginDescription* PluginSelectorComponent::getPluginDescriptionForRow (int row) const
{
    if (! juce::isPositiveAndBelow (row, rows.size()))
        return nullptr;

    const auto typeIndex = rows.getReference (row).typeIndex;
    if (! juce::isPositiveAndBelow (typeIndex, allTypes.size()))
        return nullptr;

    return &allTypes.getReference (typeIndex);
}

//==============================================================================
void PluginSelectorComponent::paintListBoxItem (int rowNumber, juce::Graphics& g,
                                                int width, int height, bool rowIsSelected)
{
    if (! juce::isPositiveAndBelow (rowNumber, rows.size()))
        return;

    const auto& row = rows.getReference (rowNumber);
    const auto surfaceColour = MixerLookAndFeel::getSurfaceColour();

    if (row.isGroup())
    {
        const auto& group = groups.getReference (row.groupIndex);
        g.fillAll (surfaceColour.brighter (0.07f));

        const bool expanded = filtering || isGroupExpanded (group.name);

        g.setColour (MixerLookAndFeel::getTextColour());
        g.setFont (juce::Font (juce::FontOptions (14.0f)).boldened());

        auto textBounds = juce::Rectangle<int> (rowPadding + arrowReserve, 0,
                                                juce::jmax (0, width - rowPadding * 2 - arrowReserve),
                                                height);
        g.drawText (group.name, textBounds, juce::Justification::centredLeft, true);

        auto arrowBounds = juce::Rectangle<int> (rowPadding, 0, arrowReserve, height);
        g.drawText (getCollapseArrow (expanded), arrowBounds,
                    juce::Justification::centredLeft, false);

        g.setColour (MixerLookAndFeel::getMutedTextColour());
        g.setFont (juce::Font (juce::FontOptions (14.0f)));
        g.drawText ("(" + juce::String (group.typeIndices.size()) + ")",
                    textBounds, juce::Justification::centredRight, false);

        g.setColour (MixerLookAndFeel::getBorderColour());
        g.drawHorizontalLine (height - 1, 0.0f, (float) width);
        return;
    }

    const auto* descPtr = getPluginDescriptionForRow (rowNumber);
    if (descPtr == nullptr)
        return;

    const auto& desc = *descPtr;
    const bool isCurrent = getPluginIdentifier (desc) == currentIdentifier;

    const auto selectedColour = MixerLookAndFeel::getAccentColour();
    g.fillAll (rowIsSelected ? selectedColour : surfaceColour);

    auto textColour = rowIsSelected ? MixerLookAndFeel::getBackgroundColour()
                                    : MixerLookAndFeel::getTextColour();
    if (isCurrent && ! rowIsSelected)
        textColour = MixerLookAndFeel::getAccentColour();

    g.setColour (textColour);
    g.setFont (juce::Font (juce::FontOptions (14.0f)));

    auto textBounds = juce::Rectangle<int> (pluginIndent, 0,
                                            juce::jmax (0, width - pluginIndent - rowPadding),
                                            height);
    g.drawText (desc.name, textBounds, juce::Justification::centredLeft, true);
}

//==============================================================================
void PluginSelectorComponent::listBoxItemClicked (int row, const juce::MouseEvent&)
{
    if (! juce::isPositiveAndBelow (row, rows.size()))
        return;

    if (rows.getReference (row).isGroup())
        toggleGroup (rows.getReference (row).groupIndex);
}

void PluginSelectorComponent::listBoxItemDoubleClicked (int row, const juce::MouseEvent&)
{
    if (! juce::isPositiveAndBelow (row, rows.size()))
        return;

    if (rows.getReference (row).isGroup())
    {
        toggleGroup (rows.getReference (row).groupIndex);
        return;
    }

    if (auto* desc = getPluginDescriptionForRow (row))
        commitSelection (*desc);
}

void PluginSelectorComponent::returnKeyPressed (int lastRowSelected)
{
    if (! juce::isPositiveAndBelow (lastRowSelected, rows.size()))
        return;

    if (rows.getReference (lastRowSelected).isGroup())
    {
        toggleGroup (rows.getReference (lastRowSelected).groupIndex);
        return;
    }

    if (auto* desc = getPluginDescriptionForRow (lastRowSelected))
        commitSelection (*desc);
}

//==============================================================================
bool PluginSelectorComponent::isGroupExpanded (const juce::String& groupName) const
{
    return expandedGroups.contains (groupName, true);
}

void PluginSelectorComponent::toggleGroup (int groupIndex)
{
    if (! juce::isPositiveAndBelow (groupIndex, groups.size()))
        return;

    const auto name = groups.getReference (groupIndex).name;

    if (expandedGroups.contains (name, true))
        expandedGroups.removeString (name, true);
    else
        expandedGroups.add (name);

    const int anchorGroup = groupIndex;
    rebuildRows();
    listBox.updateContent();

    // 保持被点击的厂商标头可见
    for (int i = 0; i < rows.size(); ++i)
    {
        if (rows.getReference (i).groupIndex == anchorGroup)
        {
            listBox.selectRow (i);
            break;
        }
    }
}

//==============================================================================
void PluginSelectorComponent::rebuildGroups (const juce::String& query)
{
    groups.clear();

    auto matchesQuery = [&query] (const juce::PluginDescription& desc) -> bool
    {
        if (query.isEmpty())
            return true;

        return desc.name.containsIgnoreCase (query)
            || desc.manufacturerName.containsIgnoreCase (query);
    };

    std::map<juce::String, juce::Array<int>> byVendor;

    for (int i = 0; i < allTypes.size(); ++i)
    {
        if (matchesQuery (allTypes.getReference (i)))
            byVendor[getVendorName (allTypes.getReference (i))].add (i);
    }

    juce::StringArray vendorNames;
    for (const auto& entry : byVendor)
        vendorNames.add (entry.first);

    vendorNames.sort (true);

    const auto internalVendorIndex = vendorNames.indexOf ("MiniMixer", true);
    if (internalVendorIndex > 0)
    {
        vendorNames.remove (internalVendorIndex);
        vendorNames.insert (0, "MiniMixer");
    }

    for (const auto& vendor : vendorNames)
    {
        Group group;
        group.name = vendor;
        group.typeIndices = byVendor[vendor];
        groups.add (group);
    }
}

void PluginSelectorComponent::rebuildRows()
{
    rows.clear();

    for (int groupIndex = 0; groupIndex < groups.size(); ++groupIndex)
    {
        const auto& group = groups.getReference (groupIndex);

        Row headerRow;
        headerRow.groupIndex = groupIndex;
        rows.add (headerRow);

        if (! filtering && ! isGroupExpanded (group.name))
            continue;

        for (auto typeIndex : group.typeIndices)
        {
            Row pluginRow;
            pluginRow.typeIndex = typeIndex;
            rows.add (pluginRow);
        }
    }
}

//==============================================================================
void PluginSelectorComponent::applyFilter()
{
    const auto query = searchEditor.getText();
    filtering = query.isNotEmpty();

    rebuildGroups (query);

    // 非搜索状态下，自动展开当前插件所在厂商
    if (! filtering && currentIdentifier.isNotEmpty())
    {
        for (const auto& group : groups)
        {
            for (auto typeIndex : group.typeIndices)
            {
                if (getPluginIdentifier (allTypes.getReference (typeIndex)) == currentIdentifier)
                {
                    if (! expandedGroups.contains (group.name, true))
                        expandedGroups.add (group.name);
                    break;
                }
            }
        }
    }

    rebuildRows();
    listBox.updateContent();

    if (rows.isEmpty())
    {
        listBox.deselectAllRows();
        emptyLabel.setVisible (true);
        return;
    }

    emptyLabel.setVisible (false);

    auto row = findRowForCurrentPlugin();
    if (row < 0)
        row = findFirstPluginRow();

    if (row < 0)
    {
        listBox.deselectAllRows();
        return;
    }

    listBox.selectRow (row);
    listBox.scrollToEnsureRowIsOnscreen (row);
}

void PluginSelectorComponent::commitSelection (const juce::PluginDescription& desc)
{
    if (hasFinished)
        return;

    hasFinished = true;

    if (onResult != nullptr)
    {
        auto cb = std::move (onResult);
        onResult = nullptr;
        cb (desc);
    }

    closeDialog();
}

int PluginSelectorComponent::findRowForCurrentPlugin() const
{
    if (currentIdentifier.isEmpty())
        return -1;

    for (int i = 0; i < rows.size(); ++i)
    {
        if (auto* desc = getPluginDescriptionForRow (i))
        {
            if (getPluginIdentifier (*desc) == currentIdentifier)
                return i;
        }
    }

    return -1;
}

int PluginSelectorComponent::findFirstPluginRow() const
{
    for (int i = 0; i < rows.size(); ++i)
    {
        if (! rows.getReference (i).isGroup())
            return i;
    }

    return -1;
}

void PluginSelectorComponent::closeDialog()
{
    if (auto* dialog = findParentComponentOfClass<juce::DialogWindow>())
    {
        dialog->exitModalState (0);
        return;
    }

    if (onDismiss != nullptr)
        onDismiss();
}

//==============================================================================
bool PluginSelectorComponent::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress (juce::KeyPress::escapeKey))
    {
        closeDialog();
        return true;
    }

    return false;
}

} // namespace minimixer
