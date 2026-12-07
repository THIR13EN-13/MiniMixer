#pragma once

// Tone Generator 的原生窗口编辑器：Win32 + GDI+，不依赖 JUCE。

#include "ToneGeneratorNative.h"

#include "public.sdk/source/common/pluginview.h"

#include <windows.h>
#include <gdiplus.h>

#include <array>

namespace minimixer
{
namespace tg
{

class ToneGeneratorView final  : public Steinberg::CPluginView
{
public:
    explicit ToneGeneratorView (ToneGeneratorPlugin& plugin);
    ~ToneGeneratorView() override;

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
        Rect withoutTop (int height) const { return { x, y + height, w, h - height }; }
        Rect left (int width) const { return { x, y, width, h }; }
        Rect withoutLeft (int width) const { return { x + width, y, w - width, h }; }
        Rect centreWithWidth (int width) const
        {
            const auto newWidth = width < w ? width : w;
            return { x + (w - newWidth) / 2, y, newWidth, h };
        }
        bool contains (int px, int py) const
        {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };

    enum class HitType { none, knob, waveform, antialias, wobble, logSweep, power };

    struct Hit
    {
        HitType type = HitType::none;
        int index = 0;
    };

    ToneGeneratorPlugin& owner;

    HWND window = nullptr;
    bool dragging = false;
    int  dragKnob = -1;
    int  dragStartY = 0;
    double dragStartValue = 0.0;
    double dragSensitivity = 1.0;

    std::array<Rect, 5> knobRects {};
    std::array<Rect, 5> waveformRects {};
    Rect antialiasRect, wobbleRect, logSweepRect, powerRect, titleRect;
    std::array<Rect, 3> sectionRects {};

    void createWindow (HWND parent);
    void destroyWindow();

    void layout();
    Hit hitTest (int x, int y) const;

    void paint (HDC dc);
    void drawText (Gdiplus::Graphics& graphics, const wchar_t* text, Rect area, float pixelSize,
                   unsigned int colour, bool bold, bool centred) const;
    void drawKnob (Gdiplus::Graphics& graphics, Rect area, const wchar_t* name, const wchar_t* valueText,
                   double value, double minimum, double maximum, bool enabled) const;
    void drawButton (Gdiplus::Graphics& graphics, Rect area, const wchar_t* text,
                     bool active, bool enabled) const;
    void drawCheckBox (Gdiplus::Graphics& graphics, Rect area, const wchar_t* text,
                       bool active, bool enabled) const;

    void handleMouseDown (int x, int y, bool doubleClick);
    void handleMouseMove (int x, int y, bool shiftDown);
    void handleMouseUp();
    void handleRightClick (int x, int y);
    void applyKnobValue (int knob, double value);

    double getKnobValue (int knob) const;
    void   resetKnob (int knob);

    LRESULT handleMessage (UINT message, WPARAM wParam, LPARAM lParam);

    static LRESULT CALLBACK windowProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

    ToneGeneratorView (const ToneGeneratorView&) = delete;
    ToneGeneratorView& operator= (const ToneGeneratorView&) = delete;
};

} // namespace tg
} // namespace minimixer
