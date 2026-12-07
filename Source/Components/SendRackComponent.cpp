#include "SendRackComponent.h"
#include "../LookAndFeel/MixerLookAndFeel.h"
#include "../Settings/AppSettings.h"
#include "PrecisionDragSlider.h"

namespace minimixer
{

namespace
{
    constexpr int rowHeight = 24;
    constexpr int dragThreshold = 6;

    bool parseSendDragDescription (const juce::var& description, int& trackIndex, int& sendIndex)
    {
        if (! description.isString())
            return false;

        const auto parts = juce::StringArray::fromTokens (description.toString(), ":", "");

        if (parts.size() != 3 || parts[0] != "send")
            return false;

        trackIndex = parts[1].getIntValue();
        sendIndex = parts[2].getIntValue();
        return trackIndex >= 0 && sendIndex >= 0;
    }
}

//==============================================================================
/** 发送电平使用整条背景填充，不绘制默认滑块拇指和轨道。 */
class SendLevelSlider  : public PrecisionDragSlider
{
public:
    SendLevelSlider()
        : PrecisionDragSlider (DragMode::horizontal, 0.1)
    {
        // 避免继承 JUCE 默认的蓝绿色，统一使用项目的中性灰强调色。
        setColour (juce::Slider::thumbColourId, MixerLookAndFeel::getAccentColour());
    }

    void setBipolar (bool shouldBeBipolar)
    {
        bipolar = shouldBeBipolar;
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        auto sliderBounds = getLocalBounds();

        if (getTextBoxPosition() != juce::Slider::NoTextBox)
        {
            sliderBounds = getLookAndFeel().getSliderLayout (*this).sliderBounds;
            sliderBounds = sliderBounds.withSizeKeepingCentre (sliderBounds.getWidth(),
                                                               juce::jmin (10, sliderBounds.getHeight()));
        }

        auto bounds = sliderBounds.toFloat().reduced (1.0f);

        if (bounds.getWidth() <= 0.0f || bounds.getHeight() <= 0.0f)
            return;

        constexpr float cornerSize = 5.0f;
        auto background = MixerLookAndFeel::getElevatedColour();

        if (isMouseOverOrDragging())
            background = background.brighter (0.06f);

        g.setColour (MixerLookAndFeel::getTrackTintedColour (*this, background));
        g.fillRoundedRectangle (bounds, cornerSize);

        const auto proportion = juce::jlimit (0.0, 1.0, valueToProportionOfLength (getValue()));
        const auto valueX = bounds.getX() + bounds.getWidth() * static_cast<float> (proportion);
        const auto centreX = bounds.getCentreX();
        const auto fillX = bipolar ? juce::jmin (centreX, valueX) : bounds.getX();
        const auto fillWidth = bipolar ? std::abs (valueX - centreX) : valueX - bounds.getX();

        if (fillWidth > 0.0f)
        {
            auto fillColour = findColour (juce::Slider::thumbColourId);

            if (fillColour.isTransparent())
                fillColour = MixerLookAndFeel::getAccentColour();

            g.setColour (MixerLookAndFeel::getTrackTintedColour (*this, fillColour)
                             .withAlpha (isEnabled() ? 0.42f : 0.22f));
            g.fillRoundedRectangle ({ fillX, bounds.getY(), fillWidth, bounds.getHeight() },
                                    juce::jmin (cornerSize, fillWidth * 0.5f));
        }

        if (bipolar)
        {
            g.setColour (MixerLookAndFeel::getBorderColour().withAlpha (0.45f));
            g.drawVerticalLine (juce::roundToInt (centreX), bounds.getY(), bounds.getBottom());
        }
    }

protected:
    double getDragPixelsForFullRange() override
    {
        auto sliderBounds = getLocalBounds();

        if (getTextBoxPosition() != juce::Slider::NoTextBox)
            sliderBounds = getLookAndFeel().getSliderLayout (*this).sliderBounds;

        return juce::jmax (1, sliderBounds.getWidth());
    }

private:
    bool bipolar = false;
};

//==============================================================================
/** 非模态发送编辑面板：ComboBox 展开时不会被其他 PopupMenu 关闭。 */
class SendEditorPanel  : public juce::Component
{
public:
    using Target = SendRackComponent::Target;

    std::function<void (const Target&)> onTargetChanged;
    std::function<void (float)> onLevelChanged;
    std::function<void (float)> onPanChanged;
    std::function<void()> onDeleteClicked;
    std::function<void()> onDismiss;

    SendEditorPanel (const std::vector<Target>& options, const Target& currentTarget, float gainDb, float panValue)
        : choices (options)
    {
        int selectedId = 0;

        for (size_t i = 0; i < choices.size(); ++i)
            if (choices[i].matches (currentTarget))
                selectedId = static_cast<int> (i) + 1;

        if (selectedId == 0)
        {
            choices.push_back (currentTarget);
            selectedId = static_cast<int> (choices.size());
        }

        for (size_t i = 0; i < choices.size(); ++i)
            target.addItem (choices[i].label.isNotEmpty() ? choices[i].label : TRANS ("无效目标"),
                            static_cast<int> (i) + 1);

        target.setSelectedId (selectedId, juce::dontSendNotification);
        target.onChange = [this]
        {
            const auto index = target.getSelectedId() - 1;

            if (onTargetChanged != nullptr && juce::isPositiveAndBelow (index, static_cast<int> (choices.size())))
                onTargetChanged (choices[static_cast<size_t> (index)]);
        };
        addAndMakeVisible (target);

        remove.onClick = [this]
        {
            if (onDeleteClicked != nullptr)
                onDeleteClicked();

            dismiss();
        };
        addAndMakeVisible (remove);

        level.setSliderStyle (juce::Slider::LinearHorizontal);
        level.setTextBoxStyle (juce::Slider::TextBoxRight, false, 36, 20);
        level.setRange (-60.0, 12.0, 0.1);
        level.setDoubleClickReturnValue (true, -6.0);
        level.setValue (gainDb, juce::dontSendNotification);
        level.onValueChange = [this]
        {
            if (onLevelChanged != nullptr)
                onLevelChanged (static_cast<float> (level.getValue()));
        };
        addAndMakeVisible (level);

        pan.setSliderStyle (juce::Slider::LinearHorizontal);
        pan.setTextBoxStyle (juce::Slider::TextBoxRight, false, 36, 20);
        pan.setRange (-100.0, 100.0, 0.1);
        pan.setTextValueSuffix ("%");
        pan.setDoubleClickReturnValue (true, 0.0);
        pan.setBipolar (true);
        pan.setTooltip (TRANS ("Pan：-100 为全左，0 为居中，100 为全右"));
        pan.setValue (panValue * 100.0, juce::dontSendNotification);
        pan.onValueChange = [this]
        {
            if (onPanChanged != nullptr)
                onPanChanged (static_cast<float> (pan.getValue() / 100.0));
        };
        addAndMakeVisible (pan);

        setSize (228, 88);
        juce::Desktop::getInstance().addGlobalMouseListener (this);
    }

    ~SendEditorPanel() override
    {
        juce::Desktop::getInstance().removeGlobalMouseListener (this);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (MixerLookAndFeel::getSurfaceColour());
        g.setColour (MixerLookAndFeel::getBorderColour());
        g.drawRect (getLocalBounds(), 1);
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced (6);
        auto targetRow = area.removeFromTop (22);
        remove.setBounds (targetRow.removeFromRight (42));
        targetRow.removeFromRight (4);
        target.setBounds (targetRow);

        area.removeFromTop (4);
        level.setBounds (area.removeFromTop (22));
        area.removeFromTop (4);
        pan.setBounds (area.removeFromTop (22));
    }

private:
    void mouseDown (const juce::MouseEvent& event) override
    {
        if (target.isPopupActive() || event.eventComponent == this
            || isParentOf (event.eventComponent))
            return;

        dismiss();
    }

    void dismiss()
    {
        auto callback = onDismiss;

        if (callback != nullptr)
            callback();
    }

    std::vector<Target> choices;
    juce::ComboBox target;
    juce::TextButton remove { TRANS ("删除") };
    SendLevelSlider level;
    SendLevelSlider pan;
};

//==============================================================================
class SendPowerButton  : public juce::Component,
                         public juce::SettableTooltipClient
{
public:
    std::function<void (bool)> onToggled;
    std::function<void (juce::Point<int>)> onPopupMenu;

    SendPowerButton()
    {
        setMouseClickGrabsKeyboardFocus (false);
        setTooltip (TRANS ("开启或关闭发送"));
    }

    void setPowerState (bool shouldBeEnabled)
    {
        if (powerOn == shouldBeEnabled)
            return;

        powerOn = shouldBeEnabled;
        repaint();
    }

    /** 圆点与开关分割线共用的颜色：关闭时与轨道背景同色，按压时变暗。 */
    juce::Colour getPowerDotColour() const
    {
        if (! powerOn)
            return MixerLookAndFeel::getSurfaceColour();

        return pressed ? MixerLookAndFeel::getMutedTextColour().darker (0.45f)
                       : MixerLookAndFeel::getAccentColour();
    }

    void paint (juce::Graphics& g) override
    {
        auto dotCentre = getLocalBounds().toFloat().getCentre();
        dotCentre.x += 1.0f;
        dotCentre.y -= 3.0f;
        const auto dotBounds = juce::Rectangle<float> (4.0f, 4.0f).withCentre (dotCentre);
        g.setColour (MixerLookAndFeel::getTrackTintedColour (*this, getPowerDotColour()));
        g.fillEllipse (dotBounds);
    }

    void mouseDown (const juce::MouseEvent& event) override
    {
        if (event.mods.isPopupMenu())
        {
            if (onPopupMenu != nullptr)
                onPopupMenu (event.getScreenPosition());
            return;
        }

        if (! isEnabled())
            return;

        pressed = true;
        repaint();
    }

    void mouseUp (const juce::MouseEvent& event) override
    {
        const bool shouldToggle = pressed && isEnabled() && getLocalBounds().contains (event.getPosition());
        pressed = false;
        repaint();

        if (shouldToggle && onToggled != nullptr)
            onToggled (! powerOn);
    }

private:
    bool powerOn = true;
    bool pressed = false;
};

//==============================================================================
class SendRackComponent::Row  : public juce::Component
{
public:
    Row (SendRackComponent& rack, int rowIndex)
        : owner (rack), index (rowIndex)
    {
        setWantsKeyboardFocus (true);

        level.setSliderStyle (juce::Slider::LinearHorizontal);
        level.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        level.setRange (-60.0, 12.0, 0.1);
        level.setDoubleClickReturnValue (true, -6.0);
        level.setWantsKeyboardFocus (false);
        level.addMouseListener (this, false);
        addAndMakeVisible (level);

        auto togglePower = [this] (bool enabled)
        {
            if (! juce::isPositiveAndBelow (index, static_cast<int> (owner.entries.size())))
                return;

            owner.entries[static_cast<size_t> (index)].enabled = enabled;
            setData (owner.entries[static_cast<size_t> (index)], owner.settingsLocked);
            owner.listeners.call ([this, enabled] (Listener& l)
            {
                l.sendEnableChanged (owner.trackIndex, index, enabled);
            });
        };
        powerButton.onToggled = togglePower;
        powerButton.onPopupMenu = [this] (juce::Point<int> screenPosition)
        {
            owner.showRowMenu (index, screenPosition);
        };
        addAndMakeVisible (powerButton);

        lockedPowerButton.setClickingTogglesState (true);
        lockedPowerButton.setColour (juce::TextButton::buttonColourId,
                                     MixerLookAndFeel::getSurfaceColour());
        lockedPowerButton.setColour (juce::TextButton::buttonOnColourId,
                                     MixerLookAndFeel::getElevatedColour());
        lockedPowerButton.setTooltip (TRANS ("单击开启或关闭发送"));
        lockedPowerButton.onClick = [this, togglePower]
        {
            togglePower (lockedPowerButton.getToggleState());
        };
        addChildComponent (lockedPowerButton);

        nameLabel.setJustificationType (juce::Justification::centredLeft);
        nameLabel.getProperties().set ("clipTextDirectly", true);
        nameLabel.setMinimumHorizontalScale (1.0f);
        valueLabel.setJustificationType (juce::Justification::centredRight);

        for (auto* label : { &nameLabel, &valueLabel })
        {
            label->setFont (juce::Font (juce::FontOptions (12.0f)));
            label->setInterceptsMouseClicks (false, false);
            addAndMakeVisible (*label);
        }

        nameLabel.setFont (juce::Font (juce::FontOptions (11.0f)));
        valueLabel.setFont (juce::Font (juce::FontOptions (12.0f)));
        valueLabel.setMinimumHorizontalScale (0.85f);
    }

    void setData (const Entry& entry, bool locked)
    {
        const bool lockModeChanged = lockedPowerButton.isVisible() != locked;

        updating = true;
        level.setValue (entry.gainDb, juce::dontSendNotification);
        updating = false;

        nameLabel.setText (entry.target.label.isNotEmpty() ? entry.target.label : TRANS ("无效目标"),
                           juce::dontSendNotification);
        nameLabel.setJustificationType (locked ? juce::Justification::centred
                                               : juce::Justification::centredLeft);
        valueLabel.setText (juce::String (entry.gainDb, 1), juce::dontSendNotification);
        valueLabel.setVisible (! locked);

        const auto textColour = entry.blocked ? juce::Colour (0xFFE05252)
                                              : MixerLookAndFeel::getTextColour();

        for (auto* label : { &nameLabel, &valueLabel })
            label->setColour (juce::Label::textColourId, textColour);

        const auto tooltip = locked ? TRANS ("单击开启或关闭发送")
                                    : entry.blocked ? TRANS ("该发送会形成反馈环路，未连接")
                                                    : TRANS ("横向拖动调整电平；上下拖动排序，Alt+方向键也可排序");
        level.setTooltip (tooltip);
        nameLabel.setTooltip (tooltip);
        valueLabel.setTooltip (tooltip);
        level.setEnabled (! locked);
        level.setInterceptsMouseClicks (! locked, false);
        level.setVisible (! locked);
        level.setAlpha (entry.enabled ? 1.0f : 0.55f);
        powerButton.setPowerState (entry.enabled);
        powerButton.setEnabled (! locked);
        powerButton.setVisible (! locked);
        lockedPowerButton.setToggleState (entry.enabled, juce::dontSendNotification);
        lockedPowerButton.setVisible (locked);
        level.setColour (juce::Slider::thumbColourId,
                         entry.blocked ? juce::Colour (0xFFE05252)
                                       : entry.enabled ? MixerLookAndFeel::getAccentColour()
                                                       : MixerLookAndFeel::getMutedTextColour());

        for (auto* label : { &nameLabel, &valueLabel })
            label->setAlpha (entry.enabled ? 1.0f : 0.60f);

        if (lockModeChanged)
            resized();
    }

    void setDropTargetHighlighted (bool highlighted)
    {
        if (dropTargetHighlighted == highlighted)
            return;

        dropTargetHighlighted = highlighted;
        repaint();
    }

    void paint (juce::Graphics& g) override
    {
        if (dropTargetHighlighted)
        {
            g.setColour (MixerLookAndFeel::getTrackTintedColour (
                *this, MixerLookAndFeel::getAccentColour()).withAlpha (0.30f));
            g.fillRoundedRectangle (getLocalBounds().toFloat().reduced (1.0f), 3.0f);
        }
    }

    void paintOverChildren (juce::Graphics& g) override
    {
        if (! powerButton.isVisible())
            return;

        constexpr float separatorX = 13.5f;
        // 分割线始终使用轨道背景色
        g.setColour (MixerLookAndFeel::getTrackTintedColour (
            *this, MixerLookAndFeel::getSurfaceColour()));
        g.drawLine (separatorX, 3.0f, separatorX,
                    static_cast<float> (getHeight() - 3), 1.0f);
    }

    void resized() override
    {
        level.setBounds (getLocalBounds());
        lockedPowerButton.setBounds (getLocalBounds());

        if (powerButton.isVisible())
            powerButton.setBounds (3, 0, 7, getHeight());

        auto textArea = getLocalBounds().reduced (2, 0);

        if (powerButton.isVisible())
            textArea.removeFromLeft (9);

        if (valueLabel.isVisible())
        {
            auto valueArea = textArea.removeFromRight (32);
            valueLabel.setBounds (valueArea);

            // 数值仍在原 32px 区域内右对齐；名称可以使用数值文字左侧的空白。
            const auto valueTextWidth = juce::jmin (valueArea.getWidth() - 4,
                juce::GlyphArrangement::getStringWidthInt (valueLabel.getFont(), valueLabel.getText()));
            const auto valueTextLeft = valueArea.getRight() - valueTextWidth - 2;
            textArea.setRight (juce::jmax (textArea.getX(), valueTextLeft - 2));
        }

        nameLabel.setBounds (textArea);
    }

    void mouseDown (const juce::MouseEvent& event) override
    {
        if (event.mods.isPopupMenu())
        {
            owner.showRowMenu (index, event.getScreenPosition());
            return;
        }

        mouseDownScreen = event.getScreenPosition();
        dragging = false;
        grabKeyboardFocus();
    }

    void mouseDrag (const juce::MouseEvent& event) override
    {
        if (owner.settingsLocked || dragging || event.mods.isRightButtonDown())
            return;

        const auto delta = event.getScreenPosition() - mouseDownScreen;
        const auto absX = std::abs (delta.getX());
        const auto absY = std::abs (delta.getY());

        if (absY < dragThreshold || absY <= absX)
            return;

        if (auto* container = juce::DragAndDropContainer::findParentDragContainerFor (this))
        {
            dragging = true;
            container->startDragging (juce::var ("send:" + juce::String (owner.trackIndex)
                                                 + ":" + juce::String (index)), this);
        }
    }

    void mouseUp (const juce::MouseEvent&) override
    {
        dragging = false;
    }

    SendLevelSlider level;
    SendPowerButton powerButton;
    juce::TextButton lockedPowerButton;
    juce::Label nameLabel;
    juce::Label valueLabel;
    bool updating = false;

private:
    SendRackComponent& owner;
    int index = 0;
    juce::Point<int> mouseDownScreen;
    bool dragging = false;
    bool dropTargetHighlighted = false;
};

//==============================================================================
SendRackComponent::SendRackComponent()
{
    viewport.setViewedComponent (&content, false);
    viewport.setScrollBarsShown (false, false, true, false);
    viewport.setScrollBarThickness (8);
    addAndMakeVisible (viewport);
    addChildComponent (scrollBar);

    addButton.setColour (juce::TextButton::buttonColourId,
                         MixerLookAndFeel::getBackgroundColour());
    addButton.setColour (juce::TextButton::textColourOffId,
                         MixerLookAndFeel::getMutedTextColour());
    addButton.onClick = [this] { showAddMenu(); };
    content.addAndMakeVisible (addButton);
}

SendRackComponent::~SendRackComponent() = default;

void SendRackComponent::setTargetOptions (const std::vector<Target>& newOptions)
{
    targetOptions = newOptions;
    addButton.setEnabled (! settingsLocked && ! targetOptions.empty());
}

//==============================================================================
void SendRackComponent::setEntries (const std::vector<Entry>& newEntries)
{
    bool structureChanged = entries.size() != newEntries.size();

    for (size_t i = 0; ! structureChanged && i < entries.size(); ++i)
    {
        structureChanged = ! entries[i].target.matches (newEntries[i].target);
    }

    entries = newEntries;

    if (structureChanged || rows.size() != entries.size())
        rebuildRows();
    else
        updateRowData();

    resized();
}

void SendRackComponent::setSettingsLocked (bool locked)
{
    if (settingsLocked == locked)
        return;

    settingsLocked = locked;
    addButton.setVisible (! locked);
    addButton.setEnabled (! locked && ! targetOptions.empty());

    if (locked)
        editorPanel.reset();
    updateDropTarget (-1);
    updateRowData();
    resized();
}

//==============================================================================
void SendRackComponent::rebuildRows()
{
    rows.clear();

    for (size_t i = 0; i < entries.size(); ++i)
    {
        const int rowIndex = static_cast<int> (i);
        auto row = std::make_unique<Row> (*this, rowIndex);
        row->level.onValueChange = [this, rowIndex]
        {
            if (updatingUi || settingsLocked || rowIndex >= static_cast<int> (entries.size())
                || rowIndex >= static_cast<int> (rows.size())
                || rows[static_cast<size_t> (rowIndex)]->updating)
                return;

            const auto gain = static_cast<float> (rows[static_cast<size_t> (rowIndex)]->level.getValue());
            entries[static_cast<size_t> (rowIndex)].gainDb = gain;
            rows[static_cast<size_t> (rowIndex)]->setData (entries[static_cast<size_t> (rowIndex)], settingsLocked);
            listeners.call ([&] (Listener& l) { l.sendLevelChanged (trackIndex, rowIndex, gain); });
        };

        content.addAndMakeVisible (*row);
        rows.push_back (std::move (row));
    }

    updateRowData();
}

void SendRackComponent::updateRowData()
{
    updatingUi = true;

    for (size_t i = 0; i < rows.size() && i < entries.size(); ++i)
        rows[i]->setData (entries[i], settingsLocked);

    updatingUi = false;
}

//==============================================================================
void SendRackComponent::resized()
{
    viewport.setBounds (getLocalBounds());

    const int rowCount = static_cast<int> (rows.size()) + (addButton.isVisible() ? 1 : 0);
    const int contentHeight = juce::jmax (rowHeight, rowCount * rowHeight);

    const bool needsVerticalScroll = ! AppSettings::getInstance().getHideRackScrollbars()
                                     && contentHeight > viewport.getHeight() && viewport.getHeight() > 0;
    const int scrollBarThickness = viewport.getScrollBarThickness();
    const int contentWidth = juce::jmax (1, viewport.getWidth()
                                                - (needsVerticalScroll ? scrollBarThickness : 0));
    content.setSize (contentWidth, contentHeight);

    auto scrollBarBounds = viewport.getBounds();
    scrollBarBounds.setLeft (scrollBarBounds.getRight() - scrollBarThickness);
    scrollBar.setBounds (scrollBarBounds);
    scrollBar.setVisible (needsVerticalScroll);
    scrollBar.repaint();

    auto area = content.getLocalBounds();

    for (auto& row : rows)
        row->setBounds (area.removeFromTop (rowHeight));

    if (addButton.isVisible())
        addButton.setBounds (area.removeFromTop (rowHeight));
}

//==============================================================================
bool SendRackComponent::isTargetUsed (const Target& target) const
{
    for (const auto& entry : entries)
        if (entry.target.matches (target))
            return true;

    return false;
}

void SendRackComponent::showAddMenu()
{
    if (settingsLocked || targetOptions.empty())
        return;

    juce::PopupMenu menu;
    bool hasTrackTargets = false;
    bool hasDeviceTargets = false;

    for (const auto& option : targetOptions)
        (option.outputDeviceTarget == 0 ? hasTrackTargets : hasDeviceTargets) = true;

    if (hasTrackTargets)
        menu.addSectionHeader (TRANS ("轨道 / 侧链"));

    for (size_t i = 0; i < targetOptions.size(); ++i)
        if (targetOptions[i].outputDeviceTarget == 0)
            menu.addItem (static_cast<int> (i) + 1, targetOptions[i].label, ! isTargetUsed (targetOptions[i]));

    if (hasTrackTargets && hasDeviceTargets)
        menu.addSeparator();

    if (hasDeviceTargets)
        menu.addSectionHeader (TRANS ("设备输出"));

    for (size_t i = 0; i < targetOptions.size(); ++i)
        if (targetOptions[i].outputDeviceTarget != 0)
            menu.addItem (static_cast<int> (i) + 1, targetOptions[i].label, ! isTargetUsed (targetOptions[i]));

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&addButton),
                        [safeThis = juce::Component::SafePointer<SendRackComponent> (this)] (int result)
    {
        if (safeThis == nullptr)
            return;

        const auto optionIndex = result - 1;

        if (juce::isPositiveAndBelow (optionIndex, static_cast<int> (safeThis->targetOptions.size()))
            && ! safeThis->isTargetUsed (safeThis->targetOptions[static_cast<size_t> (optionIndex)]))
        {
            safeThis->listeners.call ([&] (Listener& l)
            {
                l.sendAddRequested (safeThis->trackIndex,
                                    safeThis->targetOptions[static_cast<size_t> (optionIndex)]);
            });
        }
    });
}

//==============================================================================
void SendRackComponent::showRowMenu (int rowIndex, juce::Point<int> screenPosition)
{
    if (! juce::isPositiveAndBelow (rowIndex, static_cast<int> (entries.size())))
        return;

    if (settingsLocked)
    {
        juce::PopupMenu menu;
        menu.addItem (5, TRANS ("已锁定"), false);
        menu.showMenuAsync (juce::PopupMenu::Options()
                                .withTargetScreenArea ({ screenPosition.x, screenPosition.y, 1, 1 }));
        return;
    }

    editorPanel.reset();

    const auto& entry = entries[static_cast<size_t> (rowIndex)];
    auto panel = std::make_unique<SendEditorPanel> (targetOptions, entry.target, entry.gainDb, entry.pan);
    auto* rawPanel = panel.get();

    rawPanel->onTargetChanged = [safeThis = juce::Component::SafePointer<SendRackComponent> (this), rowIndex]
                                (const Target& target)
    {
        if (safeThis != nullptr && ! safeThis->settingsLocked
            && juce::isPositiveAndBelow (rowIndex, static_cast<int> (safeThis->entries.size())))
        {
            safeThis->listeners.call ([&] (Listener& l)
            {
                l.sendTargetChanged (safeThis->trackIndex, rowIndex, target);
            });
        }
    };
    rawPanel->onLevelChanged = [safeThis = juce::Component::SafePointer<SendRackComponent> (this), rowIndex]
                               (float gainDb)
    {
        if (safeThis != nullptr && ! safeThis->settingsLocked
            && juce::isPositiveAndBelow (rowIndex, static_cast<int> (safeThis->entries.size())))
        {
            safeThis->listeners.call ([&] (Listener& l)
            {
                l.sendLevelChanged (safeThis->trackIndex, rowIndex, gainDb);
            });
        }
    };
    rawPanel->onPanChanged = [safeThis = juce::Component::SafePointer<SendRackComponent> (this), rowIndex]
                             (float pan)
    {
        if (safeThis != nullptr && ! safeThis->settingsLocked
            && juce::isPositiveAndBelow (rowIndex, static_cast<int> (safeThis->entries.size())))
        {
            safeThis->listeners.call ([&] (Listener& l)
            {
                l.sendPanChanged (safeThis->trackIndex, rowIndex, pan);
            });
        }
    };
    rawPanel->onDeleteClicked = [safeThis = juce::Component::SafePointer<SendRackComponent> (this), rowIndex]
    {
        if (safeThis != nullptr && ! safeThis->settingsLocked
            && juce::isPositiveAndBelow (rowIndex, static_cast<int> (safeThis->entries.size())))
        {
            safeThis->listeners.call ([&] (Listener& l)
            {
                l.sendDeleteRequested (safeThis->trackIndex, rowIndex);
            });
        }
    };
    rawPanel->onDismiss = [safeThis = juce::Component::SafePointer<SendRackComponent> (this)]
    {
        if (safeThis != nullptr)
            safeThis->editorPanel.reset();
    };

    if (auto* topLevel = getTopLevelComponent())
    {
        editorPanel = std::move (panel);
        topLevel->addAndMakeVisible (*rawPanel);

        auto position = topLevel->getLocalPoint (nullptr, screenPosition);
        position.x = juce::jlimit (0, juce::jmax (0, topLevel->getWidth() - rawPanel->getWidth()), position.x);
        position.y = juce::jlimit (0, juce::jmax (0, topLevel->getHeight() - rawPanel->getHeight()), position.y);
        rawPanel->setTopLeftPosition (position);
        rawPanel->toFront (false);
    }
}

void SendRackComponent::requestMove (int fromIndex, int toIndex)
{
    if (settingsLocked || ! juce::isPositiveAndBelow (fromIndex, static_cast<int> (entries.size()))
        || ! juce::isPositiveAndBelow (toIndex, static_cast<int> (entries.size()))
        || fromIndex == toIndex)
        return;

    juce::MessageManager::callAsync (
        [safeThis = juce::Component::SafePointer<SendRackComponent> (this), fromIndex, toIndex]
        {
            if (safeThis != nullptr && ! safeThis->settingsLocked
                && juce::isPositiveAndBelow (fromIndex, static_cast<int> (safeThis->entries.size()))
                && juce::isPositiveAndBelow (toIndex, static_cast<int> (safeThis->entries.size())))
            {
                safeThis->listeners.call ([&] (Listener& l)
                {
                    l.sendOrderChanged (safeThis->trackIndex, fromIndex, toIndex);
                });
            }
        });
}

//==============================================================================
bool SendRackComponent::keyPressed (const juce::KeyPress& key)
{
    const bool up = key == juce::KeyPress (juce::KeyPress::upKey, juce::ModifierKeys::altModifier, 0);
    const bool down = key == juce::KeyPress (juce::KeyPress::downKey, juce::ModifierKeys::altModifier, 0);

    if (! up && ! down)
        return false;

    for (size_t i = 0; i < rows.size(); ++i)
    {
        if (rows[i]->hasKeyboardFocus (true))
        {
            requestMove (static_cast<int> (i), static_cast<int> (i) + (up ? -1 : 1));
            return true;
        }
    }

    return false;
}

//==============================================================================
int SendRackComponent::getRowIndexAtPoint (juce::Point<int> position) const
{
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i]->getLocalBounds().contains (rows[i]->getLocalPoint (this, position)))
            return static_cast<int> (i);

    return -1;
}

void SendRackComponent::updateDropTarget (int rowIndex)
{
    dropTargetRow = rowIndex;

    for (size_t i = 0; i < rows.size(); ++i)
        rows[i]->setDropTargetHighlighted (static_cast<int> (i) == dropTargetRow);
}

bool SendRackComponent::isInterestedInDragSource (const SourceDetails& details)
{
    int sourceTrack = -1, fromIndex = -1;
    return ! settingsLocked
           && parseSendDragDescription (details.description, sourceTrack, fromIndex)
           && sourceTrack == trackIndex
           && juce::isPositiveAndBelow (fromIndex, static_cast<int> (entries.size()));
}

void SendRackComponent::itemDragEnter (const SourceDetails& details)
{
    updateDropTarget (getRowIndexAtPoint (details.localPosition));
}

void SendRackComponent::itemDragMove (const SourceDetails& details)
{
    updateDropTarget (getRowIndexAtPoint (details.localPosition));
}

void SendRackComponent::itemDragExit (const SourceDetails&)
{
    updateDropTarget (-1);
}

void SendRackComponent::itemDropped (const SourceDetails& details)
{
    updateDropTarget (-1);

    int sourceTrack = -1, fromIndex = -1;

    if (! parseSendDragDescription (details.description, sourceTrack, fromIndex)
        || sourceTrack != trackIndex)
        return;

    requestMove (fromIndex, getRowIndexAtPoint (details.localPosition));
}

} // namespace minimixer
