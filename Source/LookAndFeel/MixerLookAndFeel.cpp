#include "MixerLookAndFeel.h"
#include <cmath>

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

namespace minimixer
{

namespace
{
    struct ThemeTint
    {
        float hue = 0.0f;
        float saturation = 0.0f;
        float brightness = 1.0f;
    };

    // 当前与上一份主题参数：上一份用于把组件构造时缓存的颜色映射到新主题。
    ThemeTint currentTheme;
    ThemeTint previousTheme;

    // 主题调色板的基准色（全部为中性灰，主题变换只作用在这些颜色上）。
    const juce::Colour themePaletteBases[]
    {
        juce::Colour (0xFF121212), juce::Colour (0xFF1A1A1A), juce::Colour (0xFF242424),
        juce::Colour (0xFF3C3C3C), juce::Colour (0xFFE5E5E5), juce::Colour (0xFF8F8F8F),
        juce::Colour (0xFF8C8C8C), juce::Colour (0xFF9E9E9E), juce::Colour (0xFF6A6A6A)
    };

    /** 0..1 的平滑插值。 */
    inline float smoothThemeStep (float value) noexcept
    {
        value = juce::jlimit (0.0f, 1.0f, value);
        return value * value * (3.0f - 2.0f * value);
    }

    /** 组件（背景/面板/边框等）的明度映射。

        压暗时整体等比缩放，提亮时整体平移。两种方式都保持各层级之间的
        明暗差不变，不会像“向反相线性插值”那样在中间档位把所有基色压到
        同一个明度，导致整个界面变成同一种颜色。
    */
    float themedLayerValue (float baseValue, float brightness) noexcept
    {
        if (brightness < 1.0f)
        {
            const auto amount = smoothThemeStep ((1.0f - brightness) / 0.5f);
            return baseValue * (1.0f - 0.6f * amount);
        }

        const auto amount = smoothThemeStep ((brightness - 1.0f) / 0.5f);
        return juce::jlimit (0.0f, 1.0f, baseValue + 0.5f * amount);
    }

    /** 组件色：主题色相 + 按层级微调的饱和度，形成组件之间的色差。 */
    juce::Colour themedLayerColour (const ThemeTint& theme, juce::Colour base) noexcept
    {
        const auto baseValue = base.getBrightness();
        const auto value = themedLayerValue (baseValue, theme.brightness);

        // 越亮的层级（边框、旋钮底色）饱和度略高，越暗的背景越接近中性灰。
        // 这样各层级除了明暗不同，颜色浓度也有差异，便于区分。
        const auto layer = juce::jlimit (0.0f, 1.0f, (baseValue - 0.07f) / 0.35f);
        const auto saturation = juce::jlimit (0.0f, 1.0f,
                                              theme.saturation * (0.70f + 0.35f * layer));

        return juce::Colour::fromHSV (theme.hue, saturation, value, base.getFloatAlpha());
    }

    juce::Colour applyThemeTo (const ThemeTint& theme, juce::Colour base) noexcept
    {
        const bool neutral = theme.saturation <= 0.001f
                             && std::abs (theme.brightness - 1.0f) < 0.001f;

        if (neutral)
            return base;

        const auto baseValue = base.getBrightness();

        // 前景（正文/弱化文字/强调色）：只做中性的黑白与明暗变化，不参与主题染色，
        // 避免文字被染成与背景相近的颜色而看不见。
        if (baseValue > 0.5f)
        {
            const auto background = themedLayerColour (theme, juce::Colour (0xFF121212));
            const auto backgroundValue = background.getPerceivedBrightness();
            const bool useDarkText = backgroundValue >= 0.5f;

            const auto rawForeground = [&theme, useDarkText] (float value)
            {
                auto result = useDarkText ? 1.0f - value : value;

                if (theme.brightness < 1.0f)
                {
                    const auto amount = smoothThemeStep ((1.0f - theme.brightness) / 0.5f);
                    result *= 1.0f - 0.6f * amount;
                }

                return result;
            };

            // 前景是中性灰、背景带主题色，两者明度接近时（例如高饱和度 + 高明暗度
            // 的中间调背景）灰色文字和图标会看不清。以最暗的强调色为基准整体平移
            // 全部前景色，既保证与背景的最小明度差，又保留正文/弱化文字的层级差。
            constexpr float accentBaseValue = 140.0f / 255.0f;  // 0x8C
            constexpr float minContrastGap = 0.35f;

            const auto reference = rawForeground (accentBaseValue);
            const auto shift = useDarkText
                                   ? juce::jmin (0.0f, backgroundValue - minContrastGap - reference)
                                   : juce::jmax (0.0f, backgroundValue + minContrastGap - reference);

            const auto value = juce::jlimit (0.0f, 1.0f, rawForeground (baseValue) + shift);

            return juce::Colour::fromHSV (0.0f, 0.0f, value, base.getFloatAlpha());
        }

        return themedLayerColour (theme, base);
    }

    // 需要随主题刷新的通用颜色 ID（只处理组件自己显式设置过的颜色）。
    const int themeColourIds[]
    {
        juce::Label::textColourId, juce::Label::outlineColourId,
        juce::TextButton::buttonColourId, juce::TextButton::buttonOnColourId,
        juce::TextButton::textColourOffId, juce::TextButton::textColourOnId,
        juce::ToggleButton::textColourId, juce::ToggleButton::tickColourId,
        juce::ComboBox::backgroundColourId, juce::ComboBox::textColourId,
        juce::ComboBox::outlineColourId, juce::ComboBox::arrowColourId,
        juce::TextEditor::backgroundColourId, juce::TextEditor::textColourId,
        juce::TextEditor::outlineColourId, juce::TextEditor::focusedOutlineColourId,
        juce::TextEditor::highlightColourId,
        juce::Slider::thumbColourId, juce::Slider::trackColourId,
        juce::Slider::rotarySliderFillColourId, juce::Slider::rotarySliderOutlineColourId,
        juce::Slider::textBoxTextColourId, juce::Slider::textBoxBackgroundColourId,
        juce::Slider::textBoxOutlineColourId,
        juce::ListBox::backgroundColourId, juce::ListBox::textColourId,
        juce::ListBox::outlineColourId,
        juce::TabbedComponent::backgroundColourId, juce::TabbedComponent::outlineColourId,
        juce::PopupMenu::backgroundColourId, juce::PopupMenu::textColourId,
        juce::PopupMenu::highlightedBackgroundColourId, juce::PopupMenu::highlightedTextColourId
    };

    void refreshExplicitColours (juce::Component& component)
    {
        for (auto colourId : themeColourIds)
        {
            if (! component.isColourSpecified (colourId))
                continue;

            const auto cached = component.findColour (colourId, false);
            const auto translated = MixerLookAndFeel::translateCachedColour (cached);

            if (translated != cached)
                component.setColour (colourId, translated);
        }

        for (auto* child : component.getChildren())
            refreshExplicitColours (*child);
    }
}

//==============================================================================
void MixerLookAndFeel::setThemeTint (float hue, float saturation, float brightness) noexcept
{
    previousTheme = currentTheme;

    currentTheme.hue        = hue - std::floor (hue);
    currentTheme.saturation = juce::jlimit (0.0f, 1.0f, saturation);
    currentTheme.brightness = juce::jlimit (0.5f, 1.5f, brightness);
}

float MixerLookAndFeel::getThemeHue() noexcept        { return currentTheme.hue; }
float MixerLookAndFeel::getThemeSaturation() noexcept { return currentTheme.saturation; }
float MixerLookAndFeel::getThemeBrightness() noexcept { return currentTheme.brightness; }

juce::Colour MixerLookAndFeel::applyTheme (juce::Colour base) noexcept
{
    return applyThemeTo (currentTheme, base);
}

juce::Colour MixerLookAndFeel::translateCachedColour (juce::Colour cached) noexcept
{
    if (cached.isTransparent())
        return cached;

    for (auto base : themePaletteBases)
    {
        if (applyThemeTo (previousTheme, base) != cached)
            continue;

        const auto translated = applyThemeTo (currentTheme, base);
        return translated;
    }

    return cached;
}

juce::Colour MixerLookAndFeel::ensureReadableTextColour (juce::Colour text) noexcept
{
    const auto textBrightness = text.getPerceivedBrightness();
    const auto contrastAgainst = [textBrightness] (juce::Colour backdrop)
    {
        return std::abs (textBrightness - backdrop.getPerceivedBrightness());
    };

    // 与主背景或控件底色至少有一处对比足够时保持不变
    if (juce::jmax (contrastAgainst (getBackgroundColour()),
                    contrastAgainst (getElevatedColour())) >= 0.3f)
        return text;

    return getTextColour().withMultipliedAlpha (text.getFloatAlpha());
}

void MixerLookAndFeel::refreshThemeColours (juce::Component& root)
{
    if (auto* lf = dynamic_cast<MixerLookAndFeel*> (&root.getLookAndFeel()))
        lf->refreshColourScheme();

    root.sendLookAndFeelChange();
    refreshExplicitColours (root);
}

//==============================================================================
juce::Colour MixerLookAndFeel::getTrackTintedColour (const juce::Component& component,
                                                      juce::Colour baseColour) noexcept
{
    for (auto* current = &component; current != nullptr; current = current->getParentComponent())
    {
        const auto& properties = current->getProperties();

        if (! properties.contains ("trackTintColour"))
            continue;

        const auto argb = static_cast<juce::uint32> (static_cast<int> (properties["trackTintColour"]));
        const juce::Colour tint (argb);
        return baseColour.interpolatedWith (tint.withAlpha (1.0f), tint.getFloatAlpha() * 0.22f);
    }

    return baseColour;
}

//==============================================================================
MixerLookAndFeel::MixerLookAndFeel()
{
    // 默认字体跟随 Windows 系统 UI 字体（中文系统通常是「Microsoft YaHei UI」）
#if JUCE_WINDOWS
    NONCLIENTMETRICSW metrics {};
    metrics.cbSize = sizeof (metrics);

    if (SystemParametersInfoW (SPI_GETNONCLIENTMETRICS, sizeof (metrics), &metrics, 0))
    {
        const juce::String systemFontFace (metrics.lfMessageFont.lfFaceName);

        if (systemFontFace.isNotEmpty())
            setDefaultSansSerifTypefaceName (systemFontFace);
    }
#endif
    refreshColourScheme();
}

//==============================================================================
void MixerLookAndFeel::refreshColourScheme()
{
    setColour (juce::ResizableWindow::backgroundColourId, getBackgroundColour());
    setColour (juce::ComboBox::backgroundColourId,         getElevatedColour());
    setColour (juce::ComboBox::textColourId,               getTextColour());
    setColour (juce::ComboBox::arrowColourId,              getTextColour());
    setColour (juce::ComboBox::outlineColourId,            juce::Colours::transparentBlack);
    setColour (juce::PopupMenu::backgroundColourId,        getSurfaceColour());
    setColour (juce::PopupMenu::textColourId,              getTextColour());
    setColour (juce::PopupMenu::highlightedBackgroundColourId, getElevatedColour());
    setColour (juce::PopupMenu::highlightedTextColourId,   getTextColour());
    setColour (juce::TextButton::buttonColourId,           getElevatedColour());
    setColour (juce::TextButton::buttonOnColourId,         getAccentColour());
    setColour (juce::TextButton::textColourOnId,           getBackgroundColour());
    setColour (juce::TextButton::textColourOffId,          getTextColour());
    setColour (juce::TextEditor::backgroundColourId,       getSurfaceColour());
    setColour (juce::TextEditor::textColourId,             getTextColour());
    setColour (juce::TextEditor::outlineColourId,          juce::Colours::transparentBlack);
    setColour (juce::TextEditor::focusedOutlineColourId,   juce::Colours::transparentBlack);

    // ========== Slider 颜色完全由 drawRotarySlider/drawLinearSlider 动态决定 ==========
    // 不在这里设置任何 Slider 颜色，避免覆盖动态颜色逻辑
    setColour (juce::Slider::backgroundColourId,           getSurfaceColour());
    setColour (juce::Slider::rotarySliderOutlineColourId,  getElevatedColour());  // 旋钮轮廓
    setColour (juce::Slider::rotarySliderFillColourId,     getNeutralAccentColour());  // 默认填充（中性灰）
    setColour (juce::Slider::textBoxTextColourId,          getTextColour());
    setColour (juce::Slider::textBoxBackgroundColourId,    getSurfaceColour());
    setColour (juce::Slider::textBoxOutlineColourId,       juce::Colours::transparentBlack);
    setColour (juce::Label::textColourId,                  getTextColour());
    setColour (juce::Label::outlineColourId,               juce::Colours::transparentBlack);
    setColour (juce::TooltipWindow::backgroundColourId,    getElevatedColour());
    setColour (juce::TooltipWindow::textColourId,          getTextColour());
    setColour (juce::TooltipWindow::outlineColourId,       juce::Colours::transparentBlack);

    // 列表 / 标签页 / 标签栏：去除所有描边，改用纯色块区分层级
    setColour (juce::ListBox::outlineColourId,             juce::Colours::transparentBlack);
    setColour (juce::TabbedComponent::outlineColourId,     juce::Colours::transparentBlack);
    setColour (juce::TabbedButtonBar::tabOutlineColourId,  juce::Colours::transparentBlack);
    setColour (juce::TabbedButtonBar::frontOutlineColourId, juce::Colours::transparentBlack);

    // 表格 / 列表 / 滚动条：统一为深色主题（避免默认浅色表头和蓝色滚动条）
    setColour (juce::ListBox::backgroundColourId,          getBackgroundColour());
    setColour (juce::ListBox::textColourId,                getTextColour());
    setColour (juce::TableHeaderComponent::backgroundColourId, getSurfaceColour());
    setColour (juce::TableHeaderComponent::textColourId,       getMutedTextColour());
    setColour (juce::TableHeaderComponent::outlineColourId,    getBorderColour());
    setColour (juce::TableHeaderComponent::highlightColourId,  getElevatedColour());
    setColour (juce::ScrollBar::backgroundColourId,        juce::Colours::transparentBlack);
    setColour (juce::ScrollBar::trackColourId,             juce::Colours::transparentBlack);
    setColour (juce::ScrollBar::thumbColourId,             getBorderColour());
}

//==============================================================================
void MixerLookAndFeel::drawRotarySlider (juce::Graphics& g, int x, int y, int width, int height,
                                         float sliderPosProportional, float rotaryStartAngle,
                                         float rotaryEndAngle, juce::Slider& slider)
{
    auto bounds = juce::Rectangle<int> (x, y, width, height).toFloat().reduced (2.0f);
    auto radius = juce::jmin (bounds.getWidth(), bounds.getHeight()) * 0.5f;
    auto centre = bounds.getCentre();
    auto angle = rotaryStartAngle + sliderPosProportional * (rotaryEndAngle - rotaryStartAngle);

    // 中性值（旋钮的默认值，由组件通过属性传入；缺省为 0）
    const auto neutralValue = (double) slider.getProperties().getWithDefault ("neutralValue", 0.0);

    // 根据 slider 的当前值相对中性值选择颜色
    auto currentValue = slider.getValue();
    auto neutralThreshold = 0.01;  // 接近中性值的阈值

    juce::Colour accentColour;
    if (std::abs (currentValue - neutralValue) < neutralThreshold)
    {
        // 中性值：使用中性灰
        accentColour = getNeutralAccentColour();
    }
    else if (currentValue > neutralValue)
    {
        // 高于中性值：使用暖橙色
        accentColour = getPositiveAccentColour();
    }
    else
    {
        // 低于中性值：使用冷蓝色
        accentColour = getNegativeAccentColour();
    }

    accentColour = getTrackTintedColour (slider, accentColour);

    // 扁平化：纯色圆盘，无渐变、描边和投影
    const auto arcRadius = juce::jmax (1.0f, radius - 2.5f);
    const auto bodyRadius = juce::jmax (1.0f, arcRadius - 4.0f);
    const auto arcStroke = juce::PathStrokeType (2.0f,
                                                 juce::PathStrokeType::mitered,
                                                 juce::PathStrokeType::butt);

    g.setColour (getTrackTintedColour (slider, getElevatedColour()));
    g.fillEllipse (centre.x - bodyRadius, centre.y - bodyRadius,
                   bodyRadius * 2.0f, bodyRadius * 2.0f);

    // 弧线轨道（细环）
    juce::Path arcBackground;
    arcBackground.addCentredArc (centre.x, centre.y, arcRadius, arcRadius,
                                 0.0f, rotaryStartAngle, rotaryEndAngle, true);
    g.setColour (getTrackTintedColour (slider, getBorderColour()));
    g.strokePath (arcBackground, arcStroke);

    // 计算中性值（旋钮默认值）对应的角度
    auto range = slider.getMaximum() - slider.getMinimum();

    double neutralProportion = (range > 0.0) ? (neutralValue - slider.getMinimum()) / range : 0.5;
    neutralProportion = juce::jlimit (0.0, 1.0, neutralProportion);

    auto neutralAngle = static_cast<float> (rotaryStartAngle + neutralProportion * (rotaryEndAngle - rotaryStartAngle));

    // 值弧线：从中间位置向当前值位置填充
    if (std::abs (angle - neutralAngle) > 0.001f)
    {
        juce::Path arcValue;
        auto startAngle = juce::jmin (angle, neutralAngle);
        auto endAngle = juce::jmax (angle, neutralAngle);
        arcValue.addCentredArc (centre.x, centre.y, arcRadius, arcRadius,
                                0.0f, startAngle, endAngle, true);
        g.setColour (accentColour);
        g.strokePath (arcValue, arcStroke);
    }

    // 指针：圆点指示，位于圆盘靠外侧的半径上
    const auto dotCentre = centre.getPointOnCircumference (bodyRadius * 0.62f, angle);
    const auto dotRadius = juce::jmax (1.8f, bodyRadius * 0.17f);
    g.setColour (accentColour);
    g.fillEllipse (dotCentre.x - dotRadius, dotCentre.y - dotRadius,
                   dotRadius * 2.0f, dotRadius * 2.0f);
}

//==============================================================================
int MixerLookAndFeel::getSliderThumbRadius (juce::Slider& slider)
{
    // 紧凑推子自行在绘制时保留 2px 端部间距，不再使用 JUCE 的默认上下缩进。
    if (static_cast<bool> (slider.getProperties().getWithDefault (compactFaderLayoutProperty, false)))
        return 0;

    return LookAndFeel_V4::getSliderThumbRadius (slider);
}

//==============================================================================
void MixerLookAndFeel::drawFaderScale (juce::Graphics& g, const juce::Rectangle<float>& trackBounds,
                                       juce::Slider& slider)
{
    if (trackBounds.getHeight() <= 1.0f)
        return;

    const auto minDb = slider.getMinimum();
    const auto maxDb = slider.getMaximum();

    if (maxDb <= minDb)
        return;

    const auto lineColour = ensureReadableTextColour (getMutedTextColour());

    auto valueToY = [&trackBounds, &slider] (double db)
    {
        const auto prop = slider.valueToProportionOfLength (db);
        return trackBounds.getY() + (1.0f - static_cast<float> (prop)) * trackBounds.getHeight();
    };

    // 刻度与推子轨道之间的间距；刻度线与标注都从 tickX 起算，整体同步右移。
    const float tickX = trackBounds.getRight() + faderGeometry::trackToTickGap;

    g.setColour (lineColour.withAlpha (0.75f));

    for (const auto& tick : faderGeometry::ticks)
    {
        if (tick.db < minDb - 0.001 || tick.db > maxDb + 0.001)
            continue;

        const auto y = valueToY (tick.db);
        g.fillRect (juce::Rectangle<float> (tickX, y - 0.5f,
                                            tick.major ? faderGeometry::majorTickLength : faderGeometry::minorTickLength, 1.0f));
    }

    // 主刻度标注 dB 数值，空间不足时自动省略。
    g.setColour (lineColour);
    g.setFont (juce::Font (juce::FontOptions (faderGeometry::tickLabelFontSize)));

    for (const auto& tick : faderGeometry::ticks)
    {
        if (! tick.major)
            continue;
        if (tick.db < minDb - 0.001 || tick.db > maxDb + 0.001)
            continue;

        const auto labelX = tickX + faderGeometry::majorTickLength + faderGeometry::tickLabelGap;
        const auto labelWidth = juce::jmax (1.0f, static_cast<float> (slider.getWidth()) - labelX - 1.0f);

        if (labelWidth < 12.0f)
            continue;

        const auto y = valueToY (tick.db);
        const auto text = tick.db > 0.0
                              ? "+" + juce::String (tick.db, 0)
                              : juce::String (tick.db, 0);

        g.drawText (text, juce::Rectangle<float> (labelX, y - 7.0f, labelWidth, 14.0f),
                    juce::Justification::centredLeft, false);
    }
}

//==============================================================================
void MixerLookAndFeel::drawLinearSlider (juce::Graphics& g, int x, int y, int width, int height,
                                         float sliderPos, float minSliderPos, float maxSliderPos,
                                         const juce::Slider::SliderStyle style, juce::Slider& slider)
{
    if (style == juce::Slider::LinearVertical)
    {
        auto bounds = juce::Rectangle<int> (x, y, width, height).toFloat().reduced (
            faderGeometry::horizontalInset, faderGeometry::verticalInset);
        auto trackWidth = juce::jmin (faderTrackWidth,
                                      bounds.getWidth() * faderGeometry::trackWidthFactor);
        // 轨道上下各让出半个滑块高度：滑块到顶/到底时，轨道端头与滑块中心齐平
        const auto trackHeight = juce::jmax (1.0f, bounds.getHeight() - (float) (faderThumbHeight));
        auto trackBounds = bounds.withSizeKeepingCentre (trackWidth, trackHeight);

        // 根据 slider 的当前值动态选择颜色
        auto currentValue = slider.getValue();
        auto neutralThreshold = 0.01;  // 接近零的阈值

        juce::Colour accentColour;
        if (std::abs (currentValue) < neutralThreshold)
        {
            // 中性值（接近零）：使用中性灰
            accentColour = getNeutralAccentColour();
        }
        else if (currentValue > 0.0)
        {
            // 正值：使用暖橙色
            accentColour = getPositiveAccentColour();
        }
        else
        {
            // 负值：使用冷蓝色
            accentColour = getNegativeAccentColour();
        }

        accentColour = getTrackTintedColour (slider, accentColour);

        // 轨道：纯色块标记位置（无外框），电平表绘制在色块内部；背景保持暗色
        g.setColour (getMeterBackgroundColour());
        g.fillRect (trackBounds);

        // 内置电平表：绘制在轨道内部（由 FaderComponent 通过属性传入 dB 值）
        {
            const auto& props = slider.getProperties();

            if (props.contains ("meterLeftDb") && props.contains ("meterRightDb"))
            {
                static constexpr float meterMinDb = -60.0f;
                static constexpr float meterMaxDb = 6.0f;
                const auto barWidth = juce::jmax (2.0f, (trackBounds.getWidth() - 4.0f) * 0.5f - 1.0f);

                auto levelToY = [&trackBounds] (float db)
                {
                    const auto t = juce::jlimit (0.0f, 1.0f,
                                                 (db - meterMinDb) / (meterMaxDb - meterMinDb));
                    return trackBounds.getBottom() - t * trackBounds.getHeight();
                };

                auto colourFor = [] (float db)
                {
                    if (db >= -0.1f) return juce::Colour (0xffe05252);
                    if (db >= -9.0f) return juce::Colour (0xffe0c04a);
                    return juce::Colour (0xff45c46a);
                };

                const float levels[2] = { (float) (double) props["meterLeftDb"],
                                          (float) (double) props["meterRightDb"] };
                const float peaks[2]  = { (float) (double) props.getWithDefault ("meterPeakLeftDb",  (double) meterMinDb),
                                          (float) (double) props.getWithDefault ("meterPeakRightDb", (double) meterMinDb) };

                for (int ch = 0; ch < 2; ++ch)
                {
                    const auto barX = ch == 0 ? trackBounds.getX() + 2.0f
                                              : trackBounds.getRight() - 2.0f - barWidth;
                    const auto levelY = levelToY (levels[ch]);

                    if (levelY < trackBounds.getBottom() - 0.5f)
                    {
                        g.setColour (colourFor (levels[ch]));
                        g.fillRect (juce::Rectangle<float> (barX, levelY, barWidth,
                                                            trackBounds.getBottom() - levelY));
                    }

                    const auto peakY = levelToY (peaks[ch]);

                    if (peaks[ch] > meterMinDb + 0.1f)
                    {
                        g.setColour (colourFor (peaks[ch]).brighter (0.45f));
                        g.fillRect (juce::Rectangle<float> (barX, peakY - 1.0f, barWidth, 1.5f));
                    }
                }
            }
        }

        // 推子头：中心位置映射到缩短后的轨道范围，两端居中且不越界
        auto thumbWidth = juce::jmin (faderThumbWidth,
                                      bounds.getWidth() * faderGeometry::thumbWidthFactor);
        auto thumbHeight = (float) faderThumbHeight;
        const auto proportion = bounds.getHeight() > 1.0f
                                    ? juce::jlimit (0.0f, 1.0f, (sliderPos - bounds.getY()) / bounds.getHeight())
                                    : 0.0f;
        const auto thumbCentreY = trackBounds.getY() + proportion * trackBounds.getHeight();
        auto thumbBounds = juce::Rectangle<float> (bounds.getCentreX() - thumbWidth * 0.5f,
                                                   thumbCentreY - thumbHeight * 0.5f,
                                                   thumbWidth, thumbHeight);
        // 推子头（半透明色块，让内部电平条透出来）
        g.setColour (getTrackTintedColour (slider, getBorderColour()).withAlpha (0.55f));
        g.fillRoundedRectangle (thumbBounds, faderGeometry::thumbCornerRadius);
        g.setColour (accentColour);
        g.drawHorizontalLine (juce::roundToInt (thumbCentreY),
                              thumbBounds.getX() + faderGeometry::thumbCentreLineInset,
                              thumbBounds.getRight() - faderGeometry::thumbCentreLineInset);

        // 紧凑推子在轨道右侧绘制 dB 刻度，与推子头行程共用同一套几何。
        if (static_cast<bool> (slider.getProperties().getWithDefault (compactFaderLayoutProperty, false)))
            drawFaderScale (g, trackBounds, slider);
    }
    else
    {
        // 水平滑块回退到父类实现
        LookAndFeel_V4::drawLinearSlider (g, x, y, width, height, sliderPos,
                                          minSliderPos, maxSliderPos, style, slider);
    }
}

//==============================================================================
void MixerLookAndFeel::drawButtonBackground (juce::Graphics& g, juce::Button& button,
                                             const juce::Colour& /*backgroundColour*/,
                                             bool shouldDrawButtonAsHighlighted,
                                             bool shouldDrawButtonAsDown)
{
    auto bounds = button.getLocalBounds().toFloat().reduced (1.0f);
    auto baseColour = getTrackTintedColour (
        button, button.getToggleState() ? getAccentColour() : getElevatedColour());

    if (shouldDrawButtonAsDown)
        baseColour = baseColour.darker (0.2f);
    else if (shouldDrawButtonAsHighlighted)
        baseColour = baseColour.brighter (0.1f);

    g.setColour (baseColour);
    g.fillRoundedRectangle (bounds, 4.0f);
}

//==============================================================================
void MixerLookAndFeel::drawComboBox (juce::Graphics& g, int width, int height, bool /*isButtonDown*/,
                                     int buttonX, int buttonY, int buttonW, int buttonH,
                                     juce::ComboBox& box)
{
    auto bounds = juce::Rectangle<int> (0, 0, width, height).toFloat().reduced (1.0f);
    constexpr float corner = 5.0f;

    auto background = getTrackTintedColour (box, box.findColour (juce::ComboBox::backgroundColourId));
    const bool active = box.hasKeyboardFocus (true);

    if (active)
        background = background.interpolatedWith (getTrackTintedColour (box, getAccentColour()), 0.22f);
    else if (box.isMouseOverOrDragging())
        background = background.brighter (0.06f);

    // 纯色块：不再绘制外框
    g.setColour (background);
    g.fillRoundedRectangle (bounds, corner);

    // 下拉箭头：细线条 chevron，比实心三角形更轻巧
    auto arrowArea = juce::Rectangle<int> (buttonX, buttonY, buttonW, buttonH).toFloat();

    if (arrowArea.isEmpty())
        arrowArea = juce::Rectangle<float> (bounds.getRight() - 20.0f, bounds.getY(),
                                            20.0f, bounds.getHeight());

    // 箭头整体左移，避免过于贴近组合框尾部
    const auto cx = arrowArea.getCentreX() - 5.0f;
    const auto cy = arrowArea.getCentreY();
    constexpr float halfWidth = 4.5f;
    constexpr float halfHeight = 2.5f;

    juce::Path chevron;
    chevron.startNewSubPath (cx - halfWidth, cy - halfHeight);
    chevron.lineTo (cx, cy + halfHeight);
    chevron.lineTo (cx + halfWidth, cy - halfHeight);

    g.setColour (getTrackTintedColour (box, active ? getAccentColour()
                                                   : getMutedTextColour().brighter (0.45f)));
    g.strokePath (chevron, juce::PathStrokeType (1.6f,
                                                 juce::PathStrokeType::mitered,
                                                 juce::PathStrokeType::rounded));
}

//==============================================================================
void MixerLookAndFeel::positionComboBoxText (juce::ComboBox& box, juce::Label& label)
{
    label.setBounds (6, 1, box.getWidth() - 24, box.getHeight() - 2);
    label.setFont (juce::Font (juce::FontOptions (14.0f)));
    label.setJustificationType (juce::Justification::centredLeft);
    label.setMinimumHorizontalScale (1.0f);
}

void MixerLookAndFeel::drawLabel (juce::Graphics& g, juce::Label& label)
{
    // 下拉框及发送目标名称保持正常字形，超出文字区域的字符直接裁掉，不横向压缩或添加省略号。
    const bool clipDirectly = dynamic_cast<juce::ComboBox*> (label.getParentComponent()) != nullptr
                              || static_cast<bool> (label.getProperties().getWithDefault ("clipTextDirectly", false));

    // 自带底色的标签（如轨道名）已按自身底色算好文字明暗，不再按主题背景纠正
    const bool useExactTextColour = static_cast<bool> (label.getProperties().getWithDefault ("useExactTextColour", false));
    auto labelTextColour = label.findColour (juce::Label::textColourId);

    if (! useExactTextColour)
        labelTextColour = ensureReadableTextColour (labelTextColour);

    if (clipDirectly && ! label.isBeingEdited())
    {
        const auto alpha = label.isEnabled() ? 1.0f : 0.5f;
        const auto textArea = getLabelBorderSize (label).subtractedFrom (label.getLocalBounds());

        g.setColour (labelTextColour.withMultipliedAlpha (alpha));
        g.setFont (getLabelFont (label));
        g.drawText (label.getText(), textArea, label.getJustificationType(), false);
        return;
    }

    if (! label.isBeingEdited())
    {
        // 与 V4 的绘制一致，但文字色会按当前主题背景自动纠正对比
        g.fillAll (label.findColour (juce::Label::backgroundColourId));

        const auto alpha = label.isEnabled() ? 1.0f : 0.5f;
        const auto font = juce::Font (getLabelFont (label));

        g.setColour (labelTextColour.withMultipliedAlpha (alpha));
        g.setFont (font);

        const auto textArea = getLabelBorderSize (label).subtractedFrom (label.getLocalBounds());
        g.drawFittedText (label.getText(), textArea, label.getJustificationType(),
                          juce::jmax (1, static_cast<int> (static_cast<float> (textArea.getHeight())
                                                          / font.getHeight())),
                          label.getMinimumHorizontalScale());

        g.setColour (label.findColour (juce::Label::outlineColourId).withMultipliedAlpha (alpha));
        g.drawRect (label.getLocalBounds());
        return;
    }

    LookAndFeel_V4::drawLabel (g, label);
}

//==============================================================================
void MixerLookAndFeel::drawButtonText (juce::Graphics& g, juce::TextButton& button,
                                       bool /*shouldDrawButtonAsHighlighted*/,
                                       bool /*shouldDrawButtonAsDown*/)
{
    const auto colour = button.findColour (button.getToggleState() ? juce::TextButton::textColourOnId
                                                                  : juce::TextButton::textColourOffId);

    g.setFont (getTextButtonFont (button, button.getHeight()));
    g.setColour (ensureReadableTextColour (colour)
                     .withMultipliedAlpha (button.isEnabled() ? 1.0f : 0.5f));
    g.drawFittedText (button.getButtonText(), button.getLocalBounds().reduced (2),
                      juce::Justification::centred, 1);
}

//==============================================================================
void MixerLookAndFeel::drawPopupMenuBackground (juce::Graphics& g, int /*width*/, int /*height*/)
{
    // 纯色块：不绘制弹出菜单外框
    g.fillAll (findColour (juce::PopupMenu::backgroundColourId));
}

//==============================================================================
void MixerLookAndFeel::drawTableHeaderBackground (juce::Graphics& g,
                                                  juce::TableHeaderComponent& header)
{
    // 表头与页面背景同色，不绘制分隔线
    g.setColour (getBackgroundColour());
    g.fillRect (header.getLocalBounds());
}

//==============================================================================
void MixerLookAndFeel::drawTabButton (juce::TabBarButton& button, juce::Graphics& g,
                                      bool isMouseOver, bool /*isMouseDown*/)
{
    // 纯色选项卡：选中页明显更亮，并带底部高亮线
    auto activeArea = button.getActiveArea();
    const bool selected = button.getToggleState();

    juce::Colour background = selected ? getElevatedColour() : getBackgroundColour();

    if (! selected && isMouseOver)
        background = getSurfaceColour();

    g.setColour (background);
    g.fillRect (activeArea);

    g.setColour (selected ? getTextColour() : getMutedTextColour());
    g.setFont (getTabButtonFont (button, static_cast<float> (activeArea.getHeight())));
    g.drawFittedText (button.getButtonText(), activeArea,
                      juce::Justification::centred, 2);

    if (selected)
    {
        g.setColour (getAccentColour());
        g.fillRect (activeArea.removeFromBottom (2));
    }
}

//==============================================================================
void MixerLookAndFeel::drawTableHeaderColumn (juce::Graphics& g, juce::TableHeaderComponent& header,
                                              const juce::String& columnName, int /*columnId*/,
                                              int width, int height, bool isMouseOver, bool isMouseDown,
                                              int columnFlags)
{
    if (isMouseDown || isMouseOver)
    {
        g.setColour (header.findColour (juce::TableHeaderComponent::highlightColourId)
                          .withMultipliedAlpha (isMouseDown ? 1.0f : 0.6f));
        g.fillAll();
    }

    auto area = juce::Rectangle<int> (width, height).reduced (8, 0);

    if ((columnFlags & (juce::TableHeaderComponent::sortedForwards
                        | juce::TableHeaderComponent::sortedBackwards)) != 0)
    {
        juce::Path sortArrow;
        sortArrow.addTriangle (0.0f, 0.0f,
                               0.5f, (columnFlags & juce::TableHeaderComponent::sortedForwards) != 0 ? -0.8f : 0.8f,
                               1.0f, 0.0f);

        g.setColour (getAccentColour());
        g.fillPath (sortArrow, sortArrow.getTransformToScaleToFit (area.removeFromRight (height / 2).reduced (2).toFloat(),
                                                                   true));
    }

    g.setColour (header.findColour (juce::TableHeaderComponent::textColourId));
    g.setFont (juce::Font (juce::FontOptions (14.0f)).boldened());
    g.drawFittedText (columnName, area, juce::Justification::centredLeft, 1);
}

//==============================================================================
void MixerLookAndFeel::drawTickBox (juce::Graphics& g, juce::Component& component,
                                    float x, float y, float w, float h,
                                    const bool ticked, const bool isEnabled,
                                    const bool shouldDrawButtonAsHighlighted,
                                    const bool shouldDrawButtonAsDown)
{
    juce::Rectangle<float> tickBounds (x, y, w, h);
    constexpr float corner = 4.0f;

    // 用实色块代替描边：未勾选为表面色，勾选后为强调色
    auto fill = getTrackTintedColour (component, ticked ? getAccentColour() : getElevatedColour());

    if (shouldDrawButtonAsDown)
        fill = fill.darker (0.1f);
    else if (shouldDrawButtonAsHighlighted)
        fill = fill.brighter (0.08f);

    if (! isEnabled)
        fill = fill.withMultipliedAlpha (0.5f);

    g.setColour (fill);
    g.fillRoundedRectangle (tickBounds, corner);

    // 细描边保证未勾选方框在深浅主题下都能辨认
    g.setColour (getBorderColour().withMultipliedAlpha (isEnabled ? 1.0f : 0.5f));
    g.drawRoundedRectangle (tickBounds.reduced (0.5f), corner, 1.0f);

    if (ticked)
    {
        g.setColour (getBackgroundColour().withMultipliedAlpha (isEnabled ? 1.0f : 0.5f));
        auto tick = getTickShape (0.75f);
        g.fillPath (tick, tick.getTransformToScaleToFit (tickBounds.reduced (tickBounds.getWidth() * 0.22f), false));
    }
}

//==============================================================================
void MixerLookAndFeel::drawPopupMenuItem (juce::Graphics& g, const juce::Rectangle<int>& area,
                                          const bool isSeparator, const bool /*isActive*/,
                                          const bool isHighlighted, const bool /*isTicked*/,
                                          const bool /*hasSubMenu*/, const juce::String& text,
                                          const juce::String& /*shortcutKeyText*/,
                                          const juce::Drawable* /*icon*/, const juce::Colour* /*textColour*/)
{
    if (isSeparator)
    {
        g.setColour (getBorderColour());
        g.fillRect (area.withSizeKeepingCentre (area.getWidth() - 10, 1));
        return;
    }

    if (isHighlighted)
    {
        g.setColour (findColour (juce::PopupMenu::highlightedBackgroundColourId));
        g.fillRect (area);
    }

    g.setColour (findColour (juce::PopupMenu::textColourId));
    g.setFont (juce::Font (juce::FontOptions (14.0f)));
    g.drawText (text, area.reduced (10, 0), juce::Justification::centredLeft, true);
}

//==============================================================================
juce::Font MixerLookAndFeel::getTextButtonFont (juce::TextButton&, int)
{
    return juce::Font (juce::FontOptions (14.0f));
}

juce::Font MixerLookAndFeel::getComboBoxFont (juce::ComboBox&)
{
    return juce::Font (juce::FontOptions (14.0f));
}

juce::Font MixerLookAndFeel::getPopupMenuFont()
{
    return juce::Font (juce::FontOptions (14.0f));
}

juce::Font MixerLookAndFeel::getTabButtonFont (juce::TabBarButton&, float)
{
    return juce::Font (juce::FontOptions (14.0f));
}

juce::Font MixerLookAndFeel::getAlertWindowFont()
{
    return juce::Font (juce::FontOptions (14.0f));
}

juce::Font MixerLookAndFeel::getAlertWindowTitleFont()
{
    return juce::Font (juce::FontOptions (14.0f)).boldened();
}

juce::Font MixerLookAndFeel::getAlertWindowMessageFont()
{
    return juce::Font (juce::FontOptions (14.0f));
}

//==============================================================================
void MixerLookAndFeel::drawToggleButton (juce::Graphics& g, juce::ToggleButton& button,
                                         bool shouldDrawButtonAsHighlighted,
                                         bool shouldDrawButtonAsDown)
{
    constexpr float fontSize = 14.0f;
    const auto tickWidth = fontSize * 1.1f;

    drawTickBox (g, button, 4.0f, ((float) button.getHeight() - tickWidth) * 0.5f,
                 tickWidth, tickWidth,
                 button.getToggleState(),
                 button.isEnabled(),
                 shouldDrawButtonAsHighlighted,
                 shouldDrawButtonAsDown);

    g.setColour (ensureReadableTextColour (button.findColour (juce::ToggleButton::textColourId)));
    g.setFont (juce::Font (juce::FontOptions (fontSize)));

    if (! button.isEnabled())
        g.setOpacity (0.5f);

    g.drawFittedText (button.getButtonText(),
                      button.getLocalBounds().withTrimmedLeft (juce::roundToInt (tickWidth) + 10)
                                             .withTrimmedRight (2),
                      juce::Justification::centredLeft, 10);
}

//==============================================================================
void MixerLookAndFeel::fillTextEditorBackground (juce::Graphics& g, int width, int height,
                                                 juce::TextEditor& textEditor)
{
    auto background = textEditor.findColour (juce::TextEditor::backgroundColourId);

    // 聚焦状态用色块区分，不再画外框
    if (textEditor.hasKeyboardFocus (true))
        background = background.interpolatedWith (getAccentColour(), 0.22f);

    g.setColour (background);
    g.fillRoundedRectangle (juce::Rectangle<int> (0, 0, width, height).toFloat().reduced (1.0f), 4.0f);
}

//==============================================================================
void MixerLookAndFeel::drawTextEditorOutline (juce::Graphics& /*g*/, int /*width*/, int /*height*/,
                                              juce::TextEditor& /*textEditor*/)
{
    // 纯色块风格：不绘制外框
}

//==============================================================================
void MixerLookAndFeel::drawCallOutBoxBackground (juce::CallOutBox& /*box*/, juce::Graphics& g,
                                                 const juce::Path& path, juce::Image& /*cachedImage*/)
{
    // 不依赖图像模糊，直接用多层描边叠出柔和投影（四周均匀，不偏移）
    constexpr int layers = 26;
    constexpr float maxSpread = 10.0f;

    for (int i = layers; i >= 1; --i)
    {
        const auto t = static_cast<float> (i) / static_cast<float> (layers);
        const auto width = 2.0f * maxSpread * t;
        const auto alpha = 0.022f * (1.0f - t) * (1.0f - t);

        g.setColour (juce::Colours::black.withAlpha (alpha));
        g.strokePath (path, juce::PathStrokeType (width, juce::PathStrokeType::curved,
                                                  juce::PathStrokeType::rounded));
    }

    g.setColour (getElevatedColour());
    g.fillPath (path);
}

int MixerLookAndFeel::getCallOutBoxBorderSize (const juce::CallOutBox& /*box*/)
{
    // 四周留出空间，避免投影被浮层窗口边界裁掉
    return 30;
}

//==============================================================================
void MixerLookAndFeel::drawMeterBar (juce::Graphics& g, const juce::Rectangle<float>& bounds,
                                     float levelDb, float peakDb, bool isClipping,
                                     float maxDb)
{
    const float minDb = -60.0f;
    const float yellowThresholdDb = -12.0f;
    const float redThresholdDb = -6.0f;
    const auto totalHeight = bounds.getHeight();

    // 复制一份非 const 的 bounds，因为后续需要使用 removeFromBottom
    auto meterBounds = bounds;

    // 背景（固定暗色，不随整体色调变化）
    g.setColour (getMeterBackgroundColour());
    g.fillRoundedRectangle (bounds, 2.0f);

    // 分段刻度线：空间充裕时每 6dB 一条，窄空间每 12dB 一条
    g.setColour (getBorderColour());
    const auto tickStepDb = (totalHeight >= 80.0f) ? 6.0f : 12.0f;

    for (float db = minDb; db <= maxDb + 0.001f; db += tickStepDb)
    {
        auto y = bounds.getBottom() - juce::jmap (db, minDb, maxDb, 0.0f, totalHeight);
        g.drawHorizontalLine (juce::roundToInt (y), bounds.getX() + 2.0f, bounds.getRight() - 2.0f);
    }

    // 限制电平值范围
    auto clampedLevel = juce::jlimit (minDb, maxDb, levelDb);
    auto levelHeight = juce::jmap (clampedLevel, minDb, maxDb, 0.0f, totalHeight);

    if (levelHeight > 1.0f)
    {
        auto levelBounds = meterBounds.removeFromBottom (levelHeight);

        // 根据阈值分段着色
        auto greenHeight = juce::jlimit (0.0f, levelBounds.getHeight(),
                                         juce::jmap (yellowThresholdDb, minDb, maxDb, 0.0f, totalHeight));
        auto yellowHeight = juce::jlimit (0.0f, levelBounds.getHeight() - greenHeight,
                                          juce::jmap (redThresholdDb, minDb, maxDb, 0.0f, totalHeight) - greenHeight);

        auto greenBounds = levelBounds.removeFromBottom (greenHeight);
        g.setColour (getMeterGreen());
        g.fillRoundedRectangle (greenBounds, 2.0f);

        if (levelBounds.getHeight() > 0.0f)
        {
            auto yellowBounds = levelBounds.removeFromBottom (juce::jmin (yellowHeight, levelBounds.getHeight()));
            g.setColour (getMeterYellow());
            g.fillRoundedRectangle (yellowBounds, 2.0f);

            if (levelBounds.getHeight() > 0.0f)
            {
                g.setColour (getMeterRed());
                g.fillRoundedRectangle (levelBounds, 2.0f);
            }
        }
    }

    // 峰值保持线
    if (peakDb > minDb)
    {
        auto peakY = bounds.getBottom() - juce::jmap (juce::jlimit (minDb, maxDb, peakDb),
                                                      minDb, maxDb, 0.0f, totalHeight);
        g.setColour (isClipping ? getClipColour() : getTextColour());
        g.drawHorizontalLine (juce::roundToInt (peakY), bounds.getX(), bounds.getRight());
    }
}

} // namespace minimixer
