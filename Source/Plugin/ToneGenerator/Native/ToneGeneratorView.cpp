#include "ToneGeneratorView.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

#pragma comment(lib, "gdiplus.lib")

namespace minimixer
{
namespace tg
{

namespace
{
    // 与主程序的灰黑主题保持一致
    constexpr unsigned int colourBackground = 0xFF121212u;
    constexpr unsigned int colourSurface    = 0xFF1A1A1Au;
    constexpr unsigned int colourElevated   = 0xFF242424u;
    constexpr unsigned int colourBorder     = 0xFF3C3C3Cu;
    constexpr unsigned int colourAccent     = 0xFF8C8C8Cu;
    constexpr unsigned int colourText       = 0xFFE5E5E5u;
    constexpr unsigned int colourMuted      = 0xFF8F8F8Fu;

    constexpr int viewWidth = 700;
    constexpr int viewHeight = 300;

    const wchar_t* knobNames[5] = { L"频率", L"周期", L"相位", L"目标频率", L"电平" };
    const wchar_t* knobSuffixes[5] = { L"Hz", L"s", L"°", L"Hz", L"dB" };
    const double knobMinimum[5] = { 1.0, 0.01, 0.0, 1.0, -144.0 };
    const double knobMaximum[5] = { 22000.0, 60.0, 180.0, 22000.0, 24.0 };
    const double knobDefault[5] = { 440.0, 2.0, 0.0, 880.0, 0.0 };
    const wchar_t* waveformNames[5] = { L"正弦", L"锯齿", L"方波", L"白噪", L"粉噪" };

    void ensureGdiplus()
    {
        static ULONG_PTR token = 0;

        if (token == 0)
        {
            Gdiplus::GdiplusStartupInput input;
            Gdiplus::GdiplusStartup (&token, &input, nullptr);
        }
    }

    Gdiplus::Color toColour (unsigned int argb)
    {
        return Gdiplus::Color (static_cast<BYTE> ((argb >> 24) & 0xFF),
                               static_cast<BYTE> ((argb >> 16) & 0xFF),
                               static_cast<BYTE> ((argb >> 8) & 0xFF),
                               static_cast<BYTE> (argb & 0xFF));
    }

    /** 读取主程序设置中的控件拖动灵敏度，与 PrecisionDragSlider 保持一致。 */
    double readDragSensitivity()
    {
        wchar_t exePath[MAX_PATH] {};
        const auto length = GetModuleFileNameW (nullptr, exePath, MAX_PATH);

        if (length == 0)
            return 1.0;

        std::wstring path (exePath, length);
        const auto slash = path.find_last_of (L"\\/");

        if (slash == std::wstring::npos)
            return 1.0;

        path = path.substr (0, slash + 1) + L"Data\\MiniMixer.settings";

        FILE* file = nullptr;

        if (_wfopen_s (&file, path.c_str(), L"rb") != 0 || file == nullptr)
            return 1.0;

        std::string text;
        char chunk[512] = {};

        while (const auto read = std::fread (chunk, 1, sizeof (chunk), file))
            text.append (chunk, read);

        std::fclose (file);

        auto readInt = [&text] (const char* key, int fallback)
        {
            const std::string token = std::string (key) + "=";
            auto position = text.find (token);

            if (position == std::string::npos)
                return fallback;

            position += token.size();
            return std::atoi (text.c_str() + position);
        };

        const auto version = readInt ("controlAdjustmentPrecisionVersion", 1);
        const auto precision = readInt ("controlAdjustmentPrecision", version >= 2 ? 2 : 1);
        constexpr double sensitivities[5] { 4.0, 2.0, 1.0, 0.5, 0.25 };
        const auto index = precision < 0 ? 0 : (precision > 4 ? 4 : precision);

        return sensitivities[index];
    }
}

//==============================================================================
ToneGeneratorView::ToneGeneratorView (ToneGeneratorPlugin& plugin)
    : owner (plugin)
{
    ensureGdiplus();
    dragSensitivity = readDragSensitivity();

    Steinberg::ViewRect size (0, 0, viewWidth, viewHeight);
    setRect (size);
}

ToneGeneratorView::~ToneGeneratorView()
{
    destroyWindow();
}

//==============================================================================
Steinberg::tresult PLUGIN_API ToneGeneratorView::isPlatformTypeSupported (Steinberg::FIDString type)
{
    if (type != nullptr && std::strcmp (type, Steinberg::kPlatformTypeHWND) == 0)
        return Steinberg::kResultTrue;

    return Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API ToneGeneratorView::attached (void* parent, Steinberg::FIDString type)
{
    if (parent == nullptr || window != nullptr)
        return Steinberg::kResultFalse;

    if (isPlatformTypeSupported (type) != Steinberg::kResultTrue)
        return Steinberg::kResultFalse;

    systemWindow = parent;
    createWindow (static_cast<HWND> (parent));
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API ToneGeneratorView::removed()
{
    destroyWindow();
    systemWindow = nullptr;
    return Steinberg::kResultTrue;
}

//==============================================================================
void ToneGeneratorView::createWindow (HWND parent)
{
    static bool classRegistered = false;
    constexpr auto* className = L"MiniMixerToneGeneratorView";

    if (! classRegistered)
    {
        WNDCLASSEXW windowClass {};
        windowClass.cbSize = sizeof (windowClass);
        windowClass.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        windowClass.lpfnWndProc = &ToneGeneratorView::windowProc;
        windowClass.hInstance = GetModuleHandleW (nullptr);
        windowClass.hCursor = LoadCursorW (nullptr, IDC_ARROW);
        windowClass.hbrBackground = nullptr;
        windowClass.lpszClassName = className;

        if (RegisterClassExW (&windowClass) == 0)
            return;

        classRegistered = true;
    }

    window = CreateWindowExW (0, className, L"Tone Generator",
                              WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                              0, 0, viewWidth, viewHeight,
                              parent, nullptr, GetModuleHandleW (nullptr), this);
}

void ToneGeneratorView::destroyWindow()
{
    if (window != nullptr)
    {
        DestroyWindow (window);
        window = nullptr;
    }

    dragging = false;
    dragKnob = -1;
}

//==============================================================================
LRESULT CALLBACK ToneGeneratorView::windowProc (HWND hwnd, UINT message,
                                                WPARAM wParam, LPARAM lParam)
{
    if (message == WM_NCCREATE)
    {
        auto* createStruct = reinterpret_cast<CREATESTRUCTW*> (lParam);
        SetWindowLongPtrW (hwnd, GWLP_USERDATA,
                           reinterpret_cast<LONG_PTR> (createStruct->lpCreateParams));
        return TRUE;
    }

    if (auto* view = reinterpret_cast<ToneGeneratorView*> (
            GetWindowLongPtrW (hwnd, GWLP_USERDATA)))
        return view->handleMessage (message, wParam, lParam);

    return DefWindowProcW (hwnd, message, wParam, lParam);
}

LRESULT ToneGeneratorView::handleMessage (UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
        {
            PAINTSTRUCT paintStruct {};
            const auto dc = BeginPaint (window, &paintStruct);

            // 双缓冲：拖动控件时会高频整窗失效，直接在屏幕 DC 上做 GDI+ 抗锯齿
            // 整帧绘制会让清屏与各图元的中间帧可见，表现为调参时面板闪烁。
            // 先渲染到内存位图再一次 BitBlt 上屏（与 Preamp610A/FET1176 同方案）。
            RECT client {};
            GetClientRect (window, &client);
            const int bufferWidth = client.right - client.left;
            const int bufferHeight = client.bottom - client.top;

            if (bufferWidth > 0 && bufferHeight > 0)
            {
                HDC memoryDc = CreateCompatibleDC (dc);
                HBITMAP memoryBitmap = CreateCompatibleBitmap (dc, bufferWidth, bufferHeight);
                const auto previousBitmap = SelectObject (memoryDc, memoryBitmap);

                paint (memoryDc);

                BitBlt (dc, 0, 0, bufferWidth, bufferHeight, memoryDc, 0, 0, SRCCOPY);

                SelectObject (memoryDc, previousBitmap);
                DeleteObject (memoryBitmap);
                DeleteDC (memoryDc);
            }

            EndPaint (window, &paintStruct);
            return 0;
        }

        case WM_SIZE:
            InvalidateRect (window, nullptr, FALSE);
            return 0;

        case WM_LBUTTONDOWN:
            SetFocus (window);
            handleMouseDown (GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam), false);
            return 0;

        case WM_LBUTTONDBLCLK:
            handleMouseDown (GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam), true);
            return 0;

        case WM_MOUSEMOVE:
            handleMouseMove (GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam),
                             (wParam & MK_SHIFT) != 0);
            return 0;

        case WM_LBUTTONUP:
            handleMouseUp();
            return 0;

        case WM_RBUTTONUP:
            handleRightClick (GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam));
            return 0;

        case WM_MOUSEWHEEL:
        {
            POINT point { GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam) };
            ScreenToClient (window, &point);
            const auto hit = hitTest (point.x, point.y);

            if (hit.type == HitType::knob)
            {
                const auto range = knobMaximum[hit.index] - knobMinimum[hit.index];
                const auto delta = (GET_WHEEL_DELTA_WPARAM (wParam) > 0 ? 1.0 : -1.0) * range / 100.0;
                applyKnobValue (hit.index, getKnobValue (hit.index) + delta);
                InvalidateRect (window, nullptr, FALSE);
            }

            return 0;
        }

        case WM_SETCURSOR:
        {
            POINT point {};
            GetCursorPos (&point);
            ScreenToClient (window, &point);
            const auto hit = hitTest (point.x, point.y);
            SetCursor (LoadCursorW (nullptr, hit.type == HitType::knob ? IDC_SIZENS : IDC_ARROW));
            return TRUE;
        }

        case WM_DESTROY:
            window = nullptr;
            return 0;

        default:
            break;
    }

    return DefWindowProcW (window, message, wParam, lParam);
}

//==============================================================================
void ToneGeneratorView::layout()
{
    RECT client {};
    GetClientRect (window, &client);

    Rect content { 0, 0, client.right, client.bottom };
    content = content.inset (12);

    titleRect = content.top (32);
    content = content.withoutTop (34);

    constexpr int gap = 8;
    constexpr int waveformWidth = 240;
    constexpr int modulationWidth = 300;

    sectionRects[0] = content.left (waveformWidth);
    content = content.withoutLeft (waveformWidth + gap);
    sectionRects[1] = content.left (modulationWidth);
    content = content.withoutLeft (modulationWidth + gap);
    sectionRects[2] = content;

    // 波形
    auto area = sectionRects[0].inset (10).withoutTop (24);
    antialiasRect = area.top (26);
    area = area.withoutTop (30);

    {
        auto row = area.top (30);

        for (int i = 0; i < 5; ++i)
        {
            const auto width = row.w / (5 - i);
            waveformRects[static_cast<size_t> (i)] = { row.x + 2, row.y, width - 4, row.h };
            row = row.withoutLeft (width);
        }
    }

    area = area.withoutTop (38);
    knobRects[0] = area.centreWithWidth (120);

    // 调制
    auto modulation = sectionRects[1].inset (10).withoutTop (24);
    {
        const auto row = modulation.top (30);
        wobbleRect = { row.x + 2, row.y, row.w / 2 - 4, row.h };
        logSweepRect = { row.x + row.w / 2 + 2, row.y, row.w - row.w / 2 - 4, row.h };
    }

    modulation = modulation.withoutTop (38);

    {
        const auto width = modulation.w / 3;
        knobRects[1] = modulation.left (width);
        knobRects[2] = modulation.withoutLeft (width).left (width);
        knobRects[3] = modulation.withoutLeft (width * 2);
    }

    // 全局
    auto global = sectionRects[2].inset (10).withoutTop (24);
    powerRect = global.top (30);
    global = global.withoutTop (38);
    knobRects[4] = global.centreWithWidth (120);
}

ToneGeneratorView::Hit ToneGeneratorView::hitTest (int x, int y) const
{
    for (int i = 0; i < 5; ++i)
        if (knobRects[static_cast<size_t> (i)].contains (x, y))
            return { HitType::knob, i };

    for (int i = 0; i < 5; ++i)
        if (waveformRects[static_cast<size_t> (i)].contains (x, y))
            return { HitType::waveform, i };

    if (antialiasRect.contains (x, y))
        return { HitType::antialias, 0 };

    if (wobbleRect.contains (x, y))
        return { HitType::wobble, 0 };

    if (logSweepRect.contains (x, y))
        return { HitType::logSweep, 0 };

    if (powerRect.contains (x, y))
        return { HitType::power, 0 };

    return {};
}

//==============================================================================
void ToneGeneratorView::paint (HDC dc)
{
    layout();

    Gdiplus::Graphics graphics (dc);
    graphics.SetSmoothingMode (Gdiplus::SmoothingModeAntiAlias);
    graphics.SetTextRenderingHint (Gdiplus::TextRenderingHintClearTypeGridFit);

    RECT client {};
    GetClientRect (window, &client);

    Gdiplus::SolidBrush background (toColour (colourBackground));
    graphics.FillRectangle (&background, 0, 0, client.right, client.bottom);

    Gdiplus::SolidBrush surface (toColour (colourSurface));

    for (const auto& section : sectionRects)
    {
        Gdiplus::GraphicsPath path;
        const auto x = static_cast<Gdiplus::REAL> (section.x);
        const auto y = static_cast<Gdiplus::REAL> (section.y);
        const auto w = static_cast<Gdiplus::REAL> (section.w);
        const auto h = static_cast<Gdiplus::REAL> (section.h);
        const auto radius = 6.0f;

        path.AddArc (x, y, radius * 2, radius * 2, 180.0f, 90.0f);
        path.AddArc (x + w - radius * 2, y, radius * 2, radius * 2, 270.0f, 90.0f);
        path.AddArc (x + w - radius * 2, y + h - radius * 2, radius * 2, radius * 2, 0.0f, 90.0f);
        path.AddArc (x, y + h - radius * 2, radius * 2, radius * 2, 90.0f, 90.0f);
        path.CloseFigure();
        graphics.FillPath (&surface, &path);
    }

    const auto parameters = owner.getParameters();

    drawText (graphics, L"Tone Generator", titleRect, 20.0f, colourText, true, false);

    const wchar_t* sectionTitles[3] = { L"波形", L"调制", L"全局" };

    for (int i = 0; i < 3; ++i)
    {
        Rect title { sectionRects[static_cast<size_t> (i)].x + 10,
                     sectionRects[static_cast<size_t> (i)].y + 10,
                     sectionRects[static_cast<size_t> (i)].w - 20, 24 };
        drawText (graphics, sectionTitles[i], title, 14.0f, colourMuted, true, false);
    }

    const bool waveNeedsAntialias = parameters.waveform == 1 || parameters.waveform == 2;
    drawCheckBox (graphics, antialiasRect, L"抗混叠", parameters.antialias, waveNeedsAntialias);

    for (int i = 0; i < 5; ++i)
        drawButton (graphics, waveformRects[static_cast<size_t> (i)], waveformNames[i],
                    parameters.waveform == i, true);

    wchar_t valueText[64] {};

    auto formatValue = [&valueText] (double value, const wchar_t* suffix)
    {
        std::swprintf (valueText, 64, L"%.1f %s", value, suffix);
        return valueText;
    };

    drawKnob (graphics, knobRects[0], knobNames[0], formatValue (parameters.frequency, knobSuffixes[0]),
              parameters.frequency, knobMinimum[0], knobMaximum[0], true);

    drawButton (graphics, wobbleRect, L"Wobble", parameters.wobble, true);
    drawButton (graphics, logSweepRect, L"Log Sweep", parameters.logSweep, parameters.wobble);

    drawKnob (graphics, knobRects[1], knobNames[1], formatValue (parameters.lengthSeconds, knobSuffixes[1]),
              parameters.lengthSeconds, knobMinimum[1], knobMaximum[1], parameters.wobble);
    drawKnob (graphics, knobRects[2], knobNames[2], formatValue (parameters.phaseShiftDegrees, knobSuffixes[2]),
              parameters.phaseShiftDegrees, knobMinimum[2], knobMaximum[2], parameters.wobble);
    drawKnob (graphics, knobRects[3], knobNames[3], formatValue (parameters.targetFrequency, knobSuffixes[3]),
              parameters.targetFrequency, knobMinimum[3], knobMaximum[3], parameters.wobble);

    drawButton (graphics, powerRect, parameters.enabled ? L"开启" : L"关闭", parameters.enabled, true);
    drawKnob (graphics, knobRects[4], knobNames[4], formatValue (parameters.levelDb, knobSuffixes[4]),
              parameters.levelDb, knobMinimum[4], knobMaximum[4], true);
}

//==============================================================================
void ToneGeneratorView::drawText (Gdiplus::Graphics& graphics, const wchar_t* text, Rect area,
                                 float pixelSize, unsigned int colour, bool bold, bool centred) const
{
    if (area.w <= 0 || area.h <= 0)
        return;

    Gdiplus::Font font (L"Microsoft YaHei", pixelSize,
                        bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                        Gdiplus::UnitPixel);

    Gdiplus::StringFormat format;
    format.SetAlignment (centred ? Gdiplus::StringAlignmentCenter : Gdiplus::StringAlignmentNear);
    format.SetLineAlignment (Gdiplus::StringAlignmentCenter);
    format.SetTrimming (Gdiplus::StringTrimmingEllipsisCharacter);
    format.SetFormatFlags (Gdiplus::StringFormatFlagsNoWrap);

    Gdiplus::SolidBrush brush (toColour (colour));
    Gdiplus::RectF rect (static_cast<Gdiplus::REAL> (area.x), static_cast<Gdiplus::REAL> (area.y),
                         static_cast<Gdiplus::REAL> (area.w), static_cast<Gdiplus::REAL> (area.h));

    graphics.DrawString (text, -1, &font, rect, &format, &brush);
}

void ToneGeneratorView::drawKnob (Gdiplus::Graphics& graphics, Rect area, const wchar_t* name,
                                  const wchar_t* valueText, double value, double minimum,
                                  double maximum, bool enabled) const
{
    constexpr int labelHeight = 26;
    area = area.inset (2);

    Rect labels { area.x, area.y + area.h - labelHeight, area.w, labelHeight };
    Rect dial { area.x, area.y, area.w, area.h - labelHeight };

    auto size = dial.w < dial.h ? dial.w : dial.h;

    if (size < 24)
        size = 24;

    const auto centreX = static_cast<Gdiplus::REAL> (dial.x + dial.w / 2);
    const auto centreY = static_cast<Gdiplus::REAL> (dial.y + dial.h / 2);
    const auto radius = static_cast<Gdiplus::REAL> (size) * 0.5f - 5.0f;

    if (radius <= 2.0f)
        return;

    const auto alpha = enabled ? 255 : 110;
    Gdiplus::RectF arcRect (centreX - radius, centreY - radius, radius * 2.0f, radius * 2.0f);

    Gdiplus::Pen backgroundPen (Gdiplus::Color (alpha, 0x3C, 0x3C, 0x3C), 5.0f);
    backgroundPen.SetStartCap (Gdiplus::LineCapRound);
    backgroundPen.SetEndCap (Gdiplus::LineCapRound);
    graphics.DrawArc (&backgroundPen, arcRect, 135.0f, 270.0f);

    auto proportion = (value - minimum) / (maximum - minimum);

    if (proportion < 0.0)
        proportion = 0.0;
    else if (proportion > 1.0)
        proportion = 1.0;

    Gdiplus::Pen valuePen (Gdiplus::Color (alpha, 0x8C, 0x8C, 0x8C), 5.0f);
    valuePen.SetStartCap (Gdiplus::LineCapRound);
    valuePen.SetEndCap (Gdiplus::LineCapRound);

    if (proportion > 0.0001)
        graphics.DrawArc (&valuePen, arcRect, 135.0f, static_cast<Gdiplus::REAL> (270.0 * proportion));

    const auto angleRadians = (135.0 + 270.0 * proportion) * 3.14159265358979323846 / 180.0;
    const auto innerRadius = radius - 10.0f;

    Gdiplus::Pen pointerPen (Gdiplus::Color (alpha, 0xE5, 0xE5, 0xE5), 2.0f);
    graphics.DrawLine (&pointerPen,
                       centreX, centreY,
                       centreX + static_cast<Gdiplus::REAL> (std::cos (angleRadians) * innerRadius),
                       centreY + static_cast<Gdiplus::REAL> (std::sin (angleRadians) * innerRadius));

    drawText (graphics, name, labels.top (labelHeight / 2), 14.0f,
              enabled ? colourMuted : (colourMuted & 0x00FFFFFFu) | 0x66000000u, false, true);
    drawText (graphics, valueText, labels.withoutTop (labelHeight / 2), 14.0f,
              enabled ? colourText : (colourText & 0x00FFFFFFu) | 0x66000000u, false, true);
}

void ToneGeneratorView::drawButton (Gdiplus::Graphics& graphics, Rect area, const wchar_t* text,
                                    bool active, bool enabled) const
{
    if (area.w <= 0 || area.h <= 0)
        return;

    const auto alpha = enabled ? 255 : 110;
    Gdiplus::SolidBrush fill (toColour (active ? colourAccent : colourElevated));
    Gdiplus::Pen border (Gdiplus::Color (alpha, 0x3C, 0x3C, 0x3C), 1.0f);

    Gdiplus::GraphicsPath path;
    const auto radius = 4.0f;
    const auto x = static_cast<Gdiplus::REAL> (area.x);
    const auto y = static_cast<Gdiplus::REAL> (area.y);
    const auto w = static_cast<Gdiplus::REAL> (area.w);
    const auto h = static_cast<Gdiplus::REAL> (area.h);

    path.AddArc (x, y, radius * 2, radius * 2, 180.0f, 90.0f);
    path.AddArc (x + w - radius * 2, y, radius * 2, radius * 2, 270.0f, 90.0f);
    path.AddArc (x + w - radius * 2, y + h - radius * 2, radius * 2, radius * 2, 0.0f, 90.0f);
    path.AddArc (x, y + h - radius * 2, radius * 2, radius * 2, 90.0f, 90.0f);
    path.CloseFigure();

    graphics.FillPath (&fill, &path);
    graphics.DrawPath (&border, &path);

    const auto textColour = active ? colourBackground : colourText;
    drawText (graphics, text, area, 14.0f,
              enabled ? textColour : (textColour & 0x00FFFFFFu) | 0x66000000u, false, true);
}

void ToneGeneratorView::drawCheckBox (Gdiplus::Graphics& graphics, Rect area, const wchar_t* text,
                                      bool active, bool enabled) const
{
    const auto alpha = enabled ? 255 : 110;
    Rect box { area.x + 2, area.y + (area.h - 16) / 2, 16, 16 };

    Gdiplus::SolidBrush fill (toColour (active ? colourAccent : colourElevated));
    Gdiplus::Pen border (Gdiplus::Color (alpha, 0x3C, 0x3C, 0x3C), 1.0f);
    graphics.FillRectangle (&fill, box.x, box.y, box.w, box.h);
    graphics.DrawRectangle (&border, box.x, box.y, box.w, box.h);

    if (active)
    {
        Gdiplus::Pen tick (Gdiplus::Color (alpha, 0x12, 0x12, 0x12), 2.0f);
        graphics.DrawLine (&tick, box.x + 4, box.y + 8, box.x + 7, box.y + 11);
        graphics.DrawLine (&tick, box.x + 7, box.y + 11, box.x + 12, box.y + 5);
    }

    Rect label { box.x + box.w + 6, area.y, area.w - box.w - 8, area.h };
    drawText (graphics, text, label, 14.0f,
              enabled ? colourText : (colourText & 0x00FFFFFFu) | 0x66000000u, false, false);
}

//==============================================================================
void ToneGeneratorView::handleMouseDown (int x, int y, bool doubleClick)
{
    const auto hit = hitTest (x, y);

    switch (hit.type)
    {
        case HitType::knob:
            if (doubleClick)
            {
                resetKnob (hit.index);
                InvalidateRect (window, nullptr, FALSE);
                return;
            }

            dragging = true;
            dragKnob = hit.index;
            dragStartY = y;
            dragStartValue = getKnobValue (hit.index);
            SetCapture (window);
            break;

        case HitType::waveform:
            owner.setWaveform (hit.index);
            InvalidateRect (window, nullptr, FALSE);
            break;

        case HitType::antialias:
        {
            const auto parameters = owner.getParameters();
            owner.setAntialias (! parameters.antialias);
            InvalidateRect (window, nullptr, FALSE);
            break;
        }

        case HitType::wobble:
        {
            const auto parameters = owner.getParameters();
            owner.setWobble (! parameters.wobble);
            InvalidateRect (window, nullptr, FALSE);
            break;
        }

        case HitType::logSweep:
        {
            const auto parameters = owner.getParameters();

            if (parameters.wobble)
                owner.setLogSweep (! parameters.logSweep);

            InvalidateRect (window, nullptr, FALSE);
            break;
        }

        case HitType::power:
        {
            const auto parameters = owner.getParameters();
            owner.setEnabled (! parameters.enabled);
            InvalidateRect (window, nullptr, FALSE);
            break;
        }

        case HitType::none:
        default:
            break;
    }
}

void ToneGeneratorView::handleMouseMove (int x, int y, bool shiftDown)
{
    (void) x;

    if (! dragging || dragKnob < 0)
        return;

    const auto range = knobMaximum[dragKnob] - knobMinimum[dragKnob];
    const auto sensitivity = dragSensitivity * (shiftDown ? 0.1 : 1.0);
    const auto delta = static_cast<double> (dragStartY - y) / 200.0 * range * sensitivity;

    applyKnobValue (dragKnob, dragStartValue + delta);
    InvalidateRect (window, nullptr, FALSE);
}

void ToneGeneratorView::handleMouseUp()
{
    if (dragging)
    {
        dragging = false;
        dragKnob = -1;
        ReleaseCapture();
    }
}

void ToneGeneratorView::handleRightClick (int x, int y)
{
    const auto hit = hitTest (x, y);

    if (hit.type != HitType::knob)
        return;

    const auto knob = hit.index;
    HMENU menu = CreatePopupMenu();
    AppendMenuW (menu, MF_STRING, 1, L"重置为默认值");
    AppendMenuW (menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW (menu, MF_STRING, 2, L"复制数值");
    AppendMenuW (menu, MF_STRING, 3, L"粘贴数值");

    POINT point { x, y };
    ClientToScreen (window, &point);

    const auto command = TrackPopupMenu (menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                         point.x, point.y, 0, window, nullptr);
    DestroyMenu (menu);

    if (command == 1)
    {
        resetKnob (knob);
        InvalidateRect (window, nullptr, FALSE);
    }
    else if (command == 2)
    {
        wchar_t buffer[96] {};
        std::swprintf (buffer, 96, L"MiniMixerParam:%s:%.6f", knobNames[knob], getKnobValue (knob));

        if (OpenClipboard (window))
        {
            EmptyClipboard();
            const auto bytes = (std::wcslen (buffer) + 1) * sizeof (wchar_t);
            HGLOBAL memory = GlobalAlloc (GMEM_MOVEABLE, bytes);

            if (memory != nullptr)
            {
                if (auto* destination = static_cast<wchar_t*> (GlobalLock (memory)))
                {
                    std::memcpy (destination, buffer, bytes);
                    GlobalUnlock (memory);
                    SetClipboardData (CF_UNICODETEXT, memory);
                }
            }

            CloseClipboard();
        }
    }
    else if (command == 3)
    {
        if (OpenClipboard (window))
        {
            if (HANDLE data = GetClipboardData (CF_UNICODETEXT))
            {
                if (auto* source = static_cast<const wchar_t*> (GlobalLock (data)))
                {
                    const std::wstring text (source);
                    GlobalUnlock (data);

                    const std::wstring prefix = std::wstring (L"MiniMixerParam:") + knobNames[knob] + L":";

                    if (text.rfind (prefix, 0) == 0)
                    {
                        const auto value = std::wcstod (text.c_str() + prefix.size(), nullptr);

                        if (value >= knobMinimum[knob] && value <= knobMaximum[knob])
                            applyKnobValue (knob, value);
                    }
                }
            }

            CloseClipboard();
        }

        InvalidateRect (window, nullptr, FALSE);
    }
}

//==============================================================================
double ToneGeneratorView::getKnobValue (int knob) const
{
    const auto parameters = owner.getParameters();

    switch (knob)
    {
        case 0: return parameters.frequency;
        case 1: return parameters.lengthSeconds;
        case 2: return parameters.phaseShiftDegrees;
        case 3: return parameters.targetFrequency;
        case 4: return parameters.levelDb;
        default: return 0.0;
    }
}

void ToneGeneratorView::applyKnobValue (int knob, double value)
{
    if (value < knobMinimum[knob])
        value = knobMinimum[knob];
    else if (value > knobMaximum[knob])
        value = knobMaximum[knob];

    switch (knob)
    {
        case 0: owner.setFrequency (static_cast<float> (value)); break;
        case 1: owner.setLengthSeconds (static_cast<float> (value)); break;
        case 2: owner.setPhaseShiftDegrees (static_cast<float> (value)); break;
        case 3: owner.setTargetFrequency (static_cast<float> (value)); break;
        case 4: owner.setLevelDb (static_cast<float> (value)); break;
        default: break;
    }
}

void ToneGeneratorView::resetKnob (int knob)
{
    applyKnobValue (knob, knobDefault[knob]);
}

} // namespace tg
} // namespace minimixer
