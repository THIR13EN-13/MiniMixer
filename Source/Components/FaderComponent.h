#pragma once

#include <JuceHeader.h>
#include "PrecisionDragSlider.h"

namespace minimixer
{

//==============================================================================
/** 带标签的竖向推子组件。

    基于 juce::Slider，使用 LinearVertical 风格，
    适合用作输出推子或输入增益。

    内置输出电平显示：通过 setLevels() 传入左右声道电平，
    电平会直接显示在推子轨道上（双条 + 峰值保持）。

    额外功能：
    - 双击数值文本可直接输入 dB 值（回车/失焦提交，Esc 取消）
    - 右键菜单：重置为默认值、复制当前值、粘贴值
*/
class FaderComponent  : public juce::Component,
                        private juce::Timer
{
public:
    //==============================================================================
    FaderComponent (const juce::String& paramName,
                    double minValueDb,
                    double maxValueDb,
                    double defaultValueDb);
    ~FaderComponent() override = default;

    //==============================================================================
    juce::Slider& getSlider() noexcept { return slider; }

    /** 设置要在推子轨道上显示的左右声道电平（dBFS，线程安全）。 */
    void setLevels (float leftDb, float rightDb);

    /** 判断某个坐标（以 Slider 为基准）是否落在推子滑块上。 */
    bool isPointOnThumb (juce::Point<int> sliderLocalPosition);

    //==============================================================================
    void paint (juce::Graphics& g) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent& event) override;

    /** 获取参数名，用于剪贴板标识。 */
    juce::String getParameterName() const noexcept { return paramName; }

    /** 重置为默认值。 */
    void resetToDefault();

    /** 设置推子顶端对应的最大增益。 */
    void setMaximumDb (double maximumDb);

    //==============================================================================
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void faderValueChanged (FaderComponent* fader) = 0;
    };

    void addListener (Listener* listener) { listeners.add (listener); }
    void removeListener (Listener* listener) { listeners.remove (listener); }

private:
    //==============================================================================
    void timerCallback() override;

    //==============================================================================
    /** 竖向推子只响应垂直位移，并且必须从滑块拇指开始拖动。 */
    class AbsoluteDragSlider  : public PrecisionDragSlider
    {
    public:
        AbsoluteDragSlider()
            : PrecisionDragSlider (DragMode::vertical, 0.1)
        {
        }

    protected:
        bool canBeginDrag (const juce::MouseEvent& event) const override;
        void dragEnded (const juce::MouseEvent& event) override;
    };

    //==============================================================================
    void updateValueLabel();
    juce::Rectangle<float> getThumbBounds();
    void showContextMenu (juce::Point<int> clickPos);
    void copyValueToClipboard() const;
    void pasteValueFromClipboard();
    static juce::String valueToDbString (double valueDb);

    //==============================================================================
    AbsoluteDragSlider slider;
    juce::Label valueLabel;
    juce::String paramName;
    double defaultValue = 0.0;
    juce::ListenerList<Listener> listeners;

    // 推子轨道上的电平显示
    static constexpr float meterMinDb = -60.0f;
    static constexpr float meterMaxDb = 6.0f;

    juce::Atomic<float> pendingLevelDb[2];
    float displayedLevelDb[2] { meterMinDb, meterMinDb };
    float peakLevelDb[2]      { meterMinDb, meterMinDb };
    double peakHoldUntilMs[2] { 0.0, 0.0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FaderComponent)
};

} // namespace minimixer
