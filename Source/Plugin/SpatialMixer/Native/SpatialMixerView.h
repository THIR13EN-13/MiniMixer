#pragma once

#include "SpatialMixerNative.h"
#include "public.sdk/source/common/pluginview.h"

#include <windows.h>
#include <gdiplus.h>

#include <array>
#include <atomic>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace minimixer
{
namespace spatial
{

class SpatialMixerView final : public Steinberg::CPluginView
{
public:
    explicit SpatialMixerView (SpatialMixerPlugin& plugin);
    ~SpatialMixerView() override;

    Steinberg::tresult PLUGIN_API isPlatformTypeSupported (Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API attached (void* parent, Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API removed() SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canResize() SMTG_OVERRIDE { return Steinberg::kResultFalse; }
    Steinberg::tresult PLUGIN_API onSize (Steinberg::ViewRect* newSize) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API checkSizeConstraint (Steinberg::ViewRect* requested) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API onKeyDown (Steinberg::char16 key, Steinberg::int16 keyCode,
                                             Steinberg::int16 modifiers) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API onWheel (float distance) SMTG_OVERRIDE;

private:
    struct Rect
    {
        int x = 0, y = 0, w = 0, h = 0;
        bool contains (int px, int py) const
        {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
        Rect inset (int horizontal, int vertical) const
        {
            return { x + horizontal, y + vertical, w - 2 * horizontal, h - 2 * vertical };
        }
    };

    struct ChannelLayout
    {
        Rect panel;
        Rect name;
        Rect shortName;
        std::array<Rect, SpatialMixerPlugin::maxSlots> slots;
        std::array<Rect, SpatialMixerPlugin::maxSlots> slotBypass;
        Rect stereoKnob;
        Rect fader;
        Rect gainValue;
        Rect mute;
    };

    enum class HitType
    {
        none, scan, inputWidth, outputWidth, globalKnob,
        slot, slotBypass, fader, mute, selectorClose, selectorPlugin
    };

    struct Hit
    {
        HitType type = HitType::none;
        int channel = -1;
        int slot = -1;
        int row = -1;
    };

    class InnerEditorWindow;

    SpatialMixerPlugin& owner;
    HWND window = nullptr;
    std::uint32_t lastRevision = 0;
    Rect viewportRect, scanRect, statusRect;
    static constexpr int globalKnobCount = kGlobalKnobCount;
    std::array<Rect, globalKnobCount> globalKnobRects {};
    std::array<Rect, globalKnobCount> globalKnobLabels {};
    std::array<ChannelLayout, SpatialMixerPlugin::stripCount> layouts {};
    std::vector<SpatialMixerPlugin::ChannelState> displayedChannels;

    Hit dragHit;
    int dragStartY = 0;
    double dragStartValue = 0.0;
    bool dragging = false;

    std::map<std::pair<int, int>, std::unique_ptr<InnerEditorWindow>> pluginWindows;

    std::vector<nativevst3::PluginDescription> availablePlugins;
    bool hasPluginCache = false;
    std::thread scanThread;
    std::atomic<bool> scanning { false };
    std::atomic<bool> cancelScan { false };
    std::mutex scanMutex;
    std::vector<nativevst3::PluginDescription> completedScan;
    bool scanResultReady = false;
    std::wstring status = L"准备扫描 VST3";

    bool selectorVisible = false;
    int selectorChannel = -1;
    int selectorSlot = -1;
    int selectorScroll = 0;
    int selectedRow = -1;
    Rect selectorRect, selectorCloseRect, selectorSearchRect, selectorListRect;
    std::vector<int> selectorRows;
    HWND searchEdit = nullptr;
    WNDPROC originalSearchEditProc = nullptr;

    static constexpr UINT scanCompleteMessage = WM_APP + 71;
    static constexpr UINT closeInnerWindowMessage = WM_APP + 72;

    void createWindow (HWND parent);
    void destroyWindow();
    void layout();
    void clampSelectorScroll();

    Hit hitTest (int x, int y) const;
    void handleMouseDown (int x, int y, bool doubleClick);
    void handleMouseMove (int x, int y, bool shiftDown);
    void handleMouseUp();
    void handleWheel (int x, int y, int delta);
    void showSlotMenu (int channelIndex, int slotIndex);

    void paint (HDC dc);
    void drawInterface (Gdiplus::Graphics& graphics, int width, int height);
    void drawChannel (Gdiplus::Graphics& graphics, int channelIndex, const ChannelLayout& item);
    void refreshChannelCache();
    void drawSelector (Gdiplus::Graphics& graphics);
    void drawText (Gdiplus::Graphics& graphics, const std::wstring& text, Rect area,
                   float pixelSize, Gdiplus::Color colour, bool bold = false,
                   int alignment = 0) const;
    void drawButton (Gdiplus::Graphics& graphics, Rect area, const std::wstring& text,
                     bool active = false, bool danger = false) const;
    void drawFader (Gdiplus::Graphics& graphics, Rect area, float gainDb,
                    const std::array<float, 2>& levels, bool stereoMeter = false) const;
    void drawWidthKnob (Gdiplus::Graphics& graphics, Rect area, float width) const;
    void drawKnob (Gdiplus::Graphics& graphics, Rect area, float proportion) const;

    void startPluginScan();
    void finishPluginScan();
    void showPluginChooser (int channelIndex, int slotIndex);
    void closePluginChooser();
    void rebuildSelectorRows();
    void chooseSelectorRow (int row);
    void updateSearchText();

    void openPluginWindow (int channelIndex, int slotIndex);
    void closePluginWindow (std::pair<int, int> key);
    void closeAllPluginWindows();

    LRESULT handleMessage (UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK windowProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK editProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

    SpatialMixerView (const SpatialMixerView&) = delete;
    SpatialMixerView& operator= (const SpatialMixerView&) = delete;
};

} // namespace spatial
} // namespace minimixer
