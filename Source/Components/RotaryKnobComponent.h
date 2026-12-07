#pragma once

#include <JuceHeader.h>
#include "PrecisionDragSlider.h"
#include <functional>

namespace minimixer
{

//==============================================================================
/** 带标签的旋钮组件。

    基于 juce::Slider，使用 RotaryDrag 风格，
    并在下方显示参数名和当前值。

    额外功能：
    - 向右拖动增大、向左拖动减小
    - 右键菜单：重置为默认值、复制当前值、粘贴值
    - Shift / Alt + 拖动：进入精调模式（灵敏度降低为 0.2x）
*/
class RotaryKnobComponent  : public juce::Component
{
public:
    //==============================================================================
    RotaryKnobComponent (const juce::String& paramName,
                         double minValue,
                         double maxValue,
                         double defaultValue,
                         double interval = 0.1,
                         const juce::String& suffix = {});
    ~RotaryKnobComponent() override = default;

    //==============================================================================
    juce::Slider& getSlider() noexcept { return slider; }

    //==============================================================================
    void paint (juce::Graphics& g) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent& event) override;

    /** 设置数值后缀（如 "dB"、"%"）。 */
    void setValueSuffix (const juce::String& suffix);

    /** 设置自定义值文本格式化函数。传入 nullptr 可恢复默认数值显示。 */
    using ValueFormatter = std::function<juce::String (double)>;
    void setValueFormatter (ValueFormatter formatter);

    /** 允许双击数值标签手动输入，回车或失焦提交，Esc 取消。 */
    void setValueEditable (bool editable = true);

    /** 紧凑标签：缩小参数名与数值字体并减少标签占高，把更多空间留给旋钮本体。 */
    void setCompactLabels (bool compact);

    /** 获取参数名，用于剪贴板标识。 */
    juce::String getParameterName() const noexcept { return paramName; }
    void setParameterName (const juce::String& newName)
    {
        if (paramName == newName)
            return;

        paramName = newName;
        nameLabel.setText (newName, juce::dontSendNotification);
    }

    /** 获取当前格式化后的显示文本。 */
    juce::String getDisplayValueText() const;
    void refreshValueDisplay() { updateValueLabel(); }

    /** 重置为默认值。 */
    void resetToDefault();

    //==============================================================================
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void rotaryKnobValueChanged (RotaryKnobComponent* knob) = 0;
    };

    void addListener (Listener* listener) { listeners.add (listener); }
    void removeListener (Listener* listener) { listeners.remove (listener); }

private:
    //==============================================================================
    /** 旋钮同时响应水平与垂直位移，向上/向右增大，向下/向左减小。 */
    class FineAdjustSlider  : public PrecisionDragSlider
    {
    };

    //==============================================================================
    void updateValueLabel();
    void showContextMenu (juce::Point<int> clickPos);
    void copyValueToClipboard() const;
    void pasteValueFromClipboard();

    //==============================================================================
    FineAdjustSlider slider;
    juce::Label nameLabel;
    juce::Label valueLabel;
    juce::String suffix;
    juce::String paramName;
    ValueFormatter valueFormatter;
    double defaultValue = 0.0;
    bool compactLabels = false;
    juce::ListenerList<Listener> listeners;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (RotaryKnobComponent)
};

} // namespace minimixer
