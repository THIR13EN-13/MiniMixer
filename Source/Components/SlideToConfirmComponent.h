#pragma once

#include <JuceHeader.h>

namespace minimixer
{

//==============================================================================
/** 滑动确认组件：必须从左侧手柄拖到最右端才算确认。

    仅在手柄上按下才开始拖动，点击轨道最右端不会直接完成，
    未拖到最右端松手会自动回到起点。
*/
class SlideToConfirmComponent  : public juce::Component
{
public:
    SlideToConfirmComponent (const juce::String& titleText, const juce::String& hintText);

    /** 拖到最右端后回调一次。 */
    std::function<void()> onConfirmed;

    void paint (juce::Graphics& g) override;

    void mouseDown (const juce::MouseEvent& event) override;
    void mouseDrag (const juce::MouseEvent& event) override;
    void mouseUp (const juce::MouseEvent& event) override;

private:
    juce::Rectangle<float> getTrackBounds() const;
    juce::Rectangle<float> getHandleBounds() const;
    void updateFromMouseX (float mouseX);
    void finishIfComplete();

    juce::String title;
    juce::String hint;
    float value = 0.0f;
    bool dragging = false;
    bool completed = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SlideToConfirmComponent)
};

} // namespace minimixer
