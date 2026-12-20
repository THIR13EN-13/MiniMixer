#include "ChannelStripComponent.h"
#include "../LookAndFeel/MixerLookAndFeel.h"
#include "../Settings/AppSettings.h"

namespace minimixer
{

//==============================================================================
namespace
{
    /** 解析插件槽拖拽描述："slot:<trackIndex>:<slotIndex>"。 */
    bool parseSlotDragDescription (const juce::var& description, int& trackIndex, int& slotIndex)
    {
        if (! description.isString())
            return false;

        auto parts = juce::StringArray::fromTokens (description.toString(), ":", "");

        if (parts.size() != 3 || parts[0] != "slot")
            return false;

        trackIndex = parts[1].getIntValue();
        slotIndex  = parts[2].getIntValue();

        return trackIndex >= 0 && slotIndex >= 0;
    }

    /** 近似 WCAG 相对亮度，用于挑选可读的文字颜色。 */
    float relativeLuminance (juce::Colour colour)
    {
        auto linearise = [] (float value)
        {
            return value <= 0.03928f ? value / 12.92f
                                     : std::pow ((value + 0.055f) / 1.055f, 2.4f);
        };

        return 0.2126f * linearise (colour.getFloatRed())
             + 0.7152f * linearise (colour.getFloatGreen())
             + 0.0722f * linearise (colour.getFloatBlue());
    }

    float contrastRatio (juce::Colour a, juce::Colour b)
    {
        const auto luminanceA = relativeLuminance (a);
        const auto luminanceB = relativeLuminance (b);

        return luminanceA > luminanceB ? (luminanceA + 0.05f) / (luminanceB + 0.05f)
                                       : (luminanceB + 0.05f) / (luminanceA + 0.05f);
    }

    /** 在深色字与亮色字中取与背景对比度更高的一个。 */
    juce::Colour pickReadableTextColour (juce::Colour background)
    {
        const juce::Colour darkColour (0xff161616);
        const juce::Colour lightColour (0xfff2f2f2);

        return contrastRatio (background, darkColour) >= contrastRatio (background, lightColour)
                   ? darkColour
                   : lightColour;
    }

    class PresetColourButton final : public juce::Button
    {
    public:
        explicit PresetColourButton (juce::Colour colourToUse)
            : juce::Button ({}), colour (colourToUse)
        {
        }

        void paintButton (juce::Graphics& g, bool highlighted, bool down) override
        {
            auto bounds = getLocalBounds().toFloat().reduced (0.5f);
            g.setColour (down ? colour.darker (0.15f) : colour);
            g.fillRoundedRectangle (bounds, 3.0f);

            if (highlighted)
            {
                g.setColour (juce::Colours::white.withAlpha (0.65f));
                g.drawRoundedRectangle (bounds, 3.0f, 1.0f);
            }
        }

    private:
        juce::Colour colour;
    };

    class ColourPickerLookAndFeel final : public MixerLookAndFeel
    {
    public:
        int getCallOutBoxBorderSize (const juce::CallOutBox&) override { return 8; }
    };

    class HorizontalColourSelector final : public juce::Component,
                                           public juce::ChangeBroadcaster
    {
    public:
        juce::Colour getCurrentColour() const { return currentColour; }

        void setCurrentColour (juce::Colour newColour,
                               juce::NotificationType notification = juce::sendNotification)
        {
            const bool changed = currentColour != newColour;
            currentColour = newColour;
            hue = newColour.getHue();
            saturation = newColour.getSaturation();
            brightness = newColour.getBrightness();
            repaint();

            if (changed && notification != juce::dontSendNotification)
                sendChangeMessage();
        }

        void paint (juce::Graphics& g) override
        {
            const auto hueArea = getHueBounds();
            const auto brightnessArea = getBrightnessBounds();
            g.fillAll (MixerLookAndFeel::getSurfaceColour());

            for (int x = 0; x < hueArea.getWidth(); ++x)
            {
                const float position = static_cast<float> (x) / juce::jmax (1, hueArea.getWidth() - 1);
                g.setColour (juce::Colour::fromHSV (position, 1.0f, 1.0f, 1.0f));
                g.fillRect (hueArea.getX() + x, hueArea.getY(), 1, hueArea.getHeight());

                g.setColour (juce::Colour::fromHSV (hue, saturation, position, 1.0f));
                g.fillRect (brightnessArea.getX() + x, brightnessArea.getY(), 1, brightnessArea.getHeight());
            }

            drawMarker (g, hueArea, hue);
            drawMarker (g, brightnessArea, brightness);
        }

        void mouseDown (const juce::MouseEvent& event) override
        {
            if (getHueBounds().contains (event.getPosition()))
                dragTarget = DragTarget::hue;
            else if (getBrightnessBounds().contains (event.getPosition()))
                dragTarget = DragTarget::brightness;
            else
                dragTarget = DragTarget::none;

            updateFromMouse (event);
        }

        void mouseDrag (const juce::MouseEvent& event) override
        {
            updateFromMouse (event);
        }

        void mouseUp (const juce::MouseEvent&) override
        {
            dragTarget = DragTarget::none;
        }

    private:
        enum class DragTarget { none, hue, brightness };

        juce::Rectangle<int> getHueBounds() const
        {
            return { 0, 0, getWidth(), 12 };
        }

        juce::Rectangle<int> getBrightnessBounds() const
        {
            return { 0, 16, getWidth(), 12 };
        }

        static void drawMarker (juce::Graphics& g, juce::Rectangle<int> area, float position)
        {
            const float x = area.getX() + position * (area.getWidth() - 1);
            g.setColour (juce::Colours::black.withAlpha (0.65f));
            g.fillRoundedRectangle (x - 3.0f, static_cast<float> (area.getY()),
                                    6.0f, static_cast<float> (area.getHeight()), 2.0f);
            g.setColour (juce::Colours::white);
            g.fillRoundedRectangle (x - 1.5f, static_cast<float> (area.getY() + 1),
                                    3.0f, static_cast<float> (area.getHeight() - 2), 1.0f);
        }

        void updateFromMouse (const juce::MouseEvent& event)
        {
            const auto area = dragTarget == DragTarget::hue ? getHueBounds()
                                                             : getBrightnessBounds();

            if (dragTarget == DragTarget::none)
                return;

            const float position = juce::jlimit (0.0f, 1.0f,
                static_cast<float> (event.x - area.getX()) / juce::jmax (1, area.getWidth() - 1));

            if (dragTarget == DragTarget::hue)
            {
                hue = position;
                saturation = 1.0f;
            }
            else
            {
                brightness = position;
            }

            const float selectedHue = hue;
            setCurrentColour (juce::Colour::fromHSV (hue, saturation, brightness,
                                                     currentColour.getFloatAlpha()));
            // 色相 1.0 与 0.0 都是红色，但拖动到最右端时标记应留在右端。
            hue = selectedHue;
            repaint();
        }

        juce::Colour currentColour { juce::uint32 (0) };
        DragTarget dragTarget = DragTarget::none;
        float hue = 0.0f;
        float saturation = 0.0f;
        float brightness = 1.0f;
    };

    class TrackColourSelectorContent final : public juce::Component,
                                             private juce::ChangeListener
    {
    public:
        std::function<void (juce::Colour)> onColourChanged;

        explicit TrackColourSelectorContent (juce::Colour initialColour)
        {
            setLookAndFeel (&pickerLookAndFeel);

            for (int i = 0; i < static_cast<int> (presetColours.size()); ++i)
            {
                auto* swatch = swatches.add (new PresetColourButton (
                    presetColours[static_cast<size_t> (i)]));
                swatch->setTooltip (TRANS ("预设颜色 ") + juce::String (i + 1));
                swatch->onClick = [this, i]
                {
                    selector.setCurrentColour (presetColours[static_cast<size_t> (i)]);
                };
                addAndMakeVisible (*swatch);
            }

            selector.setCurrentColour (initialColour, juce::dontSendNotification);
            selector.addChangeListener (this);
            addAndMakeVisible (selector);

            resetButton.onClick = [this]
            {
                if (onColourChanged != nullptr)
                    onColourChanged (juce::Colours::transparentBlack);
            };
            addAndMakeVisible (resetButton);
            setOpaque (true);
            setSize (160, 110);
        }

        ~TrackColourSelectorContent() override
        {
            selector.removeChangeListener (this);
            setLookAndFeel (nullptr);
        }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (MixerLookAndFeel::getSurfaceColour());
        }

        void resized() override
        {
            auto area = getLocalBounds();
            auto paletteArea = area.removeFromTop (60);
            constexpr int columns = 4;
            const int cellWidth = paletteArea.getWidth() / columns;

            for (int i = 0; i < swatches.size(); ++i)
            {
                const int column = i % columns;
                const int row = i / columns;
                const int x = paletteArea.getX() + column * cellWidth;
                const int width = column == columns - 1 ? paletteArea.getRight() - x : cellWidth;
                swatches[i]->setBounds ({ x, paletteArea.getY() + row * 20, width, 20 });
                swatches[i]->setBounds (swatches[i]->getBounds().reduced (1));
            }

            resetButton.setBounds (area.removeFromBottom (22));
            selector.setBounds (area);
        }

    private:
        void changeListenerCallback (juce::ChangeBroadcaster*) override
        {
            if (onColourChanged != nullptr)
                onColourChanged (selector.getCurrentColour());
        }

        ColourPickerLookAndFeel pickerLookAndFeel;
        std::array<juce::Colour, 12> presetColours {
            juce::Colour (0xffe05252), juce::Colour (0xffe8864a),
            juce::Colour (0xffe0c04a), juce::Colour (0xff82c95b),
            juce::Colour (0xff45c46a), juce::Colour (0xff45bfa8),
            juce::Colour (0xff4aa8d8), juce::Colour (0xff6478e0),
            juce::Colour (0xff9a6ee0), juce::Colour (0xffd267b4),
            juce::Colour (0xffa0a8b0), juce::Colour (0xff6e7781)
        };
        juce::OwnedArray<PresetColourButton> swatches;
        HorizontalColourSelector selector;
        juce::TextButton resetButton { TRANS ("恢复默认颜色") };
    };
}

//==============================================================================
MuteButtonComponent::MuteButtonComponent()
    : juce::Button (TRANS ("静音"))
{
    setClickingTogglesState (true);
}

void MuteButtonComponent::setOutlineColour (juce::Colour colour)
{
    if (outlineColour == colour)
        return;

    outlineColour = colour;
    repaint();
}

void MuteButtonComponent::paintButton (juce::Graphics& g, bool shouldDrawButtonAsHighlighted,
                                       bool shouldDrawButtonAsDown)
{
    auto bounds = getLocalBounds().toFloat().reduced (1.0f);
    const bool muted = getToggleState();

    // 未静音：用正文色作高对比块，随明暗主题一起反转；已静音：中性灰块
    auto background = muted ? MixerLookAndFeel::getBorderColour()
                            : MixerLookAndFeel::getTextColour();

    if (shouldDrawButtonAsHighlighted)
        background = background.brighter (muted ? 0.28f : 0.12f);

    if (shouldDrawButtonAsDown)
        background = background.darker (0.15f);

    const auto corner = juce::jmax (4.0f, juce::jmin (bounds.getWidth(), bounds.getHeight()) * 0.18f);

    g.setColour (background);
    g.fillRoundedRectangle (bounds, corner);

    // 1px 描边：颜色与轨道名文字一致
    if (! outlineColour.isTransparent())
    {
        g.setColour (outlineColour);
        g.drawRoundedRectangle (bounds.reduced (0.5f), juce::jmax (2.0f, corner - 0.5f), 1.0f);
    }

    // 耳机图标（Path 手绘）：始终按正方形居中绘制，适应整条宽度的按钮
    const auto iconSide = juce::jmin (bounds.getWidth(), bounds.getHeight()) * 0.66f;
    auto icon = juce::Rectangle<float> (iconSide, iconSide).withCentre (bounds.getCentre());

    if (icon.getWidth() < 6.0f || icon.getHeight() < 6.0f)
        return;

    const auto iconColour = muted ? MixerLookAndFeel::getTextColour().withAlpha (0.75f)
                                  : MixerLookAndFeel::getBackgroundColour();

    const auto cx = icon.getCentreX();
    const auto cy = icon.getCentreY();
    const auto w  = icon.getWidth();
    const auto h  = icon.getHeight();

    g.setColour (iconColour);

    // 头梁：从左右耳罩顶端向上弯成半圆（三次贝塞尔，控制点在顶部）
    const auto bandLeft   = cx - w * 0.36f;
    const auto bandRight  = cx + w * 0.36f;
    const auto bandBottom = cy + h * 0.10f;

    juce::Path headband;
    headband.startNewSubPath (bandLeft, bandBottom);
    headband.cubicTo (bandLeft,  cy - h * 0.52f,
                      bandRight, cy - h * 0.52f,
                      bandRight, bandBottom);

    g.strokePath (headband, juce::PathStrokeType (juce::jmax (1.6f, w * 0.10f),
                                                  juce::PathStrokeType::curved,
                                                  juce::PathStrokeType::rounded));

    // 左右耳罩：略宽的竖直圆角矩形
    const auto cupWidth  = w * 0.26f;
    const auto cupHeight = h * 0.30f;
    const auto cupTop    = bandBottom - h * 0.05f;

    auto leftCup  = juce::Rectangle<float> (bandLeft  - cupWidth * 0.5f, cupTop, cupWidth, cupHeight);
    auto rightCup = juce::Rectangle<float> (bandRight - cupWidth * 0.5f, cupTop, cupWidth, cupHeight);

    g.fillRoundedRectangle (leftCup,  cupWidth * 0.40f);
    g.fillRoundedRectangle (rightCup, cupWidth * 0.40f);
}

//==============================================================================
void ChannelStripComponent::TrackAppearanceEffect::applyEffect (juce::Image& sourceImage,
                                                                juce::Graphics& destContext,
                                                                float /*scaleFactor*/, float alpha)
{
    if (boostBrightness)
    {
        juce::Image::BitmapData pixels (sourceImage, juce::Image::BitmapData::readWrite);

        for (int y = 0; y < pixels.height; ++y)
            for (int x = 0; x < pixels.width; ++x)
            {
                const auto colour = pixels.getPixelColour (x, y);
                auto brighten = [] (juce::uint8 value)
                {
                    return static_cast<juce::uint8> (juce::jmin (255, juce::roundToInt (value * 1.18f)));
                };

                pixels.setPixelColour (x, y, juce::Colour (
                    brighten (colour.getRed()), brighten (colour.getGreen()),
                    brighten (colour.getBlue()), colour.getAlpha()));
            }
    }

    destContext.setOpacity (alpha);
    destContext.drawImageAt (sourceImage, 0, 0);
}

//==============================================================================
ChannelStripComponent::PluginRackDivider::PluginRackDivider()
{
    setMouseCursor (juce::MouseCursor::UpDownResizeCursor);
    setTooltip (TRANS ("拖动调整插件区与推子区的高度"));
}

void ChannelStripComponent::PluginRackDivider::paint (juce::Graphics& g)
{
    g.setColour (MixerLookAndFeel::getTrackTintedColour (
        *this, MixerLookAndFeel::getBorderColour()).withAlpha (0.65f));
    g.fillRect (8, 2, juce::jmax (0, getWidth() - 16), 2);

    g.setColour (MixerLookAndFeel::getMutedTextColour().withAlpha (0.75f));
    const float left = getWidth() * 0.5f - 12.0f;
    const float right = left + 24.0f;
    juce::Path handle;

    if (protrudesDownwards)
    {
        handle.startNewSubPath (left, 2.0f);
        handle.lineTo (right, 2.0f);
        handle.lineTo (right, 4.0f);
        handle.quadraticTo (right, 6.0f, right - 2.0f, 6.0f);
        handle.lineTo (left + 2.0f, 6.0f);
        handle.quadraticTo (left, 6.0f, left, 4.0f);
    }
    else
    {
        handle.startNewSubPath (left, 4.0f);
        handle.lineTo (left, 2.0f);
        handle.quadraticTo (left, 0.0f, left + 2.0f, 0.0f);
        handle.lineTo (right - 2.0f, 0.0f);
        handle.quadraticTo (right, 0.0f, right, 2.0f);
        handle.lineTo (right, 4.0f);
    }

    handle.closeSubPath();
    g.fillPath (handle);
}

void ChannelStripComponent::PluginRackDivider::mouseDown (const juce::MouseEvent& /*event*/)
{
    if (onDragStart != nullptr)
        onDragStart();
}

void ChannelStripComponent::PluginRackDivider::mouseDrag (const juce::MouseEvent& event)
{
    if (onDrag != nullptr)
        onDrag (event.getDistanceFromDragStartY());
}

//==============================================================================
void ChannelStripComponent::AddPluginButton::mouseDown (const juce::MouseEvent& event)
{
    popupMenuActive = event.mods.isPopupMenu();

    if (popupMenuActive)
    {
        if (isEnabled() && onPopupMenu != nullptr)
            onPopupMenu();

        return;
    }

    juce::TextButton::mouseDown (event);
}

void ChannelStripComponent::AddPluginButton::mouseDrag (const juce::MouseEvent& event)
{
    if (! popupMenuActive)
        juce::TextButton::mouseDrag (event);
}

void ChannelStripComponent::AddPluginButton::mouseUp (const juce::MouseEvent& event)
{
    if (popupMenuActive)
    {
        popupMenuActive = false;
        return;
    }

    juce::TextButton::mouseUp (event);
}

//==============================================================================
ChannelStripComponent::ChannelStripComponent (const juce::String& name)
{
    channelName = name;
    channelNameLabel.setText (name, juce::dontSendNotification);
    channelNameLabel.setJustificationType (juce::Justification::centred);
    channelNameLabel.setFont (juce::Font (juce::FontOptions (14.0f)).boldened());
    channelNameLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
    channelNameLabel.setColour (juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    channelNameLabel.setColour (juce::Label::backgroundWhenEditingColourId, juce::Colours::transparentBlack);
    channelNameLabel.setTooltip (TRANS ("单击选择轨道颜色，双击重命名，拖动调整顺序"));
    // 双击轨道名即可就地编辑，回车/失焦提交，Esc 取消
    channelNameLabel.setEditable (false, true, false);
    channelNameLabel.onEditorShow = [this]
    {
        if (auto* editor = channelNameLabel.getCurrentTextEditor())
            editor->setJustification (juce::Justification::centred);
    };
    // 供主界面识别「按住轨道名拖动排序」的起点
    channelNameLabel.setComponentID ("TrackNameLabel");
    channelNameLabel.onTextChange = [this]
    {
        auto newName = channelNameLabel.getText().trim();

        if (newName.isEmpty() || newName == channelName)
        {
            channelNameLabel.setText (channelName, juce::dontSendNotification);
            return;
        }

        setChannelName (newName);
        listeners.call ([this, newName] (Listener& l) { l.trackNameChanged (trackIndex, newName); });
    };
    addAndMakeVisible (channelNameLabel);

    // 轨道静音开关：自绘耳机图标，按下为静音
    muteButton.setTooltip (TRANS ("静音"));
    muteButton.setOutlineColour (MixerLookAndFeel::getTextColour());
    muteButton.onClick = [this]
    {
        listeners.call ([this] (Listener& l)
        {
            l.trackMuteChanged (trackIndex, muteButton.getToggleState());
        });
    };
    addAndMakeVisible (muteButton);

    inputRoutingCombo.setTooltip (TRANS ("输入通道"));
    outputRoutingCombo.setTooltip (TRANS ("输出通道"));
    inputRoutingCombo.setWantsKeyboardFocus (false);
    outputRoutingCombo.setWantsKeyboardFocus (false);
    inputRoutingCombo.onChange = [this]() { notifyRoutingChanged (true); };
    outputRoutingCombo.onChange = [this]() { notifyRoutingChanged (false); };
    addAndMakeVisible (inputRoutingCombo);
    addAndMakeVisible (outputRoutingCombo);

    // BUS 轨没有硬件输入，用静态标识代替输入通道选择
    busLabel.setText ("BUS", juce::dontSendNotification);
    busLabel.setJustificationType (juce::Justification::centred);
    busLabel.setFont (juce::Font (juce::FontOptions (14.0f)).boldened());
    busLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getMutedTextColour());
    busLabel.setVisible (false);
    addAndMakeVisible (busLabel);

    // 插件机架只显示已占用槽位；空槽仍保留原索引，以兼容快捷键与预设。
    pluginRackViewport.setViewedComponent (&pluginRackContent, false);
    pluginRackViewport.setScrollBarsShown (false, false, true, false);
    pluginRackViewport.setScrollBarThickness (8);
    addAndMakeVisible (pluginRackViewport);
    addChildComponent (pluginRackScrollBar);

    for (int i = 0; i < maxNumPluginSlots; ++i)
    {
        auto slot = std::make_unique<PluginSlotComponent> (i);
        slot->addListener (this);
        pluginRackContent.addChildComponent (*slot);
        pluginSlots.push_back (std::move (slot));
    }

    addPluginButton.setColour (juce::TextButton::buttonColourId,
                               MixerLookAndFeel::getBackgroundColour());
    addPluginButton.setColour (juce::TextButton::textColourOffId,
                               MixerLookAndFeel::getMutedTextColour());
    addPluginButton.onClick = [this]
    {
        if (settingsLocked)
            return;

        const int targetSlot = getFirstAvailablePluginSlot();

        if (targetSlot >= 0)
            pluginSlotClicked (targetSlot);
    };
    addPluginButton.onPopupMenu = [this] { showAddPluginMenu(); };
    pluginRackContent.addAndMakeVisible (addPluginButton);

    sendRackDivider.setTooltip (TRANS ("拖动统一调整发送区高度；按住 Shift 仅调整当前轨道"));
    sendRackDivider.onDragStart = [this]
    {
        sendRackDragStartHeight = sendRack.getHeight();
        pluginAndSendRackHeight = pluginRackViewport.getHeight() + sendRack.getHeight();
    };
    sendRackDivider.onDrag = [this] (int deltaY)
    {
        if (pluginAndSendRackHeight < 48)
            return;

        const int maxSendHeight = juce::jmax (0, pluginAndSendRackHeight);
        const int newHeight = juce::jlimit (0, maxSendHeight,
                                           sendRackDragStartHeight - deltaY);
        sendRackHeightRatio = static_cast<float> (newHeight)
                              / static_cast<float> (pluginAndSendRackHeight);
        resized();
        const bool onlyThisTrack = juce::ModifierKeys::getCurrentModifiers().isShiftDown();
        listeners.call ([this, onlyThisTrack] (Listener& l)
        {
            l.sendRackHeightRatioChanged (trackIndex, sendRackHeightRatio, onlyThisTrack);
        });
    };
    addAndMakeVisible (sendRackDivider);
    addAndMakeVisible (sendRack);

    pluginRackDivider.protrudesDownwards = true;
    pluginRackDivider.setTooltip (TRANS ("拖动调整插件/发送区与推子区的高度"));
    pluginRackDivider.onDragStart = [this]
    {
        pluginRackDragStartHeight = pluginRackViewport.getHeight() + sendRack.getHeight();
    };
    pluginRackDivider.onDrag = [this] (int deltaY)
    {
        if (pluginRackAvailableHeight <= 0)
            return;

        const int newHeight = juce::jlimit (minPluginRackHeight, maxPluginRackHeight,
                                           pluginRackDragStartHeight + deltaY);
        pluginRackHeightRatio = static_cast<float> (newHeight)
                                / static_cast<float> (pluginRackAvailableHeight);
        resized();

        // 主界面会把新比例同步到其他通道条。
        listeners.call ([this] (Listener& l)
        {
            l.pluginRackHeightRatioChanged (trackIndex, pluginRackHeightRatio);
        });
    };
    addAndMakeVisible (pluginRackDivider);

    addAndMakeVisible (outputFader);
    outputFader.addListener (this);

    updatePluginSlotVisibility();
}

//==============================================================================
PluginSlotComponent& ChannelStripComponent::getPluginSlot (int index)
{
    jassert (juce::isPositiveAndBelow (index, pluginSlots.size()));
    return *pluginSlots[static_cast<size_t> (index)];
}

//==============================================================================
void ChannelStripComponent::setSettingsLocked (bool locked)
{
    settingsLocked = locked;

    inputRoutingCombo.setEnabled (! locked);
    outputRoutingCombo.setEnabled (! locked);

    channelNameLabel.setEditable (false, ! locked, false);

    for (auto& slot : pluginSlots)
        if (slot != nullptr)
            slot->setSettingsLocked (locked);

    addPluginButton.setEnabled (! locked);
    sendRack.setSettingsLocked (locked);
}

//==============================================================================
void ChannelStripComponent::setPluginSlotInfo (int slotIndex, const juce::String& pluginName, bool isBypassed)
{
    if (! juce::isPositiveAndBelow (slotIndex, pluginSlots.size()))
        return;

    auto& slot = *pluginSlots[static_cast<size_t> (slotIndex)];
    const bool wasVisible = slot.hasPlugin() || slot.isBusy();
    slot.setPluginInfo (pluginName, isBypassed);

    if (wasVisible != (slot.hasPlugin() || slot.isBusy()))
        updatePluginSlotVisibility();
}

//==============================================================================
void ChannelStripComponent::setPluginSlotBusyState (int slotIndex, PluginSlotBusyState busyState, const juce::String& busyPluginName)
{
    if (! juce::isPositiveAndBelow (slotIndex, pluginSlots.size()))
        return;

    auto& slot = *pluginSlots[static_cast<size_t> (slotIndex)];
    const bool wasVisible = slot.hasPlugin() || slot.isBusy();
    slot.setPluginBusyState (busyState, busyPluginName);

    if (wasVisible != (slot.hasPlugin() || slot.isBusy()))
        updatePluginSlotVisibility();
}

//==============================================================================
void ChannelStripComponent::setPluginRackHeightRatio (float ratio)
{
    if (pluginRackHeightRatio == ratio)
        return;

    pluginRackHeightRatio = ratio;
    resized();
}

void ChannelStripComponent::setSendRackHeightRatio (float ratio)
{
    if (sendRackHeightRatio == ratio)
        return;

    sendRackHeightRatio = ratio;
    resized();
}

float ChannelStripComponent::getSendRackHeightRatio() const noexcept
{
    return pluginAndSendRackHeight > 0
             ? static_cast<float> (sendRack.getHeight())
                   / static_cast<float> (pluginAndSendRackHeight)
             : sendRackHeightRatio;
}

//==============================================================================
int ChannelStripComponent::getFirstAvailablePluginSlot() const noexcept
{
    for (int i = 0; i < static_cast<int> (pluginSlots.size()); ++i)
    {
        const auto& slot = *pluginSlots[static_cast<size_t> (i)];

        if (! slot.hasPlugin() && ! slot.isBusy())
            return i;
    }

    return -1;
}

//==============================================================================
void ChannelStripComponent::showAddPluginMenu()
{
    if (settingsLocked || getFirstAvailablePluginSlot() < 0)
        return;

    juce::PopupMenu menu;
    menu.addItem (1, TRANS ("加载插件..."));
    menu.addItem (2, TRANS ("粘贴插件"));

    juce::Component::SafePointer<ChannelStripComponent> safeThis (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&addPluginButton)
                                                  .withMinimumWidth (160),
                        [safeThis] (int result)
    {
        if (result == 0 || safeThis == nullptr || safeThis->settingsLocked)
            return;

        const int targetSlot = safeThis->getFirstAvailablePluginSlot();
        if (targetSlot < 0)
            return;

        switch (result)
        {
            case 1: safeThis->pluginSlotClicked (targetSlot); break;
            case 2: safeThis->pluginSlotPasteRequested (targetSlot); break;
            default: break;
        }
    });
}

//==============================================================================
void ChannelStripComponent::updatePluginSlotVisibility()
{
    visiblePluginSlotIndices.clear();

    for (int i = 0; i < static_cast<int> (pluginSlots.size()); ++i)
    {
        auto& slot = *pluginSlots[static_cast<size_t> (i)];
        const bool shouldShow = slot.hasPlugin() || slot.isBusy();
        slot.setVisible (shouldShow);

        if (shouldShow)
            visiblePluginSlotIndices.push_back (i);
    }

    addPluginButton.setVisible (getFirstAvailablePluginSlot() >= 0);
    resized();
}

//==============================================================================
void ChannelStripComponent::layoutPluginRack (juce::Rectangle<int>& bounds, int minControlsHeight)
{
    constexpr int slotHeight = 24;
    constexpr int sendDividerHeight = 6;
    constexpr int faderDividerHeight = 6;

    int contentHeight = addPluginButton.isVisible() ? slotHeight : 0;

    for (const int index : visiblePluginSlotIndices)
        contentHeight += pluginSlots[static_cast<size_t> (index)]->getPreferredHeight();

    contentHeight = juce::jmax (slotHeight, contentHeight);

    // 插件区 → 新分隔条 → 发送区 → 原分隔条 → 推子区。
    pluginRackAvailableHeight = juce::jmax (0, bounds.getHeight()
                                                      - sendDividerHeight - faderDividerHeight);
    minPluginRackHeight = juce::jmin (2 * slotHeight, pluginRackAvailableHeight);
    maxPluginRackHeight = juce::jmax (minPluginRackHeight,
                                      pluginRackAvailableHeight - minControlsHeight);

    const int desiredCombinedHeight = pluginRackHeightRatio >= 0.0f
                                          ? juce::roundToInt (pluginRackHeightRatio
                                                              * static_cast<float> (pluginRackAvailableHeight))
                                          : contentHeight;
    pluginAndSendRackHeight = juce::jlimit (minPluginRackHeight, maxPluginRackHeight,
                                            desiredCombinedHeight);

    // 插件区与发送区均允许收缩到 0；两条分隔条保留，可继续调整各区域。
    const int maxSendHeight = juce::jmax (0, pluginAndSendRackHeight);
    const int desiredSendHeight = juce::roundToInt (sendRackHeightRatio
                                                    * static_cast<float> (pluginAndSendRackHeight));
    const int sendHeight = juce::jlimit (0, maxSendHeight, desiredSendHeight);
    const int rackHeight = pluginAndSendRackHeight - sendHeight;

    pluginRackViewport.setBounds (bounds.removeFromTop (rackHeight));
    sendRackDivider.setBounds (bounds.removeFromTop (sendDividerHeight));
    sendRack.setBounds (bounds.removeFromTop (sendHeight));
    sendRack.resized();
    pluginRackDivider.setVisible (true);
    pluginRackDivider.setBounds (bounds.removeFromTop (faderDividerHeight));

    const int scrollBarThickness = pluginRackViewport.getScrollBarThickness();
    const int fullContentWidth = juce::jmax (1, pluginRackViewport.getWidth());

    auto calculateContentHeight = [this, slotHeight] (int width)
    {
        int height = addPluginButton.isVisible() ? slotHeight : 0;

        for (const int index : visiblePluginSlotIndices)
            height += pluginSlots[static_cast<size_t> (index)]->getPreferredHeightForWidth (width);

        return juce::jmax (slotHeight, height);
    };

    // VU 表高度取决于槽位宽度。先按无滚动条时的完整宽度判断是否溢出，
    // 一旦需要滚动条就在本次布局中保留，避免“出现滚动条 → 宽度变窄 →
    // VU 变矮 → 滚动条隐藏 → 宽度恢复”的无限布局循环。
    const int fullWidthContentHeight = calculateContentHeight (fullContentWidth);
    const bool needsVerticalScroll = ! AppSettings::getInstance().getHideRackScrollbars()
                                     && fullWidthContentHeight > pluginRackViewport.getHeight()
                                     && pluginRackViewport.getHeight() > 0;
    const int contentWidth = juce::jmax (1, fullContentWidth
                                                - (needsVerticalScroll ? scrollBarThickness : 0));
    contentHeight = needsVerticalScroll ? calculateContentHeight (contentWidth)
                                        : fullWidthContentHeight;
    pluginRackContent.setSize (contentWidth, contentHeight);

    auto scrollBarBounds = pluginRackViewport.getBounds();
    scrollBarBounds.setLeft (scrollBarBounds.getRight() - scrollBarThickness);
    pluginRackScrollBar.setBounds (scrollBarBounds);
    pluginRackScrollBar.setVisible (needsVerticalScroll);
    pluginRackScrollBar.repaint();

    auto rows = pluginRackContent.getLocalBounds();

    for (const int index : visiblePluginSlotIndices)
    {
        auto& slot = *pluginSlots[static_cast<size_t> (index)];
        slot.setBounds (rows.removeFromTop (slot.getPreferredHeightForWidth (contentWidth)));
    }

    if (addPluginButton.isVisible())
        addPluginButton.setBounds (rows.removeFromTop (slotHeight));
}

//==============================================================================
void ChannelStripComponent::setChannelName (const juce::String& name)
{
    channelName = name;
    channelNameLabel.setText (name, juce::dontSendNotification);
}

//==============================================================================
void ChannelStripComponent::setMuted (bool shouldMute)
{
    muteButton.setToggleState (shouldMute, juce::dontSendNotification);
    repaint();
}

//==============================================================================
void ChannelStripComponent::setPluginSidechainState (int slotIndex, bool supported,
                                                      const juce::String& sourceLabel)
{
    if (juce::isPositiveAndBelow (slotIndex, pluginSlots.size()))
        pluginSlots[static_cast<size_t> (slotIndex)]->setSidechainState (supported, sourceLabel);
}

//==============================================================================
void ChannelStripComponent::pluginSlotSidechainRequested (int slotIndex)
{
    listeners.call ([this, slotIndex] (Listener& l)
    {
        l.pluginSlotSidechainRequested (trackIndex, slotIndex);
    });
}

//==============================================================================
void ChannelStripComponent::setTrackKind (bool shouldBeBus)
{
    isBusTrack = shouldBeBus;

    busLabel.setText ("BUS", juce::dontSendNotification);
    updateRoutingVisibility();
    resized();
}

void ChannelStripComponent::setTrackSelected (bool selected)
{
    if (trackSelected == selected)
        return;

    trackSelected = selected;
    trackAppearanceEffect.boostBrightness = trackSelected;
    setComponentEffect (trackSelected ? &trackAppearanceEffect : nullptr);
    repaint();
}

void ChannelStripComponent::setTrackColour (juce::Colour colour)
{
    if (trackColour == colour)
        return;

    trackColour = colour;

    if (trackColour.getAlpha() > 0)
        getProperties().set ("trackTintColour", static_cast<int> (trackColour.getARGB()));
    else
        getProperties().remove ("trackTintColour");

    channelNameLabel.setColour (juce::Label::backgroundColourId, juce::Colours::transparentBlack);
    channelNameLabel.setColour (juce::Label::backgroundWhenEditingColourId, juce::Colours::transparentBlack);

    // 名称底色直接铺在轨道背景上，按两者合成后的实际底色挑选明暗文字，
    // 并跳过通用的主题文字纠正，避免深色字被替换成浅色字后看不清。
    juce::Colour nameTextColour = MixerLookAndFeel::getTextColour();

    if (trackColour.getAlpha() > 0)
    {
        const auto nameBarColour = MixerLookAndFeel::getSurfaceColour().interpolatedWith (
            trackColour.withAlpha (1.0f), trackColour.getFloatAlpha());
        nameTextColour = pickReadableTextColour (nameBarColour);
        channelNameLabel.getProperties().set ("useExactTextColour", true);
    }
    else
    {
        channelNameLabel.getProperties().remove ("useExactTextColour");
    }

    channelNameLabel.setColour (juce::Label::textColourId, nameTextColour);
    muteButton.setOutlineColour (nameTextColour);
    repaint();
}

void ChannelStripComponent::showTrackColourSelector()
{
    auto content = std::make_unique<TrackColourSelectorContent> (
        trackColour.getAlpha() > 0 ? trackColour : MixerLookAndFeel::getAccentColour());
    juce::Component::SafePointer<ChannelStripComponent> safeThis (this);
    content->onColourChanged = [safeThis] (juce::Colour colour)
    {
        if (safeThis == nullptr)
            return;

        safeThis->setTrackColour (colour);
        safeThis->listeners.call ([safeThis, colour] (Listener& l)
        {
            l.trackColourChanged (safeThis->trackIndex, colour);
        });
    };

    juce::CallOutBox::launchAsynchronously (std::move (content),
                                            channelNameLabel.getScreenBounds(), nullptr);
}

//==============================================================================
void ChannelStripComponent::setRoutingHidden (bool shouldHide)
{
    if (routingHidden == shouldHide)
        return;

    routingHidden = shouldHide;
    updateRoutingVisibility();
    resized();
}

//==============================================================================
void ChannelStripComponent::updateRoutingVisibility()
{
    inputRoutingCombo.setVisible (! routingHidden && ! isBusTrack);
    busLabel.setVisible (! routingHidden && isBusTrack);
    outputRoutingCombo.setVisible (! routingHidden);
}

//==============================================================================
void ChannelStripComponent::setFaderMaximumDb (double maximumDb)
{
    outputFader.setMaximumDb (maximumDb);
}

//==============================================================================
void ChannelStripComponent::setRoutingOptions (const juce::StringArray& inputLabels,
                                               const juce::Array<int>& inputIds,
                                               int selectedInputId,
                                               const juce::StringArray& outputLabels,
                                               const juce::Array<int>& outputIds,
                                               int selectedOutputId)
{
    inputRoutingCombo.clear (juce::dontSendNotification);

    // 声卡输入的 ID 约定：奇数为立体声对，偶数为单声道；
    // 其它输入源（蓝牙、ASIOVADPRO 等）使用更大的 ID，继续放在根菜单。
    juce::PopupMenu stereoInputMenu;
    juce::PopupMenu monoInputMenu;
    int firstOtherInput = 0;

    for (int i = 0; i < inputLabels.size() && i < inputIds.size(); ++i)
    {
        const int id = inputIds[i];

        if (id <= 0 || id >= 5000)
            break;

        auto& menu = (id % 2) != 0 ? stereoInputMenu : monoInputMenu;
        menu.addItem (id, inputLabels[i]);
        firstOtherInput = i + 1;
    }

    if (stereoInputMenu.getNumItems() > 0)
        inputRoutingCombo.getRootMenu()->addSubMenu (TRANS ("立体声"), stereoInputMenu);

    if (monoInputMenu.getNumItems() > 0)
        inputRoutingCombo.getRootMenu()->addSubMenu (TRANS ("单声道"), monoInputMenu);

    for (int i = firstOtherInput; i < inputLabels.size() && i < inputIds.size(); ++i)
    {
        if (inputIds[i] == 0)
            inputRoutingCombo.addSeparator();
        else
            inputRoutingCombo.addItem (inputLabels[i], inputIds[i]);
    }

    inputRoutingCombo.setSelectedId (selectedInputId, juce::dontSendNotification);

    outputRoutingCombo.clear (juce::dontSendNotification);
    for (int i = 0; i < outputLabels.size() && i < outputIds.size(); ++i)
    {
        if (outputIds[i] == 0)
            outputRoutingCombo.addSeparator();
        else
            outputRoutingCombo.addItem (outputLabels[i], outputIds[i]);
    }
    outputRoutingCombo.setSelectedId (selectedOutputId, juce::dontSendNotification);
}

//==============================================================================
void ChannelStripComponent::notifyRoutingChanged (bool inputChanged)
{
    listeners.call (&ChannelStripComponent::Listener::trackRoutingChanged,
                    trackIndex,
                    inputChanged ? inputRoutingCombo.getSelectedId() : 0,
                    inputChanged ? 0 : outputRoutingCombo.getSelectedId());
}

//==============================================================================
void ChannelStripComponent::paint (juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    bounds.removeFromTop (2.0f);
    bounds.removeFromBottom (2.0f);

    // 只对轨道底色轻度混色，组件不经过整轨图片滤镜，保持文字和控件清晰。
    auto backgroundColour = MixerLookAndFeel::getSurfaceColour();

    if (trackColour.getAlpha() > 0)
        backgroundColour = backgroundColour.interpolatedWith (
            trackColour.withAlpha (1.0f), trackColour.getFloatAlpha() * 0.12f);

    g.setColour (backgroundColour);
    g.fillRoundedRectangle (bounds, 6.0f);

    if (trackColour.getAlpha() > 0)
    {
        // 轨道名底色从名称行一直延伸到轨道底边（静音按钮绘制在其上方）
        auto nameBounds = getLocalBounds().toFloat();
        nameBounds.removeFromBottom (2.0f);
        nameBounds = nameBounds.removeFromBottom (46.0f);

        juce::Path nameBackground;
        nameBackground.addRoundedRectangle (nameBounds.getX(), nameBounds.getY(),
                                            nameBounds.getWidth(), nameBounds.getHeight(),
                                            6.0f);
        g.setColour (trackColour);
        g.fillPath (nameBackground);
    }
}

//==============================================================================
void ChannelStripComponent::resized()
{
    auto bounds = getLocalBounds().reduced (4, 4);

    // 底部固定区域：静音按钮贴在通道条最底端，轨道名位于其上方
    bounds.removeFromBottom (2);
    muteButton.setBounds (bounds.removeFromBottom (20));
    bounds.removeFromBottom (4);
    channelNameLabel.setBounds (bounds.removeFromBottom (18));
    // 此处不再额外留缝：推子绘制区域底部的 2px 正好是最低位置推子头与轨道名的间距。

    // 顶部：（可选）输入/输出路由选择
    if (! routingHidden)
    {
        bounds.removeFromTop (2);
        auto inputRow = bounds.removeFromTop (24);
        inputRoutingCombo.setBounds (inputRow);
        busLabel.setBounds (inputRow);
        bounds.removeFromTop (2);
        outputRoutingCombo.setBounds (bounds.removeFromTop (24));
    }

    bounds.removeFromTop (4);

    // 推子区最低高度：数值行 + 可用行程（避免推子被插件区压得过矮）
    constexpr int minControlsHeight = 14 + 144;
    layoutPluginRack (bounds, minControlsHeight);

    // 下部：推子占满整条宽度，数值显示在推子上方
    outputFader.setBounds (bounds);
}

//==============================================================================
void ChannelStripComponent::pluginSlotClicked (int slotIndex)
{
    listeners.call ([this, slotIndex] (Listener& l) { l.pluginSlotClicked (trackIndex, slotIndex); });
}

//==============================================================================
void ChannelStripComponent::pluginSlotReplaceRequested (int slotIndex)
{
    listeners.call ([this, slotIndex] (Listener& l) { l.pluginSlotReplaceRequested (trackIndex, slotIndex); });
}

//==============================================================================
void ChannelStripComponent::pluginSlotBypassToggled (int slotIndex, bool shouldBypass)
{
    listeners.call ([this, slotIndex, shouldBypass] (Listener& l)
    {
        l.pluginSlotBypassToggled (trackIndex, slotIndex, shouldBypass);
    });
}

//==============================================================================
void ChannelStripComponent::pluginSlotDeleteRequested (int slotIndex)
{
    listeners.call ([this, slotIndex] (Listener& l) { l.pluginSlotDeleteRequested (trackIndex, slotIndex); });
}

//==============================================================================
void ChannelStripComponent::pluginSlotCopyRequested (int slotIndex)
{
    listeners.call ([this, slotIndex] (Listener& l) { l.pluginSlotCopyRequested (trackIndex, slotIndex); });
}

//==============================================================================
void ChannelStripComponent::pluginSlotPasteRequested (int slotIndex)
{
    listeners.call ([this, slotIndex] (Listener& l) { l.pluginSlotPasteRequested (trackIndex, slotIndex); });
}

//==============================================================================
void ChannelStripComponent::pluginSlotMoveRequested (int fromSlotIndex, int toSlotIndex)
{
    listeners.call ([this, fromSlotIndex, toSlotIndex] (Listener& l)
    {
        l.pluginSlotMoveRequested (trackIndex, fromSlotIndex, trackIndex, toSlotIndex);
    });
}

//==============================================================================
void ChannelStripComponent::pluginSlotLoadCancelRequested (int slotIndex)
{
    listeners.call ([this, slotIndex] (Listener& l) { l.pluginSlotLoadCancelRequested (trackIndex, slotIndex); });
}

//==============================================================================
void ChannelStripComponent::pluginSlotRenameRequested (int slotIndex, const juce::String& newName)
{
    listeners.call ([this, slotIndex, &newName] (Listener& l)
    {
        l.pluginSlotRenameRequested (trackIndex, slotIndex, newName);
    });
}

//==============================================================================
int ChannelStripComponent::getFocusedPluginSlotIndex() const
{
    for (const int index : visiblePluginSlotIndices)
        if (pluginSlots[static_cast<size_t> (index)]->hasKeyboardFocus (true))
            return index;

    return -1;
}

//==============================================================================
void ChannelStripComponent::setAllPluginsBypassed (bool shouldBypass)
{
    for (auto& slot : pluginSlots)
    {
        if (slot->hasPlugin())
            slot->setBypassed (shouldBypass);
    }
}

//==============================================================================
void ChannelStripComponent::faderValueChanged (FaderComponent* fader)
{
    if (fader == nullptr)
        return;

    const auto valueDb = fader->getSlider().getValue();
    const auto valueText = valueDb <= -59.9 ? juce::String ("-inf dB")
                                           : juce::String (valueDb, 1) + " dB";
    notifyParameterChanged (TRANS ("推子"), valueText);
}

//==============================================================================
void ChannelStripComponent::notifyParameterChanged (const juce::String& parameterName,
                                                    const juce::String& valueText)
{
    listeners.call ([this, &parameterName, &valueText] (Listener& l)
    {
        l.channelStripParameterChanged (trackIndex, parameterName, valueText);
    });
}

//==============================================================================
int ChannelStripComponent::getSlotIndexAtPoint (juce::Point<int> pos) const
{
    for (const int index : visiblePluginSlotIndices)
    {
        auto& slot = *pluginSlots[static_cast<size_t> (index)];

        if (slot.getLocalBounds().contains (slot.getLocalPoint (this, pos)))
            return index;
    }

    // 拖动到“添加插件”或插件区剩余空白处，均复制到第一个空闲槽位。
    if (addPluginButton.isVisible()
        && addPluginButton.getLocalBounds().contains (addPluginButton.getLocalPoint (this, pos)))
        return getFirstAvailablePluginSlot();

    if (pluginRackViewport.getBounds().contains (pos))
        return getFirstAvailablePluginSlot();

    return -1;
}

//==============================================================================
void ChannelStripComponent::updateDragHoverSlot (int hoverIndex)
{
    for (size_t i = 0; i < pluginSlots.size(); ++i)
        pluginSlots[i]->setDropTargetHighlighted (static_cast<int> (i) == hoverIndex);
}

//==============================================================================
bool ChannelStripComponent::isInterestedInDragSource (const SourceDetails& dragSourceDetails)
{
    auto* sourceComp = dragSourceDetails.sourceComponent.get();
    if (sourceComp == nullptr)
        return false;

    auto* slotComp = dynamic_cast<PluginSlotComponent*> (sourceComp);
    if (slotComp == nullptr)
        return false;

    // 空槽与进行中的槽位没有可移动的插件
    if (slotComp->isBusy() || ! slotComp->hasPlugin())
        return false;

    int fromTrackIndex = -1, fromSlotIndex = -1;

    if (! parseSlotDragDescription (dragSourceDetails.description, fromTrackIndex, fromSlotIndex))
        return false;

    return juce::isPositiveAndBelow (fromSlotIndex, static_cast<int> (pluginSlots.size()));
}

//==============================================================================
void ChannelStripComponent::itemDragEnter (const SourceDetails& dragSourceDetails)
{
    auto hoverIndex = getSlotIndexAtPoint (dragSourceDetails.localPosition);
    updateDragHoverSlot (hoverIndex);
}

//==============================================================================
void ChannelStripComponent::itemDragMove (const SourceDetails& dragSourceDetails)
{
    auto hoverIndex = getSlotIndexAtPoint (dragSourceDetails.localPosition);
    updateDragHoverSlot (hoverIndex);
}

//==============================================================================
void ChannelStripComponent::itemDragExit (const SourceDetails& /*dragSourceDetails*/)
{
    updateDragHoverSlot (-1);
}

//==============================================================================
void ChannelStripComponent::itemDropped (const SourceDetails& dragSourceDetails)
{
    updateDragHoverSlot (-1);

    int fromTrackIndex = -1, fromSlotIndex = -1;

    if (! parseSlotDragDescription (dragSourceDetails.description, fromTrackIndex, fromSlotIndex))
        return;

    int toIndex = getSlotIndexAtPoint (dragSourceDetails.localPosition);

    if (toIndex < 0)
        return;

    if (fromTrackIndex == trackIndex && fromSlotIndex == toIndex)
        return;

    // 目标槽位正在加载/卸载时不接受放置
    if (pluginSlots[static_cast<size_t> (toIndex)]->isBusy())
        return;

    listeners.call ([this, fromTrackIndex, fromSlotIndex, toIndex] (Listener& l)
    {
        if (fromTrackIndex == trackIndex)
            l.pluginSlotMoveRequested (fromTrackIndex, fromSlotIndex, trackIndex, toIndex);
        else
            l.pluginSlotDuplicateRequested (fromTrackIndex, fromSlotIndex, trackIndex, toIndex);
    });
}

//==============================================================================
bool ChannelStripComponent::keyPressed (const juce::KeyPress& key)
{
    if (key == juce::KeyPress (juce::KeyPress::upKey, juce::ModifierKeys::altModifier, 0))
    {
        moveFocusedSlot (-1);
        return true;
    }

    if (key == juce::KeyPress (juce::KeyPress::downKey, juce::ModifierKeys::altModifier, 0))
    {
        moveFocusedSlot (1);
        return true;
    }

    return false;
}

//==============================================================================
void ChannelStripComponent::moveFocusedSlot (int delta)
{
    const auto focused = getFocusedPluginSlotIndex();
    if (focused < 0)
        return;

    int focusedPosition = -1;

    for (int i = 0; i < static_cast<int> (visiblePluginSlotIndices.size()); ++i)
        if (visiblePluginSlotIndices[static_cast<size_t> (i)] == focused)
            focusedPosition = i;

    const int targetPosition = focusedPosition + delta;
    if (focusedPosition < 0
        || ! juce::isPositiveAndBelow (targetPosition, getVisiblePluginSlotCount()))
        return;

    const int target = visiblePluginSlotIndices[static_cast<size_t> (targetPosition)];
    pluginSlotMoveRequested (focused, target);

    // 保持焦点跟随被移动的槽位
    pluginSlots[static_cast<size_t> (target)]->grabKeyboardFocus();
}

} // namespace minimixer
