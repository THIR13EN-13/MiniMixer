#pragma once

// PianoVocoder 的原生窗口编辑器：Win32 + GDI+，不依赖 JUCE。
// 页面包含全部三个可调参数（Level / Slice Width / Response）旋钮，
// 以及底部 128 键实时音量键盘（键盘只做电平可视化，不触发音符）。

#include "PianoVocoderNative.h"

#include "public.sdk/source/common/pluginview.h"

#include <windows.h>
#include <gdiplus.h>

namespace minimixer
{
namespace pv
{

class PianoVocoderView final : public Steinberg::CPluginView
{
public:
    explicit PianoVocoderView (PianoVocoderPlugin& plugin);
    ~PianoVocoderView() override;

    Steinberg::tresult PLUGIN_API isPlatformTypeSupported (Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API attached (void* parent, Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API removed () SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canResize () SMTG_OVERRIDE { return Steinberg::kResultFalse; }

private:
    struct Rect
    {
        int x = 0, y = 0, w = 0, h = 0;

        bool contains (int px, int py) const
        {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };

    PianoVocoderPlugin& owner;

    HWND window = nullptr;
    UINT_PTR timerId = 0;

    bool dragging = false;
    int  dragKnob = -1;
    int  dragStartY = 0;
    double dragStartNorm = 0.0;

    Rect knobRects[PianoVocoderPlugin::kParamCount] {};
    Rect keyboardRect {};

    // UI 线程侧的亮键平滑（音频线程的 keyPower 之外只做显示衰减）
    float displayMeter[128] {};

    void createWindow (HWND parent);
    void destroyWindow();

    void layout();
    int  hitTestKnob (int x, int y) const;

    void paint (HDC dc);
    void paintPanel (Gdiplus::Graphics& graphics, Rect area) const;
    void paintKnob (Gdiplus::Graphics& graphics, Rect area, int knobIndex);
    void paintKeyboard (Gdiplus::Graphics& graphics, Rect area);
    void drawText (Gdiplus::Graphics& graphics, const wchar_t* text, Rect area, float pixelSize,
                   unsigned int colour, bool bold, bool centred) const;

    void handleMouseDown (int x, int y, bool doubleClick);
    void handleMouseMove (int x, int y, bool shiftDown);
    void handleMouseUp();
    void handleRightClick (int x, int y);
    void handleWheel (int x, int y, int wheelDelta, bool shiftDown);
    void resetKnob (int knobIndex);
    void nudgeKnob (int knobIndex, double deltaNorm);

    void handleTimer();

    LRESULT handleMessage (UINT message, WPARAM wParam, LPARAM lParam);

    static LRESULT CALLBACK windowProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

    PianoVocoderView (const PianoVocoderView&) = delete;
    PianoVocoderView& operator= (const PianoVocoderView&) = delete;
};

} // namespace pv
} // namespace minimixer
