#include "SpatialMixerView.h"

#include "../../../LookAndFeel/FaderGeometry.h"

#include <windowsx.h>
#include <commctrl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>

namespace minimixer
{
namespace spatial
{

namespace
{
constexpr Gdiplus::ARGB colourBackground = 0xFF121212u;
constexpr Gdiplus::ARGB colourSurface = 0xFF1A1A1Au;
constexpr Gdiplus::ARGB colourElevated = 0xFF242424u;
constexpr Gdiplus::ARGB colourBorder = 0xFF3C3C3Cu;
constexpr Gdiplus::ARGB colourText = 0xFFE5E5E5u;
constexpr Gdiplus::ARGB colourMuted = 0xFF8F8F8Fu;
constexpr Gdiplus::ARGB colourAccent = 0xFF8C8C8Cu;
constexpr Gdiplus::ARGB colourAccentHover = 0xFF9E9E9Eu;
constexpr Gdiplus::ARGB colourDanger = 0xFFE74C3Cu;

constexpr int toolbarHeight = 40;
constexpr int stripWidth = 84;
constexpr int stripGap = 8;
constexpr int stripRowWidth = stripGap + SpatialMixerPlugin::stripCount * (stripWidth + stripGap);
/** 顶部全局旋钮行的最小单元格宽度。 */
constexpr int knobCellMinimum = 44;
constexpr int knobRowWidth = 24 + kGlobalKnobCount * knobCellMinimum;
/** 固定窗口尺寸：编辑器不允许缩放。 */
constexpr int fixedWindowWidth = stripRowWidth > knobRowWidth ? stripRowWidth : knobRowWidth;
constexpr int fixedWindowHeight = 520;
constexpr int toolbarButtonWidth = 110;
constexpr int toolbarButtonHeight = 28;
constexpr int selectorRowHeight = 28;
constexpr int globalKnobRowHeight = 66;
constexpr int globalKnobSize = 30;

struct GlobalKnobDefinition
{
    int parameter;
    const wchar_t* label;
    float minimum;
    float maximum;
    int decimals;
};

const std::array<GlobalKnobDefinition, kGlobalKnobCount> globalKnobDefinitions {{
    { SpatialMixerPlugin::globalCrossover,   L"分频", 20.0f, 400.0f, 0 },
    { SpatialMixerPlugin::globalLfeCutoff,   L"LFE低通", 40.0f, 400.0f, 0 },
    { SpatialMixerPlugin::globalSideDelay,   L"侧扩散", 0.0f, 1.0f, 2 },
    { SpatialMixerPlugin::globalRearDelay,   L"后扩散", 0.0f, 1.0f, 2 },
    { SpatialMixerPlugin::globalFrontGain,   L"前置", 0.0f, 2.0f, 2 },
    { SpatialMixerPlugin::globalCenterGain,  L"中置", 0.0f, 2.0f, 2 },
    { SpatialMixerPlugin::globalLfeGain,     L"LFE", 0.0f, 2.0f, 2 },
    { SpatialMixerPlugin::globalSideGain,    L"侧", 0.0f, 2.0f, 2 },
    { SpatialMixerPlugin::globalRearGain,    L"后", 0.0f, 2.0f, 2 },
    { SpatialMixerPlugin::globalShelfDb,     L"2.5k", -12.0f, 12.0f, 1 },
    { SpatialMixerPlugin::globalPeakDb,      L"250", -12.0f, 12.0f, 1 },
    { SpatialMixerPlugin::globalStereoBass,  L"立体低频", 0.0f, 2.0f, 2 },
    { SpatialMixerPlugin::globalSubMix,      L"SUB", 0.0f, 1.0f, 2 },
}};

std::mutex pluginCacheMutex;
std::vector<nativevst3::PluginDescription> processPluginCache;
bool processPluginCacheValid = false;

// 扫描结果的磁盘缓存：避免每次打开插件编辑器都要重新扫描 VST3 目录。
constexpr std::uint32_t pluginCacheMagic = 0x31504D53u; // SMP1
constexpr std::uint32_t pluginCacheVersion = 1;
constexpr std::uint64_t pluginCacheMaximumBytes = 64u * 1024u * 1024u;

bool hasVst3Suffix (const std::wstring& text)
{
    if (text.size() < 5)
        return false;
    auto suffix = text.substr (text.size() - 5);
    std::transform (suffix.begin(), suffix.end(), suffix.begin(), [] (wchar_t c)
    {
        return static_cast<wchar_t> (std::towlower (c));
    });
    return suffix == L".vst3";
}

std::wstring moduleFilePath()
{
    HMODULE module = nullptr;
    if (GetModuleHandleExW (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR> (&moduleFilePath), &module) == 0)
        return {};
    wchar_t buffer[MAX_PATH] {};
    const auto length = GetModuleFileNameW (module, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return {};
    return std::wstring (buffer, length);
}

// 缓存文件与插件放在同一目录（.vst3 为单文件或 bundle 两种情况都支持）。
std::wstring pluginCacheFilePath()
{
    const auto path = moduleFilePath();
    if (path.empty())
        return {};
    const auto slash = path.find_last_of (L'\\');
    if (slash == std::wstring::npos)
        return {};
    std::wstring directory = path.substr (0, slash);
    if (hasVst3Suffix (path.substr (slash + 1)))
        return directory + L"\\SpatialMixerPlugins.bin";

    for (int level = 0; level < 4 && ! directory.empty(); ++level)
    {
        const auto nameStart = directory.find_last_of (L'\\');
        const auto name = nameStart == std::wstring::npos
                              ? directory : directory.substr (nameStart + 1);
        if (hasVst3Suffix (name))
        {
            if (nameStart == std::wstring::npos)
                return {};
            return directory.substr (0, nameStart) + L"\\SpatialMixerPlugins.bin";
        }
        if (nameStart == std::wstring::npos)
            break;
        directory = directory.substr (0, nameStart);
    }
    return {};
}

void appendCacheBytes (std::vector<std::uint8_t>& bytes, const void* data, std::size_t size)
{
    const auto* source = static_cast<const std::uint8_t*> (data);
    bytes.insert (bytes.end(), source, source + size);
}

void appendCacheText (std::vector<std::uint8_t>& bytes, const std::wstring& text)
{
    const auto length = static_cast<std::uint32_t> (text.size());
    appendCacheBytes (bytes, &length, sizeof (length));
    if (! text.empty())
        appendCacheBytes (bytes, text.data(), text.size() * sizeof (wchar_t));
}

class PluginCacheReader
{
public:
    explicit PluginCacheReader (const std::vector<std::uint8_t>& source) : bytes (source) {}

    template <typename T>
    bool value (T& item)
    {
        return raw (&item, sizeof (T));
    }

    bool raw (void* destination, std::size_t size)
    {
        if (offset > bytes.size() || bytes.size() - offset < size)
            return false;
        std::memcpy (destination, bytes.data() + offset, size);
        offset += size;
        return true;
    }

    bool text (std::wstring& text)
    {
        std::uint32_t length = 0;
        if (! value (length) || length > 4096)
            return false;
        const auto size = static_cast<std::size_t> (length) * sizeof (wchar_t);
        text.assign (length, L'\0');
        return raw (text.data(), size);
    }

private:
    const std::vector<std::uint8_t>& bytes;
    std::size_t offset = 0;
};

bool loadPluginCacheFile (std::vector<nativevst3::PluginDescription>& plugins)
{
    const auto path = pluginCacheFilePath();
    if (path.empty())
        return false;
    HANDLE file = CreateFileW (path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    LARGE_INTEGER fileSize {};
    if (! GetFileSizeEx (file, &fileSize) || fileSize.QuadPart <= 0
        || static_cast<std::uint64_t> (fileSize.QuadPart) > pluginCacheMaximumBytes)
    {
        CloseHandle (file);
        return false;
    }
    std::vector<std::uint8_t> bytes (static_cast<std::size_t> (fileSize.QuadPart));
    DWORD read = 0;
    const auto readOk = ReadFile (file, bytes.data(), static_cast<DWORD> (bytes.size()),
                                  &read, nullptr) != 0
                         && read == bytes.size();
    CloseHandle (file);
    if (! readOk)
        return false;

    PluginCacheReader reader (bytes);
    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint32_t count = 0;
    if (! reader.value (magic) || magic != pluginCacheMagic
        || ! reader.value (version) || version != pluginCacheVersion
        || ! reader.value (count) || count > 100000)
        return false;

    std::vector<nativevst3::PluginDescription> parsed;
    parsed.reserve (count);
    for (std::uint32_t index = 0; index < count; ++index)
    {
        nativevst3::PluginDescription description;
        if (! reader.text (description.filePath) || ! reader.text (description.name)
            || ! reader.text (description.vendor)
            || ! reader.raw (description.classId.data(), description.classId.size()))
            return false;
        parsed.push_back (std::move (description));
    }
    plugins = std::move (parsed);
    return true;
}

void savePluginCacheFile (const std::vector<nativevst3::PluginDescription>& plugins)
{
    const auto path = pluginCacheFilePath();
    if (path.empty())
        return;
    const std::uint32_t magic = pluginCacheMagic;
    const std::uint32_t version = pluginCacheVersion;
    const auto count = static_cast<std::uint32_t> (plugins.size());
    std::vector<std::uint8_t> bytes;
    appendCacheBytes (bytes, &magic, sizeof (magic));
    appendCacheBytes (bytes, &version, sizeof (version));
    appendCacheBytes (bytes, &count, sizeof (count));
    for (const auto& description : plugins)
    {
        appendCacheText (bytes, description.filePath);
        appendCacheText (bytes, description.name);
        appendCacheText (bytes, description.vendor);
        appendCacheBytes (bytes, description.classId.data(), description.classId.size());
    }

    HANDLE file = CreateFileW (path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile (file, bytes.data(), static_cast<DWORD> (bytes.size()), &written, nullptr);
    CloseHandle (file);
}

void ensureGdiplus()
{
    static ULONG_PTR token = 0;
    if (token == 0)
    {
        Gdiplus::GdiplusStartupInput input;
        Gdiplus::GdiplusStartup (&token, &input, nullptr);
    }
}

Gdiplus::Color colour (Gdiplus::ARGB value)
{
    return Gdiplus::Color (value);
}

float linearToDb (float value)
{
    return value > 0.00001f ? 20.0f * std::log10 (value) : -100.0f;
}

struct StripDefinition
{
    std::wstring name;
    std::wstring shortName;
    bool isEndpoint = false;    // 输入 / 输出轨：带全局 Stereo 旋钮
    bool stereo = true;         // 立体声总线用双柱电平表
};

StripDefinition stripDefinition (int stripIndex)
{
    if (stripIndex == 0)
        return { L"输入", L"IN", true, true };
    if (stripIndex == SpatialMixerPlugin::stripCount - 1)
        return { L"输出", L"OUT", true, true };
    const auto& definition = busLayout()[static_cast<std::size_t> (stripIndex - 1)];
    return { definition.name, definition.shortName, false, definition.stereo };
}

std::wstring lowerCase (std::wstring text)
{
    std::transform (text.begin(), text.end(), text.begin(), [] (wchar_t c)
    {
        return static_cast<wchar_t> (std::towlower (c));
    });
    return text;
}

void addRoundedRectangle (Gdiplus::GraphicsPath& path, int x, int y, int w, int h, float radius)
{
    const auto rx = static_cast<Gdiplus::REAL> (x);
    const auto ry = static_cast<Gdiplus::REAL> (y);
    const auto rw = static_cast<Gdiplus::REAL> (w);
    const auto rh = static_cast<Gdiplus::REAL> (h);
    const auto d = radius * 2.0f;
    path.AddArc (rx, ry, d, d, 180.0f, 90.0f);
    path.AddArc (rx + rw - d, ry, d, d, 270.0f, 90.0f);
    path.AddArc (rx + rw - d, ry + rh - d, d, d, 0.0f, 90.0f);
    path.AddArc (rx, ry + rh - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}
} // namespace

class SpatialMixerView::InnerEditorWindow final : public Steinberg::IPlugFrame
{
public:
    InnerEditorWindow (SpatialMixerView& ownerView, std::pair<int, int> slotKey,
                       const std::wstring& title, Steinberg::IPlugView* childView)
        : owner (ownerView), key (slotKey), child (childView)
    {
        static bool registered = false;
        constexpr auto* className = L"SpatialMixerNativeInnerEditor";
        if (! registered)
        {
            WNDCLASSEXW wc {};
            wc.cbSize = sizeof (wc);
            wc.style = CS_HREDRAW | CS_VREDRAW;
            wc.lpfnWndProc = &InnerEditorWindow::windowProc;
            wc.hInstance = GetModuleHandleW (nullptr);
            wc.hCursor = LoadCursorW (nullptr, IDC_ARROW);
            wc.lpszClassName = className;
            if (RegisterClassExW (&wc) != 0)
                registered = true;
        }

        Steinberg::ViewRect size (0, 0, 520, 360);
        if (child != nullptr)
            child->getSize (&size);
        const auto width = std::max (80, size.right - size.left);
        const auto height = std::max (60, size.bottom - size.top);
        RECT initial { 0, 0, width, height };
        AdjustWindowRect (&initial, WS_OVERLAPPEDWINDOW, FALSE);
        hwnd = CreateWindowExW (0, className, title.c_str(), WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT,
                                initial.right - initial.left, initial.bottom - initial.top,
                                owner.window, nullptr, GetModuleHandleW (nullptr), this);
        if (hwnd == nullptr)
            return;

        if (child != nullptr)
        {
            child->setFrame (this);
            if (child->attached (hwnd, Steinberg::kPlatformTypeHWND) != Steinberg::kResultOk)
            {
                child->setFrame (nullptr);
                child->release();
                child = nullptr;
            }
            else
                childAttached = true;
        }
        ShowWindow (hwnd, SW_SHOW);
        UpdateWindow (hwnd);
    }

    ~InnerEditorWindow()
    {
        if (child != nullptr)
        {
            child->setFrame (nullptr);
            if (childAttached)
                child->removed();
            child->release();
            child = nullptr;
        }
        if (hwnd != nullptr)
            DestroyWindow (hwnd);
    }

    Steinberg::tresult PLUGIN_API queryInterface (const Steinberg::TUID iid, void** obj) override
    {
        if (obj == nullptr)
            return Steinberg::kInvalidArgument;
        const auto requested = Steinberg::FUID::fromTUID (iid);
        if (requested == Steinberg::FUnknown::iid || requested == Steinberg::IPlugFrame::iid)
        {
            *obj = static_cast<Steinberg::IPlugFrame*> (this);
            return Steinberg::kResultOk;
        }
        *obj = nullptr;
        return Steinberg::kNoInterface;
    }
    Steinberg::uint32 PLUGIN_API addRef() override { return 1; }
    Steinberg::uint32 PLUGIN_API release() override { return 1; }

    Steinberg::tresult PLUGIN_API resizeView (Steinberg::IPlugView* view,
                                              Steinberg::ViewRect* newSize) override
    {
        if (view != child || newSize == nullptr || hwnd == nullptr)
            return Steinberg::kInvalidArgument;
        const auto width = std::max (80, newSize->right - newSize->left);
        const auto height = std::max (60, newSize->bottom - newSize->top);
        RECT adjusted { 0, 0, width, height };
        AdjustWindowRect (&adjusted, WS_OVERLAPPEDWINDOW, FALSE);
        SetWindowPos (hwnd, nullptr, 0, 0, adjusted.right - adjusted.left,
                      adjusted.bottom - adjusted.top, SWP_NOMOVE | SWP_NOZORDER);
        child->onSize (newSize);
        return Steinberg::kResultOk;
    }

    void onResized()
    {
        if (child == nullptr || hwnd == nullptr)
            return;
        RECT client {};
        GetClientRect (hwnd, &client);
        Steinberg::ViewRect size (0, 0, client.right, client.bottom);
        child->onSize (&size);
    }

private:
    SpatialMixerView& owner;
    std::pair<int, int> key;
    Steinberg::IPlugView* child = nullptr;
    bool childAttached = false;
    HWND hwnd = nullptr;

    static LRESULT CALLBACK windowProc (HWND hwndValue, UINT message, WPARAM wParam, LPARAM lParam)
    {
        if (message == WM_NCCREATE)
        {
            auto* create = reinterpret_cast<CREATESTRUCTW*> (lParam);
            SetWindowLongPtrW (hwndValue, GWLP_USERDATA,
                               reinterpret_cast<LONG_PTR> (create->lpCreateParams));
            return TRUE;
        }
        auto* self = reinterpret_cast<InnerEditorWindow*> (
            GetWindowLongPtrW (hwndValue, GWLP_USERDATA));
        if (self != nullptr)
        {
            if (message == WM_SIZE)
            {
                self->onResized();
                return 0;
            }
            if (message == WM_CLOSE)
            {
                if (self->owner.window != nullptr)
                    PostMessageW (self->owner.window, closeInnerWindowMessage,
                                  static_cast<WPARAM> (self->key.first),
                                  static_cast<LPARAM> (self->key.second));
                return 0;
            }
            if (message == WM_DESTROY)
            {
                self->hwnd = nullptr;
                return 0;
            }
        }
        return DefWindowProcW (hwndValue, message, wParam, lParam);
    }
};

SpatialMixerView::SpatialMixerView (SpatialMixerPlugin& plugin) : owner (plugin)
{
    ensureGdiplus();
    {
        std::lock_guard<std::mutex> lock (pluginCacheMutex);
        if (processPluginCacheValid)
        {
            availablePlugins = processPluginCache;
            hasPluginCache = true;
        }
    }
    if (! hasPluginCache && loadPluginCacheFile (availablePlugins) && ! availablePlugins.empty())
    {
        hasPluginCache = true;
        std::lock_guard<std::mutex> lock (pluginCacheMutex);
        processPluginCache = availablePlugins;
        processPluginCacheValid = true;
    }
    if (hasPluginCache)
        status = L"已缓存 " + std::to_wstring (availablePlugins.size()) + L" 个 VST3 插件";
    Steinberg::ViewRect initial (0, 0, fixedWindowWidth, fixedWindowHeight);
    setRect (initial);
    owner.setPreChangeCallback ([this] { closeAllPluginWindows(); });
}

SpatialMixerView::~SpatialMixerView()
{
    cancelScan.store (true);
    if (scanThread.joinable())
        scanThread.join();
    owner.setPreChangeCallback (nullptr);
    closeAllPluginWindows();
    destroyWindow();
}

Steinberg::tresult PLUGIN_API SpatialMixerView::isPlatformTypeSupported (Steinberg::FIDString type)
{
    return type != nullptr && std::strcmp (type, Steinberg::kPlatformTypeHWND) == 0
               ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API SpatialMixerView::attached (void* parent, Steinberg::FIDString type)
{
    if (parent == nullptr || window != nullptr
        || isPlatformTypeSupported (type) != Steinberg::kResultTrue)
        return Steinberg::kResultFalse;
    systemWindow = parent;
    createWindow (static_cast<HWND> (parent));
    if (window == nullptr)
        return Steinberg::kResultFalse;
    SetTimer (window, 1, 33, nullptr);
    owner.setPreChangeCallback ([this] { closeAllPluginWindows(); });
    refreshChannelCache();
    layout();
    if (! hasPluginCache)
        startPluginScan();
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API SpatialMixerView::removed()
{
    if (window != nullptr)
        KillTimer (window, 1);
    closeAllPluginWindows();
    closePluginChooser();
    cancelScan.store (true);
    if (scanThread.joinable())
        scanThread.join();
    owner.setPreChangeCallback (nullptr);
    destroyWindow();
    systemWindow = nullptr;
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API SpatialMixerView::onSize (Steinberg::ViewRect* newSize)
{
    if (newSize == nullptr)
        return Steinberg::kInvalidArgument;
    // 固定尺寸：忽略宿主给出的宽高。
    const auto width = fixedWindowWidth;
    const auto height = fixedWindowHeight;
    Steinberg::ViewRect clamped (newSize->left, newSize->top,
                                 newSize->left + width, newSize->top + height);
    setRect (clamped);
    if (window != nullptr)
        SetWindowPos (window, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER);
    InvalidateRect (window, nullptr, FALSE);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SpatialMixerView::checkSizeConstraint (Steinberg::ViewRect* requested)
{
    if (requested == nullptr)
        return Steinberg::kInvalidArgument;
    requested->right = requested->left + fixedWindowWidth;
    requested->bottom = requested->top + fixedWindowHeight;
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API SpatialMixerView::onKeyDown (Steinberg::char16, Steinberg::int16 keyCode,
                                                           Steinberg::int16)
{
    if (selectorVisible && keyCode == VK_ESCAPE)
    {
        closePluginChooser();
        InvalidateRect (window, nullptr, FALSE);
        return Steinberg::kResultTrue;
    }
    if (selectorVisible && keyCode == VK_RETURN)
    {
        chooseSelectorRow (selectedRow);
        return Steinberg::kResultTrue;
    }
    return Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API SpatialMixerView::onWheel (float distance)
{
    if (selectorVisible)
    {
        selectorScroll = std::max (0, selectorScroll - static_cast<int> (distance * 3.0f));
        clampSelectorScroll();
    }
    InvalidateRect (window, nullptr, FALSE);
    return Steinberg::kResultTrue;
}

void SpatialMixerView::createWindow (HWND parent)
{
    static bool registered = false;
    constexpr auto* className = L"SpatialMixerNativeMainView";
    if (! registered)
    {
        WNDCLASSEXW wc {};
        wc.cbSize = sizeof (wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = &SpatialMixerView::windowProc;
        wc.hInstance = GetModuleHandleW (nullptr);
        wc.hCursor = LoadCursorW (nullptr, IDC_ARROW);
        wc.lpszClassName = className;
        if (RegisterClassExW (&wc) == 0)
            return;
        registered = true;
    }
    window = CreateWindowExW (0, className, L"Spatial Mixer",
                              WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                              0, 0, rect.right - rect.left, rect.bottom - rect.top,
                              parent, nullptr, GetModuleHandleW (nullptr), this);
}

void SpatialMixerView::destroyWindow()
{
    closePluginChooser();
    if (window != nullptr)
    {
        DestroyWindow (window);
        window = nullptr;
    }
    dragging = false;
}

void SpatialMixerView::refreshChannelCache()
{
    displayedChannels.clear();
    displayedChannels.reserve (SpatialMixerPlugin::stripCount);
    for (int index = 0; index < SpatialMixerPlugin::stripCount; ++index)
        displayedChannels.push_back (owner.getStripState (index, false));
}

void SpatialMixerView::layout()
{
    if (window == nullptr)
        return;
    RECT client {};
    GetClientRect (window, &client);
    const int width = std::max (fixedWindowWidth, static_cast<int> (client.right));
    const int height = std::max (fixedWindowHeight, static_cast<int> (client.bottom));

    scanRect = { 12, 11, toolbarButtonWidth, toolbarButtonHeight };
    statusRect = { scanRect.x + scanRect.w + 16, 11,
                   std::max (0, width - scanRect.x - scanRect.w - 28), toolbarButtonHeight };

    // 第二行：全局参数旋钮
    const auto knobCellWidth = std::max (knobCellMinimum, (width - 24) / globalKnobCount);
    for (int index = 0; index < globalKnobCount; ++index)
    {
        const auto cellX = 12 + index * knobCellWidth;
        globalKnobRects[static_cast<std::size_t> (index)]
            = { cellX + (knobCellWidth - globalKnobSize) / 2, toolbarHeight + 4,
                globalKnobSize, globalKnobSize };
        globalKnobLabels[static_cast<std::size_t> (index)]
            = { cellX, toolbarHeight + 36, knobCellWidth, 12 };
    }

    viewportRect = { 0, toolbarHeight + globalKnobRowHeight + 4, width,
                     std::max (0, height - toolbarHeight - globalKnobRowHeight - 30) };

    const auto panelHeight = std::max (360, viewportRect.h - 2 * stripGap);
    const auto panelY = viewportRect.y + stripGap;
    // 轨道行较窄时居中，避免右侧留一大片空白。
    const auto stripOrigin = std::max (stripGap, (width - stripRowWidth) / 2 + stripGap);
    for (int index = 0; index < SpatialMixerPlugin::stripCount; ++index)
    {
        auto& item = layouts[static_cast<std::size_t> (index)];
        const auto definition = stripDefinition (index);
        item.panel = { stripOrigin + index * (stripWidth + stripGap), panelY,
                       stripWidth, panelHeight };
        if (definition.isEndpoint)
        {
            // 旋钮与轨道名同一行，数值标签单独一行，槽位与音箱轨对齐
            item.name = { item.panel.x + 6, item.panel.y + 12, 34, 18 };
            item.stereoKnob = { item.panel.x + item.panel.w - 8 - 34, item.panel.y + 6, 34, 34 };
            item.shortName = { item.panel.x + 4, item.panel.y + 42, item.panel.w - 8, 14 };
        }
        else
        {
            item.name = { item.panel.x + 10, item.panel.y + 8, item.panel.w - 20, 20 };
            item.shortName = { item.panel.x + 10, item.panel.y + 27, item.panel.w - 20, 14 };
        }

        auto y = item.panel.y + 70;
        for (int slot = 0; slot < SpatialMixerPlugin::maxSlots; ++slot)
        {
            item.slots[static_cast<std::size_t> (slot)]
                = { item.panel.x + 2, y, item.panel.w - 4, 26 };
            item.slotBypass[static_cast<std::size_t> (slot)]
                = { item.panel.x + 2, y, 18, 26 };
            y += 31;
        }

        const auto bottom = item.panel.y + item.panel.h - 8;
        // 输入 / 输出轨不提供静音按钮
        item.mute = definition.isEndpoint
                        ? Rect {}
                        : Rect { item.panel.x + 10, bottom - 26, item.panel.w - 20, 26 };
        item.gainValue = { item.panel.x + 10, bottom - 48, item.panel.w - 20, 18 };
        // 所有轨道的推子顶端保持对齐（按三槽轨道的高度计算）
        const auto faderTop = item.panel.y + 70 + SpatialMixerPlugin::maxSlots * 31 + 12;
        const auto faderWidth = static_cast<int> ((item.panel.w - 20) * 0.60f);
        item.fader = { item.panel.x + (item.panel.w - faderWidth) / 2, faderTop, faderWidth,
                       std::max (60, item.gainValue.y - faderTop - 4) };
    }

    if (selectorVisible)
    {
        const auto popupWidth = std::min (460, std::max (320, width - 24));
        const auto popupHeight = std::min (520, std::max (240, height - 24));
        selectorRect = { (width - popupWidth) / 2, (height - popupHeight) / 2,
                         popupWidth, popupHeight };
        selectorSearchRect = { selectorRect.x + 12, selectorRect.y + 14, selectorRect.w - 52, 26 };
        selectorCloseRect = { selectorRect.x + selectorRect.w - 34, selectorRect.y + 12, 24, 26 };
        selectorListRect = { selectorRect.x + 8, selectorRect.y + 50,
                             selectorRect.w - 16, selectorRect.h - 58 };
        if (searchEdit != nullptr)
            SetWindowPos (searchEdit, nullptr, selectorSearchRect.x, selectorSearchRect.y,
                          selectorSearchRect.w, selectorSearchRect.h, SWP_NOZORDER);
    }
}

void SpatialMixerView::clampSelectorScroll()
{
    const auto visibleRows = std::max (1, selectorListRect.h / selectorRowHeight);
    const auto maximum = std::max (0, static_cast<int> (selectorRows.size()) - visibleRows);
    selectorScroll = std::clamp (selectorScroll, 0, maximum);
}

void SpatialMixerView::paint (HDC dc)
{
    RECT client {};
    GetClientRect (window, &client);
    const auto width = std::max (1, static_cast<int> (client.right));
    const auto height = std::max (1, static_cast<int> (client.bottom));
    HDC memoryDC = CreateCompatibleDC (dc);
    HBITMAP bitmap = CreateCompatibleBitmap (dc, width, height);
    auto* oldBitmap = static_cast<HBITMAP> (SelectObject (memoryDC, bitmap));
    {
        Gdiplus::Graphics graphics (memoryDC);
        graphics.SetSmoothingMode (Gdiplus::SmoothingModeAntiAlias);
        graphics.SetTextRenderingHint (Gdiplus::TextRenderingHintClearTypeGridFit);
        drawInterface (graphics, width, height);
    }
    BitBlt (dc, 0, 0, width, height, memoryDC, 0, 0, SRCCOPY);
    SelectObject (memoryDC, oldBitmap);
    DeleteObject (bitmap);
    DeleteDC (memoryDC);
}

void SpatialMixerView::drawInterface (Gdiplus::Graphics& graphics, int width, int height)
{
    layout();
    if (displayedChannels.empty())
        refreshChannelCache();

    Gdiplus::SolidBrush background (colour (colourBackground));
    graphics.FillRectangle (&background, 0, 0, width, height);
    drawButton (graphics, scanRect, scanning.load() ? L"扫描中..." : L"扫描 VST3", scanning.load());
    drawText (graphics, status, statusRect, 12.0f, colour (colourMuted));

    for (int index = 0; index < globalKnobCount; ++index)
    {
        const auto& definition = globalKnobDefinitions[static_cast<std::size_t> (index)];
        const auto value = owner.getGlobalParameter (definition.parameter);
        const auto proportion = std::clamp (
            (value - definition.minimum) / (definition.maximum - definition.minimum), 0.0f, 1.0f);
        drawKnob (graphics, globalKnobRects[static_cast<std::size_t> (index)], proportion);

        const auto& labelRect = globalKnobLabels[static_cast<std::size_t> (index)];
        drawText (graphics, definition.label, labelRect, 9.0f, colour (colourMuted), false, 1);
        wchar_t valueText[64] {};
        if (definition.decimals <= 0)
            std::swprintf (valueText, 64, L"%d", static_cast<int> (std::lround (value)));
        else if (definition.decimals == 1)
            std::swprintf (valueText, 64, L"%.1f", value);
        else
            std::swprintf (valueText, 64, L"%.2f", value);
        auto valueRect = labelRect;
        valueRect.y += 12;
        drawText (graphics, valueText, valueRect, 10.0f, colour (colourText), false, 1);
    }

    for (int index = 0; index < SpatialMixerPlugin::stripCount; ++index)
        drawChannel (graphics, index, layouts[static_cast<std::size_t> (index)]);

    if (selectorVisible)
        drawSelector (graphics);
}

void SpatialMixerView::drawChannel (Gdiplus::Graphics& graphics, int channelIndex,
                                    const ChannelLayout& item)
{
    if (channelIndex < 0 || channelIndex >= static_cast<int> (displayedChannels.size()))
        return;
    const auto& state = displayedChannels[static_cast<std::size_t> (channelIndex)];
    const auto definition = stripDefinition (channelIndex);

    Gdiplus::SolidBrush surface (colour (colourSurface));
    Gdiplus::GraphicsPath panelPath;
    addRoundedRectangle (panelPath, item.panel.x, item.panel.y, item.panel.w, item.panel.h, 6.0f);
    graphics.FillPath (&surface, &panelPath);

    drawText (graphics, definition.name, item.name, definition.isEndpoint ? 13.0f : 14.0f,
              colour (colourText), true, definition.isEndpoint ? 1 : 0);
    if (definition.isEndpoint)
    {
        const auto width = channelIndex == 0 ? owner.getInputWidth() : owner.getOutputWidth();
        drawWidthKnob (graphics, item.stereoKnob, width);
        wchar_t stereoText[32] {};
        std::swprintf (stereoText, 32, L"Stereo %d%%",
                       static_cast<int> (std::lround (width * 100.0f)));
        drawText (graphics, stereoText, item.shortName, 10.0f, colour (colourMuted), false, 1);
    }
    else
    {
        drawText (graphics, definition.shortName, item.shortName, 11.0f, colour (colourMuted));
    }

    for (int slot = 0; slot < SpatialMixerPlugin::maxSlots; ++slot)
    {
        const auto& plugin = state.plugins[static_cast<std::size_t> (slot)];
        const auto& slotRect = item.slots[static_cast<std::size_t> (slot)];
        if (plugin.identifier.empty())
        {
            drawButton (graphics, slotRect, L"");
            continue;
        }

        Gdiplus::SolidBrush fill (colour (plugin.bypassed ? colourElevated : colourBorder));
        Gdiplus::Pen border (colour (colourBorder), 1.0f);
        Gdiplus::GraphicsPath slotPath;
        addRoundedRectangle (slotPath, slotRect.x, slotRect.y, slotRect.w, slotRect.h, 4.0f);
        graphics.FillPath (&fill, &slotPath);
        graphics.DrawPath (&border, &slotPath);

        Gdiplus::SolidBrush power (colour (plugin.bypassed ? colourSurface : colourAccent));
        graphics.FillEllipse (&power, slotRect.x + 5, slotRect.y + 11, 4, 4);
        Gdiplus::Pen separator (colour (colourSurface), 1.0f);
        graphics.DrawLine (&separator, slotRect.x + 14, slotRect.y + 4,
                           slotRect.x + 14, slotRect.y + slotRect.h - 4);
        drawText (graphics, plugin.name.empty() ? L"未命名插件" : plugin.name,
                  { slotRect.x + 20, slotRect.y + 1, slotRect.w - 24, slotRect.h - 2 },
                  12.0f, colour (plugin.bypassed ? colourMuted : colourText));
    }

    drawFader (graphics, item.fader, state.gainDb, owner.getStripLevels (channelIndex),
               definition.stereo);

    wchar_t gainText[64] {};
    if (state.gainDb <= -59.9f)
        std::swprintf (gainText, 64, L"-∞ dB");
    else
        std::swprintf (gainText, 64, L"%.1f dB", state.gainDb);
    drawText (graphics, gainText, item.gainValue, 12.0f, colour (colourText), false, 1);
    if (item.mute.w > 0 && item.mute.h > 0)
        drawButton (graphics, item.mute, L"静音", state.muted, state.muted);
}

void SpatialMixerView::drawText (Gdiplus::Graphics& graphics, const std::wstring& text, Rect area,
                                 float pixelSize, Gdiplus::Color textColour, bool bold,
                                 int alignment) const
{
    if (area.w <= 0 || area.h <= 0)
        return;
    Gdiplus::Font font (L"Microsoft YaHei", pixelSize,
                        bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular,
                        Gdiplus::UnitPixel);
    Gdiplus::StringFormat format;
    format.SetAlignment (alignment == 1 ? Gdiplus::StringAlignmentCenter
                         : alignment == 2 ? Gdiplus::StringAlignmentFar
                                          : Gdiplus::StringAlignmentNear);
    format.SetLineAlignment (Gdiplus::StringAlignmentCenter);
    format.SetTrimming (Gdiplus::StringTrimmingEllipsisCharacter);
    format.SetFormatFlags (Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::SolidBrush brush (textColour);
    Gdiplus::RectF bounds (static_cast<Gdiplus::REAL> (area.x), static_cast<Gdiplus::REAL> (area.y),
                           static_cast<Gdiplus::REAL> (area.w), static_cast<Gdiplus::REAL> (area.h));
    graphics.DrawString (text.c_str(), -1, &font, bounds, &format, &brush);
}

void SpatialMixerView::drawButton (Gdiplus::Graphics& graphics, Rect area, const std::wstring& text,
                                   bool active, bool danger) const
{
    if (area.w <= 0 || area.h <= 0)
        return;
    const auto fillColour = danger ? colourDanger : active ? colourAccent : colourElevated;
    Gdiplus::SolidBrush fill (colour (fillColour));
    Gdiplus::Pen pen (colour (active && ! danger ? colourAccentHover : colourBorder), 1.0f);
    Gdiplus::GraphicsPath path;
    addRoundedRectangle (path, area.x, area.y, area.w, area.h, 4.0f);
    graphics.FillPath (&fill, &path);
    graphics.DrawPath (&pen, &path);
    drawText (graphics, text, area.inset (4, 0), 12.0f,
              colour (active && ! danger ? colourBackground : colourText), false, 1);
}

void SpatialMixerView::drawFader (Gdiplus::Graphics& graphics, Rect area, float gainDb,
                                  const std::array<float, 2>& levels, bool stereoMeter) const
{
    if (area.w <= 0 || area.h <= 0)
        return;

    constexpr float minimumDb = -60.0f;
    constexpr float maximumDb = 12.0f;
    constexpr float range = maximumDb - minimumDb;

    const auto boundsX = static_cast<float> (area.x) + faderGeometry::horizontalInset;
    const auto boundsY = static_cast<float> (area.y) + faderGeometry::verticalInset;
    const auto boundsWidth = std::max (1.0f, area.w - 2.0f * faderGeometry::horizontalInset);
    const auto boundsHeight = std::max (1.0f, area.h - 2.0f * faderGeometry::verticalInset);
    const auto trackWidth = std::min (boundsWidth * faderGeometry::trackWidthFactor, 6.0f);
    const auto trackHeight = std::max (1.0f, boundsHeight - faderGeometry::thumbHeight);
    const auto trackX = boundsX + (boundsWidth - trackWidth) * 0.5f;
    const auto trackY = boundsY + (boundsHeight - trackHeight) * 0.5f;
    const auto trackBottom = trackY + trackHeight;
    Gdiplus::SolidBrush trackBackground (colour (0xFF0C0C0Cu));
    graphics.FillRectangle (&trackBackground, Gdiplus::RectF (trackX, trackY, trackWidth, trackHeight));

    constexpr float meterMinDb = -60.0f;
    constexpr float meterMaxDb = 6.0f;
    const auto barCount = stereoMeter ? 2 : 1;
    constexpr float barGap = 1.0f;
    const auto barWidth = stereoMeter ? (trackWidth - barGap) * 0.5f : trackWidth - 2.0f;
    for (int bar = 0; bar < barCount; ++bar)
    {
        const auto levelValue = stereoMeter ? levels[static_cast<std::size_t> (bar)]
                                            : 0.5f * (levels[0] + levels[1]);
        const auto db = std::clamp (linearToDb (levelValue), meterMinDb, meterMaxDb);
        const auto levelY = trackBottom - (db - meterMinDb) / (meterMaxDb - meterMinDb) * trackHeight;
        if (levelY >= trackBottom - 0.5f)
            continue;
        const auto meterColour = db >= -0.1f ? 0xFFE05252u
                                 : db >= -9.0f ? 0xFFE0C04Au : 0xFF45C46Au;
        Gdiplus::SolidBrush meterBrush (colour (meterColour));
        const auto barX = stereoMeter ? trackX + bar * (barWidth + barGap) : trackX + 1.0f;
        graphics.FillRectangle (&meterBrush, Gdiplus::RectF (barX, levelY, barWidth,
                                                             trackBottom - levelY));
    }

    const auto proportion = std::clamp ((gainDb - minimumDb) / range, 0.0f, 1.0f);
    const auto thumbCentreY = trackBottom - proportion * trackHeight;
    const auto constrainedThumbWidth = boundsWidth * faderGeometry::thumbWidthFactor;
    const auto thumbWidth = std::min (constrainedThumbWidth, faderGeometry::thumbWidth);
    const Gdiplus::RectF thumb (boundsX + (boundsWidth - thumbWidth) * 0.5f,
                                thumbCentreY - faderGeometry::thumbHeight * 0.5f,
                                thumbWidth, static_cast<float> (faderGeometry::thumbHeight));
    Gdiplus::SolidBrush thumbFill (colour (0x8C3C3C3Cu));
    Gdiplus::GraphicsPath thumbPath;
    addRoundedRectangle (thumbPath, static_cast<int> (std::lround (thumb.X)),
                         static_cast<int> (std::lround (thumb.Y)),
                         static_cast<int> (std::lround (thumb.Width)),
                         static_cast<int> (std::lround (thumb.Height)),
                         faderGeometry::thumbCornerRadius);
    graphics.FillPath (&thumbFill, &thumbPath);
    Gdiplus::Pen centreLine (colour (std::abs (gainDb) < 0.01f ? colourMuted : colourAccent), 1.0f);
    const auto centreY = static_cast<Gdiplus::REAL> (std::lround (thumbCentreY));
    graphics.DrawLine (&centreLine, thumb.X + faderGeometry::thumbCentreLineInset, centreY,
                       thumb.GetRight() - faderGeometry::thumbCentreLineInset, centreY);
}

void SpatialMixerView::drawWidthKnob (Gdiplus::Graphics& graphics, Rect area, float width) const
{
    drawKnob (graphics, area, std::clamp (width / 2.0f, 0.0f, 1.0f));
}

void SpatialMixerView::drawKnob (Gdiplus::Graphics& graphics, Rect area, float proportion) const
{
    if (area.w <= 0 || area.h <= 0)
        return;
    const auto size = static_cast<float> (std::min (area.w, area.h));
    const auto centreX = static_cast<Gdiplus::REAL> (area.x + area.w / 2);
    const auto centreY = static_cast<Gdiplus::REAL> (area.y + area.h / 2);
    const auto radius = size * 0.5f - 3.0f;
    const auto strokeWidth = std::max (3.5f, size * 0.11f);
    Gdiplus::RectF arcRect (centreX - radius, centreY - radius, radius * 2.0f, radius * 2.0f);

    Gdiplus::Pen backgroundPen (colour (colourBorder), strokeWidth);
    backgroundPen.SetStartCap (Gdiplus::LineCapRound);
    backgroundPen.SetEndCap (Gdiplus::LineCapRound);
    graphics.DrawArc (&backgroundPen, arcRect, 135.0f, 270.0f);

    const auto clampedProportion = std::clamp (proportion, 0.0f, 1.0f);
    const auto angle = 135.0f + 270.0f * clampedProportion;
    const auto sweep = angle - 135.0f;
    if (sweep > 0.01f)
    {
        Gdiplus::Pen valuePen (colour (colourAccent), strokeWidth);
        valuePen.SetStartCap (Gdiplus::LineCapRound);
        valuePen.SetEndCap (Gdiplus::LineCapRound);
        graphics.DrawArc (&valuePen, arcRect, 135.0f, sweep);
    }

    const auto radians = angle * 3.14159265358979323846f / 180.0f;
    Gdiplus::Pen pointer (colour (colourText), 1.6f);
    graphics.DrawLine (&pointer, centreX, centreY,
                       centreX + std::cos (radians) * (radius - 5.0f),
                       centreY + std::sin (radians) * (radius - 5.0f));
}

void SpatialMixerView::drawSelector (Gdiplus::Graphics& graphics)
{
    RECT client {};
    GetClientRect (window, &client);
    Gdiplus::SolidBrush backdrop (Gdiplus::Color (160, 0, 0, 0));
    graphics.FillRectangle (&backdrop, 0, 0, client.right, client.bottom);
    Gdiplus::SolidBrush panel (colour (colourBackground));
    Gdiplus::Pen border (colour (colourBorder), 1.0f);
    Gdiplus::GraphicsPath path;
    addRoundedRectangle (path, selectorRect.x, selectorRect.y, selectorRect.w, selectorRect.h, 6.0f);
    graphics.FillPath (&panel, &path);
    graphics.DrawPath (&border, &path);
    graphics.DrawRectangle (&border, selectorSearchRect.x, selectorSearchRect.y,
                            selectorSearchRect.w, selectorSearchRect.h);
    drawButton (graphics, selectorCloseRect, L"×");

    Gdiplus::Region previous;
    graphics.GetClip (&previous);
    graphics.SetClip (Gdiplus::Rect (selectorListRect.x, selectorListRect.y,
                                     selectorListRect.w, selectorListRect.h));
    const auto visibleRows = selectorListRect.h / selectorRowHeight + 1;
    for (int visible = 0; visible < visibleRows; ++visible)
    {
        const auto rowIndex = selectorScroll + visible;
        if (rowIndex < 0 || rowIndex >= static_cast<int> (selectorRows.size()))
            continue;
        const auto y = selectorListRect.y + visible * selectorRowHeight;
        if (rowIndex == selectedRow)
        {
            Gdiplus::SolidBrush highlight (colour (colourElevated));
            graphics.FillRectangle (&highlight, selectorListRect.x, y, selectorListRect.w,
                                    selectorRowHeight - 2);
        }
        const auto& description
            = availablePlugins[static_cast<std::size_t> (selectorRows[static_cast<std::size_t> (rowIndex)])];
        drawText (graphics, description.name,
                  { selectorListRect.x + 8, y, selectorListRect.w - 160, selectorRowHeight - 2 },
                  12.0f, colour (colourText));
        drawText (graphics, description.vendor,
                  { selectorListRect.x + selectorListRect.w - 148, y, 140, selectorRowHeight - 2 },
                  11.0f, colour (colourMuted), false, 2);
    }
    graphics.SetClip (&previous);

    if (selectorRows.empty())
        drawText (graphics, scanning.load() ? L"正在扫描插件..." : L"没有匹配的插件",
                  selectorListRect, 13.0f, colour (colourMuted), false, 1);
}

SpatialMixerView::Hit SpatialMixerView::hitTest (int x, int y) const
{
    if (selectorVisible)
    {
        if (selectorCloseRect.contains (x, y))
            return { HitType::selectorClose, -1, -1, -1 };
        if (selectorListRect.contains (x, y))
        {
            const auto row = selectorScroll + (y - selectorListRect.y) / selectorRowHeight;
            if (row >= 0 && row < static_cast<int> (selectorRows.size()))
                return { HitType::selectorPlugin, -1, -1, row };
        }
        return {};
    }
    if (scanRect.contains (x, y))
        return { HitType::scan, -1, -1, -1 };
    for (int index = 0; index < globalKnobCount; ++index)
    {
        if (globalKnobRects[static_cast<std::size_t> (index)].contains (x, y))
            return { HitType::globalKnob, -1, index, -1 };
    }
    for (int channel = 0; channel < SpatialMixerPlugin::stripCount; ++channel)
    {
        const auto& item = layouts[static_cast<std::size_t> (channel)];
        if (item.mute.w > 0 && item.mute.contains (x, y))
            return { HitType::mute, channel, -1, -1 };
        if (item.stereoKnob.contains (x, y))
            return { channel == 0 ? HitType::inputWidth : HitType::outputWidth,
                     channel, -1, -1 };
        if (item.fader.contains (x, y))
            return { HitType::fader, channel, -1, -1 };
        for (int slot = 0; slot < SpatialMixerPlugin::maxSlots; ++slot)
        {
            const bool hasPlugin = channel < static_cast<int> (displayedChannels.size())
                && ! displayedChannels[static_cast<std::size_t> (channel)]
                        .plugins[static_cast<std::size_t> (slot)].identifier.empty();
            if (hasPlugin && item.slotBypass[static_cast<std::size_t> (slot)].contains (x, y))
                return { HitType::slotBypass, channel, slot, -1 };
            if (item.slots[static_cast<std::size_t> (slot)].contains (x, y))
                return { HitType::slot, channel, slot, -1 };
        }
    }
    return {};
}

void SpatialMixerView::handleMouseDown (int x, int y, bool doubleClick)
{
    const auto hit = hitTest (x, y);
    if (selectorVisible)
    {
        if (hit.type == HitType::selectorClose)
            closePluginChooser();
        else if (hit.type == HitType::selectorPlugin)
        {
            selectedRow = hit.row;
            chooseSelectorRow (hit.row);
            return;
        }
        else if (! selectorRect.contains (x, y))
            closePluginChooser();
        InvalidateRect (window, nullptr, FALSE);
        return;
    }

    switch (hit.type)
    {
        case HitType::scan:
            startPluginScan();
            break;
        case HitType::inputWidth:
            if (doubleClick)
                owner.setInputWidth (1.0f);
            else
            {
                dragging = true;
                dragHit = hit;
                dragStartY = y;
                dragStartValue = owner.getInputWidth();
                SetCapture (window);
            }
            break;
        case HitType::outputWidth:
            if (doubleClick)
                owner.setOutputWidth (1.0f);
            else
            {
                dragging = true;
                dragHit = hit;
                dragStartY = y;
                dragStartValue = owner.getOutputWidth();
                SetCapture (window);
            }
            break;
        case HitType::globalKnob:
            if (doubleClick)
                owner.setGlobalParameter (
                    globalKnobDefinitions[static_cast<std::size_t> (hit.slot)].parameter,
                    SpatialMixerPlugin::globalParameterDefault (
                        globalKnobDefinitions[static_cast<std::size_t> (hit.slot)].parameter));
            else
            {
                dragging = true;
                dragHit = hit;
                dragStartY = y;
                dragStartValue = owner.getGlobalParameter (
                    globalKnobDefinitions[static_cast<std::size_t> (hit.slot)].parameter);
                SetCapture (window);
            }
            break;
        case HitType::slot:
        {
            const bool hasPlugin = hit.channel < static_cast<int> (displayedChannels.size())
                && ! displayedChannels[static_cast<std::size_t> (hit.channel)]
                        .plugins[static_cast<std::size_t> (hit.slot)].identifier.empty();
            if (hasPlugin)
                openPluginWindow (hit.channel, hit.slot);
            else
                showPluginChooser (hit.channel, hit.slot);
            break;
        }
        case HitType::slotBypass:
        {
            const auto state = owner.getStripState (hit.channel, false);
            owner.setStripSlotBypassed (hit.channel, hit.slot,
                                   ! state.plugins[static_cast<std::size_t> (hit.slot)].bypassed);
            break;
        }
        case HitType::mute:
        {
            const auto state = owner.getStripState (hit.channel, false);
            owner.setStripMuted (hit.channel, ! state.muted);
            break;
        }
        case HitType::fader:
            if (doubleClick)
                owner.setStripGainDb (hit.channel, 0.0f);
            else
            {
                dragging = true;
                dragHit = hit;
                dragStartY = y;
                dragStartValue = owner.getStripState (hit.channel, false).gainDb;
                SetCapture (window);
            }
            break;
        default:
            break;
    }
    InvalidateRect (window, nullptr, FALSE);
}

void SpatialMixerView::handleMouseMove (int, int y, bool shiftDown)
{
    if (! dragging)
        return;
    const auto sensitivity = shiftDown ? 0.1 : 1.0;
    if (dragHit.type == HitType::fader)
    {
        const auto& faderArea = layouts[static_cast<std::size_t> (dragHit.channel)].fader;
        const auto trackHeight = std::max (1, faderArea.h - 4 - faderGeometry::thumbHeight);
        const auto value = dragStartValue
            + (dragStartY - y) / static_cast<double> (trackHeight) * 72.0 * sensitivity;
        owner.setStripGainDb (dragHit.channel,
                                static_cast<float> (std::min (value, 12.0)));
    }
    else if (dragHit.type == HitType::inputWidth || dragHit.type == HitType::outputWidth)
    {
        const auto value = dragStartValue + (dragStartY - y) / 150.0 * 2.0 * sensitivity;
        const auto clamped = static_cast<float> (std::clamp (value, 0.0, 2.0));
        if (dragHit.type == HitType::inputWidth)
            owner.setInputWidth (clamped);
        else
            owner.setOutputWidth (clamped);
    }
    else if (dragHit.type == HitType::globalKnob)
    {
        const auto& definition = globalKnobDefinitions[static_cast<std::size_t> (dragHit.slot)];
        const auto span = static_cast<double> (definition.maximum - definition.minimum);
        const auto value = dragStartValue + (dragStartY - y) / 150.0 * span * sensitivity;
        owner.setGlobalParameter (definition.parameter, static_cast<float> (
            std::clamp (value, static_cast<double> (definition.minimum),
                        static_cast<double> (definition.maximum))));
    }
    InvalidateRect (window, nullptr, FALSE);
}

void SpatialMixerView::handleMouseUp()
{
    if (! dragging)
        return;
    dragging = false;
    dragHit = {};
    ReleaseCapture();
}

void SpatialMixerView::handleWheel (int, int, int delta)
{
    if (selectorVisible)
    {
        selectorScroll += delta > 0 ? -3 : 3;
        clampSelectorScroll();
    }
    InvalidateRect (window, nullptr, FALSE);
}

void SpatialMixerView::showSlotMenu (int channelIndex, int slotIndex)
{
    if (slotIndex < 0 || slotIndex >= SpatialMixerPlugin::maxSlots)
        return;
    const auto state = owner.getStripState (channelIndex, false);
    if (state.plugins[static_cast<std::size_t> (slotIndex)].identifier.empty())
    {
        showPluginChooser (channelIndex, slotIndex);
        return;
    }
    HMENU menu = CreatePopupMenu();
    AppendMenuW (menu, MF_STRING, 1, L"打开插件界面");
    AppendMenuW (menu, MF_STRING, 2, L"替换插件...");
    AppendMenuW (menu, MF_STRING, 3, L"移除插件");
    POINT point { layouts[static_cast<std::size_t> (channelIndex)]
                      .slots[static_cast<std::size_t> (slotIndex)].x,
                  layouts[static_cast<std::size_t> (channelIndex)]
                      .slots[static_cast<std::size_t> (slotIndex)].y + 26 };
    ClientToScreen (window, &point);
    const auto command = TrackPopupMenu (menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                         point.x, point.y, 0, window, nullptr);
    DestroyMenu (menu);
    if (command == 1)
        openPluginWindow (channelIndex, slotIndex);
    else if (command == 2)
        showPluginChooser (channelIndex, slotIndex);
    else if (command == 3)
        owner.clearStripSlotPlugin (channelIndex, slotIndex);
    InvalidateRect (window, nullptr, FALSE);
}

void SpatialMixerView::startPluginScan()
{
    if (scanning.load())
        return;
    if (scanThread.joinable())
        scanThread.join();
    cancelScan.store (false);
    scanning.store (true);
    status = L"正在扫描 VST3...";
    scanThread = std::thread ([this]
    {
        auto result = nativevst3::scanPlugins (nativevst3::getDefaultScanDirectories(), &cancelScan);
        {
            std::lock_guard<std::mutex> lock (scanMutex);
            completedScan = std::move (result);
            scanResultReady = true;
        }
        scanning.store (false);
        if (window != nullptr)
            PostMessageW (window, scanCompleteMessage, 0, 0);
    });
    InvalidateRect (window, nullptr, FALSE);
}

void SpatialMixerView::finishPluginScan()
{
    if (scanThread.joinable())
        scanThread.join();
    {
        std::lock_guard<std::mutex> lock (scanMutex);
        if (! scanResultReady)
            return;
        availablePlugins = std::move (completedScan);
        completedScan.clear();
        scanResultReady = false;
        hasPluginCache = true;
        {
            std::lock_guard<std::mutex> cacheLock (pluginCacheMutex);
            processPluginCache = availablePlugins;
            processPluginCacheValid = true;
        }
    }
    savePluginCacheFile (availablePlugins);
    status = L"扫描完成：" + std::to_wstring (availablePlugins.size()) + L" 个 VST3 插件"
             + L"，总延迟 " + std::to_wstring (owner.getTotalLatencySamples()) + L" 采样";
    if (selectorVisible)
        rebuildSelectorRows();
    InvalidateRect (window, nullptr, FALSE);
}

void SpatialMixerView::showPluginChooser (int channelIndex, int slotIndex)
{
    closePluginChooser();
    selectorVisible = true;
    selectorChannel = channelIndex;
    selectorSlot = slotIndex;
    layout();
    selectorScroll = 0;
    selectedRow = -1;

    searchEdit = CreateWindowExW (0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                  selectorSearchRect.x, selectorSearchRect.y,
                                  selectorSearchRect.w, selectorSearchRect.h,
                                  window, nullptr, GetModuleHandleW (nullptr), nullptr);
    if (searchEdit != nullptr)
    {
        static HFONT font = CreateFontW (-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                         DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                         CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
        SendMessageW (searchEdit, WM_SETFONT, reinterpret_cast<WPARAM> (font), TRUE);
        SendMessageW (searchEdit, EM_SETCUEBANNER, TRUE,
                      reinterpret_cast<LPARAM> (L"搜索插件..."));
        originalSearchEditProc = reinterpret_cast<WNDPROC> (
            SetWindowLongPtrW (searchEdit, GWLP_WNDPROC,
                               reinterpret_cast<LONG_PTR> (&SpatialMixerView::editProc)));
        SetFocus (searchEdit);
    }
    rebuildSelectorRows();
    if (availablePlugins.empty() && ! hasPluginCache && ! scanning.load())
        startPluginScan();
    InvalidateRect (window, nullptr, FALSE);
}

void SpatialMixerView::closePluginChooser()
{
    if (searchEdit != nullptr)
    {
        auto* edit = searchEdit;
        searchEdit = nullptr;
        originalSearchEditProc = nullptr;
        DestroyWindow (edit);
    }
    selectorVisible = false;
    selectorChannel = selectorSlot = -1;
    selectorRows.clear();
    selectedRow = -1;
    selectorScroll = 0;
    if (window != nullptr)
        InvalidateRect (window, nullptr, FALSE);
}

void SpatialMixerView::rebuildSelectorRows()
{
    selectorRows.clear();
    std::wstring query;
    if (searchEdit != nullptr)
    {
        const auto length = GetWindowTextLengthW (searchEdit);
        std::vector<wchar_t> buffer (static_cast<std::size_t> (length + 1), L'\0');
        GetWindowTextW (searchEdit, buffer.data(), length + 1);
        query = lowerCase (buffer.data());
    }

    for (int index = 0; index < static_cast<int> (availablePlugins.size()); ++index)
    {
        const auto& plugin = availablePlugins[static_cast<std::size_t> (index)];
        if (! query.empty() && lowerCase (plugin.name).find (query) == std::wstring::npos
            && lowerCase (plugin.vendor).find (query) == std::wstring::npos)
            continue;
        selectorRows.push_back (index);
    }
    std::sort (selectorRows.begin(), selectorRows.end(), [&] (int a, int b)
    {
        return lowerCase (availablePlugins[static_cast<std::size_t> (a)].name)
            < lowerCase (availablePlugins[static_cast<std::size_t> (b)].name);
    });
    if (selectedRow < 0 || selectedRow >= static_cast<int> (selectorRows.size()))
        selectedRow = selectorRows.empty() ? -1 : 0;
    clampSelectorScroll();
}

void SpatialMixerView::chooseSelectorRow (int row)
{
    if (row < 0 || row >= static_cast<int> (selectorRows.size()))
        return;
    const auto& description
        = availablePlugins[static_cast<std::size_t> (selectorRows[static_cast<std::size_t> (row)])];
    const auto error = owner.setStripSlotPlugin (selectorChannel, selectorSlot,
                                            description.identifier());
    status = error.empty() ? L"已加载：" + description.name : error;
    closePluginChooser();
}

void SpatialMixerView::updateSearchText()
{
    selectorScroll = 0;
    selectedRow = -1;
    rebuildSelectorRows();
    InvalidateRect (window, nullptr, FALSE);
}

void SpatialMixerView::openPluginWindow (int channelIndex, int slotIndex)
{
    const std::pair<int, int> key { channelIndex, slotIndex };
    if (pluginWindows.find (key) != pluginWindows.end())
        return;
    auto* view = owner.createStripSlotEditor (channelIndex, slotIndex);
    if (view == nullptr)
    {
        status = L"该插件没有可用的编辑器界面";
        InvalidateRect (window, nullptr, FALSE);
        return;
    }
    const auto state = owner.getStripState (channelIndex, false);
    auto editor = std::make_unique<InnerEditorWindow> (
        *this, key, state.plugins[static_cast<std::size_t> (slotIndex)].name, view);
    pluginWindows[key] = std::move (editor);
}

void SpatialMixerView::closePluginWindow (std::pair<int, int> key)
{
    pluginWindows.erase (key);
}

void SpatialMixerView::closeAllPluginWindows()
{
    pluginWindows.clear();
}

LRESULT CALLBACK SpatialMixerView::windowProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_NCCREATE)
    {
        auto* create = reinterpret_cast<CREATESTRUCTW*> (lParam);
        SetWindowLongPtrW (hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR> (create->lpCreateParams));
        return TRUE;
    }
    if (auto* view = reinterpret_cast<SpatialMixerView*> (
            GetWindowLongPtrW (hwnd, GWLP_USERDATA)))
        return view->handleMessage (message, wParam, lParam);
    return DefWindowProcW (hwnd, message, wParam, lParam);
}

LRESULT SpatialMixerView::handleMessage (UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
        {
            PAINTSTRUCT paintStruct {};
            const auto dc = BeginPaint (window, &paintStruct);
            paint (dc);
            EndPaint (window, &paintStruct);
            return 0;
        }
        case WM_SIZE:
            layout();
            InvalidateRect (window, nullptr, FALSE);
            return 0;
        case WM_TIMER:
            if (wParam == 1)
            {
                const auto revision = owner.getRevision();
                if (revision != lastRevision)
                {
                    lastRevision = revision;
                    refreshChannelCache();
                }
                InvalidateRect (window, nullptr, FALSE);
                return 0;
            }
            break;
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
        case WM_CAPTURECHANGED:
            dragging = false;
            dragHit = {};
            return 0;
        case WM_RBUTTONUP:
        {
            const auto hit = hitTest (GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam));
            if (hit.type == HitType::slot)
                showSlotMenu (hit.channel, hit.slot);
            return 0;
        }
        case WM_MOUSEWHEEL:
        {
            POINT point { GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam) };
            ScreenToClient (window, &point);
            handleWheel (point.x, point.y, GET_WHEEL_DELTA_WPARAM (wParam));
            return 0;
        }
        case WM_SETCURSOR:
        {
            POINT point {};
            GetCursorPos (&point);
            ScreenToClient (window, &point);
            const auto hit = hitTest (point.x, point.y);
            SetCursor (LoadCursorW (nullptr,
                hit.type == HitType::fader || hit.type == HitType::inputWidth
                    || hit.type == HitType::outputWidth || hit.type == HitType::globalKnob
                    ? IDC_SIZENS : IDC_ARROW));
            return TRUE;
        }
        case WM_KEYDOWN:
            if (selectorVisible && wParam == VK_ESCAPE)
            {
                closePluginChooser();
                return 0;
            }
            if (selectorVisible && wParam == VK_RETURN)
            {
                chooseSelectorRow (selectedRow);
                return 0;
            }
            break;
        case WM_COMMAND:
            if (searchEdit != nullptr && reinterpret_cast<HWND> (lParam) == searchEdit)
            {
                if (HIWORD (wParam) == EN_UPDATE)
                    updateSearchText();
                return 0;
            }
            break;
        case WM_CTLCOLOREDIT:
        {
            HDC dc = reinterpret_cast<HDC> (wParam);
            SetTextColor (dc, RGB (0xE5, 0xE5, 0xE5));
            SetBkColor (dc, RGB (0x24, 0x24, 0x24));
            static HBRUSH brush = CreateSolidBrush (RGB (0x24, 0x24, 0x24));
            return reinterpret_cast<LRESULT> (brush);
        }
        default:
            if (message == scanCompleteMessage)
            {
                finishPluginScan();
                return 0;
            }
            if (message == closeInnerWindowMessage)
            {
                closePluginWindow ({ static_cast<int> (wParam), static_cast<int> (lParam) });
                return 0;
            }
            if (message == WM_DESTROY)
            {
                window = nullptr;
                return 0;
            }
            break;
    }
    return DefWindowProcW (window, message, wParam, lParam);
}

LRESULT CALLBACK SpatialMixerView::editProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    HWND parent = GetParent (hwnd);
    auto* view = parent != nullptr ? reinterpret_cast<SpatialMixerView*> (
        GetWindowLongPtrW (parent, GWLP_USERDATA)) : nullptr;
    if (view == nullptr)
        return DefWindowProcW (hwnd, message, wParam, lParam);

    if (message == WM_KEYDOWN && hwnd == view->searchEdit)
    {
        if (wParam == VK_ESCAPE)
        {
            view->closePluginChooser();
            return 0;
        }
        if (wParam == VK_RETURN)
        {
            view->chooseSelectorRow (view->selectedRow);
            return 0;
        }
        if (wParam == VK_DOWN || wParam == VK_UP)
        {
            const auto direction = wParam == VK_DOWN ? 1 : -1;
            auto row = view->selectedRow + direction;
            if (row >= 0 && row < static_cast<int> (view->selectorRows.size()))
            {
                view->selectedRow = row;
                const auto visible = std::max (1, view->selectorListRect.h / selectorRowHeight);
                if (row < view->selectorScroll)
                    view->selectorScroll = row;
                if (row >= view->selectorScroll + visible)
                    view->selectorScroll = row - visible + 1;
                InvalidateRect (view->window, nullptr, FALSE);
            }
            return 0;
        }
    }
    if (view->originalSearchEditProc != nullptr)
        return CallWindowProcW (view->originalSearchEditProc, hwnd, message, wParam, lParam);
    return DefWindowProcW (hwnd, message, wParam, lParam);
}

} // namespace spatial
} // namespace minimixer
