#include "VoiceDenoiseView.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#pragma comment(lib, "gdiplus.lib")

namespace minimixer
{
namespace vd
{
namespace
{
    constexpr int viewWidth = 640;
    constexpr int viewHeight = 360;

    constexpr unsigned int colourBackground = 0xFF101315;
    constexpr unsigned int colourSurface = 0xFF171B1F;
    constexpr unsigned int colourElevated = 0xFF20262B;
    constexpr unsigned int colourBorder = 0xFF30383E;
    constexpr unsigned int colourText = 0xFFE9F0F2;
    constexpr unsigned int colourMuted = 0xFF819099;
    constexpr unsigned int colourAccent = 0xFF42D6B0;
    constexpr unsigned int colourAccentDark = 0xFF123B32;
    constexpr unsigned int colourWarning = 0xFFE3B341;
    constexpr unsigned int colourBypass = 0xFFE06655;

    Gdiplus::Color toColour (unsigned int argb)
    {
        return Gdiplus::Color (static_cast<BYTE> ((argb >> 24) & 0xFF),
                               static_cast<BYTE> ((argb >> 16) & 0xFF),
                               static_cast<BYTE> ((argb >> 8) & 0xFF),
                               static_cast<BYTE> (argb & 0xFF));
    }

    Gdiplus::Color argb (int alpha, int red, int green, int blue)
    {
        return Gdiplus::Color (static_cast<BYTE> (alpha),
                               static_cast<BYTE> (red),
                               static_cast<BYTE> (green),
                               static_cast<BYTE> (blue));
    }

    float clampValue (float value, float low, float high)
    {
        return value < low ? low : (value > high ? high : value);
    }

    const wchar_t* getLearningMessageText (int value)
    {
        switch (static_cast<LearningMessage> (value))
        {
            case LearningMessage::noiseLearning:
                return L"NO SPEECH: LEARNING NOISE ONLY";
            case LearningMessage::voiceLearning:
                return L"SPEAK: PAUSES / LOW SNR ARE IGNORED";
            case LearningMessage::voiceWaiting:
                return L"WAITING: NON-CLIP SPEECH, SNR >= 6 dB";
            case LearningMessage::noiseLearnedVoiceReset:
                return L"NOISE SAVED: RELEARN VOICE FOR THIS MODE";
            case LearningMessage::voiceLearned:
                return L"VOICE SAVED: PERSONAL CALIBRATION ACTIVE";
            case LearningMessage::learnNoiseFirst:
                return L"LEARN NOISE FIRST";
            case LearningMessage::insufficientNoise:
                return L"NOISE NOT SAVED: MORE FRAMES REQUIRED";
            case LearningMessage::insufficientVoice:
                return L"VOICE NOT SAVED: MORE ACCEPTED SPEECH NEEDED";
            case LearningMessage::modeChanged:
                return L"LEARNING CANCELLED: BAND MODE CHANGED";
            case LearningMessage::bypassed:
                return L"EXIT BYPASS TO LEARN";
            case LearningMessage::cancelled:
                return L"LEARNING CANCELLED: NOTHING COMMITTED";
            case LearningMessage::resetDone:
                return L"CURRENT BAND MODE LEARNING RESET";
            case LearningMessage::starting:
                return L"STARTING: MOUSE CLICKS ARE NOT CAPTURED";
            case LearningMessage::none:
            default:
                return L"LEARN NOISE WITHOUT SPEECH, THEN LEARN VOICE";
        }
    }

    void ensureGdiplus()
    {
        static ULONG_PTR token = 0;

        if (token == 0)
        {
            Gdiplus::GdiplusStartupInput input;
            Gdiplus::GdiplusStartup (&token, &input, nullptr);
        }
    }

    void makeRoundRect (Gdiplus::GraphicsPath& path, const Gdiplus::RectF& rect, float radius)
    {
        path.Reset();
        path.AddArc (rect.X, rect.Y, radius * 2, radius * 2, 180.0f, 90.0f);
        path.AddArc (rect.X + rect.Width - radius * 2, rect.Y, radius * 2, radius * 2, 270.0f, 90.0f);
        path.AddArc (rect.X + rect.Width - radius * 2, rect.Y + rect.Height - radius * 2,
                     radius * 2, radius * 2, 0.0f, 90.0f);
        path.AddArc (rect.X, rect.Y + rect.Height - radius * 2, radius * 2, radius * 2, 90.0f, 90.0f);
        path.CloseFigure();
    }

    void fillRoundRect (Gdiplus::Graphics& graphics, const VoiceDenoiseView::Rect& area,
                        unsigned int fill, unsigned int border, float radius = 8.0f)
    {
        Gdiplus::RectF rect (static_cast<Gdiplus::REAL> (area.x), static_cast<Gdiplus::REAL> (area.y),
                             static_cast<Gdiplus::REAL> (area.w), static_cast<Gdiplus::REAL> (area.h));
        Gdiplus::GraphicsPath path;
        makeRoundRect (path, rect, radius);
        Gdiplus::SolidBrush brush (toColour (fill));
        Gdiplus::Pen pen (toColour (border), 1.0f);
        graphics.FillPath (&brush, &path);
        graphics.DrawPath (&pen, &path);
    }
}

VoiceDenoiseView::VoiceDenoiseView (VoiceDenoisePlugin& plugin)
    : owner (plugin)
{
    ensureGdiplus();
    displayedReduction.fill (0.0f);
    Steinberg::ViewRect size (0, 0, viewWidth, viewHeight);
    setRect (size);
}

VoiceDenoiseView::~VoiceDenoiseView()
{
    destroyWindow();
}

Steinberg::tresult PLUGIN_API VoiceDenoiseView::isPlatformTypeSupported (Steinberg::FIDString type)
{
    return type != nullptr && std::strcmp (type, Steinberg::kPlatformTypeHWND) == 0
           ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API VoiceDenoiseView::attached (void* parent, Steinberg::FIDString type)
{
    if (parent == nullptr || window != nullptr || isPlatformTypeSupported (type) != Steinberg::kResultTrue)
        return Steinberg::kResultFalse;

    systemWindow = parent;
    createWindow (static_cast<HWND> (parent));
    return window != nullptr ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API VoiceDenoiseView::removed()
{
    destroyWindow();
    systemWindow = nullptr;
    return Steinberg::kResultTrue;
}

void VoiceDenoiseView::createWindow (HWND parent)
{
    static bool classRegistered = false;
    constexpr auto* className = L"MiniMixerVoiceDenoiseView";

    if (! classRegistered)
    {
        WNDCLASSEXW windowClass {};
        windowClass.cbSize = sizeof (windowClass);
        windowClass.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        windowClass.lpfnWndProc = &VoiceDenoiseView::windowProc;
        windowClass.hInstance = GetModuleHandleW (nullptr);
        windowClass.hCursor = LoadCursorW (nullptr, IDC_ARROW);
        windowClass.lpszClassName = className;

        if (RegisterClassExW (&windowClass) == 0)
            return;

        classRegistered = true;
    }

    window = CreateWindowExW (0, className, L"Voice Denoise",
                              WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                              0, 0, viewWidth, viewHeight,
                              parent, nullptr, GetModuleHandleW (nullptr), this);

    if (window != nullptr)
        SetTimer (window, 1, 33, nullptr);
}

void VoiceDenoiseView::destroyWindow()
{
    if (dragging)
        handleMouseUp();

    if (window != nullptr)
    {
        KillTimer (window, 1);
        DestroyWindow (window);
        window = nullptr;
    }

    dragKnob = -1;
    delete backBuffer;
    backBuffer = nullptr;
}

LRESULT CALLBACK VoiceDenoiseView::windowProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_NCCREATE)
    {
        auto* createStruct = reinterpret_cast<CREATESTRUCTW*> (lParam);
        SetWindowLongPtrW (hwnd, GWLP_USERDATA,
                           reinterpret_cast<LONG_PTR> (createStruct->lpCreateParams));
        return TRUE;
    }

    if (auto* view = reinterpret_cast<VoiceDenoiseView*> (GetWindowLongPtrW (hwnd, GWLP_USERDATA)))
        return view->handleMessage (message, wParam, lParam);

    return DefWindowProcW (hwnd, message, wParam, lParam);
}

LRESULT VoiceDenoiseView::handleMessage (UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
        {
            PAINTSTRUCT paintStruct {};
            const auto dc = BeginPaint (window, &paintStruct);
            paint (dc);
            EndPaint (window, &paintStruct);
            return 0;
        }

        case WM_TIMER:
            handleTick();
            return 0;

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
            handleMouseMove (GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam), (wParam & MK_SHIFT) != 0);
            return 0;

        case WM_LBUTTONUP:
            handleMouseUp();
            return 0;

        case WM_CAPTURECHANGED:
            if (dragging && reinterpret_cast<HWND> (lParam) != window)
                handleMouseUp();
            return 0;

        case WM_MOUSEWHEEL:
        {
            POINT point { GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam) };
            ScreenToClient (window, &point);
            const auto hit = hitTest (point.x, point.y);

            if (hit.type == HitType::knob)
            {
                const auto range = getKnobMaximum (hit.index) - getKnobMinimum (hit.index);
                const auto delta = (GET_WHEEL_DELTA_WPARAM (wParam) > 0 ? 1.0 : -1.0) * range / 100.0;
                owner.beginParameterEdit (getKnobParameterId (hit.index));
                applyKnobValue (hit.index, getKnobValue (hit.index) + delta);
                owner.endParameterEdit (getKnobParameterId (hit.index));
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
            const auto cursor = hit.type == HitType::knob ? IDC_SIZENS
                                : (hit.type == HitType::none ? IDC_ARROW : IDC_HAND);
            SetCursor (LoadCursorW (nullptr, cursor));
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

void VoiceDenoiseView::layout()
{
    // 640 × 360 — 迷你版 (零碰撞)
    constexpr int viewW = 640;
    constexpr int m = 12; // margin

    // ─── 顶部 (极简) ──────────────────────────────────
    headerRect  = { m, 6, 260, 20 };
    statusRect  = { m, 26, 280, 12 };
    // 顶部 row: [header ...] [LOW PERF] [BYPASS]
    lowPerfRect = { viewW - m - 100 - 140 - 8, 7, 140, 22 };
    bypassRect  = { viewW - m - 100,           7, 100, 22 };

    // ─── graph (y=44-214, h=170) ──────────────────────
    graphRect   = { m, 44, viewW - m * 2, 170 };

    // ─── 控件区 section y=224-352 (h=128) ──────────────
    constexpr int sectionTop = 224;

    // 左半 4 knob (w=70, h=78, gap=4)
    constexpr int knobW = 70;
    constexpr int knobH = 78;
    constexpr int knobGap = 4;
    const int knobTop = sectionTop + 2; // y=226
    // 4 knobs 总宽 = 4*70 + 3*4 = 292
    knobRects[0] = { m,                       knobTop, knobW, knobH };
    knobRects[1] = { m + knobW + knobGap,      knobTop, knobW, knobH };
    knobRects[2] = { m + (knobW + knobGap) * 2, knobTop, knobW, knobH };
    knobRects[3] = { m + (knobW + knobGap) * 3, knobTop, knobW, knobH };
    // knob bottom = 304

    // VOICE ACTIVITY 横跨 knob 宽
    voiceRect = { m, knobTop + knobH + 4, 292, 18 };
    // y=308-326, bottom=326

    // ─── 右半 2×2 + 状态 ────────────────────────────
    constexpr int rightX = 320;  // knob area 12+292=304 + gap 16
    const int rightW = viewW - m - rightX; // = 308
    constexpr int cellW = 148;
    constexpr int btnH = 24;
    constexpr int gap = 8;

    adaptiveRect   = { rightX,                sectionTop, cellW, btnH };
    noiseLearnRect = { rightX + cellW + gap,  sectionTop, cellW, btnH };

    const int row2Y = sectionTop + btnH + gap; // y=256
    voiceLearnRect = { rightX,               row2Y,      cellW, btnH };
    resetLearnRect = { rightX + cellW + gap,  row2Y,      cellW, btnH };

    const int row3Y = row2Y + btnH + gap;      // y=288
    learningStatusRect = { rightX, row3Y, rightW, 18 };
    learningMessageRect = { rightX, row3Y + 18 + 4, rightW, 12 }; // y=310-322

    // 左 voice bottom=326, 右 learningMsg bottom=322 → gap 4 ✓
    // 所有 bottom ≤ 326 ≤ 360 ✓
}

VoiceDenoiseView::Hit VoiceDenoiseView::hitTest (int x, int y) const
{
    // knob 只检测圆盘区域 (dial), 不包含底部文字标签
    constexpr int textAreaH = 28; // 和 drawKnob 一致
    for (int index = 0; index < totalKnobs; ++index)
    {
        const auto& k = knobRects[static_cast<std::size_t> (index)];
        Rect dial { k.x, k.y + 2, k.w, k.h - textAreaH - 2 };
        if (dial.contains (x, y))
            return { HitType::knob, index };
    }

    if (adaptiveRect.contains (x, y))
        return { HitType::adaptive, 0 };

    if (noiseLearnRect.contains (x, y))
        return { HitType::noiseLearn, 0 };

    if (voiceLearnRect.contains (x, y))
        return { HitType::voiceLearn, 0 };

    if (resetLearnRect.contains (x, y))
        return { HitType::resetLearn, 0 };

    if (bypassRect.contains (x, y))
        return { HitType::bypass, 0 };

    if (lowPerfRect.contains (x, y))
        return { HitType::lowPerformance, 0 };

    return {};
}

void VoiceDenoiseView::paint (HDC dc)
{
    layout();

    RECT client {};
    GetClientRect (window, &client);
    const int width = client.right > 0 ? client.right : 1;
    const int height = client.bottom > 0 ? client.bottom : 1;

    if (backBuffer == nullptr || static_cast<int> (backBuffer->GetWidth()) != width
        || static_cast<int> (backBuffer->GetHeight()) != height)
    {
        delete backBuffer;
        backBuffer = new Gdiplus::Bitmap (width, height, PixelFormat32bppPARGB);
    }

    Gdiplus::Graphics graphics (backBuffer);
    graphics.SetSmoothingMode (Gdiplus::SmoothingModeAntiAlias);
    graphics.SetTextRenderingHint (Gdiplus::TextRenderingHintClearTypeGridFit);

    Gdiplus::SolidBrush background (toColour (colourBackground));
    graphics.FillRectangle (&background, 0, 0, width, height);

    const auto parameters = owner.getParameters();
    wchar_t statusText[96] {};
    std::swprintf (statusText, 96, L"CAUSAL NEURAL  /  %u BANDS  /  ZERO LATENCY",
                   static_cast<unsigned int> (owner.getBandCount()));
    drawText (graphics, L"VOICE DENOISE", headerRect, 24.0f, colourText, true, false);
    drawText (graphics, statusText, statusRect, 12.0f, colourMuted, false, false);

    Gdiplus::SolidBrush statusBrush (toColour (owner.isModelAvailable() ? colourAccent : colourWarning));
    graphics.FillEllipse (&statusBrush, 678.0f, 66.0f, 8.0f, 8.0f);
    drawText (graphics, owner.isModelAvailable() ? L"AI ACTIVE" : L"AI UNAVAILABLE",
              { 692, 58, 150, 26 }, 12.0f, colourText, true, false);

    drawToggle (graphics, bypassRect, parameters.bypass ? L"BYPASSED" : L"BYPASS", parameters.bypass);
    drawToggle (graphics, lowPerfRect, parameters.lowPerformance ? L"LOW PERF  ON" : L"LOW PERF  OFF",
                parameters.lowPerformance);
    drawGraph (graphics, graphRect);

    const wchar_t* knobNames[totalKnobs] { L"Low Cut", L"Amount", L"Max Reduction", L"Speech Protect" };
    wchar_t valueText[totalKnobs][64] {};

    for (int index = 0; index < totalKnobs; ++index)
    {
        const auto value = getKnobValue (index);
        const auto minimum = getKnobMinimum (index);
        const auto maximum = getKnobMaximum (index);

        if (index == 0)
            std::swprintf (valueText[index], 64, L"%.0f Hz", value);
        else if (index == 2)
            std::swprintf (valueText[index], 64, L"%.1f dB", value);
        else
            std::swprintf (valueText[index], 64, L"%.0f", value);

        drawKnob (graphics, knobRects[static_cast<std::size_t> (index)], knobNames[index], valueText[index],
                  value, minimum, maximum);
    }

    drawToggle (graphics, adaptiveRect, parameters.adaptive ? L"ADAPTIVE  ON" : L"ADAPTIVE  OFF",
                parameters.adaptive);

    // 固定双引擎模式标签（32+64 频带融合）— 已移除按钮，直接显示说明

    const auto learningKind = static_cast<LearningKind> (owner.getLearningKind());
    const auto learningMessage = static_cast<LearningMessage> (owner.getLearningMessage());
    const int acceptedFrames = owner.getLearningAcceptedFrames();
    const int pendingFrames = owner.getLearningPendingFrames();
    const int targetFrames = owner.getLearningTargetFrames();
    const double pendingSeconds = static_cast<double> (pendingFrames)
                                  / static_cast<double> (learningPreRollFrames);
    wchar_t noiseLearnText[64] {};
    wchar_t voiceLearnText[64] {};

    if (learningKind == LearningKind::noise && pendingFrames > 0)
        std::swprintf (noiseLearnText, 64, L"NOISE WAIT %.1fs", pendingSeconds);
    else if (learningKind == LearningKind::noise)
        std::swprintf (noiseLearnText, 64, L"NOISE %d/%d", acceptedFrames, targetFrames);
    else
        std::swprintf (noiseLearnText, 64, L"%ls", owner.isNoiseLearned() ? L"NOISE LEARNED" : L"NOISE LEARN");

    if (learningKind == LearningKind::voice && pendingFrames > 0)
        std::swprintf (voiceLearnText, 64, L"VOICE WAIT %.1fs", pendingSeconds);
    else if (learningKind == LearningKind::voice)
        std::swprintf (voiceLearnText, 64, L"VOICE %d/%d", acceptedFrames, targetFrames);
    else
        std::swprintf (voiceLearnText, 64, L"%ls", owner.isVoiceLearned() ? L"VOICE LEARNED" : L"VOICE LEARN");

    drawToggle (graphics, noiseLearnRect, noiseLearnText,
                owner.isNoiseLearned() || learningKind == LearningKind::noise);
    drawToggle (graphics, voiceLearnRect, voiceLearnText,
                owner.isVoiceLearned() || learningKind == LearningKind::voice);

    fillRoundRect (graphics, resetLearnRect, colourElevated, colourBorder, 6.0f);
    wchar_t resetText[32] {};
    std::swprintf (resetText, 32, L"RESET");
    drawText (graphics, resetText, resetLearnRect, 10.0f, colourMuted, true, true);

    const wchar_t* voiceStatus = owner.isVoiceLearned() ? L"LEARNED" : L"--";
    wchar_t learningStatusText[64] {};

    if (owner.isNoiseLearned() && owner.isVoiceLearned())
        std::swprintf (learningStatusText, 64, L"N: %d%%  V: %d%%",
                       static_cast<int> (owner.getNoiseSimilarity() * 100.0f + 0.5f),
                       static_cast<int> (owner.getVoiceSimilarity() * 100.0f + 0.5f));
    else if (owner.isNoiseLearned())
        std::swprintf (learningStatusText, 64, L"N: %d%%  V: %ls",
                       static_cast<int> (owner.getNoiseSimilarity() * 100.0f + 0.5f), voiceStatus);
    else
        std::swprintf (learningStatusText, 64, L"N: %ls  V: %ls",
                       owner.isNoiseProfileReady() ? L"ADAPTIVE" : L"--", voiceStatus);
    drawText (graphics, learningStatusText, learningStatusRect, 10.0f, colourMuted, false, true);

    const bool learningWarning = learningMessage == LearningMessage::starting
                                 || learningMessage == LearningMessage::voiceWaiting
                                 || learningMessage == LearningMessage::learnNoiseFirst
                                 || learningMessage == LearningMessage::insufficientNoise
                                 || learningMessage == LearningMessage::insufficientVoice
                                 || learningMessage == LearningMessage::bypassed;
    const bool learningSuccess = learningMessage == LearningMessage::noiseLearnedVoiceReset
                                 || learningMessage == LearningMessage::voiceLearned;
    drawText (graphics, getLearningMessageText (owner.getLearningMessage()), learningMessageRect,
              10.0f, learningWarning ? colourWarning : (learningSuccess ? colourAccent : colourMuted),
              false, false);

    fillRoundRect (graphics, voiceRect, colourSurface, colourBorder);
    wchar_t voiceText[32] {};
    std::swprintf (voiceText, 32, L"VA  %d %%",
                   static_cast<int> (displayedVoice * 100.0f + 0.5f));
    drawText (graphics, voiceText, { voiceRect.x + 8, voiceRect.y, 80, voiceRect.h },
              10.0f, colourMuted, false, false);

    Rect voiceTrack { voiceRect.x + 84, voiceRect.y + (voiceRect.h - 4) / 2, voiceRect.w - 94, 4 };
    Gdiplus::SolidBrush trackBrush (toColour (colourElevated));
    graphics.FillRectangle (&trackBrush, voiceTrack.x, voiceTrack.y, voiceTrack.w, voiceTrack.h);
    Gdiplus::SolidBrush voiceBrush (toColour (colourAccent));
    graphics.FillRectangle (&voiceBrush, static_cast<Gdiplus::REAL> (voiceTrack.x),
                            static_cast<Gdiplus::REAL> (voiceTrack.y),
                            static_cast<Gdiplus::REAL> (voiceTrack.w * displayedVoice),
                            static_cast<Gdiplus::REAL> (voiceTrack.h));

    Gdiplus::Graphics target (dc);
    target.DrawImage (backBuffer, 0, 0, 0, 0, width, height, Gdiplus::UnitPixel);
}

void VoiceDenoiseView::drawText (Gdiplus::Graphics& graphics, const wchar_t* text, Rect area,
                                 float pixelSize, unsigned int colour, bool bold, bool centred) const
{
    if (area.w <= 0 || area.h <= 0)
        return;

    Gdiplus::Font font (L"Microsoft YaHei", pixelSize,
                        bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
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

void VoiceDenoiseView::drawKnob (Gdiplus::Graphics& graphics, Rect area, const wchar_t* name,
                                 const wchar_t* valueText, double value, double minimum, double maximum) const
{
    // 自适应: 底部 28px 留给文字, 上面全给 dial
    constexpr int textAreaH = 28;
    Rect dial { area.x, area.y + 2, area.w, area.h - textAreaH - 2 };
    if (dial.h < 16) dial.h = 16; // 最小 dial 保护
    const int size = dial.w < dial.h ? dial.w : dial.h;
    const auto centreX = static_cast<Gdiplus::REAL> (dial.x + dial.w / 2);
    const auto centreY = static_cast<Gdiplus::REAL> (dial.y + dial.h / 2);
    const auto radius = static_cast<Gdiplus::REAL> (size) * 0.5f - 5.0f;
    if (radius < 2.0f) return; // 太小就不画 arc 了

    Gdiplus::RectF arcRect (centreX - radius, centreY - radius, radius * 2.0f, radius * 2.0f);
    Gdiplus::Pen trackPen (toColour (colourBorder), 4.0f);
    trackPen.SetStartCap (Gdiplus::LineCapRound);
    trackPen.SetEndCap (Gdiplus::LineCapRound);
    graphics.DrawArc (&trackPen, arcRect, 135.0f, 270.0f);

    const double proportion = clampValue (static_cast<float> ((value - minimum) / (maximum - minimum)), 0.0f, 1.0f);
    Gdiplus::Pen valuePen (toColour (colourAccent), 4.0f);
    valuePen.SetStartCap (Gdiplus::LineCapRound);
    valuePen.SetEndCap (Gdiplus::LineCapRound);
    graphics.DrawArc (&valuePen, arcRect, 135.0f, static_cast<Gdiplus::REAL> (270.0 * proportion));

    const double angle = (135.0 + 270.0 * proportion) * 3.14159265358979323846 / 180.0;
    Gdiplus::Pen pointerPen (toColour (colourText), 1.5f);
    graphics.DrawLine (&pointerPen, centreX, centreY,
                       centreX + static_cast<Gdiplus::REAL> (std::cos (angle) * (radius - 7.0f)),
                       centreY + static_cast<Gdiplus::REAL> (std::sin (angle) * (radius - 7.0f)));

    // 文字区 (底部 28px, 单行居中)
    Rect textArea { area.x, area.y + area.h - textAreaH, area.w, textAreaH };
    // 名字 (小) + 值 (大) 上下挤在 28px 里, 各 14h
    drawText (graphics, name, { textArea.x, textArea.y, textArea.w, 14 },
              9.0f, colourMuted, false, true);
    drawText (graphics, valueText, { textArea.x, textArea.y + 14, textArea.w, 14 },
              10.0f, colourText, true, true);
}

void VoiceDenoiseView::drawToggle (Gdiplus::Graphics& graphics, Rect area,
                                   const wchar_t* text, bool active) const
{
    fillRoundRect (graphics, area, active ? colourAccentDark : colourElevated, colourBorder, 6.0f);
    Gdiplus::SolidBrush indicator (toColour (active ? colourAccent : colourMuted));
    graphics.FillEllipse (&indicator, static_cast<Gdiplus::REAL> (area.x + 14),
                          static_cast<Gdiplus::REAL> (area.y + area.h / 2 - 4), 8.0f, 8.0f);
    drawText (graphics, text, { area.x + 30, area.y, area.w - 42, area.h },
              12.0f, active ? colourText : colourMuted, true, false);
}

void VoiceDenoiseView::drawGraph (Gdiplus::Graphics& graphics, Rect area)
{
    fillRoundRect (graphics, area, colourSurface, colourBorder);

    // 紧凑版: 去掉标题和频率标签, 衰减图占满 + IN/OUT meter 在顶部
    Rect plot { area.x + 8, area.y + 32, area.w - 16, area.h - 64 };
    Gdiplus::Pen gridPen (toColour (colourBorder), 1.0f);

    for (int step = 0; step <= 3; ++step)
    {
        const float proportion = static_cast<float> (step) / 3.0f;
        const auto y = static_cast<Gdiplus::REAL> (plot.y + plot.h * (1.0f - proportion));
        graphics.DrawLine (&gridPen, static_cast<Gdiplus::REAL> (plot.x), y,
                           static_cast<Gdiplus::REAL> (plot.x + plot.w), y);
    }

    // IN/OUT meter 放在 graph 顶部代替标题
    drawLevelMeter (graphics, { area.x + 8, area.y + 4, area.w / 2 - 12, 22 },
                    L"IN", displayedInputDb);
    drawLevelMeter (graphics, { area.x + area.w / 2 + 4, area.y + 4, area.w / 2 - 12, 22 },
                    L"OUT", displayedOutputDb);

    const auto bandCount = owner.getBandCount();
    const float stepX = static_cast<float> (plot.w) / static_cast<float> (bandCount);
    const float barWidth = stepX * 0.62f;
    Gdiplus::SolidBrush barBrush (toColour (colourAccent));

    for (std::size_t band = 0; band < bandCount; ++band)
    {
        const float reduction = clampValue (displayedReduction[band], 0.0f, 36.0f);
        const float barHeight = plot.h * reduction / 36.0f;
        const float x = plot.x + band * stepX + (stepX - barWidth) * 0.5f;
        graphics.FillRectangle (&barBrush, x, plot.y + plot.h - barHeight, barWidth, barHeight);
    }
}

void VoiceDenoiseView::drawLevelMeter (Gdiplus::Graphics& graphics, Rect area,
                                       const wchar_t* label, float levelDb) const
{
    wchar_t valueText[32] {};
    std::swprintf (valueText, 32, L"%.1f", levelDb);
    drawText (graphics, label, { area.x, area.y, 30, area.h }, 10.0f, colourMuted, false, false);
    drawText (graphics, valueText, { area.x + area.w - 52, area.y, 52, area.h },
              10.0f, colourMuted, false, false);

    Rect track { area.x + 34, area.y + 9, area.w - 92, 6 };
    Gdiplus::SolidBrush trackBrush (toColour (colourElevated));
    graphics.FillRectangle (&trackBrush, track.x, track.y, track.w, track.h);
    const float proportion = clampValue ((levelDb + 60.0f) / 60.0f, 0.0f, 1.0f);
    Gdiplus::SolidBrush levelBrush (toColour (colourAccent));
    graphics.FillRectangle (&levelBrush, static_cast<Gdiplus::REAL> (track.x),
                            static_cast<Gdiplus::REAL> (track.y),
                            static_cast<Gdiplus::REAL> (track.w * proportion),
                            static_cast<Gdiplus::REAL> (track.h));
}

void VoiceDenoiseView::handleTick()
{
    const float inputTarget = clampValue (owner.getInputLevelDb(), -60.0f, 6.0f);
    const float outputTarget = clampValue (owner.getOutputLevelDb(), -60.0f, 6.0f);
    displayedInputDb += (inputTarget - displayedInputDb) * (inputTarget > displayedInputDb ? 0.35f : 0.08f);
    displayedOutputDb += (outputTarget - displayedOutputDb) * (outputTarget > displayedOutputDb ? 0.35f : 0.08f);

    const float voiceTarget = clampValue (owner.getVoiceActivity(), 0.0f, 1.0f);
    displayedVoice += (voiceTarget - displayedVoice) * 0.25f;

    const auto bandCount = owner.getBandCount();

    for (std::size_t band = 0; band < maxNoiseBandCount; ++band)
    {
        const float target = band < bandCount
                             ? clampValue (owner.getBandReductionDb (band), 0.0f, 36.0f) : 0.0f;
        const float coefficient = target > displayedReduction[band] ? 0.35f : 0.12f;
        displayedReduction[band] += (target - displayedReduction[band]) * coefficient;
    }

    InvalidateRect (window, nullptr, FALSE);
}

double VoiceDenoiseView::getKnobMinimum (int knob) const
{
    switch (knob)
    {
        case 0: return 20.0;   // Low Cut Hz
        case 1: return 0.0;
        case 2: return 0.0;
        case 3: return 0.0;
        default: return 0.0;
    }
}

double VoiceDenoiseView::getKnobMaximum (int knob) const
{
    switch (knob)
    {
        case 0: return 400.0;  // Low Cut Hz
        case 1: return 100.0;
        case 2: return 36.0;
        case 3: return 100.0;
        default: return 100.0;
    }
}

double VoiceDenoiseView::getKnobDefault (int knob) const
{
    constexpr double defaults[totalKnobs] { 40.0, 80.0, 24.0, 55.0 };
    if (knob >= 0 && knob < totalKnobs) return defaults[knob];
    return 0.0;
}

Steinberg::Vst::ParamID VoiceDenoiseView::getKnobParameterId (int knob) const
{
    constexpr Steinberg::Vst::ParamID ids[totalKnobs] { 5, 0, 1, 4 };
    if (knob >= 0 && knob < totalKnobs) return ids[knob];
    return 0;
}

double VoiceDenoiseView::getKnobValue (int knob) const
{
    const auto parameters = owner.getParameters();

    switch (knob)
    {
        case 0: return parameters.lowCutHz;
        case 1: return parameters.amountPercent;
        case 2: return parameters.maxReductionDb;
        case 3: return parameters.speechProtectPercent;
        default: return 0.0;
    }
}

void VoiceDenoiseView::applyKnobValue (int knob, double value)
{
    const double minimum = getKnobMinimum (knob);
    const double maximum = getKnobMaximum (knob);
    value = value < minimum ? minimum : (value > maximum ? maximum : value);
    const double normalized = (value - minimum) / (maximum - minimum);
    owner.performParameterEdit (getKnobParameterId (knob), normalized);
}

void VoiceDenoiseView::setToggle (Steinberg::Vst::ParamID id, bool enabled)
{
    owner.beginParameterEdit (id);
    owner.performParameterEdit (id, enabled ? 1.0 : 0.0);
    owner.endParameterEdit (id);
}

void VoiceDenoiseView::handleMouseDown (int x, int y, bool doubleClick)
{
    const auto hit = hitTest (x, y);
    const auto parameters = owner.getParameters();

    switch (hit.type)
    {
        case HitType::knob:
            if (doubleClick)
            {
                // 双击 knob → 重置默认值 (VST 标准行为)
                owner.beginParameterEdit (getKnobParameterId (hit.index));
                applyKnobValue (hit.index, getKnobDefault (hit.index));
                owner.endParameterEdit (getKnobParameterId (hit.index));
            }
            else
            {
                dragging = true;
                dragKnob = hit.index;
                dragStartY = y;
                dragStartValue = getKnobValue (hit.index);
                owner.beginParameterEdit (getKnobParameterId (hit.index));
                SetCapture (window);
            }
            break;

        case HitType::adaptive:
            setToggle (2, ! parameters.adaptive);
            break;

        case HitType::bypass:
            setToggle (6, ! parameters.bypass);
            break;

        case HitType::lowPerformance:
            setToggle (8, ! parameters.lowPerformance);
            break;

        case HitType::noiseLearn:
            owner.toggleNoiseLearning();
            break;

        case HitType::voiceLearn:
            owner.toggleVoiceLearning();
            break;

        case HitType::resetLearn:
            owner.resetCurrentModeLearning();
            break;

        case HitType::none:
        default:
            break;
    }

    InvalidateRect (window, nullptr, FALSE);
}

void VoiceDenoiseView::handleMouseMove (int x, int y, bool shiftDown)
{
    (void) x;

    if (! dragging || dragKnob < 0)
        return;

    const auto range = getKnobMaximum (dragKnob) - getKnobMinimum (dragKnob);
    const double sensitivity = shiftDown ? 0.1 : 1.0;
    const double delta = static_cast<double> (dragStartY - y) / 200.0 * range * sensitivity;
    applyKnobValue (dragKnob, dragStartValue + delta);
    InvalidateRect (window, nullptr, FALSE);
}

void VoiceDenoiseView::handleMouseUp()
{
    if (! dragging)
        return;

    owner.endParameterEdit (getKnobParameterId (dragKnob));
    dragging = false;
    dragKnob = -1;

    if (window != nullptr && GetCapture() == window)
        ReleaseCapture();
}

} // namespace vd
} // namespace minimixer
