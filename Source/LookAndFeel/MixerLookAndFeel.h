#pragma once

#include <JuceHeader.h>
#include "FaderGeometry.h"

namespace minimixer
{

//==============================================================================
/** 深色主题 LookAndFeel，为 Minixer 提供一致的视觉风格。

    设计目标：
    - 深色背景，减少长时间使用的视觉疲劳
    - 高对比度的控件边缘和激活状态
    - 电平表使用经典的绿/黄/红分段
    - 旋钮和推子具有 DAW 风格的专业外观
*/
class MixerLookAndFeel  : public juce::LookAndFeel_V4
{
public:
    MixerLookAndFeel();
    ~MixerLookAndFeel() override = default;

    //==============================================================================
    // 推子滑块高度（轨道两端会各让出半高，使滑块到顶/到底时中心与轨道端头齐平）
    static constexpr int faderThumbHeight = faderGeometry::thumbHeight;
    // 推子轨道（电平条）宽度与推子头最大宽度；绘制与命中测试共用这组几何。
    static constexpr float faderTrackWidth = faderGeometry::trackWidth;
    static constexpr float faderThumbWidth = faderGeometry::thumbWidth;
    static constexpr const char* compactFaderLayoutProperty = "compactFaderLayout";

    //==============================================================================
    // 界面整体色调：色相 0..1（环绕）、饱和度 0..1、明度倍率 0.5..1.5。
    // 饱和度 0 且明度为 1 时保持原始中性灰；由偏好设置控制。
    static void setThemeTint (float hue, float saturation, float brightness) noexcept;
    static float getThemeHue() noexcept;
    static float getThemeSaturation() noexcept;
    static float getThemeBrightness() noexcept;

    /** 把中性灰基色转换为当前整体色调下的颜色。 */
    static juce::Colour applyTheme (juce::Colour base) noexcept;

    /** 按当前整体色调重新写入 LookAndFeel 颜色表；主题变化后需要调用。 */
    void refreshColourScheme();

    /** 主题变化后刷新 root 及其子组件中缓存的颜色（含 LookAndFeel 颜色表）。 */
    static void refreshThemeColours (juce::Component& root);

    /** 把组件构造时缓存的旧主题颜色转换到当前主题。 */
    static juce::Colour translateCachedColour (juce::Colour cached) noexcept;

    /** 文字色与当前背景对比不足时，替换为当前主题的正文色，避免主题切换后看不清。 */
    static juce::Colour ensureReadableTextColour (juce::Colour text) noexcept;

    // 颜色访问器（中性灰黑主题，避免偏蓝）
    static juce::Colour getBackgroundColour() noexcept       { return applyTheme (juce::Colour (0xFF121212)); }
    static juce::Colour getSurfaceColour() noexcept          { return applyTheme (juce::Colour (0xFF1A1A1A)); }
    static juce::Colour getElevatedColour() noexcept         { return applyTheme (juce::Colour (0xFF242424)); }
    static juce::Colour getBorderColour() noexcept           { return applyTheme (juce::Colour (0xFF3C3C3C)); }

    /** 电平表背景：始终比轨道背景暗一档，保证电平条与背景清晰区分。 */
    static juce::Colour getMeterBackgroundColour() noexcept  { return getSurfaceColour().darker (0.55f); }
    static juce::Colour getTextColour() noexcept             { return applyTheme (juce::Colour (0xFFE5E5E5)); }
    static juce::Colour getMutedTextColour() noexcept        { return applyTheme (juce::Colour (0xFF8F8F8F)); }
    static juce::Colour getAccentColour() noexcept           { return applyTheme (juce::Colour (0xFF8C8C8C)); }
    static juce::Colour getAccentHoverColour() noexcept      { return applyTheme (juce::Colour (0xFF9E9E9E)); }
    static juce::Colour getMeterGreen() noexcept             { return juce::Colour (0xFF2ECC71); }
    static juce::Colour getMeterYellow() noexcept            { return juce::Colour (0xFFF1C40F); }
    static juce::Colour getMeterRed() noexcept               { return juce::Colour (0xFFE74C3C); }
    static juce::Colour getClipColour() noexcept             { return juce::Colour (0xFFE74C3C); }

    // 旋钮和滑条的方向性颜色（正值/负值统一中性中灰，仅中性值与偏离状态有明度差）
    static juce::Colour getPositiveAccentColour() noexcept   { return applyTheme (juce::Colour (0xFF8C8C8C)); }  // 中性中灰（正值/增加）
    static juce::Colour getNegativeAccentColour() noexcept   { return applyTheme (juce::Colour (0xFF8C8C8C)); }  // 中性中灰（负值/减少）
    static juce::Colour getNeutralAccentColour() noexcept    { return applyTheme (juce::Colour (0xFF6A6A6A)); }  // 中性暗灰（初始值）

    /** 按组件所属轨道直接混合配色，不使用整轨图片滤镜。 */
    static juce::Colour getTrackTintedColour (const juce::Component& component,
                                              juce::Colour baseColour) noexcept;

    //==============================================================================
    // LookAndFeel 重写
    void drawRotarySlider (juce::Graphics& g, int x, int y, int width, int height,
                           float sliderPosProportional, float rotaryStartAngle,
                           float rotaryEndAngle, juce::Slider& slider) override;

    void drawLinearSlider (juce::Graphics& g, int x, int y, int width, int height,
                           float sliderPos, float minSliderPos, float maxSliderPos,
                           const juce::Slider::SliderStyle style, juce::Slider& slider) override;

    int getSliderThumbRadius (juce::Slider& slider) override;

    /** 在紧凑推子轨道右侧绘制 dB 刻度线与主刻度数值标注。 */
    void drawFaderScale (juce::Graphics& g, const juce::Rectangle<float>& trackBounds,
                         juce::Slider& slider);

    void drawButtonBackground (juce::Graphics& g, juce::Button& button,
                               const juce::Colour& backgroundColour,
                               bool shouldDrawButtonAsHighlighted,
                               bool shouldDrawButtonAsDown) override;

    void drawComboBox (juce::Graphics& g, int width, int height, bool isButtonDown,
                       int buttonX, int buttonY, int buttonW, int buttonH,
                       juce::ComboBox& box) override;

    void drawPopupMenuBackground (juce::Graphics& g, int width, int height) override;

    void drawTickBox (juce::Graphics& g, juce::Component& component,
                      float x, float y, float w, float h,
                      bool ticked, bool isEnabled,
                      bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override;

    void positionComboBoxText (juce::ComboBox& box, juce::Label& label) override;
    void drawLabel (juce::Graphics& g, juce::Label& label) override;
    void drawButtonText (juce::Graphics& g, juce::TextButton& button,
                         bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override;

    void drawPopupMenuItem (juce::Graphics& g, const juce::Rectangle<int>& area,
                            const bool isSeparator, const bool isActive,
                            const bool isHighlighted, const bool isTicked,
                            const bool hasSubMenu, const juce::String& text,
                            const juce::String& shortcutKeyText,
                            const juce::Drawable* icon, const juce::Colour* textColour) override;

    void drawTableHeaderBackground (juce::Graphics& g,
                                    juce::TableHeaderComponent& header) override;

    void drawTabButton (juce::TabBarButton& button, juce::Graphics& g,
                        bool isMouseOver, bool isMouseDown) override;

    void drawTableHeaderColumn (juce::Graphics& g, juce::TableHeaderComponent& header,
                                const juce::String& columnName, int columnId,
                                int width, int height, bool isMouseOver, bool isMouseDown,
                                int columnFlags) override;

    void fillTextEditorBackground (juce::Graphics& g, int width, int height,
                                   juce::TextEditor& textEditor) override;

    void drawTextEditorOutline (juce::Graphics& g, int width, int height,
                                juce::TextEditor& textEditor) override;

    /** 弹出浮层（CallOutBox）只绘制深色背景，不绘制外描边。 */
    void drawCallOutBoxBackground (juce::CallOutBox& box, juce::Graphics& g,
                                   const juce::Path& path, juce::Image& cachedImage) override;

    /** 加大浮层四周留白，让投影有足够空间扩散。 */
    int getCallOutBoxBorderSize (const juce::CallOutBox& box) override;

    //==============================================================================
    // 统一字号：控件默认字体一律 12px（About 页面自行设置字号）
    juce::Font getTextButtonFont (juce::TextButton&, int buttonHeight) override;
    juce::Font getComboBoxFont (juce::ComboBox&) override;
    juce::Font getPopupMenuFont() override;
    juce::Font getTabButtonFont (juce::TabBarButton&, float height) override;
    juce::Font getAlertWindowFont() override;
    juce::Font getAlertWindowTitleFont() override;
    juce::Font getAlertWindowMessageFont() override;

    void drawToggleButton (juce::Graphics& g, juce::ToggleButton& button,
                           bool shouldDrawButtonAsHighlighted,
                           bool shouldDrawButtonAsDown) override;

    //==============================================================================
    // 自定义绘制辅助函数
    static void drawMeterBar (juce::Graphics& g, const juce::Rectangle<float>& bounds,
                              float levelDb, float peakDb, bool isClipping,
                              float maxDb = 0.0f);

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MixerLookAndFeel)
};

} // namespace minimixer
