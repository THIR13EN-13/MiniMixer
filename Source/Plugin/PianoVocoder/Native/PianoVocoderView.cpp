#include "PianoVocoderView.h"

#include <windowsx.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#pragma comment(lib, "gdiplus.lib")

namespace minimixer
{
namespace pv
{

namespace
{
    // 与主程序的灰黑 + 暖橙主题保持一致
    constexpr unsigned int colourBackground = 0xFF121212u;
    constexpr unsigned int colourSurface    = 0xFF1A1A1Au;
    constexpr unsigned int colourBorder     = 0xFF3C3C3Cu;
    constexpr unsigned int colourAccent     = 0xFFFF9D2Eu;
    constexpr unsigned int colourText       = 0xFFE5E5E5u;
    constexpr unsigned int colourMuted      = 0xFF8F8F8Fu;
    constexpr unsigned int colourWhiteKey   = 0xFFD9D9D9u;
    constexpr unsigned int colourBlackKey   = 0xFF141414u;
    constexpr unsigned int colourKeyBorder  = 0xFF3A3A3Au;
    constexpr unsigned int colourKeyLabel   = 0xFF5A5A5Au;

    constexpr int viewWidth  = 880;
    constexpr int viewHeight = 472;

    const wchar_t* knobNames[PianoVocoderPlugin::kParamCount] =
    {
        L"输出电平", L"切片宽度", L"跟随速度"
    };

    // 双击/右键复位使用的默认 Plain 值（与 DSP 端默认值一致）
    const double knobDefaultPlain[PianoVocoderPlugin::kParamCount] =
    {
        0.0, 1.0, 10.0
    };

    // 亮键显示增益：RMS 音量本身较小，仅用于可视化缩放，不影响声音
    constexpr float kMeterVisualGain = 8.0f;
    constexpr float kMeterDecay      = 0.80f; // 30fps 下的显示衰减系数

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

    bool isWhiteKey (int midiNote) noexcept
    {
        const int pc = midiNote % 12;
        return pc == 0 || pc == 2 || pc == 4 || pc == 5 || pc == 7 || pc == 9 || pc == 11;
    }
}

//==============================================================================
PianoVocoderView::PianoVocoderView (PianoVocoderPlugin& plugin)
    : owner (plugin)
{
    ensureGdiplus();

    Steinberg::ViewRect size (0, 0, viewWidth, viewHeight);
    setRect (size);
}

PianoVocoderView::~PianoVocoderView()
{
    destroyWindow();
}

//==============================================================================
Steinberg::tresult PLUGIN_API PianoVocoderView::isPlatformTypeSupported (Steinberg::FIDString type)
{
    if (type != nullptr && std::strcmp (type, Steinberg::kPlatformTypeHWND) == 0)
        return Steinberg::kResultTrue;

    return Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API PianoVocoderView::attached (void* parent, Steinberg::FIDString type)
{
    if (parent == nullptr || window != nullptr)
        return Steinberg::kResultFalse;

    if (isPlatformTypeSupported (type) != Steinberg::kResultTrue)
        return Steinberg::kResultFalse;

    systemWindow = parent;
    createWindow (static_cast<HWND> (parent));
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API PianoVocoderView::removed()
{
    destroyWindow();
    systemWindow = nullptr;
    return Steinberg::kResultTrue;
}

//==============================================================================
void PianoVocoderView::createWindow (HWND parent)
{
    static bool classRegistered = false;
    constexpr auto* className = L"MiniMixerPianoVocoderView";

    if (! classRegistered)
    {
        WNDCLASSEXW windowClass {};
        windowClass.cbSize = sizeof (windowClass);
        windowClass.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        windowClass.lpfnWndProc = &PianoVocoderView::windowProc;
        windowClass.hInstance = GetModuleHandleW (nullptr);
        windowClass.hCursor = LoadCursorW (nullptr, IDC_ARROW);
        windowClass.hbrBackground = nullptr;
        windowClass.lpszClassName = className;

        if (RegisterClassExW (&windowClass) == 0)
            return;

        classRegistered = true;
    }

    window = CreateWindowExW (0, className, L"PianoVocoder",
                              WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                              0, 0, viewWidth, viewHeight,
                              parent, nullptr, GetModuleHandleW (nullptr), this);

    if (window != nullptr)
        timerId = SetTimer (window, 1, 33, nullptr); // ~30fps 亮键刷新
}

void PianoVocoderView::destroyWindow()
{
    if (window != nullptr)
    {
        if (timerId != 0)
        {
            KillTimer (window, timerId);
            timerId = 0;
        }

        DestroyWindow (window);
        window = nullptr;
    }

    dragging = false;
    dragKnob = -1;
}

//==============================================================================
LRESULT CALLBACK PianoVocoderView::windowProc (HWND hwnd, UINT message,
                                               WPARAM wParam, LPARAM lParam)
{
    if (message == WM_NCCREATE)
    {
        auto* createStruct = reinterpret_cast<CREATESTRUCTW*> (lParam);
        SetWindowLongPtrW (hwnd, GWLP_USERDATA,
                           reinterpret_cast<LONG_PTR> (createStruct->lpCreateParams));
        return TRUE;
    }

    if (auto* view = reinterpret_cast<PianoVocoderView*> (
            GetWindowLongPtrW (hwnd, GWLP_USERDATA)))
        return view->handleMessage (message, wParam, lParam);

    return DefWindowProcW (hwnd, message, wParam, lParam);
}

LRESULT PianoVocoderView::handleMessage (UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
        {
            PAINTSTRUCT paintStruct {};
            const auto dc = BeginPaint (window, &paintStruct);

            // 双缓冲：整帧先绘制到内存位图，再一次性 BitBlt 上屏。
            // 否则 30fps 定时器整窗失效时，GDI+ 清屏与逐键绘制的中间帧会
            // 直接显示在屏幕 DC 上，表现为面板持续闪烁（与 FET1176 视图同方案）。
            HDC memoryDc = CreateCompatibleDC (dc);
            HBITMAP memoryBitmap = CreateCompatibleBitmap (dc, viewWidth, viewHeight);
            const auto previousBitmap = SelectObject (memoryDc, memoryBitmap);

            paint (memoryDc);

            BitBlt (dc, 0, 0, viewWidth, viewHeight, memoryDc, 0, 0, SRCCOPY);

            SelectObject (memoryDc, previousBitmap);
            DeleteObject (memoryBitmap);
            DeleteDC (memoryDc);

            EndPaint (window, &paintStruct);
            return 0;
        }

        case WM_TIMER:
            handleTimer();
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
            handleWheel (point.x, point.y, GET_WHEEL_DELTA_WPARAM (wParam),
                          (wParam & MK_SHIFT) != 0);
            return 0;
        }

        case WM_SETCURSOR:
        {
            POINT point {};
            GetCursorPos (&point);
            ScreenToClient (window, &point);
            const auto knob = hitTestKnob (point.x, point.y);
            SetCursor (LoadCursorW (nullptr, knob >= 0 ? IDC_SIZENS : IDC_ARROW));
            return TRUE;
        }

        case WM_DESTROY:
            if (timerId != 0)
            {
                KillTimer (window, timerId);
                timerId = 0;
            }
            window = nullptr;
            return 0;

        default:
            break;
    }

    return DefWindowProcW (window, message, wParam, lParam);
}

//==============================================================================
void PianoVocoderView::layout()
{
    constexpr int margin = 16;

    const Rect knobPanel { margin, 72, viewWidth - margin * 2, 146 };
    const Rect keyPanel  { margin, 230, viewWidth - margin * 2, viewHeight - 230 - margin };

    const int columnWidth = knobPanel.w / PianoVocoderPlugin::kParamCount;

    for (int i = 0; i < PianoVocoderPlugin::kParamCount; ++i)
    {
        knobRects[i] = { knobPanel.x + i * columnWidth + 6,
                         knobPanel.y + 32,
                         columnWidth - 12,
                         knobPanel.h - 40 };
    }

    keyboardRect = { keyPanel.x + 14, keyPanel.y + 38, keyPanel.w - 28, keyPanel.h - 52 };
}

int PianoVocoderView::hitTestKnob (int x, int y) const
{
    for (int i = 0; i < PianoVocoderPlugin::kParamCount; ++i)
        if (knobRects[i].contains (x, y))
            return i;

    return -1;
}

//==============================================================================
void PianoVocoderView::handleTimer()
{
    bool changed = false;

    for (int k = 0; k < 128; ++k)
    {
        const float target = owner.getKeyMeter (k) * kMeterVisualGain;
        const float clampedTarget = target > 1.0f ? 1.0f : target;
        float shown = displayMeter[k];

        if (clampedTarget > shown)
            shown = clampedTarget; // 起音立即跟随
        else
            shown *= kMeterDecay;  // 释放平滑衰减

        if (shown < 0.004f)
            shown = 0.0f;

        if (shown != displayMeter[k])
        {
            displayMeter[k] = shown;
            changed = true;
        }
    }

    // 电平只改变键盘区域：仅失效键盘矩形，避免旋钮/标题/面板以 30fps 无谓重绘。
    // 配合 WM_PAINT 的双缓冲，拖动参数后也不会出现整窗闪烁。
    if (changed)
    {
        layout(); // 首次定时器可能早于首帧绘制，先保证 keyboardRect 有效

        const RECT keyboardInvalid
        {
            keyboardRect.x,
            keyboardRect.y,
            keyboardRect.x + keyboardRect.w,
            keyboardRect.y + keyboardRect.h
        };

        InvalidateRect (window, &keyboardInvalid, FALSE);
    }
}

//==============================================================================
void PianoVocoderView::paint (HDC dc)
{
    layout();

    Gdiplus::Graphics graphics (dc);
    graphics.SetSmoothingMode (Gdiplus::SmoothingModeAntiAlias);
    graphics.SetTextRenderingHint (Gdiplus::TextRenderingHintClearTypeGridFit);

    Gdiplus::SolidBrush background (toColour (colourBackground));
    graphics.FillRectangle (&background, 0, 0, viewWidth, viewHeight);

    const Rect knobPanel { 16, 72, viewWidth - 32, 146 };
    const Rect keyPanel  { 16, 230, viewWidth - 32, viewHeight - 246 };

    paintPanel (graphics, knobPanel);
    paintPanel (graphics, keyPanel);

    drawText (graphics, L"PianoVocoder", Rect { 20, 12, 360, 32 }, 22.0f, colourText, true, false);
    drawText (graphics, L"128 个频率切片的音量 → 128 个无泛音正弦琴键",
              Rect { 20, 44, 480, 20 }, 12.0f, colourMuted, false, false);
    drawText (graphics, L"上下拖动调节 · 双击/右键复位 · 滚轮微调",
              Rect { 500, 20, 364, 20 }, 11.0f, colourMuted, false, false);

    drawText (graphics, L"参数", Rect { knobPanel.x + 14, knobPanel.y + 8, 200, 22 },
              13.0f, colourMuted, true, false);
    drawText (graphics, L"128 键 · 实时音量",
              Rect { keyPanel.x + 14, keyPanel.y + 8, 300, 22 },
              13.0f, colourMuted, true, false);

    for (int i = 0; i < PianoVocoderPlugin::kParamCount; ++i)
        paintKnob (graphics, knobRects[i], i);

    paintKeyboard (graphics, keyboardRect);
}

void PianoVocoderView::paintPanel (Gdiplus::Graphics& graphics, Rect area) const
{
    Gdiplus::GraphicsPath path;
    const auto x = static_cast<Gdiplus::REAL> (area.x);
    const auto y = static_cast<Gdiplus::REAL> (area.y);
    const auto w = static_cast<Gdiplus::REAL> (area.w);
    const auto h = static_cast<Gdiplus::REAL> (area.h);
    constexpr auto radius = 6.0f;

    path.AddArc (x, y, radius * 2, radius * 2, 180.0f, 90.0f);
    path.AddArc (x + w - radius * 2, y, radius * 2, radius * 2, 270.0f, 90.0f);
    path.AddArc (x + w - radius * 2, y + h - radius * 2, radius * 2, radius * 2, 0.0f, 90.0f);
    path.AddArc (x, y + h - radius * 2, radius * 2, radius * 2, 90.0f, 90.0f);
    path.CloseFigure();

    Gdiplus::SolidBrush surface (toColour (colourSurface));
    graphics.FillPath (&surface, &path);

    Gdiplus::Pen border (toColour (colourBorder), 1.0f);
    graphics.DrawPath (&border, &path);
}

void PianoVocoderView::paintKnob (Gdiplus::Graphics& graphics, Rect area, int knobIndex)
{
    constexpr int labelHeight = 44; // 名称 + 数值两行
    area = { area.x + 2, area.y, area.w - 4, area.h };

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

    const auto paramId = static_cast<Steinberg::Vst::ParamID> (knobIndex);
    const double norm = owner.getParamNormalized (paramId);

    Gdiplus::RectF arcRect (centreX - radius, centreY - radius, radius * 2.0f, radius * 2.0f);

    Gdiplus::Pen backgroundPen (Gdiplus::Color (255, 0x3C, 0x3C, 0x3C), 5.0f);
    backgroundPen.SetStartCap (Gdiplus::LineCapRound);
    backgroundPen.SetEndCap (Gdiplus::LineCapRound);
    graphics.DrawArc (&backgroundPen, arcRect, 135.0f, 270.0f);

    const auto proportion = static_cast<Gdiplus::REAL> (norm < 0.0 ? 0.0 : (norm > 1.0 ? 1.0 : norm));

    Gdiplus::Pen valuePen (toColour (colourAccent), 5.0f);
    valuePen.SetStartCap (Gdiplus::LineCapRound);
    valuePen.SetEndCap (Gdiplus::LineCapRound);

    if (proportion > 0.0001f)
        graphics.DrawArc (&valuePen, arcRect, 135.0f, 270.0f * proportion);

    const auto angleRadians = (135.0 + 270.0 * proportion) * 3.14159265358979323846 / 180.0;
    const auto innerRadius = radius - 10.0f;

    Gdiplus::Pen pointerPen (Gdiplus::Color (255, 0xE5, 0xE5, 0xE5), 2.0f);
    graphics.DrawLine (&pointerPen,
                       centreX, centreY,
                       centreX + static_cast<Gdiplus::REAL> (std::cos (angleRadians) * innerRadius),
                       centreY + static_cast<Gdiplus::REAL> (std::sin (angleRadians) * innerRadius));

    drawText (graphics, knobNames[knobIndex],
              Rect { labels.x, labels.y, labels.w, 22 }, 13.0f, colourMuted, false, true);

    wchar_t valueText[64] {};
    const double plain = owner.normalizedParamToPlain (paramId, norm);

    if (knobIndex == PianoVocoderPlugin::kParamLevel)
        std::swprintf (valueText, 64, L"%.1f dB", plain);
    else if (knobIndex == PianoVocoderPlugin::kParamWidth)
        std::swprintf (valueText, 64, L"%.2f 半音", plain);
    else
        std::swprintf (valueText, 64, L"%.0f ms", plain);

    drawText (graphics, valueText,
              Rect { labels.x, labels.y + 22, labels.w, 22 }, 14.0f, colourText, true, true);
}

void PianoVocoderView::paintKeyboard (Gdiplus::Graphics& graphics, Rect area)
{
    if (area.w <= 0 || area.h <= 0)
        return;

    const auto x0 = static_cast<Gdiplus::REAL> (area.x);
    const auto y0 = static_cast<Gdiplus::REAL> (area.y);
    const auto keyH = static_cast<Gdiplus::REAL> (area.h);
    const auto blackH = keyH * 0.64f;

    constexpr int whiteCount = 75; // MIDI 0..127 中白键总数
    const auto whiteW = static_cast<Gdiplus::REAL> (area.w) / static_cast<Gdiplus::REAL> (whiteCount);

    int whiteIndexBefore[128] {};
    int whites = 0;

    for (int m = 0; m < 128; ++m)
    {
        whiteIndexBefore[m] = whites;
        if (isWhiteKey (m))
            ++whites;
    }

    Gdiplus::SolidBrush whiteBrush (toColour (colourWhiteKey));
    Gdiplus::SolidBrush blackBrush (toColour (colourBlackKey));
    Gdiplus::Pen keyPen (toColour (colourKeyBorder), 1.0f);
    Gdiplus::SolidBrush meterWhite (Gdiplus::Color (170, 0xFF, 0x9D, 0x2E));
    Gdiplus::SolidBrush meterBlack (Gdiplus::Color (225, 0xFF, 0x9D, 0x2E));
    Gdiplus::SolidBrush labelBrush (toColour (colourKeyLabel));
    Gdiplus::Font labelFont (L"Microsoft YaHei", 7.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::StringFormat labelFormat;
    labelFormat.SetAlignment (Gdiplus::StringAlignmentCenter);
    labelFormat.SetLineAlignment (Gdiplus::StringAlignmentCenter);
    labelFormat.SetFormatFlags (Gdiplus::StringFormatFlagsNoWrap);

    // 第一遍：白键 + 白键亮键填充 + C 音名
    for (int m = 0; m < 128; ++m)
    {
        if (! isWhiteKey (m))
            continue;

        const auto kx = x0 + static_cast<Gdiplus::REAL> (whiteIndexBefore[m]) * whiteW;
        const Gdiplus::RectF keyRect (kx, y0, whiteW + 0.6f, keyH);
        graphics.FillRectangle (&whiteBrush, keyRect);

        const float meter = displayMeter[m];
        if (meter > 0.0f)
        {
            const auto fillH = keyH * meter;
            graphics.FillRectangle (&meterWhite,
                                    Gdiplus::RectF (kx, y0 + keyH - fillH, whiteW + 0.6f, fillH));
        }

        graphics.DrawRectangle (&keyPen, keyRect);

        if (m % 12 == 0)
        {
            wchar_t label[8] {};
            std::swprintf (label, 8, L"C%d", m / 12 - 1);
            graphics.DrawString (label, -1, &labelFont,
                                  Gdiplus::RectF (kx, y0 + keyH - 15.0f, whiteW, 12.0f),
                                  &labelFormat, &labelBrush);
        }
    }

    // 第二遍：黑键（覆盖在白键接缝上）+ 黑键亮键填充
    const auto blackW = whiteW * 0.62f;

    for (int m = 0; m < 128; ++m)
    {
        if (isWhiteKey (m))
            continue;

        // 黑键位于前一个白键与后一个白键的分界处
        const auto boundaryX = x0 + static_cast<Gdiplus::REAL> (whiteIndexBefore[m]) * whiteW;
        const auto kx = boundaryX - blackW * 0.5f;
        const Gdiplus::RectF keyRect (kx, y0, blackW, blackH);
        graphics.FillRectangle (&blackBrush, keyRect);

        const float meter = displayMeter[m];
        if (meter > 0.0f)
        {
            const auto fillH = blackH * meter;
            graphics.FillRectangle (&meterBlack,
                                    Gdiplus::RectF (kx, y0 + blackH - fillH, blackW, fillH));
        }

        graphics.DrawRectangle (&keyPen, keyRect);
    }
}

void PianoVocoderView::drawText (Gdiplus::Graphics& graphics, const wchar_t* text, Rect area,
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

//==============================================================================
void PianoVocoderView::handleMouseDown (int x, int y, bool doubleClick)
{
    const int knob = hitTestKnob (x, y);
    if (knob < 0)
        return;

    if (doubleClick)
    {
        // 双击前系统已产生一次普通按下并开始手势，先平衡掉它
        if (dragging && dragKnob >= 0)
        {
            owner.endParamGesture (static_cast<Steinberg::Vst::ParamID> (dragKnob));
            dragging = false;
            dragKnob = -1;
            ReleaseCapture();
        }

        resetKnob (knob);
        InvalidateRect (window, nullptr, FALSE);
        return;
    }

    dragging = true;
    dragKnob = knob;
    dragStartY = y;
    dragStartNorm = owner.getParamNormalized (static_cast<Steinberg::Vst::ParamID> (knob));
    SetCapture (window);
    owner.beginParamGesture (static_cast<Steinberg::Vst::ParamID> (knob));
}

void PianoVocoderView::handleMouseMove (int x, int y, bool shiftDown)
{
    (void) x;

    if (! dragging || dragKnob < 0)
        return;

    const double sensitivity = shiftDown ? 0.1 : 1.0;
    const double delta = static_cast<double> (dragStartY - y) / 200.0 * sensitivity;
    double next = dragStartNorm + delta;

    if (next < 0.0)
        next = 0.0;
    else if (next > 1.0)
        next = 1.0;

    owner.setParamFromUI (static_cast<Steinberg::Vst::ParamID> (dragKnob), next);
    InvalidateRect (window, nullptr, FALSE);
}

void PianoVocoderView::handleMouseUp()
{
    if (dragging)
    {
        owner.endParamGesture (static_cast<Steinberg::Vst::ParamID> (dragKnob));
        dragging = false;
        dragKnob = -1;
        ReleaseCapture();
    }
}

void PianoVocoderView::handleRightClick (int x, int y)
{
    const int knob = hitTestKnob (x, y);
    if (knob < 0)
        return;

    HMENU menu = CreatePopupMenu();
    AppendMenuW (menu, MF_STRING, 1, L"重置为默认值");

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
}

void PianoVocoderView::handleWheel (int x, int y, int wheelDelta, bool shiftDown)
{
    const int knob = hitTestKnob (x, y);
    if (knob < 0)
        return;

    const int steps = wheelDelta / WHEEL_DELTA;
    const double stepNorm = (shiftDown ? 0.005 : 0.03) * (steps != 0 ? steps : (wheelDelta > 0 ? 1 : -1));
    nudgeKnob (knob, stepNorm);
    InvalidateRect (window, nullptr, FALSE);
}

void PianoVocoderView::nudgeKnob (int knobIndex, double deltaNorm)
{
    const auto id = static_cast<Steinberg::Vst::ParamID> (knobIndex);
    double next = owner.getParamNormalized (id) + deltaNorm;

    if (next < 0.0)
        next = 0.0;
    else if (next > 1.0)
        next = 1.0;

    owner.beginParamGesture (id);
    owner.setParamFromUI (id, next);
    owner.endParamGesture (id);
}

void PianoVocoderView::resetKnob (int knobIndex)
{
    const auto id = static_cast<Steinberg::Vst::ParamID> (knobIndex);
    const double normalized = owner.plainParamToNormalized (id, knobDefaultPlain[knobIndex]);

    owner.beginParamGesture (id);
    owner.setParamFromUI (id, normalized);
    owner.endParamGesture (id);
}

} // namespace pv
} // namespace minimixer
