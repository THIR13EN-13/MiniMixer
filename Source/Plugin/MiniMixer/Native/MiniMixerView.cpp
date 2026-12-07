#include "MiniMixerView.h"
#include "../../../LookAndFeel/FaderGeometry.h"

#include <windowsx.h>
#include <commctrl.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>
#include <map>

namespace minimixer
{
namespace mm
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
constexpr Gdiplus::ARGB colourNeutral = 0xFF6A6A6Au;
constexpr Gdiplus::ARGB colourDanger = 0xFFE74C3Cu;
constexpr Gdiplus::ARGB colourGreen = 0xFF2ECC71u;
constexpr Gdiplus::ARGB colourYellow = 0xFFF1C40Fu;

constexpr int toolbarHeight = 40;
constexpr int stripWidth = 148;
constexpr int stripGap = 8;
// 最小窗口宽度：只保留轨道左右各一个 stripGap 的空白。
constexpr int minimumWindowWidth = stripWidth + 2 * stripGap;
constexpr int minimumWindowHeight = 500;
constexpr int toolbarButtonMaxWidth = 110;
constexpr int toolbarButtonHeight = 28;
constexpr int stripHeight = 469;
constexpr int selectorRowHeight = 28;

std::mutex pluginCacheMutex;
std::vector<nativevst3::PluginDescription> processPluginCache;
bool processPluginCacheValid = false;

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

std::wstring lowerCase (std::wstring text)
{
    std::transform (text.begin(), text.end(), text.begin(), [] (wchar_t c)
    {
        return static_cast<wchar_t> (std::towlower (c));
    });
    return text;
}

double readViewSettings (float& faderMaximum)
{
    wchar_t exePath[MAX_PATH] {};
    const auto length = GetModuleFileNameW (nullptr, exePath, MAX_PATH);
    if (length == 0)
        return 1.0;
    std::wstring path (exePath, length);
    const auto slash = path.find_last_of (L"\\/");
    if (slash == std::wstring::npos)
        return 1.0;
    path = path.substr (0, slash + 1) + L"Data\\MiniMixer.settings";
    FILE* file = nullptr;
    if (_wfopen_s (&file, path.c_str(), L"rb") != 0 || file == nullptr)
        return 1.0;
    std::string text;
    char chunk[512];
    while (const auto count = std::fread (chunk, 1, sizeof (chunk), file))
        text.append (chunk, count);
    std::fclose (file);
    auto readInt = [&] (const char* key, int fallback)
    {
        const std::string token = std::string (key) + "=";
        auto position = text.find (token);
        if (position == std::string::npos)
            return fallback;
        return std::atoi (text.c_str() + position + token.size());
    };
    const auto version = readInt ("controlAdjustmentPrecisionVersion", 1);
    const auto precision = readInt ("controlAdjustmentPrecision", version >= 2 ? 2 : 1);
    const auto maximum = readInt ("faderMaximumDb", 12);
    if (maximum == 0 || maximum == 6 || maximum == 12)
        faderMaximum = static_cast<float> (maximum);
    constexpr double values[] { 4.0, 2.0, 1.0, 0.5, 0.25 };
    return values[std::clamp (precision, 0, 4)];
}

std::wstring getPersistentPluginCachePath()
{
    HMODULE module = nullptr;
    const auto flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                       | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (! GetModuleHandleExW (flags, reinterpret_cast<LPCWSTR> (&getPersistentPluginCachePath),
                              &module))
        return {};
    std::wstring modulePath (32768, L'\0');
    const auto length = GetModuleFileNameW (module, modulePath.data(),
                                            static_cast<DWORD> (modulePath.size()));
    if (length == 0 || length >= modulePath.size())
        return {};
    modulePath.resize (length);
    const auto slash = modulePath.find_last_of (L"\\/");
    if (slash == std::wstring::npos)
        return {};
    const auto directory = modulePath.substr (0, slash) + L"\\MiniMixerCache";
    if (! CreateDirectoryW (directory.c_str(), nullptr)
        && GetLastError() != ERROR_ALREADY_EXISTS)
        return {};
    return directory + L"\\NativeVST3Cache.bin";
}

constexpr std::uint32_t pluginCacheMagic = 0x4D4D5643u;
constexpr std::uint32_t pluginCacheVersion = 1;
constexpr std::uint32_t maximumCachedPlugins = 16384;
constexpr std::uint32_t maximumCachedStringCharacters = 32768;

void appendCacheU32 (std::vector<std::uint8_t>& data, std::uint32_t value)
{
    for (int shift = 0; shift < 32; shift += 8)
        data.push_back (static_cast<std::uint8_t> (value >> shift));
}

bool appendCacheString (std::vector<std::uint8_t>& data, const std::wstring& text)
{
    if (text.size() > maximumCachedStringCharacters)
        return false;
    appendCacheU32 (data, static_cast<std::uint32_t> (text.size()));
    const auto* bytes = reinterpret_cast<const std::uint8_t*> (text.data());
    data.insert (data.end(), bytes, bytes + text.size() * sizeof (wchar_t));
    return true;
}

class PersistentCacheReader
{
public:
    explicit PersistentCacheReader (const std::vector<std::uint8_t>& source) : data (source) {}

    bool readU32 (std::uint32_t& value)
    {
        if (position + 4 > data.size())
            return false;
        value = static_cast<std::uint32_t> (data[position])
                | (static_cast<std::uint32_t> (data[position + 1]) << 8)
                | (static_cast<std::uint32_t> (data[position + 2]) << 16)
                | (static_cast<std::uint32_t> (data[position + 3]) << 24);
        position += 4;
        return true;
    }

    bool readString (std::wstring& text)
    {
        std::uint32_t count = 0;
        if (! readU32 (count) || count > maximumCachedStringCharacters)
            return false;
        const auto byteCount = static_cast<std::size_t> (count) * sizeof (wchar_t);
        if (position + byteCount > data.size())
            return false;
        text.assign (reinterpret_cast<const wchar_t*> (data.data() + position), count);
        position += byteCount;
        return true;
    }

    bool readClassId (std::array<std::uint8_t, 16>& classId)
    {
        if (position + classId.size() > data.size())
            return false;
        std::memcpy (classId.data(), data.data() + position, classId.size());
        position += classId.size();
        return true;
    }

    bool finished() const { return position == data.size(); }

private:
    const std::vector<std::uint8_t>& data;
    std::size_t position = 0;
};

bool loadPersistentPluginCache (std::vector<nativevst3::PluginDescription>& result)
{
    const auto path = getPersistentPluginCachePath();
    if (path.empty())
        return false;
    FILE* file = nullptr;
    if (_wfopen_s (&file, path.c_str(), L"rb") != 0 || file == nullptr)
        return false;
    if (_fseeki64 (file, 0, SEEK_END) != 0)
    {
        std::fclose (file);
        return false;
    }
    const auto length = _ftelli64 (file);
    if (length < 12 || length > 64 * 1024 * 1024 || _fseeki64 (file, 0, SEEK_SET) != 0)
    {
        std::fclose (file);
        return false;
    }
    std::vector<std::uint8_t> data (static_cast<std::size_t> (length));
    const auto bytesRead = std::fread (data.data(), 1, data.size(), file);
    std::fclose (file);
    if (bytesRead != data.size())
        return false;

    PersistentCacheReader reader (data);
    std::uint32_t magic = 0, version = 0, count = 0;
    if (! reader.readU32 (magic) || ! reader.readU32 (version) || ! reader.readU32 (count)
        || magic != pluginCacheMagic || version != pluginCacheVersion
        || count > maximumCachedPlugins)
        return false;
    std::vector<nativevst3::PluginDescription> parsed;
    parsed.reserve (count);
    for (std::uint32_t index = 0; index < count; ++index)
    {
        nativevst3::PluginDescription description;
        if (! reader.readString (description.filePath) || ! reader.readString (description.name)
            || ! reader.readString (description.vendor) || ! reader.readClassId (description.classId)
            || description.filePath.empty())
            return false;
        parsed.push_back (std::move (description));
    }
    if (! reader.finished())
        return false;
    result = std::move (parsed);
    return true;
}

void savePersistentPluginCache (const std::vector<nativevst3::PluginDescription>& descriptions)
{
    const auto path = getPersistentPluginCachePath();
    if (path.empty() || descriptions.size() > maximumCachedPlugins)
        return;
    std::vector<std::uint8_t> data;
    appendCacheU32 (data, pluginCacheMagic);
    appendCacheU32 (data, pluginCacheVersion);
    appendCacheU32 (data, static_cast<std::uint32_t> (descriptions.size()));
    for (const auto& description : descriptions)
    {
        if (! appendCacheString (data, description.filePath)
            || ! appendCacheString (data, description.name)
            || ! appendCacheString (data, description.vendor))
            return;
        data.insert (data.end(), description.classId.begin(), description.classId.end());
    }

    const auto temporaryPath = path + L"." + std::to_wstring (GetCurrentProcessId())
                               + L"." + std::to_wstring (GetCurrentThreadId()) + L".tmp";
    FILE* file = nullptr;
    if (_wfopen_s (&file, temporaryPath.c_str(), L"wb") != 0 || file == nullptr)
        return;
    const auto written = std::fwrite (data.data(), 1, data.size(), file);
    const auto closed = std::fclose (file) == 0;
    if (written != data.size() || ! closed
        || ! MoveFileExW (temporaryPath.c_str(), path.c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        DeleteFileW (temporaryPath.c_str());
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

class MiniMixerView::InnerEditorWindow final : public Steinberg::IPlugFrame
{
public:
    InnerEditorWindow (MiniMixerView& ownerView, std::pair<int, int> slotKey,
                       const std::wstring& title, Steinberg::IPlugView* childView)
        : owner (ownerView), key (slotKey), child (childView)
    {
        static bool registered = false;
        constexpr auto* className = L"MiniMixerNativeInnerEditor";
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
        // 插件报告不可缩放时去掉 WS_THICKFRAME / WS_MAXIMIZEBOX，边框无法拖动。
        const bool resizable = child == nullptr || child->canResize() == Steinberg::kResultTrue;
        frameStyle = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
        if (resizable)
            frameStyle |= WS_THICKFRAME | WS_MAXIMIZEBOX;
        RECT initial { 0, 0, width, height };
        AdjustWindowRect (&initial, frameStyle, FALSE);
        hwnd = CreateWindowExW (0, className, title.c_str(), frameStyle,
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
        AdjustWindowRect (&adjusted, frameStyle, FALSE);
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
    MiniMixerView& owner;
    std::pair<int, int> key;
    Steinberg::IPlugView* child = nullptr;
    bool childAttached = false;
    DWORD frameStyle = WS_OVERLAPPEDWINDOW;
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
                    PostMessageW (self->owner.window, MiniMixerView::closeInnerWindowMessage,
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

MiniMixerView::MiniMixerView (MiniMixerPlugin& plugin) : owner (plugin)
{
    ensureGdiplus();
    dragSensitivity = readViewSettings (faderMaximumDb);
    {
        std::lock_guard<std::mutex> lock (pluginCacheMutex);
        if (processPluginCacheValid)
        {
            availablePlugins = processPluginCache;
            hasPluginCache = true;
        }
    }
    if (! hasPluginCache)
    {
        std::vector<nativevst3::PluginDescription> diskCache;
        if (loadPersistentPluginCache (diskCache))
        {
            availablePlugins = diskCache;
            hasPluginCache = true;
            std::lock_guard<std::mutex> lock (pluginCacheMutex);
            processPluginCache = std::move (diskCache);
            processPluginCacheValid = true;
        }
    }
    if (hasPluginCache)
        status = L"已缓存 " + std::to_wstring (availablePlugins.size()) + L" 个 VST3 插件";
    Steinberg::ViewRect initial (0, 0, naturalWidth(), naturalHeight());
    setRect (initial);
    owner.setPreChangeCallback ([this] { closeAllPluginWindows(); });
}

MiniMixerView::~MiniMixerView()
{
    cancelScan.store (true);
    if (scanThread.joinable())
        scanThread.join();
    owner.setPreChangeCallback (nullptr);
    closeAllPluginWindows();
    destroyWindow();
}

Steinberg::tresult PLUGIN_API MiniMixerView::isPlatformTypeSupported (Steinberg::FIDString type)
{
    return type != nullptr && std::strcmp (type, Steinberg::kPlatformTypeHWND) == 0
               ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API MiniMixerView::attached (void* parent, Steinberg::FIDString type)
{
    if (parent == nullptr || window != nullptr || isPlatformTypeSupported (type) != Steinberg::kResultTrue)
        return Steinberg::kResultFalse;
    systemWindow = parent;
    createWindow (static_cast<HWND> (parent));
    if (window == nullptr)
        return Steinberg::kResultFalse;
    SetTimer (window, 1, 33, nullptr);
    owner.setPreChangeCallback ([this] { closeAllPluginWindows(); });
    if (! hasPluginCache)
        startPluginScan();
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API MiniMixerView::removed()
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

Steinberg::tresult PLUGIN_API MiniMixerView::onSize (Steinberg::ViewRect* newSize)
{
    if (newSize == nullptr)
        return Steinberg::kInvalidArgument;
    // 宿主直接下发小于最小值的尺寸时同样拒绝，窗口保持最小尺寸。
    const auto width = std::max (minimumWindowWidth, newSize->right - newSize->left);
    const auto height = std::max (minimumWindowHeight, newSize->bottom - newSize->top);
    Steinberg::ViewRect clamped (newSize->left, newSize->top,
                                 newSize->left + width, newSize->top + height);
    setRect (clamped);
    if (window != nullptr)
        SetWindowPos (window, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER);
    clampScroll();
    InvalidateRect (window, nullptr, FALSE);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API MiniMixerView::checkSizeConstraint (Steinberg::ViewRect* requested)
{
    if (requested == nullptr)
        return Steinberg::kInvalidArgument;
    // 达到最小尺寸后不再接受更小的尺寸，避免宿主继续按鼠标收缩窗口。
    if (requested->right - requested->left < minimumWindowWidth)
        requested->right = requested->left + minimumWindowWidth;
    if (requested->bottom - requested->top < minimumWindowHeight)
        requested->bottom = requested->top + minimumWindowHeight;
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API MiniMixerView::onKeyDown (Steinberg::char16, Steinberg::int16 keyCode, Steinberg::int16)
{
    if (selectorVisible && keyCode == VK_ESCAPE)
    {
        closePluginChooser();
        InvalidateRect (window, nullptr, FALSE);
        return Steinberg::kResultTrue;
    }
    if (selectorVisible && keyCode == VK_RETURN)
    {
        chooseSelectorRow (selectedSelectorRow);
        return Steinberg::kResultTrue;
    }
    return Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API MiniMixerView::onWheel (float distance)
{
    if (selectorVisible)
    {
        selectorScroll = std::max (0, selectorScroll - static_cast<int> (distance * 3.0f));
    }
    else
    {
        scrollOffset -= static_cast<int> (distance * 96.0f);
        clampScroll();
    }
    InvalidateRect (window, nullptr, FALSE);
    return Steinberg::kResultTrue;
}

void MiniMixerView::createWindow (HWND parent)
{
    static bool registered = false;
    constexpr auto* className = L"MiniMixerNativeMainView";
    if (! registered)
    {
        WNDCLASSEXW wc {};
        wc.cbSize = sizeof (wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = &MiniMixerView::windowProc;
        wc.hInstance = GetModuleHandleW (nullptr);
        wc.hCursor = LoadCursorW (nullptr, IDC_ARROW);
        wc.lpszClassName = className;
        if (RegisterClassExW (&wc) == 0)
            return;
        registered = true;
    }
    window = CreateWindowExW (0, className, L"MiniMixer", WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS,
                              0, 0, rect.right - rect.left, rect.bottom - rect.top,
                              parent, nullptr, GetModuleHandleW (nullptr), this);
}

void MiniMixerView::destroyWindow()
{
    commitTrackNameEdit (false);
    closePluginChooser();
    if (window != nullptr)
    {
        DestroyWindow (window);
        window = nullptr;
    }
    dragging = false;
}

int MiniMixerView::naturalWidth() const
{
    const auto tracks = std::max (1, owner.getNumTracks());
    return std::clamp (stripGap + tracks * (stripWidth + stripGap),
                       minimumWindowWidth, 1400);
}

int MiniMixerView::naturalHeight() const
{
    return toolbarHeight + 12 + stripHeight + 2 * stripGap + 14;
}

void MiniMixerView::requestNaturalSize()
{
    const auto currentWidth = rect.right - rect.left;
    const auto currentHeight = rect.bottom - rect.top;
    if (currentWidth == naturalWidth() && currentHeight == naturalHeight())
        return;
    Steinberg::ViewRect requested (rect.left, rect.top,
                                   rect.left + naturalWidth(), rect.top + naturalHeight());
    if (plugFrame == nullptr || plugFrame->resizeView (this, &requested) != Steinberg::kResultOk)
        onSize (&requested);
}

void MiniMixerView::clampScroll()
{
    if (window != nullptr)
        layout();
    scrollOffset = std::clamp (scrollOffset, 0, std::max (0, contentWidth - viewportRect.w));
}

void MiniMixerView::layout()
{
    if (window == nullptr)
        return;
    RECT client {};
    GetClientRect (window, &client);
    const int width = client.right;
    const int height = client.bottom;

    // 两个工具栏按钮始终等宽；窗口较窄时同步收缩以避免溢出。
    const auto buttonWidth = std::min (toolbarButtonMaxWidth,
                                       std::max (56, (width - 36) / 2));
    addTrackRect = { 12, 12, buttonWidth, toolbarButtonHeight };
    scanRect = { addTrackRect.x + buttonWidth + 12, 12, buttonWidth, toolbarButtonHeight };
    statusRect = { 12, height - 18, std::max (0, width - 24), 14 };
    viewportRect = { 0, toolbarHeight + 6, width,
                     std::max (0, height - toolbarHeight - 6 - 40) };
    scrollRect = { stripGap, height - 34, std::max (0, width - 2 * stripGap), 6 };

    laidOutTrackCount = owner.getNumTracks();
    const auto rowsWidth = laidOutTrackCount * (stripWidth + stripGap) + stripGap;
    contentWidth = std::max (viewportRect.w, rowsWidth);
    const auto centred = contentWidth == viewportRect.w
        ? std::max (stripGap, (viewportRect.w - rowsWidth) / 2) : stripGap;
    const auto panelHeight = std::max (350, viewportRect.h - 2 * stripGap);

    for (int index = 0; index < laidOutTrackCount && index < MiniMixerPlugin::maxTracks; ++index)
    {
        auto& item = trackLayouts[static_cast<std::size_t> (index)];
        item.panel = { viewportRect.x + centred + index * (stripWidth + stripGap) - scrollOffset,
                       viewportRect.y + stripGap, stripWidth, panelHeight };
        item.name = { item.panel.x + 10, item.panel.y + 8, item.panel.w - 52, 26 };
        item.remove = { item.panel.x + item.panel.w - 38, item.panel.y + 8, 28, 26 };
        item.input = { item.panel.x + 10, item.panel.y + 40, item.panel.w - 20, 24 };
        auto y = item.panel.y + 72;
        for (int slot = 0; slot < MiniMixerPlugin::maxSlots; ++slot)
        {
            item.slots[static_cast<std::size_t> (slot)]
                = { item.panel.x + 10, y, item.panel.w - 20, 26 };
            item.slotBypass[static_cast<std::size_t> (slot)]
                = { item.panel.x + 10, y, 18, 26 };
            y += 31;
        }
        y += 8;
        const auto bottom = item.panel.y + item.panel.h - 8;
        const auto lowerHeight = std::max (80, bottom - y);
        const auto faderWidth = static_cast<int> ((item.panel.w - 20) * 0.60f);
        item.fader = { item.panel.x + 10, y, faderWidth, std::max (50, lowerHeight - 24) };
        item.gainValue = { item.fader.x, bottom - 22, faderWidth, 20 };
        const auto knobX = item.panel.x + 14 + faderWidth;
        const auto knobWidth = item.panel.w - 24 - faderWidth;
        item.pan = { knobX, y + 36, knobWidth, 100 };
        item.mute = { knobX + std::max (0, (knobWidth - 64) / 2), bottom - 26,
                      std::min (64, knobWidth), 26 };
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

void MiniMixerView::paint (HDC dc)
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

void MiniMixerView::drawInterface (Gdiplus::Graphics& graphics, int width, int height)
{
    layout();
    if (static_cast<int> (displayedTracks.size()) != laidOutTrackCount)
        refreshTrackCache();
    Gdiplus::SolidBrush background (colour (colourBackground));
    graphics.FillRectangle (&background, 0, 0, width, height);
    drawButton (graphics, addTrackRect, L"＋ 添加轨道");
    drawButton (graphics, scanRect, scanning.load() ? L"扫描中..." : L"扫描 VST3", scanning.load());
    drawText (graphics, status, statusRect, 12.0f, colour (colourMuted), false, 0);

    Gdiplus::Region oldClip;
    graphics.GetClip (&oldClip);
    graphics.SetClip (Gdiplus::Rect (viewportRect.x, viewportRect.y,
                                     viewportRect.w, viewportRect.h));
    for (int index = 0; index < laidOutTrackCount; ++index)
        drawTrack (graphics, index, trackLayouts[static_cast<std::size_t> (index)]);
    graphics.SetClip (&oldClip);

    if (contentWidth > viewportRect.w && viewportRect.w > 0)
    {
        Gdiplus::SolidBrush trackBrush (colour (colourSurface));
        Gdiplus::SolidBrush thumbBrush (colour (colourAccent));
        Gdiplus::SolidBrush borderBrush (colour (colourBorder));
        graphics.FillRectangle (&trackBrush, scrollRect.x, scrollRect.y, scrollRect.w, scrollRect.h);
        const auto thumbWidth = std::max (30, static_cast<int> (
            static_cast<double> (viewportRect.w) * viewportRect.w / contentWidth));
        const auto maximum = std::max (1, contentWidth - viewportRect.w);
        const auto thumbX = scrollRect.x + static_cast<int> (
            static_cast<double> (scrollRect.w - thumbWidth) * scrollOffset / maximum);
        graphics.FillRectangle (&thumbBrush, thumbX, scrollRect.y, thumbWidth, scrollRect.h);
    }
    else
    {
        Gdiplus::SolidBrush borderBrush (colour (colourBorder));
        graphics.FillRectangle (&borderBrush, scrollRect.x, scrollRect.y + 2, scrollRect.w, 1);
    }

    if (selectorVisible)
        drawSelector (graphics);
}

void MiniMixerView::refreshTrackCache()
{
    displayedTracks.clear();
    const auto count = owner.getNumTracks();
    displayedTracks.reserve (static_cast<std::size_t> (count));
    for (int index = 0; index < count; ++index)
        displayedTracks.push_back (owner.getTrackState (index, false));
}

void MiniMixerView::drawTrack (Gdiplus::Graphics& graphics, int trackIndex,
                               const TrackLayout& item)
{
    if (item.panel.x + item.panel.w < viewportRect.x || item.panel.x > viewportRect.x + viewportRect.w)
        return;
    if (trackIndex < 0 || trackIndex >= static_cast<int> (displayedTracks.size()))
        return;
    const auto& state = displayedTracks[static_cast<std::size_t> (trackIndex)];
    Gdiplus::SolidBrush surface (colour (colourSurface));
    Gdiplus::GraphicsPath panelPath;
    addRoundedRectangle (panelPath, item.panel.x, item.panel.y, item.panel.w, item.panel.h, 6.0f);
    graphics.FillPath (&surface, &panelPath);

    const auto displayName = state.name.empty() ? L"轨道 " + std::to_wstring (trackIndex + 1) : state.name;
    drawText (graphics, displayName, item.name, 13.0f, colour (colourText), true);
    drawButton (graphics, item.remove, L"×");

    std::wstring inputName = L"宿主输入";
    if (state.inputTrack >= 0 && state.inputTrack < static_cast<int> (displayedTracks.size()))
        inputName = displayedTracks[static_cast<std::size_t> (state.inputTrack)].name;
    drawDropdown (graphics, item.input, inputName);

    for (int slot = 0; slot < MiniMixerPlugin::maxSlots; ++slot)
    {
        const auto& plugin = state.plugins[static_cast<std::size_t> (slot)];
        const auto& slotRect = item.slots[static_cast<std::size_t> (slot)];
        if (plugin.identifier.empty())
        {
            drawButton (graphics, slotRect, L"＋");
            continue;
        }

        Gdiplus::SolidBrush fill (colour (plugin.bypassed ? colourElevated : colourBorder));
        Gdiplus::Pen border (colour (colourBorder), 1.0f);
        Gdiplus::GraphicsPath slotPath;
        addRoundedRectangle (slotPath, slotRect.x, slotRect.y, slotRect.w, slotRect.h, 4.0f);
        graphics.FillPath (&fill, &slotPath);
        graphics.DrawPath (&border, &slotPath);

        Gdiplus::SolidBrush power (colour (plugin.bypassed ? colourSurface : colourAccent));
        graphics.FillEllipse (&power, slotRect.x + 5, slotRect.y + 7, 4, 4);
        Gdiplus::Pen separator (colour (colourSurface), 1.0f);
        graphics.DrawLine (&separator, slotRect.x + 14, slotRect.y + 4,
                           slotRect.x + 14, slotRect.y + slotRect.h - 4);
        drawText (graphics, plugin.name.empty() ? L"未命名插件" : plugin.name,
                  { slotRect.x + 20, slotRect.y + 1, slotRect.w - 24, slotRect.h - 2 },
                  12.0f, colour (plugin.bypassed ? colourMuted : colourText));
    }

    drawFader (graphics, item.fader, state.gainDb, owner.getTrackLevels (trackIndex));
    drawKnob (graphics, item.pan, state.pan);
    wchar_t gainText[64] {};
    if (state.gainDb <= -59.9f)
        std::swprintf (gainText, 64, L"-∞ dB");
    else
        std::swprintf (gainText, 64, L"%.1f dB", state.gainDb);
    drawText (graphics, gainText, item.gainValue, 12.0f, colour (colourText), false, 1);
    drawButton (graphics, item.mute, L"静音", state.muted, state.muted);
}

void MiniMixerView::drawText (Gdiplus::Graphics& graphics, const std::wstring& text, Rect area,
                              float pixelSize, Gdiplus::Color textColour, bool bold, int alignment) const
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

void MiniMixerView::drawButton (Gdiplus::Graphics& graphics, Rect area, const std::wstring& text,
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

void MiniMixerView::drawDropdown (Gdiplus::Graphics& graphics, Rect area,
                                  const std::wstring& text) const
{
    if (area.w <= 0 || area.h <= 0)
        return;
    // 与主程序 ComboBox 一致：纯色圆角块、无外框、左对齐文字 + 细线 chevron。
    Gdiplus::SolidBrush fill (colour (colourElevated));
    Gdiplus::GraphicsPath path;
    addRoundedRectangle (path, area.x + 1, area.y + 1, area.w - 2, area.h - 2, 5.0f);
    graphics.FillPath (&fill, &path);

    drawText (graphics, text, { area.x + 8, area.y, std::max (0, area.w - 30), area.h },
              13.0f, colour (colourText), false, 0);

    constexpr float halfWidth = 4.5f;
    constexpr float halfHeight = 2.5f;
    const auto centreX = static_cast<float> (area.x + area.w - 14);
    const auto centreY = static_cast<float> (area.y + area.h / 2);
    Gdiplus::Pen arrow (colour (0xFFB0B0B0u), 1.6f);
    arrow.SetStartCap (Gdiplus::LineCapRound);
    arrow.SetEndCap (Gdiplus::LineCapRound);
    graphics.DrawLine (&arrow, centreX - halfWidth, centreY - halfHeight, centreX, centreY + halfHeight);
    graphics.DrawLine (&arrow, centreX, centreY + halfHeight, centreX + halfWidth, centreY - halfHeight);
}

void MiniMixerView::drawFader (Gdiplus::Graphics& graphics, Rect area, float gainDb,
                               const std::array<float, 2>& levels) const
{
    if (area.w <= 0 || area.h <= 0)
        return;

    const auto boundsX = area.x + faderGeometry::horizontalInset;
    const auto boundsY = area.y + faderGeometry::verticalInset;
    const auto boundsWidth = std::max (1.0f, area.w - 2.0f * faderGeometry::horizontalInset);
    const auto boundsHeight = std::max (1.0f, area.h - 2.0f * faderGeometry::verticalInset);
    const auto constrainedTrackWidth = boundsWidth * faderGeometry::trackWidthFactor;
    const auto trackWidth = constrainedTrackWidth < faderGeometry::trackWidth
                                ? constrainedTrackWidth : faderGeometry::trackWidth;
    const auto trackHeight = std::max (1.0f, boundsHeight - faderGeometry::thumbHeight);
    const auto trackX = boundsX + (boundsWidth - trackWidth) * 0.5f;
    const auto trackY = boundsY + (boundsHeight - trackHeight) * 0.5f;
    const auto trackBottom = trackY + trackHeight;
    const Gdiplus::RectF trackRect (trackX, trackY, trackWidth, trackHeight);
    Gdiplus::SolidBrush trackBackground (colour (0xFF0C0C0Cu));
    graphics.FillRectangle (&trackBackground, trackRect);

    constexpr float meterMinDb = -60.0f;
    constexpr float meterMaxDb = 6.0f;
    const auto barWidth = std::max (2.0f, (trackWidth - 4.0f) * 0.5f - 1.0f);
    for (int channelIndex = 0; channelIndex < 2; ++channelIndex)
    {
        const auto db = std::clamp (linearToDb (levels[static_cast<std::size_t> (channelIndex)]),
                                    meterMinDb, meterMaxDb);
        const auto levelY = trackBottom - (db - meterMinDb) / (meterMaxDb - meterMinDb) * trackHeight;
        if (levelY >= trackBottom - 0.5f)
            continue;
        const auto meterColour = db >= -0.1f ? 0xFFE05252u
                                 : db >= -9.0f ? 0xFFE0C04Au : 0xFF45C46Au;
        Gdiplus::SolidBrush meterBrush (colour (meterColour));
        const auto barX = channelIndex == 0 ? trackX + 2.0f
                                            : trackX + trackWidth - 2.0f - barWidth;
        graphics.FillRectangle (&meterBrush, Gdiplus::RectF (barX, levelY, barWidth,
                                                             trackBottom - levelY));
    }

    const auto faderRange = faderMaximumDb + 60.0f;
    const auto proportion = std::clamp ((gainDb + 60.0f) / faderRange, 0.0f, 1.0f);
    const auto thumbCentreY = trackBottom - proportion * trackHeight;
    const auto constrainedThumbWidth = boundsWidth * faderGeometry::thumbWidthFactor;
    const auto thumbWidth = constrainedThumbWidth < faderGeometry::thumbWidth
                                ? constrainedThumbWidth : faderGeometry::thumbWidth;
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
    Gdiplus::Pen centreLine (colour (std::abs (gainDb) < 0.01f ? colourNeutral : colourAccent), 1.0f);
    const auto centreY = static_cast<Gdiplus::REAL> (std::lround (thumbCentreY));
    graphics.DrawLine (&centreLine, thumb.X + faderGeometry::thumbCentreLineInset, centreY,
                       thumb.GetRight() - faderGeometry::thumbCentreLineInset, centreY);

    const auto tickX = trackX + trackWidth + faderGeometry::trackToTickGap;
    Gdiplus::SolidBrush tickBrush (colour (0xBF8F8F8Fu));
    for (const auto& tick : faderGeometry::ticks)
    {
        if (tick.db < -60.001 || tick.db > faderMaximumDb + 0.001)
            continue;
        const auto tickY = trackBottom
                           - static_cast<float> ((tick.db + 60.0) / faderRange) * trackHeight;
        graphics.FillRectangle (&tickBrush, Gdiplus::RectF (
            tickX, tickY - 0.5f,
            tick.major ? faderGeometry::majorTickLength : faderGeometry::minorTickLength, 1.0f));
    }

    for (const auto& tick : faderGeometry::ticks)
    {
        if (! tick.major || tick.db < -60.001 || tick.db > faderMaximumDb + 0.001)
            continue;
        const auto labelX = tickX + faderGeometry::majorTickLength + faderGeometry::tickLabelGap;
        const auto labelWidth = area.x + area.w - labelX - 1.0f;
        if (labelWidth < 12.0f)
            continue;
        const auto tickY = trackBottom
                           - static_cast<float> ((tick.db + 60.0) / faderRange) * trackHeight;
        wchar_t label[16] {};
        if (tick.db > 0.0)
            std::swprintf (label, 16, L"+%d", static_cast<int> (tick.db));
        else
            std::swprintf (label, 16, L"%d", static_cast<int> (tick.db));
        drawText (graphics, label,
                  { static_cast<int> (std::lround (labelX)),
                    static_cast<int> (std::lround (tickY - 7.0f)),
                    static_cast<int> (std::lround (labelWidth)), 14 },
                  faderGeometry::tickLabelFontSize, colour (colourMuted));
    }
}

void MiniMixerView::drawKnob (Gdiplus::Graphics& graphics, Rect area, float value) const
{
    drawText (graphics, L"声像", { area.x, area.y, area.w, 18 }, 12.0f,
              colour (colourMuted), false, 1);
    const auto dialSize = static_cast<float> (std::max (38, std::min (58, area.w - 4)));
    const auto centreX = static_cast<Gdiplus::REAL> (area.x + area.w / 2);
    const auto centreY = static_cast<Gdiplus::REAL> (area.y + 20 + dialSize * 0.5f);
    const auto radius = dialSize * 0.5f - 4.0f;
    Gdiplus::RectF arcRect (centreX - radius, centreY - radius, radius * 2.0f, radius * 2.0f);
    Gdiplus::Pen backgroundPen (colour (colourBorder), 5.0f);
    backgroundPen.SetStartCap (Gdiplus::LineCapRound);
    backgroundPen.SetEndCap (Gdiplus::LineCapRound);
    graphics.DrawArc (&backgroundPen, arcRect, 135.0f, 270.0f);

    const auto proportion = std::clamp ((value + 1.0f) * 0.5f, 0.0f, 1.0f);
    const auto angle = 135.0f + 270.0f * proportion;
    const auto sweep = angle - 270.0f;
    if (std::abs (sweep) > 0.01f)
    {
        Gdiplus::Pen valuePen (colour (std::abs (value) < 0.001f ? colourNeutral : colourAccent), 5.0f);
        valuePen.SetStartCap (Gdiplus::LineCapRound);
        valuePen.SetEndCap (Gdiplus::LineCapRound);
        graphics.DrawArc (&valuePen, arcRect, sweep < 0.0f ? angle : 270.0f, std::abs (sweep));
    }
    const auto radians = angle * 3.14159265358979323846f / 180.0f;
    Gdiplus::Pen pointer (colour (colourText), 2.0f);
    graphics.DrawLine (&pointer, centreX, centreY,
                       centreX + std::cos (radians) * (radius - 10.0f),
                       centreY + std::sin (radians) * (radius - 10.0f));
    wchar_t valueText[32] {};
    if (std::abs (value) < 0.005f)
        std::wcscpy (valueText, L"C");
    else
        std::swprintf (valueText, 32, L"%c%d", value < 0.0f ? L'L' : L'R',
                       static_cast<int> (std::abs (value) * 100.0f + 0.5f));
    drawText (graphics, valueText, { area.x, area.y + 82, area.w, 18 }, 12.0f,
              colour (colourText), false, 1);
}

void MiniMixerView::drawSelector (Gdiplus::Graphics& graphics)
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
        const auto& row = selectorRows[static_cast<std::size_t> (rowIndex)];
        Rect rowRect { selectorListRect.x, selectorListRect.y + visible * selectorRowHeight,
                       selectorListRect.w, selectorRowHeight };
        const bool selected = rowIndex == selectedSelectorRow;
        Gdiplus::SolidBrush fill (colour (selected ? colourAccent : row.group ? colourElevated : colourSurface));
        graphics.FillRectangle (&fill, rowRect.x, rowRect.y, rowRect.w, rowRect.h);
        const auto textColour = selected ? colourBackground : colourText;
        const auto label = row.group ? std::wstring (collapsedGroups.count (row.text) ? L"▸ " : L"▾ ")
                                         + row.text + L"  (" + std::to_wstring (row.count) + L")"
                                     : row.text;
        Rect textRect { rowRect.x + (row.group ? 10 : 26), rowRect.y,
                        rowRect.w - (row.group ? 20 : 34), rowRect.h };
        drawText (graphics, label, textRect, row.group ? 13.0f : 12.0f,
                  colour (textColour), row.group);
        Gdiplus::Pen line (colour (colourBorder), 1.0f);
        graphics.DrawLine (&line, rowRect.x, rowRect.y + rowRect.h - 1,
                           rowRect.x + rowRect.w, rowRect.y + rowRect.h - 1);
    }
    graphics.SetClip (&previous);
    if (selectorRows.empty())
        drawText (graphics, scanning.load() ? L"正在扫描插件..." : L"没有匹配的插件",
                  selectorListRect, 13.0f, colour (colourMuted), false, 1);
}

MiniMixerView::Hit MiniMixerView::hitTest (int x, int y) const
{
    if (selectorVisible)
    {
        if (selectorCloseRect.contains (x, y))
            return { HitType::selectorClose, -1, -1, -1 };
        if (selectorListRect.contains (x, y))
        {
            const auto row = selectorScroll + (y - selectorListRect.y) / selectorRowHeight;
            if (row >= 0 && row < static_cast<int> (selectorRows.size()))
            {
                const auto& item = selectorRows[static_cast<std::size_t> (row)];
                return { item.group ? HitType::selectorGroup : HitType::selectorPlugin,
                         -1, -1, row };
            }
        }
        return {};
    }
    if (addTrackRect.contains (x, y)) return { HitType::addTrack };
    if (scanRect.contains (x, y)) return { HitType::scan };
    if (Rect { scrollRect.x, scrollRect.y - 5, scrollRect.w, scrollRect.h + 10 }.contains (x, y))
        return { HitType::horizontalScroll };
    for (int track = 0; track < laidOutTrackCount; ++track)
    {
        const auto& item = trackLayouts[static_cast<std::size_t> (track)];
        if (item.remove.contains (x, y)) return { HitType::removeTrack, track };
        if (item.name.contains (x, y)) return { HitType::trackName, track };
        if (item.input.contains (x, y)) return { HitType::input, track };
        if (item.fader.contains (x, y)) return { HitType::fader, track };
        if (item.pan.contains (x, y)) return { HitType::pan, track };
        if (item.mute.contains (x, y)) return { HitType::mute, track };
        for (int slot = 0; slot < MiniMixerPlugin::maxSlots; ++slot)
        {
            const bool hasPlugin = track < static_cast<int> (displayedTracks.size())
                && ! displayedTracks[static_cast<std::size_t> (track)]
                        .plugins[static_cast<std::size_t> (slot)].identifier.empty();
            if (hasPlugin && item.slotBypass[static_cast<std::size_t> (slot)].contains (x, y))
                return { HitType::slotBypass, track, slot };
            if (item.slots[static_cast<std::size_t> (slot)].contains (x, y))
                return { HitType::slot, track, slot };
        }
    }
    return {};
}

void MiniMixerView::handleMouseDown (int x, int y, bool doubleClick)
{
    const auto hit = hitTest (x, y);
    if (selectorVisible)
    {
        if (hit.type == HitType::selectorClose)
            closePluginChooser();
        else if (hit.type == HitType::selectorGroup && hit.row >= 0)
        {
            const auto name = selectorRows[static_cast<std::size_t> (hit.row)].text;
            if (collapsedGroups.count (name)) collapsedGroups.erase (name);
            else collapsedGroups.insert (name);
            rebuildSelectorRows();
        }
        else if (hit.type == HitType::selectorPlugin)
        {
            selectedSelectorRow = hit.row;
            if (doubleClick)
                chooseSelectorRow (hit.row);
        }
        else if (! selectorRect.contains (x, y))
            closePluginChooser();
        InvalidateRect (window, nullptr, FALSE);
        return;
    }

    switch (hit.type)
    {
        case HitType::addTrack:
            if (owner.addTrack() < 0)
                status = L"内部轨道数量已达上限";
            else
                requestNaturalSize();
            break;
        case HitType::scan:
            startPluginScan();
            break;
        case HitType::removeTrack:
            if (owner.getNumTracks() <= 1)
                status = L"至少保留一条内部轨道";
            else
            {
                owner.removeTrack (hit.track);
                requestNaturalSize();
            }
            break;
        case HitType::trackName:
            if (doubleClick)
                beginTrackNameEdit (hit.track);
            break;
        case HitType::input:
            showInputMenu (hit.track);
            break;
        case HitType::slot:
        {
            const auto state = owner.getTrackState (hit.track, false);
            const bool hasPlugin = ! state.plugins[static_cast<std::size_t> (hit.slot)].identifier.empty();
            if (hasPlugin)
            {
                if (doubleClick)
                    openPluginWindow (hit.track, hit.slot);
            }
            else if (! doubleClick)
                showPluginChooser (hit.track, hit.slot);
            break;
        }
        case HitType::slotBypass:
        {
            const auto state = owner.getTrackState (hit.track, false);
            owner.setSlotBypassed (hit.track, hit.slot,
                                   ! state.plugins[static_cast<std::size_t> (hit.slot)].bypassed);
            break;
        }
        case HitType::mute:
        {
            const auto state = owner.getTrackState (hit.track);
            owner.setTrackMuted (hit.track, ! state.muted);
            break;
        }
        case HitType::fader:
            if (doubleClick)
                owner.setTrackGainDb (hit.track, 0.0f);
            else
            {
                dragging = true;
                dragHit = hit;
                dragStartY = y;
                dragStartValue = owner.getTrackState (hit.track).gainDb;
                SetCapture (window);
            }
            break;
        case HitType::pan:
            if (doubleClick)
                owner.setTrackPan (hit.track, 0.0f);
            else
            {
                dragging = true;
                dragHit = hit;
                dragStartY = y;
                dragStartValue = owner.getTrackState (hit.track).pan;
                SetCapture (window);
            }
            break;
        case HitType::horizontalScroll:
            dragging = true;
            dragHit = hit;
            dragStartX = x;
            dragStartValue = scrollOffset;
            SetCapture (window);
            break;
        default:
            break;
    }
    InvalidateRect (window, nullptr, FALSE);
}

void MiniMixerView::handleMouseMove (int x, int y, bool shiftDown)
{
    if (! dragging)
        return;
    const auto sensitivity = dragSensitivity * (shiftDown ? 0.1 : 1.0);
    if (dragHit.type == HitType::fader)
    {
        const auto& faderArea = trackLayouts[static_cast<std::size_t> (dragHit.track)].fader;
        const auto boundsHeight = std::max (1.0f, faderArea.h
                                            - 2.0f * faderGeometry::verticalInset);
        const auto trackHeight = std::max (1.0f, boundsHeight - faderGeometry::thumbHeight);
        const auto value = dragStartValue + (dragStartY - y) / trackHeight
            * (faderMaximumDb + 60.0f) * sensitivity;
        owner.setTrackGainDb (dragHit.track, static_cast<float> (std::min (value, static_cast<double> (faderMaximumDb))));
    }
    else if (dragHit.type == HitType::pan)
    {
        const auto value = dragStartValue + (dragStartY - y) / 180.0 * 2.0 * sensitivity;
        owner.setTrackPan (dragHit.track, static_cast<float> (value));
    }
    else if (dragHit.type == HitType::horizontalScroll)
    {
        const auto thumbWidth = std::max (30, static_cast<int> (
            static_cast<double> (viewportRect.w) * viewportRect.w / std::max (1, contentWidth)));
        const auto travel = std::max (1, scrollRect.w - thumbWidth);
        const auto maximum = std::max (0, contentWidth - viewportRect.w);
        scrollOffset = static_cast<int> (dragStartValue + (x - dragStartX)
                                         * static_cast<double> (maximum) / travel);
        clampScroll();
    }
    InvalidateRect (window, nullptr, FALSE);
}

void MiniMixerView::handleMouseUp()
{
    if (! dragging)
        return;
    dragging = false;
    dragHit = {};
    ReleaseCapture();
}

void MiniMixerView::handleWheel (int, int, int delta)
{
    if (selectorVisible)
    {
        const auto visibleRows = std::max (1, selectorListRect.h / selectorRowHeight);
        const auto maximum = std::max (0, static_cast<int> (selectorRows.size()) - visibleRows);
        selectorScroll = std::clamp (selectorScroll + (delta > 0 ? -3 : 3), 0, maximum);
    }
    else
    {
        scrollOffset += delta > 0 ? -72 : 72;
        clampScroll();
    }
    InvalidateRect (window, nullptr, FALSE);
}

void MiniMixerView::showInputMenu (int trackIndex)
{
    if (trackIndex < 0 || trackIndex >= owner.getNumTracks())
        return;
    HMENU menu = CreatePopupMenu();
    AppendMenuW (menu, MF_STRING, 1, L"宿主输入");
    for (int index = 0; index < owner.getNumTracks(); ++index)
    {
        if (index == trackIndex)
            continue;
        const auto flags = MF_STRING | (owner.wouldCreateFeedback (trackIndex, index)
                                            ? MF_DISABLED | MF_GRAYED : 0);
        AppendMenuW (menu, flags, static_cast<UINT_PTR> (index + 2),
                     owner.getTrackState (index).name.c_str());
    }
    POINT point { trackLayouts[static_cast<std::size_t> (trackIndex)].input.x,
                  trackLayouts[static_cast<std::size_t> (trackIndex)].input.y
                      + trackLayouts[static_cast<std::size_t> (trackIndex)].input.h };
    ClientToScreen (window, &point);
    const auto command = TrackPopupMenu (menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                         point.x, point.y, 0, window, nullptr);
    DestroyMenu (menu);
    if (command != 0)
    {
        const auto input = command == 1 ? -1 : static_cast<int> (command) - 2;
        owner.setTrackInput (trackIndex, input);
    }
    InvalidateRect (window, nullptr, FALSE);
}

void MiniMixerView::showSlotMenu (int trackIndex, int slotIndex)
{
    const auto state = owner.getTrackState (trackIndex);
    if (slotIndex < 0 || slotIndex >= MiniMixerPlugin::maxSlots)
        return;
    if (state.plugins[static_cast<std::size_t> (slotIndex)].identifier.empty())
    {
        showPluginChooser (trackIndex, slotIndex);
        return;
    }
    HMENU menu = CreatePopupMenu();
    AppendMenuW (menu, MF_STRING, 1, L"打开插件界面");
    AppendMenuW (menu, MF_STRING, 2, L"替换插件...");
    AppendMenuW (menu, MF_STRING, 3, L"移除插件");
    POINT point { trackLayouts[static_cast<std::size_t> (trackIndex)]
                      .slots[static_cast<std::size_t> (slotIndex)].x,
                  trackLayouts[static_cast<std::size_t> (trackIndex)]
                      .slots[static_cast<std::size_t> (slotIndex)].y + 26 };
    ClientToScreen (window, &point);
    const auto command = TrackPopupMenu (menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                         point.x, point.y, 0, window, nullptr);
    DestroyMenu (menu);
    if (command == 1)
        openPluginWindow (trackIndex, slotIndex);
    else if (command == 2)
        showPluginChooser (trackIndex, slotIndex);
    else if (command == 3)
        owner.clearSlotPlugin (trackIndex, slotIndex);
    InvalidateRect (window, nullptr, FALSE);
}

void MiniMixerView::startPluginScan()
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
        if (! cancelScan.load())
            savePersistentPluginCache (result);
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

void MiniMixerView::finishPluginScan()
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
    status = L"扫描完成：" + std::to_wstring (availablePlugins.size()) + L" 个 VST3 插件";
    if (selectorVisible)
        rebuildSelectorRows();
    InvalidateRect (window, nullptr, FALSE);
}

void MiniMixerView::showPluginChooser (int trackIndex, int slotIndex)
{
    closePluginChooser();
    selectorVisible = true;
    selectorTrack = trackIndex;
    selectorSlot = slotIndex;
    RECT client {};
    GetClientRect (window, &client);
    const auto popupWidth = std::min (460, std::max (320, static_cast<int> (client.right) - 24));
    const auto popupHeight = std::min (520, std::max (240, static_cast<int> (client.bottom) - 24));
    selectorRect = { (client.right - popupWidth) / 2, (client.bottom - popupHeight) / 2,
                     popupWidth, popupHeight };
    selectorSearchRect = { selectorRect.x + 12, selectorRect.y + 14, selectorRect.w - 52, 26 };
    selectorCloseRect = { selectorRect.x + selectorRect.w - 34, selectorRect.y + 12, 24, 26 };
    selectorListRect = { selectorRect.x + 8, selectorRect.y + 50,
                         selectorRect.w - 16, selectorRect.h - 58 };
    selectorScroll = 0;
    selectedSelectorRow = -1;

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
            SetWindowLongPtrW (searchEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR> (&MiniMixerView::editProc)));
        SetFocus (searchEdit);
    }
    rebuildSelectorRows();
    if (availablePlugins.empty() && ! hasPluginCache && ! scanning.load())
        startPluginScan();
    InvalidateRect (window, nullptr, FALSE);
}

void MiniMixerView::closePluginChooser()
{
    if (searchEdit != nullptr)
    {
        auto* edit = searchEdit;
        searchEdit = nullptr;
        originalSearchEditProc = nullptr;
        DestroyWindow (edit);
    }
    selectorVisible = false;
    selectorTrack = selectorSlot = -1;
    selectorRows.clear();
    selectedSelectorRow = -1;
    selectorScroll = 0;
    if (window != nullptr)
        InvalidateRect (window, nullptr, FALSE);
}

void MiniMixerView::rebuildSelectorRows()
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

    std::map<std::wstring, std::vector<int>> groups;
    for (int index = 0; index < static_cast<int> (availablePlugins.size()); ++index)
    {
        const auto& plugin = availablePlugins[static_cast<std::size_t> (index)];
        if (! query.empty() && lowerCase (plugin.name).find (query) == std::wstring::npos
            && lowerCase (plugin.vendor).find (query) == std::wstring::npos)
            continue;
        const auto vendor = plugin.vendor.empty() ? L"未知厂商" : plugin.vendor;
        groups[vendor].push_back (index);
    }
    for (auto& group : groups)
    {
        std::sort (group.second.begin(), group.second.end(), [&] (int a, int b)
        {
            return lowerCase (availablePlugins[static_cast<std::size_t> (a)].name)
                < lowerCase (availablePlugins[static_cast<std::size_t> (b)].name);
        });
        SelectorRow header;
        header.group = true;
        header.text = group.first;
        header.count = static_cast<int> (group.second.size());
        const auto headerIndex = static_cast<int> (selectorRows.size());
        selectorRows.push_back (header);
        if (query.empty() && collapsedGroups.count (group.first))
            continue;
        for (const auto pluginIndex : group.second)
        {
            SelectorRow row;
            row.groupIndex = headerIndex;
            row.pluginIndex = pluginIndex;
            row.text = availablePlugins[static_cast<std::size_t> (pluginIndex)].name;
            selectorRows.push_back (std::move (row));
        }
    }
    if (selectedSelectorRow < 0 || selectedSelectorRow >= static_cast<int> (selectorRows.size())
        || selectorRows[static_cast<std::size_t> (selectedSelectorRow)].group)
    {
        selectedSelectorRow = -1;
        for (int index = 0; index < static_cast<int> (selectorRows.size()); ++index)
            if (! selectorRows[static_cast<std::size_t> (index)].group)
            {
                selectedSelectorRow = index;
                break;
            }
    }
}

void MiniMixerView::chooseSelectorRow (int row)
{
    if (row < 0 || row >= static_cast<int> (selectorRows.size()))
        return;
    const auto selected = selectorRows[static_cast<std::size_t> (row)];
    if (selected.group)
        return;
    const auto& description = availablePlugins[static_cast<std::size_t> (selected.pluginIndex)];
    const auto error = owner.setSlotPlugin (selectorTrack, selectorSlot, description.identifier());
    status = error.empty() ? L"已加载：" + description.name : error;
    closePluginChooser();
}

void MiniMixerView::updateSearchText()
{
    selectorScroll = 0;
    selectedSelectorRow = -1;
    rebuildSelectorRows();
    InvalidateRect (window, nullptr, FALSE);
}

void MiniMixerView::beginTrackNameEdit (int trackIndex)
{
    commitTrackNameEdit (false);
    if (trackIndex < 0 || trackIndex >= laidOutTrackCount)
        return;
    const auto area = trackLayouts[static_cast<std::size_t> (trackIndex)].name;
    nameEditTrack = trackIndex;
    nameEdit = CreateWindowExW (0, L"EDIT", owner.getTrackState (trackIndex).name.c_str(),
                                WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                area.x, area.y + 3, area.w, area.h - 5,
                                window, nullptr, GetModuleHandleW (nullptr), nullptr);
    if (nameEdit == nullptr)
        return;
    static HFONT font = CreateFontW (-15, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                     CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei");
    SendMessageW (nameEdit, WM_SETFONT, reinterpret_cast<WPARAM> (font), TRUE);
    originalNameEditProc = reinterpret_cast<WNDPROC> (
        SetWindowLongPtrW (nameEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR> (&MiniMixerView::editProc)));
    SetFocus (nameEdit);
    SendMessageW (nameEdit, EM_SETSEL, 0, -1);
}

void MiniMixerView::commitTrackNameEdit (bool apply)
{
    if (nameEdit == nullptr)
        return;
    auto* edit = nameEdit;
    const auto track = nameEditTrack;
    nameEdit = nullptr;
    nameEditTrack = -1;
    originalNameEditProc = nullptr;
    if (apply && track >= 0)
    {
        const auto length = GetWindowTextLengthW (edit);
        std::vector<wchar_t> text (static_cast<std::size_t> (length + 1), L'\0');
        GetWindowTextW (edit, text.data(), length + 1);
        owner.setTrackName (track, text.data());
    }
    DestroyWindow (edit);
    InvalidateRect (window, nullptr, FALSE);
}

void MiniMixerView::openPluginWindow (int trackIndex, int slotIndex)
{
    const std::pair<int, int> key { trackIndex, slotIndex };
    if (pluginWindows.find (key) != pluginWindows.end())
        return;
    auto* view = owner.createSlotEditor (trackIndex, slotIndex);
    if (view == nullptr)
    {
        status = L"该插件没有可用的编辑器界面";
        InvalidateRect (window, nullptr, FALSE);
        return;
    }
    auto name = owner.getTrackState (trackIndex).plugins[static_cast<std::size_t> (slotIndex)].name;
    auto editor = std::make_unique<InnerEditorWindow> (*this, key, name, view);
    pluginWindows[key] = std::move (editor);
}

void MiniMixerView::closePluginWindow (std::pair<int, int> key)
{
    pluginWindows.erase (key);
}

void MiniMixerView::closeAllPluginWindows()
{
    pluginWindows.clear();
}

LRESULT CALLBACK MiniMixerView::windowProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_NCCREATE)
    {
        auto* create = reinterpret_cast<CREATESTRUCTW*> (lParam);
        SetWindowLongPtrW (hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR> (create->lpCreateParams));
        return TRUE;
    }
    if (auto* view = reinterpret_cast<MiniMixerView*> (GetWindowLongPtrW (hwnd, GWLP_USERDATA)))
        return view->handleMessage (message, wParam, lParam);
    return DefWindowProcW (hwnd, message, wParam, lParam);
}

LRESULT MiniMixerView::handleMessage (UINT message, WPARAM wParam, LPARAM lParam)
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
                    refreshTrackCache();
                    if (laidOutTrackCount != owner.getNumTracks())
                        requestNaturalSize();
                    clampScroll();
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
            handleMouseMove (GET_X_LPARAM (lParam), GET_Y_LPARAM (lParam), (wParam & MK_SHIFT) != 0);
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
            if (hit.type == HitType::slot || hit.type == HitType::slotBypass)
                showSlotMenu (hit.track, hit.slot);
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
                hit.type == HitType::fader || hit.type == HitType::pan ? IDC_SIZENS : IDC_ARROW));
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
                chooseSelectorRow (selectedSelectorRow);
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
            if (nameEdit != nullptr && reinterpret_cast<HWND> (lParam) == nameEdit)
            {
                if (HIWORD (wParam) == EN_KILLFOCUS)
                    commitTrackNameEdit (true);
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

LRESULT CALLBACK MiniMixerView::editProc (HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    HWND parent = GetParent (hwnd);
    auto* view = parent != nullptr ? reinterpret_cast<MiniMixerView*> (
        GetWindowLongPtrW (parent, GWLP_USERDATA)) : nullptr;
    if (view == nullptr)
        return DefWindowProcW (hwnd, message, wParam, lParam);

    const bool isSearch = hwnd == view->searchEdit;
    const bool isName = hwnd == view->nameEdit;
    auto original = isSearch ? view->originalSearchEditProc : view->originalNameEditProc;

    if (message == WM_KEYDOWN && isName)
    {
        if (wParam == VK_RETURN)
        {
            view->commitTrackNameEdit (true);
            return 0;
        }
        if (wParam == VK_ESCAPE)
        {
            view->commitTrackNameEdit (false);
            return 0;
        }
    }
    if (message == WM_KEYDOWN && isSearch)
    {
        if (wParam == VK_ESCAPE)
        {
            view->closePluginChooser();
            return 0;
        }
        if (wParam == VK_RETURN)
        {
            view->chooseSelectorRow (view->selectedSelectorRow);
            return 0;
        }
        if (wParam == VK_DOWN || wParam == VK_UP)
        {
            const auto direction = wParam == VK_DOWN ? 1 : -1;
            auto row = view->selectedSelectorRow + direction;
            while (row >= 0 && row < static_cast<int> (view->selectorRows.size())
                && view->selectorRows[static_cast<std::size_t> (row)].group)
                row += direction;
            if (row >= 0 && row < static_cast<int> (view->selectorRows.size()))
            {
                view->selectedSelectorRow = row;
                const auto visible = std::max (1, view->selectorListRect.h / selectorRowHeight);
                if (row < view->selectorScroll) view->selectorScroll = row;
                if (row >= view->selectorScroll + visible) view->selectorScroll = row - visible + 1;
                InvalidateRect (view->window, nullptr, FALSE);
            }
            return 0;
        }
    }
    if (original != nullptr)
        return CallWindowProcW (original, hwnd, message, wParam, lParam);
    return DefWindowProcW (hwnd, message, wParam, lParam);
}

} // namespace mm
} // namespace minimixer
