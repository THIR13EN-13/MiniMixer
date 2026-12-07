#pragma once

#include "MiniMixerNative.h"
#include "public.sdk/source/common/pluginview.h"

#include <windows.h>
#include <gdiplus.h>

#include <atomic>
#include <map>
#include <set>
#include <thread>

namespace minimixer
{
namespace mm
{

class MiniMixerView final : public Steinberg::CPluginView
{
public:
    explicit MiniMixerView (MiniMixerPlugin& plugin);
    ~MiniMixerView() override;

    Steinberg::tresult PLUGIN_API isPlatformTypeSupported (Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API attached (void* parent, Steinberg::FIDString type) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API removed() SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API canResize() SMTG_OVERRIDE { return Steinberg::kResultTrue; }
    Steinberg::tresult PLUGIN_API onSize (Steinberg::ViewRect* newSize) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API checkSizeConstraint (Steinberg::ViewRect* requested) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API onKeyDown (Steinberg::char16 key, Steinberg::int16 keyCode, Steinberg::int16 modifiers) SMTG_OVERRIDE;
    Steinberg::tresult PLUGIN_API onWheel (float distance) SMTG_OVERRIDE;

private:
    struct Rect
    {
        int x = 0, y = 0, w = 0, h = 0;
        bool contains (int px, int py) const
        {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
        Rect inset (int amount) const { return { x + amount, y + amount, w - 2 * amount, h - 2 * amount }; }
        Rect inset (int horizontal, int vertical) const
        {
            return { x + horizontal, y + vertical, w - 2 * horizontal, h - 2 * vertical };
        }
    };

    struct TrackLayout
    {
        Rect panel, name, remove, input;
        std::array<Rect, MiniMixerPlugin::maxSlots> slots;
        std::array<Rect, MiniMixerPlugin::maxSlots> slotBypass;
        Rect fader, pan, mute, gainValue;
    };

    enum class HitType
    {
        none, addTrack, scan, removeTrack, trackName, input, slot, slotBypass, fader, pan, mute,
        horizontalScroll, selectorClose, selectorGroup, selectorPlugin
    };

    struct Hit
    {
        HitType type = HitType::none;
        int track = -1;
        int slot = -1;
        int row = -1;
    };

    struct SelectorRow
    {
        bool group = false;
        int groupIndex = -1;
        int pluginIndex = -1;
        std::wstring text;
        int count = 0;
    };

    class InnerEditorWindow;

    MiniMixerPlugin& owner;
    HWND window = nullptr;
    std::uint32_t lastRevision = 0;
    int scrollOffset = 0;
    int contentWidth = 0;
    Rect viewportRect, addTrackRect, scanRect, statusRect, scrollRect;
    std::array<TrackLayout, MiniMixerPlugin::maxTracks> trackLayouts {};
    std::vector<MiniMixerPlugin::TrackState> displayedTracks;
    int laidOutTrackCount = 0;

    Hit dragHit;
    int dragStartY = 0;
    int dragStartX = 0;
    double dragStartValue = 0.0;
    double dragSensitivity = 1.0;
    float faderMaximumDb = 12.0f;
    bool dragging = false;

    HWND nameEdit = nullptr;
    int nameEditTrack = -1;
    WNDPROC originalNameEditProc = nullptr;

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
    int selectorTrack = -1;
    int selectorSlot = -1;
    int selectorScroll = 0;
    int selectedSelectorRow = -1;
    Rect selectorRect, selectorCloseRect, selectorSearchRect, selectorListRect;
    std::vector<SelectorRow> selectorRows;
    std::set<std::wstring> collapsedGroups;
    HWND searchEdit = nullptr;
    WNDPROC originalSearchEditProc = nullptr;

    static constexpr UINT scanCompleteMessage = WM_APP + 41;
    static constexpr UINT closeInnerWindowMessage = WM_APP + 42;

    void createWindow (HWND parent);
    void destroyWindow();
    void layout();
    int naturalWidth() const;
    int naturalHeight() const;
    void requestNaturalSize();
    void clampScroll();

    Hit hitTest (int x, int y) const;
    void handleMouseDown (int x, int y, bool doubleClick);
    void handleMouseMove (int x, int y, bool shiftDown);
    void handleMouseUp();
    void handleWheel (int x, int y, int delta);
    void showInputMenu (int trackIndex);
    void showSlotMenu (int trackIndex, int slotIndex);

    void paint (HDC dc);
    void drawInterface (Gdiplus::Graphics& graphics, int width, int height);
    void drawTrack (Gdiplus::Graphics& graphics, int trackIndex, const TrackLayout& layout);
    void refreshTrackCache();
    void drawSelector (Gdiplus::Graphics& graphics);
    void drawText (Gdiplus::Graphics& graphics, const std::wstring& text, Rect area,
                   float pixelSize, Gdiplus::Color colour, bool bold = false,
                   int alignment = 0) const;
    void drawButton (Gdiplus::Graphics& graphics, Rect area, const std::wstring& text,
                     bool active = false, bool danger = false) const;
    void drawDropdown (Gdiplus::Graphics& graphics, Rect area, const std::wstring& text) const;
    void drawKnob (Gdiplus::Graphics& graphics, Rect area, float value) const;
    void drawFader (Gdiplus::Graphics& graphics, Rect area, float gainDb,
                    const std::array<float, 2>& levels) const;

    void startPluginScan();
    void finishPluginScan();
    void showPluginChooser (int trackIndex, int slotIndex);
    void closePluginChooser();
    void rebuildSelectorRows();
    void chooseSelectorRow (int row);
    void updateSearchText();

    void beginTrackNameEdit (int trackIndex);
    void commitTrackNameEdit (bool apply);
    void openPluginWindow (int trackIndex, int slotIndex);
    void closePluginWindow (std::pair<int, int> key);
    void closeAllPluginWindows();

    LRESULT handleMessage (UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK windowProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK editProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);

    MiniMixerView (const MiniMixerView&) = delete;
    MiniMixerView& operator= (const MiniMixerView&) = delete;
};

} // namespace mm
} // namespace minimixer
