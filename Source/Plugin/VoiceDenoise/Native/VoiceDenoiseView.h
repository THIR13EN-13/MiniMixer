#pragma once

#include "VoiceDenoiseNative.h"

#include "public.sdk/source/common/pluginview.h"

#include <windows.h>
#include <gdiplus.h>

#include <array>

namespace minimixer
{
namespace vd
{

class VoiceDenoiseView final : public Steinberg::CPluginView
{
public:
    explicit VoiceDenoiseView (VoiceDenoisePlugin& plugin);
    ~VoiceDenoiseView() override;

    Steinberg::tresult PLUGIN_API isPlatformTypeSupported (Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API attached (void* parent, Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API removed() SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canResize() SMTG_OVERRIDE { return Steinberg::kResultFalse; }

public:
    struct Rect
    {
        int x = 0, y = 0, w = 0, h = 0;

        bool contains (int px, int py) const
        {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };

private:
    enum class HitType { none, knob, adaptive, bypass, bandMode, noiseLearn, voiceLearn, resetLearn, lowPerformance };

    struct Hit
    {
        HitType type = HitType::none;
        int index = 0;
    };

    VoiceDenoisePlugin& owner;
    HWND window = nullptr;
    Gdiplus::Bitmap* backBuffer = nullptr;

    bool dragging = false;
    int dragKnob = -1;
    int dragStartY = 0;
    double dragStartValue = 0.0;

    float displayedInputDb = -60.0f;
    float displayedOutputDb = -60.0f;
    float displayedVoice = 0.0f;
    std::array<float, maxNoiseBandCount> displayedReduction {};

    static constexpr int totalKnobs = 4; // Low Cut / Amount / Max Reduction / Speech Protect
    std::array<Rect, totalKnobs> knobRects {};
    std::array<Rect, bandModeCount> bandModeRects {};
    Rect headerRect, statusRect, graphRect;
    Rect adaptiveRect, bypassRect, voiceRect, lowPerfRect;
    Rect noiseLearnRect, voiceLearnRect, resetLearnRect;
    Rect learningStatusRect, learningMessageRect;

    void createWindow (HWND parent);
    void destroyWindow();
    void layout();
    Hit hitTest (int x, int y) const;

    void paint (HDC dc);
    void drawText (Gdiplus::Graphics& graphics, const wchar_t* text, Rect area, float pixelSize,
                   unsigned int colour, bool bold, bool centred) const;
    void drawKnob (Gdiplus::Graphics& graphics, Rect area, const wchar_t* name,
                   const wchar_t* valueText, double value, double minimum, double maximum) const;
    void drawToggle (Gdiplus::Graphics& graphics, Rect area, const wchar_t* text, bool active) const;
    void drawGraph (Gdiplus::Graphics& graphics, Rect area);
    void drawLevelMeter (Gdiplus::Graphics& graphics, Rect area, const wchar_t* label,
                         float levelDb) const;

    void handleMouseDown (int x, int y, bool doubleClick);
    void handleMouseMove (int x, int y, bool shiftDown);
    void handleMouseUp();
    void handleTick();
    void setToggle (Steinberg::Vst::ParamID id, bool enabled);

    double getKnobValue (int knob) const;
    double getKnobMinimum (int knob) const;
    double getKnobMaximum (int knob) const;
    double getKnobDefault (int knob) const;
    Steinberg::Vst::ParamID getKnobParameterId (int knob) const;
    void applyKnobValue (int knob, double value);

    LRESULT handleMessage (UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK windowProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

    VoiceDenoiseView (const VoiceDenoiseView&) = delete;
    VoiceDenoiseView& operator= (const VoiceDenoiseView&) = delete;
};

} // namespace vd
} // namespace minimixer
