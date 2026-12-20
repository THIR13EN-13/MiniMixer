#include "Fet1176View.h"
#include "RevDNetwork.h"

#include <windowsx.h>
#include <cmath>
#include <cstring>
#include <cstdio>

#pragma comment(lib, "gdiplus.lib")

namespace minimixer {
namespace fet1176 {
namespace {
constexpr double pi = 3.14159265358979323846;
constexpr int panelOffsetX = -60;
constexpr int secondaryKnobsOffsetX = -60;
constexpr int rightSectionOffsetX = -130;
constexpr double vuSweepDegrees = 45.0;
constexpr Gdiplus::ARGB ivory = 0xFFE8E5DD;
constexpr Gdiplus::ARGB white = 0xFFFFFFFF;
constexpr Gdiplus::ARGB amber = 0xFFD7A34B;
constexpr Gdiplus::ARGB red = 0xFFC34D3D;
constexpr Gdiplus::ARGB keyFace = 0xFF242628;

ULONG_PTR gdiToken = 0;
void ensureGdi()
{
    if (gdiToken == 0)
    {
        Gdiplus::GdiplusStartupInput startup;
        Gdiplus::GdiplusStartup (&gdiToken, &startup, nullptr);
    }
}

Gdiplus::Color colour (Gdiplus::ARGB value) { return Gdiplus::Color (value); }

void fillRect (Gdiplus::Graphics& g, int x, int y, int w, int h, Gdiplus::ARGB fill)
{
    Gdiplus::SolidBrush brush (colour (fill));
    g.FillRectangle (&brush, x, y, w, h);
}

} // namespace

double vuScaleAngleRadians (double scalePosition)
{
    // 刻度与指针共用此映射。
    return ((vuSweepDegrees * -0.5) + vuSweepDegrees * scalePosition) * pi / 180.0;
}

double level24NeedleAngleRadians (float levelDb)
{
    if (! std::isfinite (levelDb)) return vuScaleAngleRadians (0.0);
    const auto position = (std::min) (1.0, (std::max) (0.0, (levelDb + 24.0) / 24.0));
    return vuScaleAngleRadians (position);
}

double grNeedleAngleRadians (float gainReductionDb)
{
    // 表盘数字位置：-20/-10/-7/-5/-3/-1/0。GR=0 必须停在 0，
    // 而不是刻度最右端的 +3；衰减增加时指针向左。
    static constexpr double reductionDb[7] { 0.0, 1.0, 3.0, 5.0, 7.0, 10.0, 20.0 };
    static constexpr double positions[7] { 0.70, 0.62, 0.51, 0.40, 0.29, 0.18, 0.0 };
    const auto gr = (std::max) (0.0f, gainReductionDb);
    if (gr <= 0.0f) return vuScaleAngleRadians (positions[0]);
    for (int i = 0; i < 6; ++i)
    {
        if (gr <= reductionDb[i + 1])
        {
            const auto fraction = (gr - reductionDb[i])
                                   / (reductionDb[i + 1] - reductionDb[i]);
            return vuScaleAngleRadians (positions[i]
                                         + (positions[i + 1] - positions[i]) * fraction);
        }
    }
    return vuScaleAngleRadians (positions[6]);
}

double smallKnobAngleRadians (float normalizedValue)
{
    const auto v = static_cast<double> ((std::max) (0.0f, (std::min) (1.0f, normalizedValue)));
    return (-135.0 + 270.0 * v) * pi / 180.0;
}

void knobValueText (Steinberg::Vst::ParamID id, double normalizedValue,
                    wchar_t* destination, std::size_t capacity)
{
    if (destination == nullptr || capacity == 0) return;
    if (id == pidAttack)
        std::swprintf (destination, capacity, L"%.2f",
                       RevDNetwork::attackSeconds (normalizedValue) * 1000.0);
    else if (id == pidRelease)
        std::swprintf (destination, capacity, L"%.0f",
                       RevDNetwork::releaseSeconds (normalizedValue) * 1000.0);
    else
    {
        // ∞ 端点等价于 60；离开端点后，在 ∞→48 以及其余相邻刻度间连续读数。
        static constexpr double positions[9] { 0.0, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875, 1.0 };
        static constexpr double numbers[9] { 60.0, 48.0, 36.0, 30.0, 24.0, 18.0, 12.0, 6.0, 0.0 };
        const auto v = (std::min) (1.0, (std::max) (0.0, normalizedValue));
        if (v <= 0.0)
            std::swprintf (destination, capacity, L"\x221E");
        else
        {
            auto segment = 0;
            while (segment < 7 && v > positions[segment + 1]) ++segment;
            const auto fraction = (v - positions[segment])
                                   / (positions[segment + 1] - positions[segment]);
            const auto number = numbers[segment]
                                + (numbers[segment + 1] - numbers[segment]) * fraction;
            std::swprintf (destination, capacity, L"%.1f", number);
        }
    }
}

double largeKnobAngleRadians (float normalizedValue)
{
    const auto v = static_cast<double> ((std::max) (0.0f, (std::min) (1.0f, normalizedValue)));
    // 从用户参考图像素提取的主旋钮刻度角；数字在偶数索引 0,2,...,16。
    static constexpr double anchors[9] { -161.6, -123.2, -83.3, -41.1, 0.0,
                                          42.1, 83.5, 122.5, 160.4 };
    const auto position = v * 8.0;
    const auto index = (std::min) (7, static_cast<int> (position));
    const auto fraction = position - index;
    return (anchors[index] + (anchors[index + 1] - anchors[index]) * fraction) * pi / 180.0;
}

namespace {

double angleFor (float normalizedValue, bool large = false)
{
    if (large) return largeKnobAngleRadians (normalizedValue);
    return smallKnobAngleRadians (normalizedValue);
}

void drawRadialKnob (Gdiplus::Graphics& g, int cx, int cy, int radius, float value,
                     bool large, bool active)
{
    Gdiplus::SolidBrush face (0xFF252729);
    g.FillEllipse (&face, cx - radius, cy - radius, 2 * radius, 2 * radius);

    const auto a = angleFor (value, large);
    const auto pointerOuter = static_cast<float> (radius);
    const auto pointerInner = static_cast<float> (radius * (large ? 0.46f : 0.40f));
    Gdiplus::Pen pointer (colour (active ? amber : ivory), 2.0f);
    pointer.SetLineCap (Gdiplus::LineCapFlat, Gdiplus::LineCapFlat, Gdiplus::DashCapFlat);
    g.DrawLine (&pointer,
                static_cast<Gdiplus::REAL> (cx + std::sin (a) * pointerInner),
                static_cast<Gdiplus::REAL> (cy - std::cos (a) * pointerInner),
                static_cast<Gdiplus::REAL> (cx + std::sin (a) * pointerOuter),
                static_cast<Gdiplus::REAL> (cy - std::cos (a) * pointerOuter));
}
} // namespace

Fet1176View::Fet1176View (Fet1176Plugin& plugin) : owner (plugin)
{
    ensureGdi();
    Steinberg::ViewRect size (0, 0, editorWidth, editorHeight);
    setRect (size);
    layout();
}

Fet1176View::~Fet1176View() { destroyWindow(); }

Steinberg::tresult PLUGIN_API Fet1176View::isPlatformTypeSupported (Steinberg::FIDString type)
{
    return type != nullptr && std::strcmp (type, Steinberg::kPlatformTypeHWND) == 0
               ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API Fet1176View::attached (void* parent, Steinberg::FIDString type)
{
    if (parent == nullptr || window != nullptr
        || isPlatformTypeSupported (type) != Steinberg::kResultTrue)
        return Steinberg::kResultFalse;
    systemWindow = parent;
    createWindow (static_cast<HWND> (parent));
    return window != nullptr ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API Fet1176View::removed()
{
    destroyWindow();
    systemWindow = nullptr;
    return Steinberg::kResultTrue;
}

void Fet1176View::createWindow (HWND parent)
{
    static bool registered = false;
    static constexpr wchar_t className[] = L"MiniMixerFet1176RevDView";
    if (! registered)
    {
        WNDCLASSEXW wc {};
        wc.cbSize = sizeof (wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = &Fet1176View::windowProc;
        wc.hInstance = GetModuleHandleW (nullptr);
        wc.hCursor = LoadCursorW (nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = className;
        if (RegisterClassExW (&wc) == 0) return;
        registered = true;
    }
    window = CreateWindowExW (0, className, L"Mini 76 FET",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, editorWidth, editorHeight,
        parent, nullptr, GetModuleHandleW (nullptr), this);
    if (window != nullptr) SetTimer (window, 1, 33, nullptr);
}

void Fet1176View::destroyWindow()
{
    mouseUp();
    if (window != nullptr)
    {
        KillTimer (window, 1);
        DestroyWindow (window);
        window = nullptr;
    }
}

void Fet1176View::layout()
{
    knobRects = {
        Rect { 68, 30, 144, 138 },    // Input，中心 (140,88)
        Rect { 258, 30, 144, 138 },   // Output，中心 (330,88)
        Rect { 413, 27, 68, 66 },     // Attack，中心 (447,58)
        Rect { 413, 94, 68, 68 }      // Release，与 Attack 同轴
    };
    // ratioRects 按 Ratio ID 索引：4/8/12/20/ALL；视觉顺序由绘制映射决定。
    static const int ratioDisplayIndex[5] { 3, 2, 1, 0, 4 };
    for (int display = 0; display < 5; ++display)
        ratioRects[static_cast<std::size_t> (ratioDisplayIndex[display])] =
            { 598, 40 + display * 22, 18, 20 };
    for (int i = 0; i < 4; ++i)
        meterRects[static_cast<std::size_t> (i)] = { 838, 40 + i * 28, 18, 24 };
    linkRect = { 184, 142, 42, 24 };
}

void Fet1176View::text (Gdiplus::Graphics& g, const wchar_t* value, Rect area, float size,
                        Gdiplus::ARGB colourValue, bool bold, bool center) const
{
    Gdiplus::FontFamily family (L"Segoe UI");
    Gdiplus::Font font (&family, size, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                        Gdiplus::UnitPixel);
    Gdiplus::SolidBrush brush (colour (colourValue));
    Gdiplus::StringFormat format;
    format.SetAlignment (center ? Gdiplus::StringAlignmentCenter : Gdiplus::StringAlignmentNear);
    format.SetLineAlignment (Gdiplus::StringAlignmentCenter);
    format.SetTrimming (Gdiplus::StringTrimmingEllipsisCharacter);
    g.DrawString (value, -1, &font,
        Gdiplus::RectF (static_cast<Gdiplus::REAL> (area.x), static_cast<Gdiplus::REAL> (area.y),
                        static_cast<Gdiplus::REAL> (area.w), static_cast<Gdiplus::REAL> (area.h)),
        &format, &brush);
}

void Fet1176View::largeKnob (Gdiplus::Graphics& g, Rect area, float value, int index) const
{
    const auto cx = area.x + area.w / 2;
    const auto cy = area.y + 58;
    const auto active = draggingKnob == index;
    static const wchar_t* labels[17] {
        L"\x221E", nullptr, L"48", nullptr, L"36", nullptr, L"30", nullptr,
        L"24", nullptr, L"18", nullptr, L"12", nullptr, L"6", nullptr, L"0"
    };
    for (int i = 0; i <= 16; ++i)
    {
        // 与参考图一致：∞ 和 0 是底部两端，48 在左下而不是端点。
        const auto label = labels[i];
        const auto a = angleFor (static_cast<float> (i / 16.0), true);
        Gdiplus::SolidBrush dot (colour (ivory));
        const auto radius = 1.4f;
        const auto orbit = 38.0f + 2.0f + radius;
        const auto dx = static_cast<Gdiplus::REAL> (cx + std::sin (a) * orbit);
        const auto dy = static_cast<Gdiplus::REAL> (cy - std::cos (a) * orbit);
        g.FillEllipse (&dot, dx - radius, dy - radius, radius * 2.0f, radius * 2.0f);
        if (label != nullptr)
        {
            auto lx = static_cast<int> (cx + std::sin (a) * 53.0);
            const auto ly = static_cast<int> (cy - std::cos (a) * 53.0);
            const auto infinity = i == 0;
            text (g, label, { lx - 12, ly - (infinity ? 8 : 7), 24, infinity ? 16 : 14 },
                  infinity ? 11.0f : 8.5f, ivory, true, true);
        }
    }
    drawRadialKnob (g, cx, cy, 38, value, true, active);
    wchar_t centerValue[16] {};
    knobValueText (index == 0 ? pidInput : pidOutput, value, centerValue, 16);
    text (g, centerValue, { cx - 32, cy - 9, 64, 18 }, 11.0f, ivory, true, true);
    text (g, index == 0 ? L"INPUT" : L"OUTPUT",
          { area.x + 31, area.y + 119, area.w - 62, 10 }, 7.0f, ivory, true, true);
    // 刻度本身已给出读数，不在旋钮下方重复显示近似数字。
}

void Fet1176View::smallKnob (Gdiplus::Graphics& g, Rect area, float value, int index) const
{
    const auto cx = area.x + area.w / 2;
    const auto cy = index == 2 ? 58 : 126;
    for (int i = 0; i <= 6; ++i)
    {
        const auto a = smallKnobAngleRadians (static_cast<float> (i / 6.0));
        Gdiplus::SolidBrush tick (colour (ivory));
        const auto x = static_cast<Gdiplus::REAL> (cx + std::sin (a) * 25.4f);
        const auto y = static_cast<Gdiplus::REAL> (cy - std::cos (a) * 25.4f);
        g.FillEllipse (&tick, x - 1.4f, y - 1.4f, 2.8f, 2.8f);
    }
    const auto scaleNumber = [&] (const wchar_t* glyph, int marker)
    {
        const auto a = smallKnobAngleRadians (static_cast<float> (marker / 6.0));
        const auto x = static_cast<int> (cx + std::sin (a) * 34.0);
        const auto y = static_cast<int> (cy - std::cos (a) * 34.0);
        text (g, glyph, { x - 10, y - 7, 20, 14 }, 9.0f, ivory, true, true);
    };
    scaleNumber (L"3", 2);
    scaleNumber (L"5", 4);
    scaleNumber (L"1", 0);
    scaleNumber (L"7", 6);
    drawRadialKnob (g, cx, cy, 22, value, false, draggingKnob == index);
    wchar_t centerValue[16] {};
    knobValueText (index == 2 ? pidAttack : pidRelease, value, centerValue, 16);
    text (g, centerValue, { cx - 22, cy - 7, 44, 14 }, 8.5f, ivory, true, true);
    text (g, index == 2 ? L"ATTACK" : L"RELEASE",
          { area.x - 18, index == 2 ? 8 : 157, area.w + 36, index == 2 ? 13 : 10 },
          8.0f, ivory, true, true);
}

void Fet1176View::knob (Gdiplus::Graphics& g, int index) const
{
    const auto id = index == 0 ? pidInput : index == 1 ? pidOutput
                    : index == 2 ? pidAttack : pidRelease;
    const auto value = static_cast<float> (owner.getParamNormalized (id));
    const auto state = g.Save();
    if (index > 0)
        g.TranslateTransform (static_cast<Gdiplus::REAL> (secondaryKnobsOffsetX), 0.0f);
    if (index < 2)
        largeKnob (g, knobRects[static_cast<std::size_t> (index)], value, index);
    else
        smallKnob (g, knobRects[static_cast<std::size_t> (index)], value, index);
    g.Restore (state);
}

void Fet1176View::verticalKey (Gdiplus::Graphics& g, Rect area, bool active, bool off) const
{
    fillRect (g, area.x, area.y, area.w, area.h,
              active ? (off ? red : amber) : keyFace);
}

void Fet1176View::vuMeter (Gdiplus::Graphics& g, Rect area) const
{
    Gdiplus::Rect face (area.x, area.y, area.w, area.h);
    Gdiplus::SolidBrush meterFace (colour (amber));
    g.FillRectangle (&meterFace, face);

    const auto oldClip = g.Save();
    g.SetClip (face);
    const auto levelMode = meterMode == 1 || meterMode == 2;
    const auto cx = area.x + area.w / 2;
    // 轴心位于表窗之外；半径优先利用表窗宽度，中央数字仍保留顶部空间。
    const auto endAngle = std::fabs (vuScaleAngleRadians (0.0));
    const auto radius = static_cast<float> (
        (area.w * 0.5 - 10.0) / std::sin (endAngle) + 8.0);
    const auto cy = area.y + radius + 3.0f;
    const auto scaleCy = cy - 4.0f;
    const auto innerArcRadius = radius - 40.0f;
    const auto tickOuterRadius = innerArcRadius + 13.0f;
    const auto numberRadius = tickOuterRadius + 7.0f;
    const auto arcNumber = [&] (const wchar_t* glyph, double a, float size,
                                Gdiplus::ARGB colourValue)
    {
        const auto state = g.Save();
        const auto x = static_cast<Gdiplus::REAL> (cx + std::sin (a) * numberRadius);
        const auto y = static_cast<Gdiplus::REAL> (scaleCy - std::cos (a) * numberRadius);
        g.TranslateTransform (x, y, Gdiplus::MatrixOrderPrepend);
        g.RotateTransform (static_cast<Gdiplus::REAL> (a * 180.0 / pi),
                           Gdiplus::MatrixOrderPrepend);
        text (g, glyph, { -15, -7, 30, 14 }, size, colourValue, true, true);
        g.Restore (state);
    };
    Gdiplus::Pen innerArc (colour (0xFF6B5636), 2.4f);
    g.DrawArc (&innerArc,
               static_cast<Gdiplus::REAL> (cx - innerArcRadius),
               static_cast<Gdiplus::REAL> (scaleCy - innerArcRadius),
               static_cast<Gdiplus::REAL> (2 * innerArcRadius),
               static_cast<Gdiplus::REAL> (2 * innerArcRadius),
               -90.0f - static_cast<Gdiplus::REAL> (vuSweepDegrees * 0.5),
               static_cast<Gdiplus::REAL> (vuSweepDegrees));
    for (int i = 0; i <= 30; i += 3)
    {
        const auto a = vuScaleAngleRadians (i / 30.0);
        const auto hot = levelMode ? i >= 27 : i >= 24;
        Gdiplus::Pen tick (colour (hot ? red : 0xFF4B3920), 1.2f);
        g.DrawLine (&tick,
                    static_cast<Gdiplus::REAL> (cx + std::sin (a) * innerArcRadius),
                    static_cast<Gdiplus::REAL> (scaleCy - std::cos (a) * innerArcRadius),
                    static_cast<Gdiplus::REAL> (cx + std::sin (a) * tickOuterRadius),
                    static_cast<Gdiplus::REAL> (scaleCy - std::cos (a) * tickOuterRadius));
    }
    if (levelMode)
    {
        static const wchar_t* numbers[5] { L"-24", L"-18", L"-12", L"-6", L"0" };
        for (int i = 0; i < 5; ++i)
        {
            const auto a = vuScaleAngleRadians (i / 4.0);
            arcNumber (numbers[i], a, 7.6f, i == 4 ? red : 0xFF4B3920);
        }
    }
    else
    {
        static const wchar_t* numbers[10] {
            L"-20", L"-10", L"-7", L"-5", L"-3", L"-1", L"0", L"+1", L"+2", L"+3"
        };
        constexpr double positions[10] { 0.0, 0.18, 0.29, 0.40, 0.51, 0.62, 0.70, 0.82, 0.91, 1.0 };
        for (int i = 0; i < 10; ++i)
        {
            const auto a = vuScaleAngleRadians (positions[i]);
            arcNumber (numbers[i], a, 7.2f, i >= 7 ? red : 0xFF4B3920);
        }
    }
    if (levelMode)
        text (g, meterMode == 1 ? L"IN -24" : L"OUT -24",
              { area.x + 10, area.y + 4, 62, 10 }, 6.0f, red, true);
    text (g, L"VU", { cx - 26, area.y + 51, 52, 19 }, 12.0f, red, true, true);

    if (meterMode != 3)
    {
        // GR 按衰减数字向左；IN/OUT 按实际 dB 电平向右。
        const auto a = meterMode == 0
            ? grNeedleAngleRadians (grDisplay)
            : level24NeedleAngleRadians (meterMode == 1 ? inDisplay : outDisplay);
        Gdiplus::Pen needle (colour (0xFF272019), 1.0f);
        g.DrawLine (&needle, static_cast<Gdiplus::REAL> (cx), static_cast<Gdiplus::REAL> (cy),
                    static_cast<Gdiplus::REAL> (cx + std::sin (a) * (radius - 16)),
                    static_cast<Gdiplus::REAL> (cy - std::cos (a) * (radius - 16)));
    }
    g.Restore (oldClip);
}

void Fet1176View::paint (HDC dc)
{
    Gdiplus::Graphics g (dc);
    g.SetSmoothingMode (Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint (Gdiplus::TextRenderingHintClearTypeGridFit);

    Gdiplus::Rect background (0, 0, editorWidth, editorHeight);
    Gdiplus::SolidBrush backgroundBrush (colour (0xFF1B1D1E));
    g.FillRectangle (&backgroundBrush, background);
    g.TranslateTransform (static_cast<Gdiplus::REAL> (panelOffsetX), 0.0f);

    for (int i = 0; i < 4; ++i) knob (g, i);

    // RATIO、VU、型号和 METER 作为右侧组单独平移，组内布局保持不变。
    const auto rightSectionState = g.Save();
    g.TranslateTransform (static_cast<Gdiplus::REAL> (rightSectionOffsetX), 0.0f);

    text (g, L"RATIO", { 566, 20, 72, 14 }, 8.0f, ivory, true, true);
    // 显示顺序与 UAD 一致：20/12/8/4；ALL 独立位于第五键。
    static const int ratioDisplayIndex[5] { 3, 2, 1, 0, 4 };
    static const Steinberg::Vst::ParamID ratioIds[5] {
        pidRatio4, pidRatio8, pidRatio12, pidRatio20, pidRatioAll
    };
    for (int display = 0; display < 5; ++display)
    {
        const auto i = ratioDisplayIndex[display];
        const auto area = ratioRects[static_cast<std::size_t> (i)];
        verticalKey (g, area, owner.getParamNormalized (ratioIds[i]) >= 0.5, i == 4);
        static const wchar_t* ratioLabels[5] { L"4", L"8", L"12", L"20", L"ALL" };
        text (g, ratioLabels[i], { area.x - 30, area.y - 1, 36, area.h + 2 }, 8.0f,
              i == 4 ? white : ivory, true, true);
    }

    vuMeter (g, { 643, 41, 170, 85 });
    text (g, L"MINI 76LN  LIMITING AMPLIFIER", { 608, 148, 240, 15 },
          9.0f, ivory, true, true);

    text (g, L"METER", { 824, 20, 66, 14 }, 8.0f, ivory, true, true);
    static const wchar_t* meterLabels[4] { L"GR", L"IN", L"OUT", L"OFF" };
    const auto bypassed = ! owner.parameters().power;
    for (int i = 0; i < 4; ++i)
    {
        const auto area = meterRects[static_cast<std::size_t> (i)];
        const auto active = i == 3 ? bypassed : meterMode == i;
        verticalKey (g, area, active, i == 3);
        text (g, meterLabels[i], { area.x + 23, area.y - 1, 48, area.h + 2 }, 8.0f,
              i == 3 && bypassed ? white : ivory, true, false);
    }
    g.Restore (rightSectionState);

    const auto linked = owner.getParamNormalized (pidLink) >= 0.5;
    fillRect (g, linkRect.x, linkRect.y, linkRect.w, linkRect.h,
              linked ? 0xFF3B3325 : keyFace);
    text (g, L"LINK", { linkRect.x, linkRect.y, linkRect.w, linkRect.h },
          8.0f, linked ? amber : ivory, true, true);

}

bool Fet1176View::knobContains (int index, int x, int y) const
{
    const auto& area = knobRects[static_cast<std::size_t> (index)];
    const auto cx = area.x + area.w / 2;
    const auto cy = index < 2 ? area.y + 58 : (index == 2 ? 58 : 126);
    const auto radius = index < 2 ? 38 : 22;
    const auto localX = x - (index == 0 ? 0 : secondaryKnobsOffsetX);
    const auto dx = localX - cx;
    const auto dy = y - cy;
    return dx * dx + dy * dy <= radius * radius;
}

Fet1176View::Hit Fet1176View::hitTest (int x, int y, int& index) const
{
    // 绘制时整体平移，输入坐标先还原为面板设计坐标。
    const auto designX = x - panelOffsetX;
    // LINK 位于两个大旋钮矩形之间的重叠边缘，必须先于旋钮响应。
    if (linkRect.contains (designX, y)) return Hit::link;
    for (int i = 0; i < 4; ++i)
        if (knobContains (i, designX, y)) { index = i; return Hit::knob; }
    const auto rightSectionX = designX - rightSectionOffsetX;
    for (int i = 0; i < 5; ++i)
        if (ratioRects[static_cast<std::size_t> (i)].contains (rightSectionX, y)) { index = i; return Hit::ratio; }
    for (int i = 0; i < 4; ++i)
        if (meterRects[static_cast<std::size_t> (i)].contains (rightSectionX, y)) { index = i; return Hit::meter; }
    return Hit::none;
}

void Fet1176View::clickRatio (int index)
{
    static const Steinberg::Vst::ParamID ids[5] {
        pidRatio4, pidRatio8, pidRatio12, pidRatio20, pidRatioAll
    };
    owner.selectRatioFromEditor (ids[index]);
    InvalidateRect (window, nullptr, FALSE);
}

void Fet1176View::clickMeter (int index)
{
    if (index == 3)
    {
        const auto next = owner.getParamNormalized (pidPower) >= 0.5 ? 0.0 : 1.0;
        owner.beginParameterGesture (pidPower);
        owner.setParameterFromEditor (pidPower, next);
        owner.endParameterGesture (pidPower);
    }
    else
    {
        // 表头选择不改变旁通；旁通只由 OFF 键切换。
        meterMode = index;
    }
    InvalidateRect (window, nullptr, FALSE);
}

void Fet1176View::clickLink()
{
    const auto next = owner.getParamNormalized (pidLink) >= 0.5 ? 0.0 : 1.0;
    owner.beginParameterGesture (pidLink);
    owner.setParameterFromEditor (pidLink, next);
    owner.endParameterGesture (pidLink);
    InvalidateRect (window, nullptr, FALSE);
}

void Fet1176View::mouseDown (int x, int y, bool doubleClick)
{
    int index = -1;
    const auto hit = hitTest (x, y, index);
    if (hit == Hit::ratio) { clickRatio (index); return; }
    if (hit == Hit::meter) { clickMeter (index); return; }
    if (hit == Hit::link) { clickLink(); return; }
    if (hit == Hit::knob)
    {
        static const Steinberg::Vst::ParamID ids[4] { pidInput, pidOutput, pidAttack, pidRelease };
        const auto id = ids[index];
        if (doubleClick)
        {
            static constexpr double defaults[4] { 0.375, 0.625, 1.0 / 3.0, 0.5 };
            owner.beginLinkedGesture (id);
            owner.setLinkedPanelFromEditor (id, defaults[index]);
            owner.endLinkedGesture (id);
            InvalidateRect (window, nullptr, FALSE);
            return;
        }
        draggingKnob = index;
        dragParameter = id;
        dragLastY = y;
        dragValue = owner.getParamNormalized (id);
        owner.beginLinkedGesture (id);
        gestureActive = true;
        SetCapture (window);
        SetCursor (LoadCursorW (nullptr, IDC_SIZENS));
    }
}

void Fet1176View::mouseMove (int y, bool fine)
{
    if (draggingKnob < 0) return;
    const auto sensitivity = fine ? 0.0008 : 0.0045;
    dragValue = (std::min) (1.0, (std::max) (0.0,
        owner.getParamNormalized (dragParameter) + (dragLastY - y) * sensitivity));
    dragLastY = y;
    owner.setLinkedPanelFromEditor (dragParameter, dragValue);
    dragValue = owner.getParamNormalized (dragParameter);
    InvalidateRect (window, nullptr, FALSE);
}

void Fet1176View::mouseUp (bool captureAlreadyLost)
{
    if (gestureActive) owner.endLinkedGesture (dragParameter);
    draggingKnob = -1;
    dragParameter = 0;
    gestureActive = false;
    if (! captureAlreadyLost && window != nullptr && GetCapture() == window)
        ReleaseCapture();
}

void Fet1176View::wheelKnob (int index, int delta, bool fine)
{
    static const Steinberg::Vst::ParamID ids[4] { pidInput, pidOutput, pidAttack, pidRelease };
    const auto id = ids[index];
    const auto step = (fine ? 0.005 : 0.02) * (delta > 0 ? 1.0 : -1.0);
    const auto next = (std::min) (1.0, (std::max) (0.0,
        owner.getParamNormalized (id) + step));
    owner.beginLinkedGesture (id);
    owner.setLinkedPanelFromEditor (id, next);
    owner.endLinkedGesture (id);
    InvalidateRect (window, nullptr, FALSE);
}

void Fet1176View::tick()
{
    const auto targetGr = owner.gainReductionDb();
    const auto targetIn = owner.inputLevelDb();
    const auto targetOut = owner.outputLevelDb();
    grDisplay += (targetGr - grDisplay) * 0.35f;
    inDisplay += (targetIn - inDisplay) * (targetIn > inDisplay ? 0.65f : 0.16f);
    outDisplay += (targetOut - outDisplay) * (targetOut > outDisplay ? 0.65f : 0.16f);
    InvalidateRect (window, nullptr, FALSE);
}

LRESULT Fet1176View::message (UINT msg, WPARAM wParam, LPARAM lParam)
{
    switch (msg)
    {
        case WM_ERASEBKGND: return 1;
        case WM_SETCURSOR:
            if (LOWORD (lParam) == HTCLIENT && draggingKnob >= 0)
            { SetCursor (LoadCursorW (nullptr, IDC_SIZENS)); return 1; }
            return DefWindowProcW (window, msg, wParam, lParam);
        case WM_PAINT:
        {
            PAINTSTRUCT ps {};
            const auto dc = BeginPaint (window, &ps);
            HDC memory = CreateCompatibleDC (dc);
            HBITMAP bitmap = CreateCompatibleBitmap (dc, editorWidth, editorHeight);
            const auto old = SelectObject (memory, bitmap);
            paint (memory);
            BitBlt (dc, 0, 0, editorWidth, editorHeight, memory, 0, 0, SRCCOPY);
            SelectObject (memory, old);
            DeleteObject (bitmap);
            DeleteDC (memory);
            EndPaint (window, &ps);
            return 0;
        }
        case WM_PRINTCLIENT:
            if (wParam != 0) paint (reinterpret_cast<HDC> (wParam));
            return 0;
        case WM_TIMER: tick(); return 0;
        case WM_LBUTTONDOWN:
            mouseDown (GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam), false); return 0;
        case WM_LBUTTONDBLCLK:
            mouseDown (GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam), true); return 0;
        case WM_MOUSEMOVE:
            mouseMove (GET_Y_LPARAM (lParam), (wParam & MK_SHIFT) != 0); return 0;
        case WM_LBUTTONUP: mouseUp(); return 0;
        case WM_CAPTURECHANGED:
            if (gestureActive) mouseUp (true);
            return 0;
        case WM_CANCELMODE: mouseUp(); return 0;
        case WM_MOUSEWHEEL:
        {
            POINT point { GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam) };
            ScreenToClient (window, &point);
            int index = -1;
            if (hitTest (point.x, point.y, index) == Hit::knob)
                wheelKnob (index, GET_WHEEL_DELTA_WPARAM (wParam), (wParam & MK_SHIFT) != 0);
            return 0;
        }
        case WM_MOUSEACTIVATE: return MA_ACTIVATE;
        default: return DefWindowProcW (window, msg, wParam, lParam);
    }
}

LRESULT CALLBACK Fet1176View::windowProc (HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == WM_NCCREATE)
    {
        const auto* create = reinterpret_cast<CREATESTRUCTW*> (lParam);
        SetWindowLongPtrW (hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR> (create->lpCreateParams));
        return DefWindowProcW (hwnd, msg, wParam, lParam);
    }
    auto* view = reinterpret_cast<Fet1176View*> (GetWindowLongPtrW (hwnd, GWLP_USERDATA));
    if (view != nullptr) return view->message (msg, wParam, lParam);
    return DefWindowProcW (hwnd, msg, wParam, lParam);
}

} // namespace fet1176
} // namespace minimixer
