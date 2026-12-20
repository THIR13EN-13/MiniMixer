#pragma once

#include "Fet1176Native.h"
#include "public.sdk/source/common/pluginview.h"

#include <windows.h>
#include <gdiplus.h>
#include <array>
#include <cstddef>

namespace minimixer {
namespace fet1176 {

// 面板绘制与几何回归共用；返回顺时针偏离 12 点的弧度。
double largeKnobAngleRadians (float normalizedValue);
double smallKnobAngleRadians (float normalizedValue);
void knobValueText (Steinberg::Vst::ParamID id, double normalizedValue,
                    wchar_t* destination, std::size_t capacity);
double vuScaleAngleRadians (double scalePosition);
double grNeedleAngleRadians (float gainReductionDb);
double level24NeedleAngleRadians (float levelDb);

class Fet1176View final : public Steinberg::CPluginView
{
public:
    static constexpr int editorWidth = 700;
    static constexpr int editorHeight = 175;

    explicit Fet1176View (Fet1176Plugin& plugin);
    ~Fet1176View() override;

    Steinberg::tresult PLUGIN_API isPlatformTypeSupported (Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API attached (void* parent, Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API removed() SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canResize() SMTG_OVERRIDE { return Steinberg::kResultFalse; }

private:
    struct Rect { int x = 0, y = 0, w = 0, h = 0;
        bool contains (int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    };
    enum class Hit { none, knob, ratio, meter, link };

    Fet1176Plugin& owner;
    HWND window = nullptr;
    std::array<Rect, 4> knobRects {};
    std::array<Rect, 5> ratioRects {};
    std::array<Rect, 4> meterRects {};
    Rect linkRect {};
    int draggingKnob = -1;
    Steinberg::Vst::ParamID dragParameter = 0;
    int dragLastY = 0;
    double dragValue = 0.0;
    bool gestureActive = false;
    int meterMode = 0; // 0=GR, 1=IN, 2=OUT, 3=OFF 旁通
    float grDisplay = 0.0f;
    float inDisplay = -60.0f;
    float outDisplay = -60.0f;

    void createWindow (HWND parent);
    void destroyWindow();
    void paint (HDC dc);
    void layout();
    Hit hitTest (int x, int y, int& index) const;
    bool knobContains (int index, int x, int y) const;
    void clickRatio (int index);
    void clickMeter (int index);
    void clickLink();
    void mouseDown (int x, int y, bool doubleClick);
    void mouseMove (int y, bool fine);
    void mouseUp (bool captureAlreadyLost = false);
    void wheelKnob (int index, int delta, bool fine);
    void tick();

    void text (Gdiplus::Graphics& g, const wchar_t* value, Rect area, float size,
               Gdiplus::ARGB color, bool bold = false, bool center = false) const;
    void knob (Gdiplus::Graphics& g, int index) const;
    void largeKnob (Gdiplus::Graphics& g, Rect area, float value, int index) const;
    void smallKnob (Gdiplus::Graphics& g, Rect area, float value, int index) const;
    void vuMeter (Gdiplus::Graphics& g, Rect area) const;
    void verticalKey (Gdiplus::Graphics& g, Rect area, bool active, bool off = false) const;
    LRESULT message (UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK windowProc (HWND, UINT, WPARAM, LPARAM);

    Fet1176View (const Fet1176View&) = delete;
    Fet1176View& operator= (const Fet1176View&) = delete;
};

} // namespace fet1176
} // namespace minimixer
