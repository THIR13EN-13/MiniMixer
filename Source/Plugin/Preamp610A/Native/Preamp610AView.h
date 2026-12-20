#pragma once

#include "Preamp610ANative.h"
#include "public.sdk/source/common/pluginview.h"

#include <windows.h>
#include <gdiplus.h>

#include <array>

namespace minimixer {
namespace preamp610a {

class Preamp610AView final : public Steinberg::CPluginView
{
public:
    explicit Preamp610AView(Preamp610APlugin& plugin);
    ~Preamp610AView() override;

    Steinberg::tresult PLUGIN_API isPlatformTypeSupported(Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API attached(void* parent, Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API removed() SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canResize() SMTG_OVERRIDE { return Steinberg::kResultFalse; }

    enum class Hit { none, inputSelect, inputPad, inputGain, polarity, lowEq, highEq, level, output, power };

private:
    struct Rect { int x = 0, y = 0, w = 0, h = 0; bool contains(int px, int py) const; };

    Preamp610APlugin& owner;
    HWND window = nullptr;
    bool dragging = false;
    Hit dragHit = Hit::none;
    int dragStartY = 0;
    double dragStartValue = 0.0;
    std::array<Rect, 5> knobRects {};
    Rect inputSelectRect, inputPadRect, polarityRect, powerRect;

    void createWindow(HWND parent);
    void destroyWindow();
    void layout();
    Hit hitTest(int x, int y) const;
    void paint(HDC dc);
    void drawText(Gdiplus::Graphics& g, const wchar_t* text, const Rect& area, float size,
                  Gdiplus::Color color, bool bold = false) const;
    void drawKnob(Gdiplus::Graphics& g, const Rect& area, const wchar_t* label,
                  const wchar_t* value, double normalized, bool enabled) const;
    void drawButton(Gdiplus::Graphics& g, const Rect& area, const wchar_t* text, bool active) const;
    void handleMouseDown(int x, int y, bool doubleClick);
    void handleMouseMove(int y, bool fine);
    void handleMouseUp();
    void adjust(Hit hit, double value, bool gesture);
    double valueFor(Hit hit) const;
    void reset(Hit hit);
    LRESULT handleMessage(UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
#ifdef PREAMP610A_UI_TESTING
public:
    void paintForTesting(HDC dc) { paint(dc); }
#endif
};

} // namespace preamp610a
} // namespace minimixer
