#include "Preamp610AView.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#pragma comment(lib, "gdiplus.lib")

namespace minimixer {
namespace preamp610a {
namespace {

constexpr int width = 760;
constexpr int height = 390;
constexpr double pi = 3.14159265358979323846;
ULONG_PTR gdiToken = 0;

void ensureGdiplus()
{
    if (gdiToken == 0)
    {
        Gdiplus::GdiplusStartupInput input;
        Gdiplus::GdiplusStartup(&gdiToken, &input, nullptr);
    }
}

Gdiplus::Color color(unsigned argb)
{
    return Gdiplus::Color(static_cast<BYTE>(argb >> 24), static_cast<BYTE>(argb >> 16),
                          static_cast<BYTE>(argb >> 8), static_cast<BYTE>(argb));
}

Steinberg::Vst::ParamID idFor(Preamp610AView::Hit hit)
{
    using Hit = Preamp610AView::Hit;
    switch (hit)
    {
        case Hit::inputSelect: return pidInputSelect;
        case Hit::inputPad: return pidInputPad;
        case Hit::inputGain: return pidInputGain;
        case Hit::polarity: return pidPolarity;
        case Hit::lowEq: return pidLowEq;
        case Hit::highEq: return pidHighEq;
        case Hit::level: return pidLevel;
        case Hit::output: return pidOutput;
        case Hit::power: return pidPower;
        default: return 0;
    }
}

} // namespace

bool Preamp610AView::Rect::contains(int px, int py) const
{
    return px >= x && px < x + w && py >= y && py < y + h;
}

Preamp610AView::Preamp610AView(Preamp610APlugin& plugin) : owner(plugin)
{
    ensureGdiplus();
    Steinberg::ViewRect size(0, 0, width, height);
    setRect(size);
}

Preamp610AView::~Preamp610AView() { destroyWindow(); }

Steinberg::tresult PLUGIN_API Preamp610AView::isPlatformTypeSupported(Steinberg::FIDString type)
{
    return type != nullptr && std::strcmp(type, Steinberg::kPlatformTypeHWND) == 0
         ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API Preamp610AView::attached(void* parent, Steinberg::FIDString type)
{
    if (parent == nullptr || window != nullptr || isPlatformTypeSupported(type) != Steinberg::kResultTrue)
        return Steinberg::kResultFalse;
    createWindow(static_cast<HWND>(parent));
    return window != nullptr ? Steinberg::kResultOk : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API Preamp610AView::removed()
{
    destroyWindow();
    return Steinberg::kResultOk;
}

void Preamp610AView::createWindow(HWND parent)
{
    static bool registered = false;
    constexpr auto className = L"MiniMixer610AView";
    if (!registered)
    {
        WNDCLASSEXW wc {};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = &Preamp610AView::windowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = className;
        if (RegisterClassExW(&wc) == 0) return;
        registered = true;
    }
    window = CreateWindowExW(0, className, L"Mini 610 A", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                             0, 0, width, height, parent, nullptr,
                             GetModuleHandleW(nullptr), this);
    layout();
}

void Preamp610AView::destroyWindow()
{
    if (window != nullptr) DestroyWindow(window);
    window = nullptr;
    dragging = false;
    dragHit = Hit::none;
}

LRESULT CALLBACK Preamp610AView::windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_NCCREATE)
    {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    if (auto* view = reinterpret_cast<Preamp610AView*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)))
        return view->handleMessage(message, wParam, lParam);
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT Preamp610AView::handleMessage(UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
        case WM_ERASEBKGND: return 1;
        case WM_PAINT:
        {
            PAINTSTRUCT ps {};
            const HDC dc = BeginPaint(window, &ps);

            // 双缓冲：拖动旋钮/滚轮时 adjust() 会高频整窗失效，若直接在屏幕 DC
            // 上做 GDI+ 抗锯齿整帧绘制，清屏与各图元的中间帧可见，表现为调参时
            // 面板持续闪烁。先渲染到内存位图再一次 BitBlt 上屏（与 FET1176 同方案）。
            RECT client {};
            GetClientRect(window, &client);
            const int bufferWidth = client.right - client.left;
            const int bufferHeight = client.bottom - client.top;

            if (bufferWidth > 0 && bufferHeight > 0)
            {
                HDC memoryDc = CreateCompatibleDC(dc);
                HBITMAP memoryBitmap = CreateCompatibleBitmap(dc, bufferWidth, bufferHeight);
                const auto previousBitmap = SelectObject(memoryDc, memoryBitmap);

                paint(memoryDc);

                BitBlt(dc, 0, 0, bufferWidth, bufferHeight, memoryDc, 0, 0, SRCCOPY);

                SelectObject(memoryDc, previousBitmap);
                DeleteObject(memoryBitmap);
                DeleteDC(memoryDc);
            }

            EndPaint(window, &ps);
            return 0;
        }
        case WM_LBUTTONDOWN:
            SetFocus(window);
            handleMouseDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), false);
            return 0;
        case WM_LBUTTONDBLCLK:
            handleMouseDown(GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), true);
            return 0;
        case WM_MOUSEMOVE:
            if (dragging) handleMouseMove(GET_Y_LPARAM(lParam), (wParam & MK_SHIFT) != 0);
            return 0;
        case WM_LBUTTONUP:
            handleMouseUp();
            return 0;
        case WM_MOUSEWHEEL:
        {
            POINT p { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ScreenToClient(window, &p);
            const auto hit = hitTest(p.x, p.y);
            const auto id = idFor(hit);
            if (id != 0)
            {
                const int steps = id == pidInputGain ? 2 : (id == pidLowEq ? 2 : (id == pidHighEq ? 3 : 0));
                const double delta = steps > 0 ? 1.0 / steps : 0.025;
                adjust(hit, valueFor(hit) + (GET_WHEEL_DELTA_WPARAM(wParam) > 0 ? delta : -delta), true);
            }
            return 0;
        }
        case WM_SETCURSOR:
        {
            POINT p {};
            GetCursorPos(&p);
            ScreenToClient(window, &p);
            SetCursor(LoadCursorW(nullptr, hitTest(p.x, p.y) == Hit::none ? IDC_ARROW : IDC_HAND));
            return TRUE;
        }
        case WM_DESTROY: window = nullptr; return 0;
        default: break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

void Preamp610AView::layout()
{
    const int y = 137;
    const int knobWidth = 126;
    const int startX = 30;
    const int spacing = 143;
    for (int i = 0; i < 5; ++i)
        knobRects[i] = { startX + i * spacing, y, knobWidth, 174 };
    inputSelectRect = { 36, 60, 108, 29 };
    inputPadRect = { 36, 93, 108, 19 };
    polarityRect = { 164, 65, 94, 34 };
    powerRect = { 630, 54, 92, 40 };
}

Preamp610AView::Hit Preamp610AView::hitTest(int x, int y) const
{
    if (inputSelectRect.contains(x, y)) return Hit::inputSelect;
    if (inputPadRect.contains(x, y)) return Hit::inputPad;
    if (polarityRect.contains(x, y)) return Hit::polarity;
    if (powerRect.contains(x, y)) return Hit::power;
    const Hit ids[5] { Hit::inputGain, Hit::lowEq, Hit::highEq, Hit::level, Hit::output };
    for (int i = 0; i < 5; ++i) if (knobRects[i].contains(x, y)) return ids[i];
    return Hit::none;
}

double Preamp610AView::valueFor(Hit hit) const
{
    const auto id = idFor(hit);
    return id == 0 ? 0.0 : owner.getParamNormalized(id);
}

void Preamp610AView::adjust(Hit hit, double value, bool gesture)
{
    const auto id = idFor(hit);
    if (id == 0) return;
    if (gesture) owner.beginParameterGesture(id);
    owner.setParameterFromEditor(id, std::max(0.0, std::min(1.0, value)));
    if (gesture) owner.endParameterGesture(id);
    InvalidateRect(window, nullptr, FALSE);
}

void Preamp610AView::reset(Hit hit)
{
    const auto id = idFor(hit);
    const double defaultValue = id == pidInputGain ? 0.0 : id == pidLowEq ? 0.5
        : id == pidHighEq ? 1.0 / 3.0 : id == pidLevel ? 0.380584716797
        : id == pidOutput ? 0.5 : id == pidPower ? 1.0 : 0.0;
    if (id != 0)
    {
        owner.beginParameterGesture(id);
        owner.setParameterFromEditor(id, defaultValue);
        owner.endParameterGesture(id);
        InvalidateRect(window, nullptr, FALSE);
    }
}

void Preamp610AView::handleMouseDown(int x, int y, bool doubleClick)
{
    const auto hit = hitTest(x, y);
    if (hit == Hit::none) return;
    SetCapture(window);
    if (doubleClick) { reset(hit); return; }
    if (hit == Hit::inputSelect || hit == Hit::inputPad || hit == Hit::polarity || hit == Hit::power)
    {
        adjust(hit, valueFor(hit) < 0.5 ? 1.0 : 0.0, true);
        dragging = false;
        return;
    }
    dragging = true;
    dragHit = hit;
    dragStartY = y;
    dragStartValue = valueFor(hit);
    owner.beginParameterGesture(idFor(hit));
}

void Preamp610AView::handleMouseMove(int y, bool fine)
{
    if (!dragging) return;
    const double sensitivity = fine ? 0.0008 : 0.004;
    adjust(dragHit, dragStartValue + (dragStartY - y) * sensitivity, false);
}

void Preamp610AView::handleMouseUp()
{
    if (dragging) owner.endParameterGesture(idFor(dragHit));
    dragging = false;
    dragHit = Hit::none;
    ReleaseCapture();
}

void Preamp610AView::drawText(Gdiplus::Graphics& g, const wchar_t* text, const Rect& area,
                              float size, Gdiplus::Color color, bool bold) const
{
    Gdiplus::FontFamily family(L"Segoe UI");
    Gdiplus::Font font(&family, size, bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                       Gdiplus::UnitPixel);
    Gdiplus::SolidBrush brush(color);
    Gdiplus::StringFormat format;
    format.SetAlignment(Gdiplus::StringAlignmentCenter);
    format.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    const Gdiplus::RectF rect(static_cast<Gdiplus::REAL>(area.x), static_cast<Gdiplus::REAL>(area.y),
                              static_cast<Gdiplus::REAL>(area.w), static_cast<Gdiplus::REAL>(area.h));
    g.DrawString(text, -1, &font, rect, &format, &brush);
}

void Preamp610AView::drawKnob(Gdiplus::Graphics& g, const Rect& area, const wchar_t* label,
                              const wchar_t* value, double normalized, bool enabled) const
{
    drawText(g, label, { area.x, area.y, area.w, 25 }, 13, color(0xFFB8B4AA), true);
    const int diameter = 82;
    const int cx = area.x + area.w / 2;
    const int cy = area.y + 75;
    const Gdiplus::Rect outer(cx - diameter / 2, cy - diameter / 2, diameter, diameter);
    Gdiplus::SolidBrush body(enabled ? color(0xFF2B2A27) : color(0xFF1B1B1A));
    Gdiplus::Pen rim(color(0xFF48453E), 1.5f);
    g.FillEllipse(&body, outer);
    g.DrawEllipse(&rim, outer);

    const double angle = (-135.0 + 270.0 * normalized) * pi / 180.0;
    const float x1 = static_cast<float>(cx + std::sin(angle) * 24.0);
    const float y1 = static_cast<float>(cy - std::cos(angle) * 24.0);
    const float x2 = static_cast<float>(cx + std::sin(angle) * 34.0);
    const float y2 = static_cast<float>(cy - std::cos(angle) * 34.0);
    Gdiplus::Pen indicator(enabled ? color(0xFFE2D8C2) : color(0xFF66625A), 3.0f);
    g.DrawLine(&indicator, x1, y1, x2, y2);
    drawText(g, value, { area.x, area.y + 121, area.w, 25 }, 13,
             enabled ? color(0xFFE7E0D2) : color(0xFF6F6B63));
}

void Preamp610AView::drawButton(Gdiplus::Graphics& g, const Rect& area, const wchar_t* text, bool active) const
{
    Gdiplus::SolidBrush brush(active ? color(0xFFD7C9AA) : color(0xFF24231F));
    Gdiplus::Pen border(color(0xFF555047), 1.0f);
    g.FillRectangle(&brush, area.x, area.y, area.w, area.h);
    g.DrawRectangle(&border, area.x, area.y, area.w - 1, area.h - 1);
    drawText(g, text, area, 12, active ? color(0xFF171713) : color(0xFFB7B0A2), true);
}

void Preamp610AView::paint(HDC dc)
{
    RECT client {};
    GetClientRect(window, &client);
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::SolidBrush background(color(0xFF171714));
    g.FillRectangle(&background, 0, 0, client.right, client.bottom);
    Gdiplus::SolidBrush header(color(0xFF201F1B));
    g.FillRectangle(&header, 0, 0, width, 116);

    drawText(g, L"MINI 610 A", { 30, 20, 330, 34 }, 25, color(0xFFE5DDCC), true);
    drawText(g, L"TUBE PREAMP & EQ", { 278, 70, 300, 20 }, 10, color(0xFF8F887A));
    const bool micSelected = owner.getParamNormalized(pidInputSelect) >= 0.5;
    drawButton(g, inputSelectRect, micSelected ? L"MIC" : L"LINE", micSelected);
    const bool padActive = owner.getParamNormalized(pidInputPad) >= 0.5;
    drawButton(g, inputPadRect, padActive ? L"PAD -20 dB" : L"PAD OFF", micSelected && padActive);
    drawButton(g, polarityRect, owner.getParamNormalized(pidPolarity) >= 0.5 ? L"Ø 180" : L"Ø 0",
               owner.getParamNormalized(pidPolarity) >= 0.5);
    drawButton(g, powerRect, owner.getParamNormalized(pidPower) < 0.5 ? L"POWER OFF" : L"POWER ON",
               owner.getParamNormalized(pidPower) >= 0.5);

    const wchar_t* labels[5] { L"INPUT GAIN", L"LOW EQ", L"HIGH EQ", L"LEVEL", L"OUTPUT" };
    wchar_t values[5][32] {};
    for (int i = 0; i < 5; ++i)
    {
        const Steinberg::Vst::ParamID id = i == 0 ? pidInputGain : i == 1 ? pidLowEq
            : i == 2 ? pidHighEq : i == 3 ? pidLevel : pidOutput;
        Steinberg::Vst::String128 text {};
        owner.getParamStringByValue(id, owner.getParamNormalized(id), text);
        int length = 0;
        for (; length < 31 && text[length] != 0; ++length) values[i][length] = text[length];
        values[i][length] = 0;
        drawKnob(g, knobRects[i], labels[i], values[i], owner.getParamNormalized(id),
                 owner.getParamNormalized(pidPower) >= 0.5);
    }
    drawText(g, L"LO / OFF / HI", { 30, 330, 126, 20 }, 10, color(0xFF777165));
    drawText(g, L"100 Hz SHELF", { 173, 330, 126, 20 }, 10, color(0xFF777165));
    drawText(g, L"10 kHz SHELF", { 316, 330, 126, 20 }, 10, color(0xFF777165));
    drawText(g, L"DRAG · WHEEL · DOUBLE-CLICK RESET", { 30, 360, 700, 18 }, 10, color(0xFF625E55));
}

} // namespace preamp610a
} // namespace minimixer
