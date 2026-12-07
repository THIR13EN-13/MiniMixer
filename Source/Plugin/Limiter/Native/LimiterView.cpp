#include "LimiterView.h"

#include <windowsx.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <string>

#pragma comment(lib, "gdiplus.lib")

namespace minimixer
{
namespace lm
{

namespace
{
    constexpr unsigned int colourBackground = 0xFF121212u;
    constexpr unsigned int colourSurface    = 0xFF1A1A1Au;
    constexpr unsigned int colourElevated   = 0xFF242424u;
    constexpr unsigned int colourBorder     = 0xFF3C3C3Cu;
    constexpr unsigned int colourAccent     = 0xFF8C8C8Cu;
    constexpr unsigned int colourText       = 0xFFE5E5E5u;
    constexpr unsigned int colourMuted      = 0xFF8F8F8Fu;

    constexpr int viewWidth = 760;
    constexpr int viewHeight = 300;

    const wchar_t* knobNames[6] = { L"Ceiling", L"Threshold", L"Ratio",
                                    L"Attack", L"Release", L"LookHead" };
    const wchar_t* knobSuffixes[6] = { L"dB", L"dB", L"", L"ms", L"ms", L"ms" };
    const double knobMinimum[6] = { -60.0, -60.0, 1.0, 0.01, 1.0, 0.0 };
    const double knobMaximum[6] = { 12.0, 0.0, 100.0, 50.0, 1000.0, 5.0 };
    const double knobDefault[6] = { 0.0, -6.0, 100.0, 1.0, 100.0, 0.0 };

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

    Gdiplus::Color argb (int alpha, int red, int green, int blue)
    {
        return Gdiplus::Color (static_cast<BYTE> (alpha), static_cast<BYTE> (red),
                               static_cast<BYTE> (green), static_cast<BYTE> (blue));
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
LimiterView::LimiterView (LimiterPlugin& plugin)
    : owner (plugin)
{
    ensureGdiplus();
    dragSensitivity = readDragSensitivity();

    Steinberg::ViewRect size (0, 0, viewWidth, viewHeight);
    setRect (size);
}

LimiterView::~LimiterView()
{
    destroyWindow();
}

//==============================================================================
Steinberg::tresult PLUGIN_API LimiterView::isPlatformTypeSupported (Steinberg::FIDString type)
{
    if (type != nullptr && std::strcmp (type, Steinberg::kPlatformTypeHWND) == 0)
        return Steinberg::kResultTrue;

    return Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API LimiterView::attached (void* parent, Steinberg::FIDString type)
{
    if (parent == nullptr || window != nullptr)
        return Steinberg::kResultFalse;

    if (isPlatformTypeSupported (type) != Steinberg::kResultTrue)
        return Steinberg::kResultFalse;

    systemWindow = parent;
    createWindow (static_cast<HWND> (parent));
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API LimiterView::removed()
{
    destroyWindow();
    systemWindow = nullptr;
    return Steinberg::kResultTrue;
}

//==============================================================================
void LimiterView::createWindow (HWND parent)
{
    static bool classRegistered = false;
    constexpr auto* className = L"MiniMixerLimiterView";

    if (! classRegistered)
    {
        WNDCLASSEXW windowClass {};
        windowClass.cbSize = sizeof (windowClass);
        windowClass.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        windowClass.lpfnWndProc = &LimiterView::windowProc;
        windowClass.hInstance = GetModuleHandleW (nullptr);
        windowClass.hCursor = LoadCursorW (nullptr, IDC_ARROW);
        windowClass.lpszClassName = className;

        if (RegisterClassExW (&windowClass) == 0)
            return;

        classRegistered = true;
    }

    window = CreateWindowExW (0, className, L"Limiter&Compressor",
                              WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                              0, 0, viewWidth, viewHeight,
                              parent, nullptr, GetModuleHandleW (nullptr), this);

    if (window != nullptr)
        SetTimer (window, 1, 33, nullptr);
}

void LimiterView::destroyWindow()
{
    if (window != nullptr)
    {
        KillTimer (window, 1);
        DestroyWindow (window);
        window = nullptr;
    }

    dragging = false;
    dragKnob = -1;

    delete backBuffer;
    backBuffer = nullptr;
}

//==============================================================================
LRESULT CALLBACK LimiterView::windowProc (HWND hwnd, UINT message,
                                          WPARAM wParam, LPARAM lParam)
{
    if (message == WM_NCCREATE)
    {
        auto* createStruct = reinterpret_cast<CREATESTRUCTW*> (lParam);
        SetWindowLongPtrW (hwnd, GWLP_USERDATA,
                           reinterpret_cast<LONG_PTR> (createStruct->lpCreateParams));
        return TRUE;
    }

    if (auto* view = reinterpret_cast<LimiterView*> (
            GetWindowLongPtrW (hwnd, GWLP_USERDATA)))
        return view->handleMessage (message, wParam, lParam);

    return DefWindowProcW (hwnd, message, wParam, lParam);
}

LRESULT LimiterView::handleMessage (UINT message, WPARAM wParam, LPARAM lParam)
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
            handleMouseMove (GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam),
                             (wParam & MK_SHIFT) != 0);
            return 0;

        case WM_LBUTTONUP:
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
void LimiterView::layout()
{
    RECT client {};
    GetClientRect (window, &client);

    auto area = Rect { 0, 0, client.right, client.bottom }.inset (12);
    titleRect = area.top (32);
    area = area.withoutTop (32);

    constexpr int columnGap = 20;
    auto meterArea = area.left ((area.w - columnGap) / 2);
    area = area.withoutLeft ((area.w - columnGap) / 2 + columnGap);

    auto toggleArea = meterArea.bottom (26);
    toggleArea = Rect { 0, 0, toggleArea.w, 22 }.withCentre (toggleArea);
    meterArea = Rect { meterArea.x, meterArea.y, meterArea.w, meterArea.h - 26 };

    darkVuRect = toggleArea.left (toggleArea.w / 2);
    compressorRect = toggleArea.withoutLeft (toggleArea.w / 2);

    auto meterHeight = meterArea.h < 210 ? meterArea.h : 210;
    auto meterWidth = static_cast<int> (meterHeight * 1.5f);

    if (meterWidth > meterArea.w)
        meterWidth = meterArea.w;

    meterRect = Rect { 0, 0, meterWidth, meterHeight }.withCentre (meterArea);

    auto placeKnobs = [this] (Rect row, int firstIndex)
    {
        for (int i = 0; i < 3; ++i)
        {
            const auto width = row.w / (3 - i);
            auto cell = row.left (width).inset (2);
            const auto knobWidth = cell.w < 82 ? cell.w : 82;
            const auto knobHeight = cell.h < 88 ? cell.h : 88;
            knobRects[static_cast<size_t> (firstIndex + i)] =
                Rect { 0, 0, knobWidth, knobHeight }.withCentre (cell);
            row = row.withoutLeft (width);
        }
    };

    const auto topRow = area.top (area.h / 2);
    placeKnobs (topRow, 0);
    placeKnobs (area.withoutTop (area.h / 2), 3);
}

LimiterView::Hit LimiterView::hitTest (int x, int y) const
{
    for (int i = 0; i < 6; ++i)
        if (knobRects[static_cast<size_t> (i)].contains (x, y))
            return { HitType::knob, i };

    if (darkVuRect.contains (x, y))
        return { HitType::darkVu, 0 };

    if (compressorRect.contains (x, y))
        return { HitType::compressor, 0 };

    return {};
}

//==============================================================================
void LimiterView::paint (HDC dc)
{
    layout();

    RECT client {};
    GetClientRect (window, &client);

    const auto width = client.right > 0 ? client.right : 1;
    const auto height = client.bottom > 0 ? client.bottom : 1;

    // 双缓冲：表针 30 Hz 刷新时先画到内存位图，避免整窗重绘造成闪烁。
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

    drawText (graphics, L"Limiter&Compressor", titleRect, 20.0f, colourText, true, true);

    const auto parameters = owner.getParameters();
    const auto compressorMode = owner.getCompressorEnabled();
    const auto darkMode = owner.getDarkVuMeter();

    drawMeter (graphics, meterRect, darkMode, displayedLevelDb, displayedReductionDb,
               parameters.thresholdDb);

    drawToggle (graphics, darkVuRect, L"Dark VU", darkMode);
    drawToggle (graphics, compressorRect, L"Compressor", compressorMode);

    wchar_t text[64] {};

    auto ratioText = [&text] (double value)
    {
        if (value >= 99.95)
            std::swprintf (text, 64, L"∞ : 1");
        else
            std::swprintf (text, 64, L"%.1f : 1", value);

        return text;
    };

    auto dbText = [&text] (double value)
    {
        std::swprintf (text, 64, L"%.1f dB", value);
        return text;
    };

    auto msText = [&text] (double value)
    {
        std::swprintf (text, 64, L"%.2f ms", value);
        return text;
    };

    for (int i = 0; i < 6; ++i)
    {
        const auto value = getKnobValue (i);
        const wchar_t* valueText = L"";

        if (i == 2)
            valueText = ratioText (value);
        else if (i == 3 || i == 4 || i == 5)
            valueText = (i == 3 && value < 10.0) ? msText (value) : msText (value);
        else
            valueText = dbText (value);

        drawKnob (graphics, knobRects[static_cast<size_t> (i)], getKnobName (i), valueText,
                  value, getKnobMinimum (i), getKnobMaximum (i),
                  i == 1 ? 0.0 : getKnobDefault (i), true);
    }

    Gdiplus::Graphics target (dc);
    target.DrawImage (backBuffer, 0, 0, 0, 0, width, height, Gdiplus::UnitPixel);
}

//==============================================================================
void LimiterView::drawText (Gdiplus::Graphics& graphics, const wchar_t* text, Rect area,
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

void LimiterView::drawKnob (Gdiplus::Graphics& graphics, Rect area, const wchar_t* name,
                            const wchar_t* valueText, double value, double minimum,
                            double maximum, double neutral, bool enabled) const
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

    auto neutralProportion = (neutral - minimum) / (maximum - minimum);

    if (neutralProportion < 0.0)
        neutralProportion = 0.0;
    else if (neutralProportion > 1.0)
        neutralProportion = 1.0;

    Gdiplus::Pen valuePen (Gdiplus::Color (alpha, 0x8C, 0x8C, 0x8C), 5.0f);
    valuePen.SetStartCap (Gdiplus::LineCapRound);
    valuePen.SetEndCap (Gdiplus::LineCapRound);

    if (std::abs (proportion - neutralProportion) > 0.0005)
    {
        const auto start = proportion < neutralProportion ? proportion : neutralProportion;
        const auto sweep = std::abs (proportion - neutralProportion) * 270.0;
        graphics.DrawArc (&valuePen, arcRect, static_cast<Gdiplus::REAL> (135.0 + 270.0 * start),
                          static_cast<Gdiplus::REAL> (sweep));
    }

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

void LimiterView::drawToggle (Gdiplus::Graphics& graphics, Rect area, const wchar_t* text, bool active) const
{
    if (area.w <= 0 || area.h <= 0)
        return;

    Gdiplus::SolidBrush fill (toColour (active ? colourAccent : colourElevated));
    Gdiplus::GraphicsPath path;
    makeRoundRect (path, Gdiplus::RectF (static_cast<Gdiplus::REAL> (area.x),
                                         static_cast<Gdiplus::REAL> (area.y),
                                         static_cast<Gdiplus::REAL> (area.w),
                                         static_cast<Gdiplus::REAL> (area.h)), 4.0f);
    Gdiplus::Pen border (toColour (colourBorder), 1.0f);
    graphics.FillPath (&fill, &path);
    graphics.DrawPath (&border, &path);

    drawText (graphics, text, area, 14.0f, active ? colourBackground : colourText, false, true);
}

//==============================================================================
void LimiterView::drawMeter (Gdiplus::Graphics& graphics, Rect area, bool darkMode,
                             float levelDb, float reductionDb, float thresholdDb) const
{
    if (area.w <= 30 || area.h <= 30)
        return;

    const auto face = Gdiplus::RectF (static_cast<Gdiplus::REAL> (area.x + 3),
                                      static_cast<Gdiplus::REAL> (area.y + 3),
                                      static_cast<Gdiplus::REAL> (area.w - 6),
                                      static_cast<Gdiplus::REAL> (area.h - 6));

    Gdiplus::GraphicsPath casingPath;
    makeRoundRect (casingPath, face, 9.0f);
    Gdiplus::LinearGradientBrush casing (Gdiplus::PointF (face.X, face.Y),
                                         Gdiplus::PointF (face.X, face.Y + face.Height),
                                         argb (255, 0x45, 0x41, 0x39),
                                         argb (255, 0x14, 0x13, 0x10));
    graphics.FillPath (&casing, &casingPath);

    Gdiplus::Pen casingBorder (argb (255, 0x71, 0x69, 0x5B), 1.0f);
    graphics.DrawPath (&casingBorder, &casingPath);

    const auto inner = Gdiplus::RectF (face.X + 6.0f, face.Y + 6.0f,
                                       face.Width - 12.0f, face.Height - 12.0f);
    Gdiplus::GraphicsPath innerPath;
    makeRoundRect (innerPath, inner, 5.0f);

    Gdiplus::LinearGradientBrush faceBrush (Gdiplus::PointF (inner.X, inner.Y),
                                            Gdiplus::PointF (inner.X, inner.Y + inner.Height),
                                            darkMode ? argb (255, 0x27, 0x28, 0x24) : argb (255, 0xF3, 0xE7, 0xC8),
                                            darkMode ? argb (255, 0x11, 0x13, 0x10) : argb (255, 0xC9, 0xAF, 0x7D));
    {
        Gdiplus::Color colours[3] { darkMode ? argb (255, 0x27, 0x28, 0x24) : argb (255, 0xF3, 0xE7, 0xC8),
                                    darkMode ? argb (255, 0x1B, 0x1D, 0x1A) : argb (255, 0xE4, 0xD2, 0xAA),
                                    darkMode ? argb (255, 0x11, 0x13, 0x10) : argb (255, 0xC9, 0xAF, 0x7D) };
        Gdiplus::REAL positions[3] { 0.0f, 0.55f, 1.0f };
        faceBrush.SetInterpolationColors (colours, positions, 3);
    }

    graphics.FillPath (&faceBrush, &innerPath);

    const auto scaleColour = darkMode ? argb (255, 0xB7, 0xB8, 0xAE) : argb (255, 0x3C, 0x30, 0x22);
    const auto redColour = darkMode ? argb (255, 0xE0, 0x64, 0x55) : argb (255, 0x9B, 0x2C, 0x24);
    const auto needleColour = darkMode ? argb (255, 0xE2, 0xD7, 0xBA) : argb (255, 0x24, 0x1C, 0x15);
    const bool detailedLabels = inner.Width >= 180.0f && inner.Height >= 100.0f;

    // 纸纹
    Gdiplus::SolidBrush speckle (darkMode ? argb (6, 255, 255, 255) : argb (9, 0x5B, 0x44, 0x28));

    for (int i = 0; i < 36; ++i)
    {
        const auto x = inner.X + static_cast<float> ((i * 73) % 997) / 997.0f * inner.Width;
        const auto y = inner.Y + static_cast<float> ((i * 193) % 991) / 991.0f * inner.Height;
        graphics.FillEllipse (&speckle, x, y, 0.8f, 0.8f);
    }

    const Gdiplus::PointF pivot (inner.X + inner.Width * 0.5f, inner.Y + inner.Height + 18.0f);
    const auto centreLineY = inner.Y + inner.Height * 0.5f;
    const auto arcCosine = static_cast<float> (std::cos (45.0 * 3.14159265358979323846 / 180.0));
    const auto radius = (pivot.Y - centreLineY) / (0.98f * arcCosine);

    auto pointAt = [&pivot] (float angleDegrees, float length) -> Gdiplus::PointF
    {
        const auto radians = angleDegrees * 3.14159265358979323846 / 180.0;
        return { pivot.X + static_cast<float> (std::sin (radians)) * length,
                 pivot.Y - static_cast<float> (std::cos (radians)) * length };
    };

    auto angleForProportion = [] (float proportion)
    {
        return -45.0f + proportion * 90.0f;
    };

    auto drawArcPath = [&graphics, &pointAt, &angleForProportion] (float start, float end,
                                                                   float arcRadius,
                                                                   Gdiplus::Pen& pen)
    {
        Gdiplus::PointF points[33];

        for (int i = 0; i <= 32; ++i)
        {
            const auto proportion = start + (end - start) * static_cast<float> (i) / 32.0f;
            points[i] = pointAt (angleForProportion (proportion), arcRadius);
        }

        graphics.DrawLines (&pen, points, 33);
    };

    graphics.SetClip (&innerPath);

    {
        Gdiplus::Pen scalePen (scaleColour, 1.3f);
        drawArcPath (0.0f, 1.0f, radius * 0.98f, scalePen);

        Gdiplus::Pen redPen (redColour, 2.1f);
        drawArcPath (0.9f, 1.0f, radius * 0.98f, redPen);

        Gdiplus::Pen outerPen (Gdiplus::Color (90, scaleColour.GetR(), scaleColour.GetG(), scaleColour.GetB()), 0.7f);
        drawArcPath (0.0f, 1.0f, radius * 1.02f, outerPen);
    }

    for (int i = 0; i <= 30; ++i)
    {
        const auto proportion = static_cast<float> (i) / 30.0f;
        const auto angle = angleForProportion (proportion);
        const bool major = i % 5 == 0;
        Gdiplus::Pen tickPen (proportion >= 0.9f ? redColour : scaleColour, major ? 1.8f : 0.8f);
        const auto from = pointAt (angle, radius * (major ? 0.91f : 0.94f));
        const auto to = pointAt (angle, radius * 0.99f);
        graphics.DrawLine (&tickPen, from, to);
    }

    if (detailedLabels)
    {
        const float labels[6] { -60.0f, -40.0f, -20.0f, -10.0f, -5.0f, 0.0f };

        for (const auto value : labels)
        {
            const auto angle = angleForProportion ((value + 60.0f) / 60.0f);
            const auto position = pointAt (angle, radius * 0.78f);
            wchar_t buffer[16] {};
            std::swprintf (buffer, 16, L"%.0f", value);
            const auto colour = value >= -5.0f ? (darkMode ? 0xFFE06455u : 0xFF9B2C24u)
                                               : (darkMode ? 0xFFB7B8AEu : 0xFF3C3022u);
            drawText (graphics, buffer,
                      Rect { static_cast<int> (position.X) - 18, static_cast<int> (position.Y) - 7, 36, 14 },
                      10.5f, colour, true, true);
        }
    }

    {
        auto proportion = (thresholdDb + 60.0f) / 60.0f;
        proportion = proportion < 0.0f ? 0.0f : (proportion > 1.0f ? 1.0f : proportion);
        const auto angle = angleForProportion (proportion);
        Gdiplus::Pen thresholdPen (redColour, 1.7f);
        graphics.DrawLine (&thresholdPen, pointAt (angle, radius * 0.90f),
                           pointAt (angle, radius * 0.995f));
    }

    {
        const auto vuColour = darkMode ? 0xFFB7B8AEu : 0xFF3C3022u;

        if (detailedLabels)
        {
            drawText (graphics, L"VU",
                      Rect { static_cast<int> (pivot.X) - 29,
                             static_cast<int> (inner.Y + inner.Height - 49) - 11, 58, 22 },
                      17.0f, vuColour, true, true);
            drawText (graphics, L"dB",
                      Rect { static_cast<int> (pivot.X) - 20,
                             static_cast<int> (inner.Y + inner.Height - 30) - 7, 40, 13 },
                      9.0f, vuColour, false, true);
        }
        else
        {
            drawText (graphics, L"VU",
                      Rect { static_cast<int> (pivot.X) - 18,
                             static_cast<int> (inner.Y + inner.Height - 7) - 5, 36, 10 },
                      8.0f, vuColour, true, true);
        }
    }

    // 衰减三角标记
    {
        auto proportion = reductionDb / 60.0f;
        proportion = proportion < 0.0f ? 0.0f : (proportion > 1.0f ? 1.0f : proportion);
        const auto angle = angleForProportion (1.0f - proportion);
        const auto markerCentre = pointAt (angle, radius * 1.02f);
        const auto radians = angle * 3.14159265358979323846 / 180.0;
        const Gdiplus::PointF outward (static_cast<float> (std::sin (radians)),
                                       static_cast<float> (-std::cos (radians)));
        const Gdiplus::PointF tangent (static_cast<float> (std::cos (radians)),
                                       static_cast<float> (std::sin (radians)));
        const Gdiplus::PointF tip (markerCentre.X - outward.X * 6.0f,
                                   markerCentre.Y - outward.Y * 6.0f);
        const Gdiplus::PointF baseCentre (markerCentre.X + outward.X * 4.0f,
                                          markerCentre.Y + outward.Y * 4.0f);
        const Gdiplus::PointF baseLeft (baseCentre.X - tangent.X * 5.5f,
                                        baseCentre.Y - tangent.Y * 5.5f);
        const Gdiplus::PointF baseRight (baseCentre.X + tangent.X * 5.5f,
                                         baseCentre.Y + tangent.Y * 5.5f);

        Gdiplus::PointF shadow[3] { { baseLeft.X + 1.0f, baseLeft.Y + 1.0f },
                                    { baseRight.X + 1.0f, baseRight.Y + 1.0f },
                                    { tip.X + 1.0f, tip.Y + 1.0f } };
        Gdiplus::SolidBrush shadowBrush (argb (56, 0, 0, 0));
        graphics.FillPolygon (&shadowBrush, shadow, 3);

        Gdiplus::PointF triangle[3] { baseLeft, baseRight, tip };
        Gdiplus::SolidBrush markerBrush (Gdiplus::Color (255,
                                                         redColour.GetR() * 3 / 4,
                                                         redColour.GetG() * 3 / 4,
                                                         redColour.GetB() * 3 / 4));
        graphics.FillPolygon (&markerBrush, triangle, 3);
    }

    // 指针
    {
        auto proportion = (levelDb + 60.0f) / 60.0f;
        proportion = proportion < 0.0f ? 0.0f : (proportion > 1.0f ? 1.0f : proportion);
        const auto angle = angleForProportion (proportion);
        const auto needleEnd = pointAt (angle, radius * 0.94f);

        Gdiplus::Pen shadowPen (argb (56, 0, 0, 0), 3.0f);
        graphics.DrawLine (&shadowPen, pivot.X + 1.5f, pivot.Y + 1.5f,
                           needleEnd.X + 1.5f, needleEnd.Y + 1.5f);

        Gdiplus::Pen needlePen (needleColour, 2.0f);
        graphics.DrawLine (&needlePen, pivot, needleEnd);

        Gdiplus::Pen redPen (redColour, 2.1f);
        graphics.DrawLine (&redPen, pointAt (angle, radius * 0.84f), needleEnd);
    }

    graphics.ResetClip();

    // 玻璃反光
    graphics.SetClip (&innerPath);
    {
        Gdiplus::LinearGradientBrush glass (Gdiplus::PointF (inner.X, inner.Y),
                                            Gdiplus::PointF (inner.X, inner.Y + inner.Height * 0.5f),
                                            argb (33, 255, 255, 255), argb (0, 255, 255, 255));
        graphics.FillPath (&glass, &innerPath);

        Gdiplus::PointF reflection[3] { { inner.X, inner.Y },
                                        { inner.X + inner.Width * 0.42f, inner.Y },
                                        { inner.X, inner.Y + inner.Height * 0.60f } };
        Gdiplus::SolidBrush reflectionBrush (argb (9, 255, 255, 255));
        graphics.FillPolygon (&reflectionBrush, reflection, 3);
    }
    graphics.ResetClip();

    Gdiplus::Pen innerBorder (argb (255, 0x2A, 0x24, 0x1C), 1.2f);
    graphics.DrawPath (&innerBorder, &innerPath);
}

//==============================================================================
void LimiterView::handleTick()
{
    const auto targetLevel = std::fmax (-60.0f, std::fmin (0.0f, owner.getOutputLevelDb()));
    const auto targetReduction = std::fmax (0.0f, owner.getGainReductionDb());

    const auto levelCoefficient = targetLevel > displayedLevelDb ? 0.35f : 0.08f;
    displayedLevelDb += (targetLevel - displayedLevelDb) * levelCoefficient;

    const auto reductionCoefficient = targetReduction > displayedReductionDb ? 0.30f : 0.12f;
    displayedReductionDb += (targetReduction - displayedReductionDb) * reductionCoefficient;

    InvalidateRect (window, nullptr, FALSE);
}

//==============================================================================
double LimiterView::getKnobMinimum (int knob) const
{
    if (knob == 0)
        return -60.0;

    if (knob == 2)
        return 1.0;

    return knobMinimum[knob];
}

double LimiterView::getKnobMaximum (int knob) const
{
    const auto compressorMode = owner.getCompressorEnabled();

    if (knob == 0)
        return compressorMode ? 60.0 : 12.0;

    if (knob == 2)
        return compressorMode ? 20.0 : 100.0;

    return knobMaximum[knob];
}

double LimiterView::getKnobDefault (int knob) const
{
    return knobDefault[knob];
}

const wchar_t* LimiterView::getKnobName (int knob) const
{
    if (knob == 0)
        return owner.getCompressorEnabled() ? L"Out Gain" : L"Ceiling";

    return knobNames[knob];
}

double LimiterView::getKnobValue (int knob) const
{
    const auto parameters = owner.getParameters();

    switch (knob)
    {
        case 0: return parameters.ceilingDb;
        case 1: return parameters.thresholdDb;
        case 2: return parameters.ratio;
        case 3: return parameters.attackMs;
        case 4: return parameters.releaseMs;
        case 5: return parameters.lookAheadMs;
        default: return 0.0;
    }
}

void LimiterView::applyKnobValue (int knob, double value)
{
    const auto minimum = getKnobMinimum (knob);
    const auto maximum = getKnobMaximum (knob);

    if (value < minimum)
        value = minimum;
    else if (value > maximum)
        value = maximum;

    switch (knob)
    {
        case 0: owner.setCeilingDb (static_cast<float> (value)); break;
        case 1: owner.setThresholdDb (static_cast<float> (value)); break;
        case 2: owner.setRatio (static_cast<float> (value)); break;
        case 3: owner.setAttackMs (static_cast<float> (value)); break;
        case 4: owner.setReleaseMs (static_cast<float> (value)); break;
        case 5: owner.setLookAheadMs (static_cast<float> (value)); break;
        default: break;
    }
}

void LimiterView::resetKnob (int knob)
{
    applyKnobValue (knob, getKnobDefault (knob));
}

//==============================================================================
void LimiterView::handleMouseDown (int x, int y, bool doubleClick)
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

        case HitType::darkVu:
            owner.setDarkVuMeter (! owner.getDarkVuMeter());
            InvalidateRect (window, nullptr, FALSE);
            break;

        case HitType::compressor:
            owner.setCompressorEnabled (! owner.getCompressorEnabled());
            InvalidateRect (window, nullptr, FALSE);
            break;

        case HitType::none:
        default:
            break;
    }
}

void LimiterView::handleMouseMove (int x, int y, bool shiftDown)
{
    (void) x;

    if (! dragging || dragKnob < 0)
        return;

    const auto range = getKnobMaximum (dragKnob) - getKnobMinimum (dragKnob);
    const auto sensitivity = dragSensitivity * (shiftDown ? 0.1 : 1.0);
    const auto delta = static_cast<double> (dragStartY - y) / 200.0 * range * sensitivity;

    applyKnobValue (dragKnob, dragStartValue + delta);
    InvalidateRect (window, nullptr, FALSE);
}

void LimiterView::handleMouseUp()
{
    if (dragging)
    {
        dragging = false;
        dragKnob = -1;
        ReleaseCapture();
    }
}

} // namespace lm
} // namespace minimixer
