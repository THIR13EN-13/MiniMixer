#include "SubHarmonicView.h"

#include <windowsx.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#pragma comment(lib, "gdiplus.lib")

namespace minimixer
{
namespace subharmonic
{

namespace
{
constexpr Gdiplus::ARGB colourBackground = 0xFF111111u;
constexpr Gdiplus::ARGB colourSurface = 0xFF1A1A1Au;
constexpr Gdiplus::ARGB colourRowAlt = 0xFF202020u;
constexpr Gdiplus::ARGB colourElevated = 0xFF2B2B2Bu;
constexpr Gdiplus::ARGB colourBorder = 0xFF3A3A3Au;
constexpr Gdiplus::ARGB colourText = 0xFFE6E6E6u;
constexpr Gdiplus::ARGB colourMuted = 0xFF969696u;
constexpr Gdiplus::ARGB colourAccent = 0xFFC8C8C8u;

constexpr int viewWidth = 720;
constexpr int viewHeight = 590;
constexpr int headerHeight = 82;
constexpr int rowHeight = 38;
constexpr int listTop = 126;

/** 每页的参数 ID；新增参数只需加入对应分组。 */
const std::array<std::vector<int>, 4> pages {{
    {
        paramMix, paramOutputDb, paramDetectorLevel, paramSubOnly,
        paramDryDb, paramStereoCross, paramSmoothingMs
    },
    {
        paramDetectorHpFreq, paramDetectorHpQ, paramDetectorLpFreq,
        paramDetectorLpQ, paramTiltFreq, paramTiltQ, paramTiltGainDb
    },
    {
        paramAttackMs, paramReleaseMs, paramSilenceThreshold,
        paramActiveThreshold, paramTriggerThreshold, paramMinFreq,
        paramMaxFreq, paramPitchSmoothingMs, paramInitialFreq,
        paramResetOnSilence
    },
    {
        paramTone1Ratio, paramTone2Ratio, paramTone1Level, paramTone2Level,
        paramOutputHpFreq, paramOutputHpQ, paramCleanLpFreq, paramCleanLpQ,
        paramSynthGainDb, paramLimiterEnabled, paramLimitStart,
        paramLimitCeiling, paramCompDepthDb, paramCompFollow, paramCompCurve
    }
}};

const std::array<const wchar_t*, 4> pageNames {
    L"主要", L"检测滤波", L"包络 / 测频", L"振荡 / 输出"
};

const std::array<const wchar_t*, paramCount> parameterNames {
    L"SUB 生成量", L"总输出电平", L"检测输入电平", L"仅输出 SUB",
    L"干声电平", L"左右 SUB 交叉量", L"输出参数平滑时间",
    L"检测高通频率", L"检测高通 Q", L"检测低通频率",
    L"检测低通 Q", L"低频倾斜频率", L"低频倾斜 Q", L"低频倾斜增益",
    L"包络起音时间", L"包络释放时间", L"静音门限", L"激活门限",
    L"施密特触发门限", L"最低检测频率", L"最高检测频率",
    L"音高平滑时间", L"初始振荡频率", L"静音重置相位",
    L"第一谐波比例", L"第二谐波比例", L"第一谐波电平", L"第二谐波电平",
    L"输出高通频率", L"输出高通 Q", L"清理低通频率", L"清理低通 Q",
    L"合成增益", L"软限幅器", L"限幅起点", L"限幅上限",
    L"平衡补偿深度", L"平衡补偿跟随", L"平衡补偿曲线"
};

/** 初始化 GDI+；进程内只启动一次。 */
void ensureGdiplus()
{
    static ULONG_PTR token = 0;
    if (token == 0)
    {
        Gdiplus::GdiplusStartupInput input;
        Gdiplus::GdiplusStartup (&token, &input, nullptr);
    }
}

/** ARGB 转 GDI+ Color。 */
Gdiplus::Color toColour (Gdiplus::ARGB argb)
{
    return Gdiplus::Color (static_cast<BYTE> ((argb >> 24) & 0xFF),
                           static_cast<BYTE> ((argb >> 16) & 0xFF),
                           static_cast<BYTE> ((argb >> 8) & 0xFF),
                           static_cast<BYTE> (argb & 0xFF));
}

/** 生成界面显示的参数值，保留足够精度用于小阈值。 */
std::wstring valueTextFor (int index, float value)
{
    const auto& spec = parameterSpec (index);
    wchar_t buffer[64] {};
    if (spec.stepCount > 0)
    {
        if (index == paramSubOnly)
            return value >= 0.5f ? L"仅 SUB" : L"混合";
        return value >= 0.5f ? L"开" : L"关";
    }

    if (spec.percent)
        std::swprintf (buffer, 64, L"%.*f%%", spec.decimals, value * 100.0f);
    else if (std::strcmp (spec.units, "dB") == 0)
        std::swprintf (buffer, 64, L"%.*f dB", spec.decimals, value);
    else if (std::strcmp (spec.units, "Hz") == 0)
        std::swprintf (buffer, 64, L"%.*f Hz", spec.decimals, value);
    else if (std::strcmp (spec.units, "ms") == 0)
        std::swprintf (buffer, 64, L"%.*f ms", spec.decimals, value);
    else if (std::strcmp (spec.units, "Q") == 0)
        std::swprintf (buffer, 64, L"Q %.*f", spec.decimals, value);
    else
        std::swprintf (buffer, 64, L"%.*f", spec.decimals, value);
    return buffer;
}
} // namespace

SubHarmonicView::SubHarmonicView (SubHarmonicPlugin& plugin) : owner (plugin)
{
    ensureGdiplus();
    Steinberg::ViewRect size (0, 0, viewWidth, viewHeight);
    setRect (size);
    for (int index = 0; index < paramCount; ++index)
        displayedValues[static_cast<std::size_t> (index)] = owner.getParameterPlain (index);
}

SubHarmonicView::~SubHarmonicView()
{
    destroyWindow();
}

Steinberg::tresult PLUGIN_API SubHarmonicView::isPlatformTypeSupported (
    Steinberg::FIDString type)
{
    return type != nullptr && std::strcmp (type, Steinberg::kPlatformTypeHWND) == 0
               ? Steinberg::kResultTrue
               : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API SubHarmonicView::attached (void* parent,
                                                         Steinberg::FIDString type)
{
    if (parent == nullptr || window != nullptr
        || isPlatformTypeSupported (type) != Steinberg::kResultTrue)
        return Steinberg::kResultFalse;
    systemWindow = parent;
    createWindow (static_cast<HWND> (parent));
    return window != nullptr ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API SubHarmonicView::removed()
{
    destroyWindow();
    systemWindow = nullptr;
    return Steinberg::kResultTrue;
}

void SubHarmonicView::createWindow (HWND parent)
{
    static bool classRegistered = false;
    constexpr auto* className = L"MiniMixerSubHarmonicView";

    if (! classRegistered)
    {
        WNDCLASSEXW windowClass {};
        windowClass.cbSize = sizeof (windowClass);
        windowClass.style = CS_DBLCLKS;
        windowClass.lpfnWndProc = &SubHarmonicView::windowProc;
        windowClass.hInstance = GetModuleHandleW (nullptr);
        windowClass.hCursor = LoadCursorW (nullptr, IDC_ARROW);
        windowClass.lpszClassName = className;
        RegisterClassExW (&windowClass);
        classRegistered = true;
    }

    editFont = CreateFontW (-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                            CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");

    window = CreateWindowExW (
        0, className, L"SUB Harmonic",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
        0, 0, viewWidth, viewHeight, parent, nullptr, GetModuleHandleW (nullptr), this);
    SetTimer (window, 1, 40, nullptr);
    layout();
}

void SubHarmonicView::destroyWindow()
{
    finishTextEdit (false);
    if (gestureActive && dragIndex >= 0)
        owner.endParameterGesture (dragIndex);
    gestureActive = false;
    dragging = false;

    if (window != nullptr)
    {
        KillTimer (window, 1);
        DestroyWindow (window);
        window = nullptr;
    }
    if (editFont != nullptr)
    {
        DeleteObject (editFont);
        editFont = nullptr;
    }
}

LRESULT CALLBACK SubHarmonicView::windowProc (HWND hwnd, UINT message,
                                              WPARAM wParam, LPARAM lParam)
{
    if (message == WM_NCCREATE)
    {
        auto* createStruct = reinterpret_cast<CREATESTRUCTW*> (lParam);
        SetWindowLongPtrW (hwnd, GWLP_USERDATA,
                           reinterpret_cast<LONG_PTR> (createStruct->lpCreateParams));
        return TRUE;
    }
    if (auto* view = reinterpret_cast<SubHarmonicView*> (
            GetWindowLongPtrW (hwnd, GWLP_USERDATA)))
        return view->handleMessage (message, wParam, lParam);
    return DefWindowProcW (hwnd, message, wParam, lParam);
}

LRESULT SubHarmonicView::handleMessage (UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT:
        {
            PAINTSTRUCT paintStruct {};
            const auto dc = BeginPaint (window, &paintStruct);

            // 先在兼容位图中完成整帧 GDI+ 绘制，再一次性 BitBlt，
            // 避免拖滑杆时背景和文字直接在屏幕 DC 上交替出现。
            RECT client {};
            GetClientRect (window, &client);
            const auto width = client.right - client.left;
            const auto height = client.bottom - client.top;
            if (width > 0 && height > 0)
            {
                auto* memoryDC = CreateCompatibleDC (dc);
                auto* bitmap = CreateCompatibleBitmap (dc, width, height);
                auto* oldBitmap = static_cast<HBITMAP> (SelectObject (memoryDC, bitmap));
                paint (memoryDC);
                const auto& update = paintStruct.rcPaint;
                BitBlt (dc, update.left, update.top,
                        update.right - update.left, update.bottom - update.top,
                        memoryDC, update.left, update.top, SRCCOPY);
                SelectObject (memoryDC, oldBitmap);
                DeleteObject (bitmap);
                DeleteDC (memoryDC);
            }

            EndPaint (window, &paintStruct);
            return 0;
        }

        case WM_SIZE:
            InvalidateRect (window, nullptr, FALSE);
            return 0;

        case WM_TIMER:
        {
            for (int index = 0; index < paramCount; ++index)
            {
                const auto current = owner.getParameterPlain (index);
                auto& displayed = displayedValues[static_cast<std::size_t> (index)];
                if (std::abs (current - displayed) > 1.0e-7f)
                {
                    displayed = current;
                    invalidateParameterRow (index);
                }
            }
            return 0;
        }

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
            handleWheel (GET_WHEEL_DELTA_WPARAM (wParam), point.x, point.y,
                         (wParam & MK_SHIFT) != 0);
            return 0;
        }

        case WM_SETCURSOR:
        {
            POINT point {};
            GetCursorPos (&point);
            ScreenToClient (window, &point);
            const auto hit = hitTest (point.x, point.y);
            const auto cursor = hit.type == HitType::slider ? IDC_SIZEWE
                                : hit.type == HitType::value ? IDC_IBEAM
                                : IDC_ARROW;
            SetCursor (LoadCursorW (nullptr, cursor));
            return TRUE;
        }

        case WM_DESTROY:
            window = nullptr;
            valueEdit = nullptr;
            return 0;

        default:
            break;
    }
    return DefWindowProcW (window, message, wParam, lParam);
}

void SubHarmonicView::layout()
{
    const int margin = 18;
    const int tabGap = 8;
    const int tabWidth = (viewWidth - margin * 2 - tabGap * 3) / 4;
    for (int page = 0; page < 4; ++page)
        tabRects[static_cast<std::size_t> (page)] = {
            margin + page * (tabWidth + tabGap), 72, tabWidth, 34
        };

    for (int index = 0; index < paramCount; ++index)
    {
        rowRects[static_cast<std::size_t> (index)] = { 0, 0, 0, 0 };
        sliderRects[static_cast<std::size_t> (index)] = { 0, 0, 0, 0 };
        valueRects[static_cast<std::size_t> (index)] = { 0, 0, 0, 0 };
    }

    const auto& ids = pages[static_cast<std::size_t> (activePage)];
    const auto rowPitch = ids.size() > 11 ? 29 : rowHeight;
    for (int row = 0; row < static_cast<int> (ids.size()); ++row)
    {
        const auto index = ids[static_cast<std::size_t> (row)];
        const auto y = listTop + row * rowPitch;
        rowRects[static_cast<std::size_t> (index)] = {
            margin, y, viewWidth - margin * 2, rowPitch - 3
        };
        sliderRects[static_cast<std::size_t> (index)] = {
            262, y + (rowPitch - 16) / 2, 270, 16
        };
        valueRects[static_cast<std::size_t> (index)] = {
            548, y + (rowPitch - 25) / 2, 150, 25
        };
    }
}

bool SubHarmonicView::isVisibleOnActivePage (int index) const
{
    if (index < 0 || index >= paramCount)
        return false;
    const auto& ids = pages[static_cast<std::size_t> (activePage)];
    for (const auto id : ids)
        if (id == index)
            return true;
    return false;
}

SubHarmonicView::Hit SubHarmonicView::hitTest (int x, int y) const
{
    for (int page = 0; page < 4; ++page)
        if (tabRects[static_cast<std::size_t> (page)].contains (x, y))
            return { HitType::tab, -1, page };

    for (int index = 0; index < paramCount; ++index)
    {
        if (! isVisibleOnActivePage (index))
            continue;
        if (valueRects[static_cast<std::size_t> (index)].contains (x, y))
            return { HitType::value, index, activePage };
        if (sliderRects[static_cast<std::size_t> (index)].contains (x, y))
            return { HitType::slider, index, activePage };
    }
    return {};
}

void SubHarmonicView::handleMouseDown (int x, int y, bool doubleClick)
{
    const auto hit = hitTest (x, y);
    if (hit.type == HitType::tab)
    {
        finishTextEdit (true);
        activePage = hit.page;
        layout();
        InvalidateRect (window, nullptr, FALSE);
        return;
    }

    if (hit.type == HitType::value)
    {
        if (doubleClick)
            beginTextEdit (hit.index);
        return;
    }

    if (hit.type != HitType::slider)
        return;

    const auto index = hit.index;
    const auto& spec = parameterSpec (index);
    if (spec.stepCount > 0)
    {
        const auto enabled = owner.getParameterPlain (index) >= 0.5f;
        owner.beginParameterGesture (index);
        applyParameter (index, enabled ? spec.minimum : spec.maximum);
        owner.endParameterGesture (index);
        return;
    }

    if (doubleClick)
    {
        resetParameter (index);
        return;
    }

    finishTextEdit (true);
    dragging = true;
    gestureActive = true;
    dragIndex = index;
    dragStartX = x;
    dragStartValue = owner.getParameterPlain (index);
    owner.beginParameterGesture (index);

    const auto area = sliderRects[static_cast<std::size_t> (index)];
    if (! doubleClick)
    {
        const auto normalized = static_cast<double> (x - area.x)
                                / static_cast<double> (area.w);
        applyNormalized (index, normalized);
        dragStartValue = owner.getParameterPlain (index);
        dragStartX = x;
    }
    SetCapture (window);
}

void SubHarmonicView::handleMouseMove (int x, int y, bool shiftDown)
{
    (void) y;
    if (! dragging || dragIndex < 0)
        return;

    const auto& area = sliderRects[static_cast<std::size_t> (dragIndex)];
    const auto pixels = static_cast<float> (x - dragStartX);
    if (shiftDown)
    {
        const auto& spec = parameterSpec (dragIndex);
        const auto range = spec.maximum - spec.minimum;
        applyParameter (dragIndex, dragStartValue
                                   + pixels / static_cast<float> (area.w) * range * 0.1f);
    }
    else
    {
        const auto startNormalized = parameterToNormalized (dragIndex, dragStartValue);
        applyNormalized (dragIndex, startNormalized
                                    + static_cast<double> (pixels) / area.w);
    }
}

void SubHarmonicView::handleMouseUp()
{
    if (! dragging)
        return;
    dragging = false;
    ReleaseCapture();
    if (gestureActive && dragIndex >= 0)
        owner.endParameterGesture (dragIndex);
    gestureActive = false;
    dragIndex = -1;
}

void SubHarmonicView::handleWheel (int delta, int x, int y, bool shiftDown)
{
    const auto hit = hitTest (x, y);
    if (hit.type != HitType::slider && hit.type != HitType::value)
        return;

    const auto index = hit.index;
    const auto& spec = parameterSpec (index);
    if (spec.stepCount > 0)
    {
        if (delta == 0)
            return;
        owner.beginParameterGesture (index);
        applyParameter (index, owner.getParameterPlain (index) >= 0.5f
                                   ? spec.minimum : spec.maximum);
        owner.endParameterGesture (index);
        return;
    }

    const auto current = parameterToNormalized (index, owner.getParameterPlain (index));
    const auto increments = shiftDown ? 0.002 : 0.01;
    const auto direction = delta > 0 ? 1.0 : -1.0;
    owner.beginParameterGesture (index);
    applyNormalized (index, current + direction * increments);
    owner.endParameterGesture (index);
}

void SubHarmonicView::applyParameter (int index, float value)
{
    if (index < 0 || index >= paramCount)
        return;
    owner.setParameterFromEditor (index, value);
    displayedValues[static_cast<std::size_t> (index)] = owner.getParameterPlain (index);
    invalidateParameterRow (index);
}

void SubHarmonicView::invalidateParameterRow (int index)
{
    if (window == nullptr || ! isVisibleOnActivePage (index))
        return;
    const auto row = rowRects[static_cast<std::size_t> (index)];
    RECT update { row.x, row.y, row.x + row.w, row.y + row.h };
    InvalidateRect (window, &update, FALSE);
}

void SubHarmonicView::applyNormalized (int index, double normalized)
{
    applyParameter (index, parameterFromNormalized (index, normalized));
}

void SubHarmonicView::resetParameter (int index)
{
    if (index < 0 || index >= paramCount)
        return;
    owner.beginParameterGesture (index);
    applyParameter (index, parameterSpec (index).defaultValue);
    owner.endParameterGesture (index);
}

void SubHarmonicView::beginTextEdit (int index)
{
    if (! isVisibleOnActivePage (index))
        return;
    finishTextEdit (true);

    const auto area = valueRects[static_cast<std::size_t> (index)];
    valueEdit = CreateWindowExW (
        WS_EX_CLIENTEDGE, L"EDIT", L"",
        WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_RIGHT,
        area.x, area.y, area.w, area.h, window,
        reinterpret_cast<HMENU> (static_cast<INT_PTR> (index + 1)),
        GetModuleHandleW (nullptr), nullptr);
    if (valueEdit == nullptr)
        return;

    SendMessageW (valueEdit, WM_SETFONT, reinterpret_cast<WPARAM> (editFont), TRUE);
    const auto text = valueTextFor (index, owner.getParameterPlain (index));
    SetWindowTextW (valueEdit, text.c_str());
    SendMessageW (valueEdit, EM_SETSEL, 0, -1);
    originalEditProc = reinterpret_cast<WNDPROC> (SetWindowLongPtrW (
        valueEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR> (&SubHarmonicView::editProc)));
    SetWindowLongPtrW (valueEdit, GWLP_USERDATA, reinterpret_cast<LONG_PTR> (this));
    SetFocus (valueEdit);
}

void SubHarmonicView::finishTextEdit (bool commit)
{
    if (valueEdit == nullptr)
        return;

    if (commit)
        commitTextEdit();

    const auto edit = valueEdit;
    valueEdit = nullptr;
    if (originalEditProc != nullptr)
        SetWindowLongPtrW (edit, GWLP_WNDPROC,
                           reinterpret_cast<LONG_PTR> (originalEditProc));
    originalEditProc = nullptr;
    DestroyWindow (edit);
    SetFocus (window);
    InvalidateRect (window, nullptr, FALSE);
}

void SubHarmonicView::commitTextEdit()
{
    if (valueEdit == nullptr)
        return;
    const auto index = static_cast<int> (GetDlgCtrlID (valueEdit)) - 1;
    if (index < 0 || index >= paramCount)
        return;

    wchar_t wide[64] {};
    GetWindowTextW (valueEdit, wide, 63);
    char narrow[64] {};
    int length = 0;
    for (; length < 63 && wide[length] != 0; ++length)
        narrow[length] = wide[length] < 128 ? static_cast<char> (wide[length]) : '?';

    const auto& spec = parameterSpec (index);

    // 跳过 "Q"、"Hz" 等前缀，直接提取用户输入或显示文本中的数值。
    const char* cursor = narrow;
    while (*cursor != 0 && *cursor != '-' && *cursor != '+'
           && *cursor != '.' && (*cursor < '0' || *cursor > '9'))
        ++cursor;

    char* end = nullptr;
    double plain = std::strtod (cursor, &end);
    if (end == cursor && spec.stepCount > 0)
    {
        plain = (wcsstr (wide, L"开") != nullptr
                 || wcsstr (wide, L"SUB") != nullptr
                 || wcsstr (wide, L"On") != nullptr) ? 1.0 : 0.0;
    }
    else if (spec.percent)
    {
        // 界面始终显示百分数，因此输入 40 或 40% 都表示 40%。
        plain *= 0.01;
    }

    owner.beginParameterGesture (index);
    applyParameter (index, static_cast<float> (plain));
    owner.endParameterGesture (index);
}

LRESULT CALLBACK SubHarmonicView::editProc (HWND hwnd, UINT message,
                                            WPARAM wParam, LPARAM lParam)
{
    auto* view = reinterpret_cast<SubHarmonicView*> (
        GetWindowLongPtrW (hwnd, GWLP_USERDATA));
    if (view != nullptr)
    {
        switch (message)
        {
            case WM_KEYDOWN:
                if (wParam == VK_RETURN)
                {
                    view->finishTextEdit (true);
                    return 0;
                }
                if (wParam == VK_ESCAPE)
                {
                    view->finishTextEdit (false);
                    return 0;
                }
                break;

            case WM_KILLFOCUS:
                if (view->valueEdit == hwnd)
                    view->finishTextEdit (true);
                return 0;

            default:
                break;
        }
        if (view->originalEditProc != nullptr)
            return CallWindowProcW (view->originalEditProc, hwnd, message, wParam, lParam);
    }
    return DefWindowProcW (hwnd, message, wParam, lParam);
}

void SubHarmonicView::paint (HDC dc)
{
    layout();
    Gdiplus::Graphics graphics (dc);
    graphics.SetSmoothingMode (Gdiplus::SmoothingModeAntiAlias);
    graphics.SetTextRenderingHint (Gdiplus::TextRenderingHintClearTypeGridFit);

    Gdiplus::SolidBrush background (toColour (colourBackground));
    graphics.FillRectangle (&background, 0, 0, viewWidth, viewHeight);

    drawText (graphics, L"SUB Harmonic", { 18, 10, 330, 34 },
              22.0f, colourText, true, false);
    drawText (graphics, L"全部参数可自动化 · 双击数值精确输入 · 双击滑杆复位",
              { 18, 42, 500, 22 }, 11.5f, colourMuted, false, false);

    drawTabs (graphics);

    const auto& ids = pages[static_cast<std::size_t> (activePage)];
    for (int row = 0; row < static_cast<int> (ids.size()); ++row)
    {
        const auto index = ids[static_cast<std::size_t> (row)];
        const auto rowRect = rowRects[static_cast<std::size_t> (index)];
        if (row % 2 == 1)
        {
            Gdiplus::SolidBrush brush (toColour (colourRowAlt));
            graphics.FillRectangle (&brush, rowRect.x, rowRect.y, rowRect.w, rowRect.h);
        }
        drawParameterRow (graphics, index);
    }
}

void SubHarmonicView::drawTabs (Gdiplus::Graphics& graphics) const
{
    for (int page = 0; page < 4; ++page)
    {
        const auto area = tabRects[static_cast<std::size_t> (page)];
        const bool active = page == activePage;
        Gdiplus::SolidBrush brush (toColour (active ? colourAccent : colourSurface));
        Gdiplus::Pen border (toColour (colourBorder), 1.0f);
        graphics.FillRectangle (&brush, area.x, area.y, area.w, area.h);
        graphics.DrawRectangle (&border, area.x, area.y, area.w, area.h);
        drawText (graphics, pageNames[static_cast<std::size_t> (page)], area,
                  13.0f, active ? colourBackground : colourText, active, true);
    }
}

void SubHarmonicView::drawParameterRow (Gdiplus::Graphics& graphics, int index) const
{
    const auto row = rowRects[static_cast<std::size_t> (index)];
    const auto slider = sliderRects[static_cast<std::size_t> (index)];
    const auto valueRect = valueRects[static_cast<std::size_t> (index)];
    const auto value = owner.getParameterPlain (index);

    drawText (graphics, parameterNames[static_cast<std::size_t> (index)],
              { row.x + 10, row.y, 240, row.h }, 12.5f, colourText, false, false);
    drawSlider (graphics, index, slider);

    if (valueEdit == nullptr || GetDlgCtrlID (valueEdit) != index + 1)
    {
        drawText (graphics, valueTextFor (index, value).c_str(), valueRect,
                  12.5f, colourText, true, true);
    }
}

void SubHarmonicView::drawSlider (Gdiplus::Graphics& graphics, int index,
                                  Rect area) const
{
    const auto& spec = parameterSpec (index);
    const auto value = owner.getParameterPlain (index);

    if (spec.stepCount > 0)
    {
        const bool enabled = value >= 0.5f;
        const int switchWidth = 50;
        const int switchX = area.x;
        const auto track = Rect { switchX, area.y - 1, switchWidth, area.h + 2 };
        Gdiplus::SolidBrush brush (toColour (enabled ? colourAccent : colourElevated));
        Gdiplus::Pen border (toColour (colourBorder), 1.0f);
        graphics.FillRectangle (&brush, track.x, track.y, track.w, track.h);
        graphics.DrawRectangle (&border, track.x, track.y, track.w, track.h);
        Gdiplus::SolidBrush knob (toColour (enabled ? colourBackground : colourMuted));
        graphics.FillRectangle (&knob, enabled ? track.x + track.w - 18 : track.x + 3,
                                track.y + 3, 15, track.h - 6);
        return;
    }

    const auto normalized = parameterToNormalized (index, value);
    const auto centerY = area.y + area.h / 2;
    Gdiplus::Pen trackPen (toColour (colourBorder), 4.0f);
    trackPen.SetStartCap (Gdiplus::LineCapRound);
    trackPen.SetEndCap (Gdiplus::LineCapRound);
    graphics.DrawLine (&trackPen, area.x, centerY, area.x + area.w, centerY);

    if (normalized > 0.001f)
    {
        Gdiplus::Pen valuePen (toColour (colourAccent), 4.0f);
        valuePen.SetStartCap (Gdiplus::LineCapRound);
        valuePen.SetEndCap (Gdiplus::LineCapRound);
        const auto valueEndX = static_cast<Gdiplus::REAL> (area.x)
                               + static_cast<Gdiplus::REAL> (area.w) * normalized;
        graphics.DrawLine (&valuePen, static_cast<Gdiplus::REAL> (area.x),
                           static_cast<Gdiplus::REAL> (centerY),
                           valueEndX, static_cast<Gdiplus::REAL> (centerY));
    }

    const auto knobX = area.x + static_cast<Gdiplus::REAL> (area.w * normalized);
    Gdiplus::SolidBrush knobBrush (toColour (colourText));
    graphics.FillEllipse (&knobBrush, knobX - 5.0f, centerY - 5.0f, 10.0f, 10.0f);
}

void SubHarmonicView::drawText (Gdiplus::Graphics& graphics, const wchar_t* text,
                                Rect area, float pixelSize, Gdiplus::ARGB colour,
                                bool bold, bool centred) const
{
    if (area.w <= 0 || area.h <= 0 || text == nullptr)
        return;
    Gdiplus::Font font (L"Microsoft YaHei UI", pixelSize,
                        bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                        Gdiplus::UnitPixel);
    Gdiplus::StringFormat format;
    format.SetAlignment (centred ? Gdiplus::StringAlignmentCenter
                                 : Gdiplus::StringAlignmentNear);
    format.SetLineAlignment (Gdiplus::StringAlignmentCenter);
    format.SetTrimming (Gdiplus::StringTrimmingEllipsisCharacter);
    format.SetFormatFlags (Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::SolidBrush brush (toColour (colour));
    Gdiplus::RectF rect (static_cast<Gdiplus::REAL> (area.x),
                         static_cast<Gdiplus::REAL> (area.y),
                         static_cast<Gdiplus::REAL> (area.w),
                         static_cast<Gdiplus::REAL> (area.h));
    graphics.DrawString (text, -1, &font, rect, &format, &brush);
}

} // namespace subharmonic
} // namespace minimixer
