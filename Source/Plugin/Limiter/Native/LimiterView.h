#pragma once

// Limiter & Compressor 的原生窗口编辑器：Win32 + GDI+，不依赖 JUCE。

#include "LimiterNative.h"

#include "public.sdk/source/common/pluginview.h"

#include <windows.h>
#include <gdiplus.h>

#include <array>

namespace minimixer
{
namespace lm
{

class LimiterView final  : public Steinberg::CPluginView
{
public:
    explicit LimiterView (LimiterPlugin& plugin);
    ~LimiterView() override;

    Steinberg::tresult PLUGIN_API isPlatformTypeSupported (Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API attached (void* parent, Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API removed () SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canResize () SMTG_OVERRIDE { return Steinberg::kResultFalse; }

private:
    struct Rect
    {
        int x = 0, y = 0, w = 0, h = 0;

        Rect inset (int amount) const { return { x + amount, y + amount, w - 2 * amount, h - 2 * amount }; }
        Rect top (int height) const { return { x, y, w, height }; }
        Rect bottom (int height) const { return { x, y + h - height, w, height }; }
        Rect left (int width) const { return { x, y, width, h }; }
        Rect withoutTop (int height) const { return { x, y + height, w, h - height }; }
        Rect withoutLeft (int width) const { return { x + width, y, w - width, h }; }
        Rect withCentre (const Rect& other) const
        {
            return { other.x + (other.w - w) / 2, other.y + (other.h - h) / 2, w, h };
        }
        bool contains (int px, int py) const
        {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };

    enum class HitType { none, knob, darkVu, compressor };

    struct Hit
    {
        HitType type = HitType::none;
        int index = 0;
    };

    LimiterPlugin& owner;

    HWND window = nullptr;
    Gdiplus::Bitmap* backBuffer = nullptr;
    bool dragging = false;
    int  dragKnob = -1;
    int  dragStartY = 0;
    double dragStartValue = 0.0;
    double dragSensitivity = 1.0;

    float displayedLevelDb = -60.0f;
    float displayedReductionDb = 0.0f;

    std::array<Rect, 6> knobRects {};
    Rect titleRect, meterRect, darkVuRect, compressorRect;

    void createWindow (HWND parent);
    void destroyWindow();

    void layout();
    Hit hitTest (int x, int y) const;

    void paint (HDC dc);
    void drawText (Gdiplus::Graphics& graphics, const wchar_t* text, Rect area, float pixelSize,
                   unsigned int colour, bool bold, bool centred) const;
    void drawKnob (Gdiplus::Graphics& graphics, Rect area, const wchar_t* name, const wchar_t* valueText,
                   double value, double minimum, double maximum, double neutral, bool enabled) const;
    void drawToggle (Gdiplus::Graphics& graphics, Rect area, const wchar_t* text, bool active) const;
    void drawMeter (Gdiplus::Graphics& graphics, Rect area, bool darkMode, float levelDb,
                    float reductionDb, float thresholdDb) const;

    void handleMouseDown (int x, int y, bool doubleClick);
    void handleMouseMove (int x, int y, bool shiftDown);
    void handleMouseUp();

    void handleTick();

    double getKnobValue (int knob) const;
    void   applyKnobValue (int knob, double value);
    void   resetKnob (int knob);

    double getKnobMinimum (int knob) const;
    double getKnobMaximum (int knob) const;
    double getKnobDefault (int knob) const;
    const wchar_t* getKnobName (int knob) const;

    LRESULT handleMessage (UINT message, WPARAM wParam, LPARAM lParam);

    static LRESULT CALLBACK windowProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

    LimiterView (const LimiterView&) = delete;
    LimiterView& operator= (const LimiterView&) = delete;
};

} // namespace lm
} // namespace minimixer
