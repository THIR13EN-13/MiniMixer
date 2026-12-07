#include "FaderComponent.h"
#include "../LookAndFeel/MixerLookAndFeel.h"

namespace minimixer
{

namespace
{
    static constexpr const char* clipboardPrefix = "MiniMixerParam:";
}

//==============================================================================
FaderComponent::FaderComponent (const juce::String& name,
                                double minValueDb,
                                double maxValueDb,
                                double defaultValueDb)
    : paramName (name), defaultValue (defaultValueDb)
{
    slider.setSliderStyle (juce::Slider::LinearVertical);
    slider.getProperties().set (MixerLookAndFeel::compactFaderLayoutProperty, true);
    slider.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
    slider.setScrollWheelEnabled (false);
    // 点击轨道不立即跳值，只有拖动鼠标时才改变推子
    slider.setSliderSnapsToMousePosition (false);
    slider.setRange (minValueDb, maxValueDb, 0.1);
    slider.setValue (defaultValue, juce::dontSendNotification);
    slider.setDoubleClickReturnValue (true, defaultValue);
    slider.addMouseListener (this, true);
    addAndMakeVisible (slider);

    valueLabel.setJustificationType (juce::Justification::centred);
    valueLabel.setFont (juce::Font (juce::FontOptions (12.0f)).boldened());
    valueLabel.setMinimumHorizontalScale (0.70f);
    valueLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
    addAndMakeVisible (valueLabel);

    updateValueLabel();

    // 双击数值即可手动输入 dB 值（回车/失焦提交，Esc 取消）
    valueLabel.setEditable (false, true, false);
    valueLabel.onTextChange = [this]
    {
        auto text = valueLabel.getText().trim().toLowerCase();

        if (text.endsWith ("db"))
            text = text.dropLastCharacters (2).trim();

        if (text == "-inf" || text == "inf")
        {
            slider.setValue (slider.getMinimum(), juce::sendNotificationSync);
            updateValueLabel();
            return;
        }

        if (text.isEmpty() || ! text.containsOnly ("0123456789.+-"))
        {
            updateValueLabel();
            return;
        }

        slider.setValue (juce::jlimit (slider.getMinimum(), slider.getMaximum(), text.getDoubleValue()),
                         juce::sendNotificationSync);
        updateValueLabel();
    };

    slider.onValueChange = [this]
    {
        updateValueLabel();
        listeners.call ([this] (Listener& l) { l.faderValueChanged (this); });
    };

    for (auto& level : pendingLevelDb)
        level.set (meterMinDb);

    startTimerHz (30);
}

//==============================================================================
void FaderComponent::setLevels (float leftDb, float rightDb)
{
    pendingLevelDb[0].set (juce::jlimit (meterMinDb, meterMaxDb, leftDb));
    pendingLevelDb[1].set (juce::jlimit (meterMinDb, meterMaxDb, rightDb));
}

//==============================================================================
bool FaderComponent::isPointOnThumb (juce::Point<int> sliderLocalPosition)
{
    return getThumbBounds().expanded (2.0f).contains (sliderLocalPosition.toFloat());
}

juce::Rectangle<float> FaderComponent::getThumbBounds()
{
    // 与 MixerLookAndFeel::drawLinearSlider 使用同一套几何。
    const auto bounds = slider.getLocalBounds().toFloat().reduced (
        faderGeometry::horizontalInset, faderGeometry::verticalInset);
    const auto thumbHeight = static_cast<float> (MixerLookAndFeel::faderThumbHeight);
    const auto thumbWidth = juce::jmin (MixerLookAndFeel::faderThumbWidth,
                                        bounds.getWidth() * faderGeometry::thumbWidthFactor);
    const auto proportion = 1.0f - static_cast<float> (slider.valueToProportionOfLength (slider.getValue()));
    // 推子头在整条轨道内移动，两端贴住轨道端头
    const auto centreY = bounds.getY() + thumbHeight * 0.5f
                         + proportion * juce::jmax (0.0f, bounds.getHeight() - thumbHeight);

    return { bounds.getCentreX() - thumbWidth * 0.5f,
             centreY - thumbHeight * 0.5f,
             thumbWidth, thumbHeight };
}

//==============================================================================
void FaderComponent::timerCallback()
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    bool needsRepaint = false;

    for (int ch = 0; ch < 2; ++ch)
    {
        const auto target = juce::jlimit (meterMinDb, meterMaxDb, pendingLevelDb[ch].get());
        const auto next = target >= displayedLevelDb[ch]
                              ? target
                              : juce::jmax (target, displayedLevelDb[ch] - 1.5f);

        if (next != displayedLevelDb[ch])
        {
            displayedLevelDb[ch] = next;
            needsRepaint = true;
        }

        if (displayedLevelDb[ch] > peakLevelDb[ch])
        {
            peakLevelDb[ch] = displayedLevelDb[ch];
            peakHoldUntilMs[ch] = now + 1200.0;
            needsRepaint = true;
        }
        else if (now > peakHoldUntilMs[ch])
        {
            const auto decayed = juce::jmax (displayedLevelDb[ch], peakLevelDb[ch] - 1.0f);

            if (decayed != peakLevelDb[ch])
            {
                peakLevelDb[ch] = decayed;
                needsRepaint = true;
            }
        }
    }

    if (needsRepaint)
    {
        // 通过 Slider 属性传给 LookAndFeel，由其在轨道内部绘制，保证完全对齐
        auto& props = slider.getProperties();
        props.set ("meterLeftDb",  (double) displayedLevelDb[0]);
        props.set ("meterRightDb", (double) displayedLevelDb[1]);
        props.set ("meterPeakLeftDb",  (double) peakLevelDb[0]);
        props.set ("meterPeakRightDb", (double) peakLevelDb[1]);
        slider.repaint();
    }
}

//==============================================================================
void FaderComponent::paint (juce::Graphics& g)
{
    g.fillAll (juce::Colours::transparentBlack);
}

//==============================================================================
void FaderComponent::resized()
{
    auto bounds = getLocalBounds();

    // 数值显示在推子上方
    valueLabel.setBounds (bounds.removeFromTop (14));
    valueLabel.setFont (juce::Font (juce::FontOptions (12.0f)).boldened());

    // 最高点的推子头从滑块顶部向内 2px，因此数值标签与推子头之间不再额外留缝。
    // 轨道两端的让位由 LookAndFeel 在绘制时处理（滑块中心与轨道端头齐平），
    // 因此滑块本身仍占满整个可用区域，保证拖动位置与视觉一致
    slider.setBounds (bounds.reduced (4, 0));
}

//==============================================================================
bool FaderComponent::AbsoluteDragSlider::canBeginDrag (const juce::MouseEvent& event) const
{
    auto* owner = dynamic_cast<FaderComponent*> (getParentComponent());
    return owner != nullptr && owner->isPointOnThumb (event.getPosition());
}

//==============================================================================
void FaderComponent::AbsoluteDragSlider::dragEnded (const juce::MouseEvent& event)
{
    auto* owner = dynamic_cast<FaderComponent*> (getParentComponent());

    if (owner == nullptr)
        return;

    const auto thumbScreen = getScreenPosition().toFloat() + owner->getThumbBounds().getCentre();
    auto source = event.source;
    source.setScreenPosition (thumbScreen);
    source.revealCursor();
}

//==============================================================================
void FaderComponent::mouseDown (const juce::MouseEvent& event)
{
    if (event.mods.isPopupMenu())
    {
        // 只有右键点在滑块上才弹出参数菜单；其余区域交给轨道空白菜单处理
        const auto sliderPos = event.getEventRelativeTo (&slider).getPosition();

        if (isPointOnThumb (sliderPos))
            showContextMenu (getLocalPoint (event.eventComponent, event.getPosition()));

        return;
    }

    Component::mouseDown (event);
}

//==============================================================================
void FaderComponent::resetToDefault()
{
    slider.setValue (defaultValue, juce::sendNotification);
}

//==============================================================================
void FaderComponent::setMaximumDb (double maximumDb)
{
    if (juce::approximatelyEqual (slider.getMaximum(), maximumDb))
        return;

    const auto cappedValue = juce::jmin (slider.getValue(), maximumDb);
    slider.setRange (slider.getMinimum(), maximumDb, 0.1);
    slider.setValue (cappedValue, juce::sendNotification);
    repaint();
}

//==============================================================================
void FaderComponent::updateValueLabel()
{
    valueLabel.setText (valueToDbString (slider.getValue()).dropLastCharacters (3),
                        juce::dontSendNotification);
}

//==============================================================================
void FaderComponent::showContextMenu (juce::Point<int> clickPos)
{
    juce::PopupMenu menu;
    menu.addItem (1, TRANS ("重置为默认值") + " (" + valueToDbString (defaultValue) + ")", true, false);
    menu.addSeparator();
    menu.addItem (2, TRANS ("复制数值"), true, false);
    menu.addItem (3, TRANS ("粘贴数值"), true, false);

    auto screenPos = localPointToGlobal (clickPos);
    auto targetArea = juce::Rectangle<int> (screenPos.x, screenPos.y, 1, 1);

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea (targetArea)
                                                              .withMinimumWidth (140),
                        [this] (int result)
    {
        switch (result)
        {
            case 1:
                resetToDefault();
                break;
            case 2:
                copyValueToClipboard();
                break;
            case 3:
                pasteValueFromClipboard();
                break;
            default:
                break;
        }
    });
}

//==============================================================================
void FaderComponent::copyValueToClipboard() const
{
    juce::SystemClipboard::copyTextToClipboard (clipboardPrefix + paramName + ":" + juce::String (slider.getValue(), 6));
}

//==============================================================================
void FaderComponent::pasteValueFromClipboard()
{
    auto text = juce::SystemClipboard::getTextFromClipboard();
    auto token = clipboardPrefix + paramName + ":";

    if (text.startsWith (token))
    {
        auto valueText = text.substring (token.length());
        auto value = valueText.getDoubleValue();

        if (value >= slider.getMinimum() && value <= slider.getMaximum())
            slider.setValue (value, juce::sendNotification);
    }
}

//==============================================================================
juce::String FaderComponent::valueToDbString (double valueDb)
{
    if (valueDb <= -59.9)
        return "-inf dB";

    return juce::String (valueDb, 1) + " dB";
}

} // namespace minimixer
