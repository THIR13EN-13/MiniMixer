// ==============================================================================
// MiniMixerSandboxHost —— 插件沙箱宿主进程（原型）
//
// 职责：
//   1) 打开客户端创建的共享内存，校验协议；
//   2) 加载指定 VST3，按客户端要求创建实例；
//   3) 在自旋循环里消费音频块，调用插件 process 后发布应答；
//   4) 编辑器窗口在独立 GUI 线程里创建 / 泵消息 / 嵌入客户端窗口，
//      音频线程只把命令转发过去（不做任何窗口操作，避免推迟音频块）；
//   5) 父进程（客户端）退出后自动退出，避免孤儿进程。
//
// 启动参数：
//   --map <name>        共享内存映射名（客户端创建）
//   --plugin <path>     VST3 文件路径
//   --parent-pid <pid>  客户端 PID；父进程消失后自行退出
//   --delay-ms <n>      故障注入：每块额外睡眠 n 毫秒
// ==============================================================================

#include "SandboxProtocol.h"

#include "Plugin/MiniMixer/Native/NativeVST3.h"

#include "pluginterfaces/base/funknown.h"
#include "pluginterfaces/gui/iplugview.h"

#include <windows.h>
#include <avrt.h>
#include <immintrin.h>
#include <shellapi.h>
#include <timeapi.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "avrt.lib")

// 宿主侧不链接任何插件实现，需要自行提供 GUI 接口的 IID 定义，
// 与插件工程（MiniMixerNative.cpp 等）中的做法保持一致。
namespace Steinberg
{
DEF_CLASS_IID (IPlugView)
DEF_CLASS_IID (IPlugFrame)
}

using minimixer::nativevst3::PluginDescription;
using minimixer::nativevst3::PluginInstance;
using minimixer::sandbox::AudioSlot;
using minimixer::sandbox::ControlBlock;
using minimixer::sandbox::ControlCommand;
using minimixer::sandbox::ControlStatus;
using minimixer::sandbox::kChannelCount;
using minimixer::sandbox::kMagic;
using minimixer::sandbox::kMaxStateBytes;
using minimixer::sandbox::kMaxBlockSize;
using minimixer::sandbox::kProtocolVersion;
using minimixer::sandbox::kSharedRegionSize;
using minimixer::sandbox::kSlotCount;
using minimixer::sandbox::kStateHostFailed;
using minimixer::sandbox::kStateHostReady;
using minimixer::sandbox::SharedHeader;

namespace
{
constexpr int kHostSpinIterations = 60000; // 空闲时自旋预算，约 100~200 µs
constexpr DWORD kHostIdleWaitMs = 1;

struct HostOptions
{
    std::wstring mapName;
    std::wstring pluginPath;
    std::uint32_t parentPid = 0;
    int delayMs = 0;
};

void reportError (const wchar_t* text)
{
    OutputDebugStringW (text);
    OutputDebugStringW (L"\n");
    std::fwprintf (stderr, L"[SandboxHost] %ls\n", text);
    std::fflush (stderr);
}

bool parseOptions (int argc, wchar_t** argv, HostOptions& options)
{
    for (int index = 1; index < argc; ++index)
    {
        const std::wstring argument = argv[index];
        auto next = [&] (const wchar_t*& value) -> bool
        {
            if (index + 1 >= argc)
                return false;
            value = argv[++index];
            return true;
        };

        const wchar_t* value = nullptr;
        if (argument == L"--map" && next (value))
            options.mapName = value;
        else if (argument == L"--plugin" && next (value))
            options.pluginPath = value;
        else if (argument == L"--parent-pid" && next (value))
            options.parentPid = static_cast<std::uint32_t> (std::wcstoul (value, nullptr, 10));
        else if (argument == L"--delay-ms" && next (value))
            options.delayMs = static_cast<int> (std::max (0L, std::wcstol (value, nullptr, 10)));
    }
    return ! options.mapName.empty() && ! options.pluginPath.empty();
}

// 实时优先级 + MMCSS "Pro Audio"。任何一步失败都只降级，不阻止运行。
void enableRealtimeAudio()
{
    SetPriorityClass (GetCurrentProcess(), REALTIME_PRIORITY_CLASS);
    SetThreadPriority (GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);

    DWORD taskIndex = 0;
    HANDLE mmcss = AvSetMmThreadCharacteristicsW (L"Pro Audio", &taskIndex);
    if (mmcss != nullptr)
        AvSetMmThreadPriority (mmcss, AVRT_PRIORITY_CRITICAL);
}

// 把父进程 / 自身工作集抬高，配合 VirtualLock 减少共享页被换出。
void raiseWorkingSet()
{
    SetProcessWorkingSetSize (GetCurrentProcess(), 32 * 1024 * 1024, 128 * 1024 * 1024);
    SetPriorityClass (GetCurrentProcess(), HIGH_PRIORITY_CLASS);
}

double ticksToUs (LONGLONG ticks, LONGLONG frequency)
{
    return static_cast<double> (ticks) * 1000000.0 / static_cast<double> (frequency);
}

// 复用原生 VST3 扫描器，按文件路径找到对应的插件类描述。
bool resolvePlugin (const std::wstring& path, PluginDescription& description, std::wstring& error)
{
    namespace fs = std::filesystem;
    std::error_code filesystemError;
    const fs::path module (path);
    if (! fs::exists (module, filesystemError))
    {
        error = L"插件路径不存在：" + path;
        return false;
    }

    const fs::path directory = fs::is_directory (module, filesystemError)
        ? module : module.parent_path();
    const auto candidates = minimixer::nativevst3::scanPlugins ({ directory.wstring() });
    if (candidates.empty())
    {
        error = L"扫描插件目录未找到任何 VST3：" + directory.wstring();
        return false;
    }

    for (const auto& candidate : candidates)
    {
        std::error_code compareError;
        if (fs::equivalent (fs::path (candidate.filePath), module, compareError))
        {
            description = candidate;
            return true;
        }
    }

    // 传入的是 .vst3 目录时，扫描结果里存的是目录内的二进制路径。
    const auto prefix = module.wstring();
    for (const auto& candidate : candidates)
    {
        if (candidate.filePath.rfind (prefix, 0) == 0)
        {
            description = candidate;
            return true;
        }
    }

    error = L"未在插件中找到可加载的音频模块：" + path;
    return false;
}

// 编辑器窗口只做隐藏，真正销毁由 closeEditor 命令控制。
LRESULT CALLBACK editorWindowProc (HWND window, UINT message, WPARAM wParam, LPARAM lParam)
{
    if (message == WM_CLOSE)
    {
        ShowWindow (window, SW_HIDE);
        return 0;
    }
    return DefWindowProcW (window, message, wParam, lParam);
}

} // namespace

int wmain (int argc, wchar_t** argv)
{
    SetConsoleOutputCP (CP_UTF8);
    timeBeginPeriod (1); // 缩短空闲等待的唤醒粒度

    HostOptions options;
    if (! parseOptions (argc, argv, options))
    {
        reportError (L"参数无效：需要 --map 与 --plugin");
        return 2;
    }

    // ---- 共享内存 -----------------------------------------------------------
    HANDLE mapping = OpenFileMappingW (FILE_MAP_ALL_ACCESS, FALSE, options.mapName.c_str());
    if (mapping == nullptr)
    {
        reportError (L"打开共享内存失败");
        return 3;
    }

    auto* header = static_cast<SharedHeader*> (
        MapViewOfFile (mapping, FILE_MAP_ALL_ACCESS, 0, 0, kSharedRegionSize));
    if (header == nullptr)
    {
        reportError (L"映射共享内存失败");
        CloseHandle (mapping);
        return 3;
    }

    if (header->magic.load (std::memory_order_acquire) != kMagic
        || header->version.load (std::memory_order_acquire) != kProtocolVersion)
    {
        reportError (L"共享内存协议不匹配");
        UnmapViewOfFile (header);
        CloseHandle (mapping);
        return 3;
    }

    raiseWorkingSet();
    VirtualLock (header, kSharedRegionSize);

    const double sampleRate = header->sampleRate.load (std::memory_order_acquire);
    const int maximumBlockSize = static_cast<int> (
        std::min<std::uint32_t> (header->maxBlockSize.load (std::memory_order_acquire),
                                 static_cast<std::uint32_t> (kMaxBlockSize)));
    if (maximumBlockSize <= 0 || sampleRate <= 1.0)
    {
        reportError (L"共享内存中的采样率 / 块大小无效");
        UnmapViewOfFile (header);
        CloseHandle (mapping);
        return 4;
    }

    // ---- 父进程监视 ---------------------------------------------------------
    HANDLE parent = nullptr;
    if (options.parentPid != 0)
    {
        parent = OpenProcess (SYNCHRONIZE, FALSE, options.parentPid);
        if (parent == nullptr)
        {
            // 客户端已经退出，无需再加载插件。
            UnmapViewOfFile (header);
            CloseHandle (mapping);
            return 0;
        }
    }

    const std::wstring requestEventName = options.mapName + L"-req";
    const std::wstring responseEventName = options.mapName + L"-resp";
    HANDLE requestEvent = OpenEventW (SYNCHRONIZE | EVENT_MODIFY_STATE, FALSE,
                                       requestEventName.c_str());
    HANDLE responseEvent = OpenEventW (EVENT_MODIFY_STATE, FALSE, responseEventName.c_str());

    // ---- 加载插件 -----------------------------------------------------------
    PluginDescription description;
    std::wstring error;
    if (! resolvePlugin (options.pluginPath, description, error))
    {
        reportError (error.c_str());
        header->stateFlags.fetch_or (kStateHostFailed);
        return 5;
    }

    auto plugin = PluginInstance::create (description, sampleRate, maximumBlockSize, error);
    if (plugin == nullptr)
    {
        reportError (error.empty() ? L"创建插件实例失败" : error.c_str());
        header->stateFlags.fetch_or (kStateHostFailed);
        return 5;
    }

    // ---- 就绪 ---------------------------------------------------------------
    header->hostPid.store (GetCurrentProcessId(), std::memory_order_release);
    header->generation.fetch_add (1, std::memory_order_acq_rel);
    header->stateFlags.fetch_or (kStateHostReady, std::memory_order_release);

    enableRealtimeAudio();

    HANDLE controlEvent = OpenEventW (SYNCHRONIZE, FALSE,
                                      (options.mapName + L"-ctrl").c_str());
    HANDLE controlResponseEvent = OpenEventW (EVENT_MODIFY_STATE, FALSE,
                                              (options.mapName + L"-ctrlresp").c_str());

    LARGE_INTEGER frequency {};
    QueryPerformanceFrequency (&frequency);

    std::uint32_t lastHandled = header->responseSeq.load (std::memory_order_acquire);
    std::uint32_t lastControlHandled = header->control.requestSeq.load (std::memory_order_acquire);

    // ---- 编辑器窗口 ---------------------------------------------------------
    // 窗口创建 / 消息泵 / 嵌入全部交给独立的 GUI 线程：
    // 插件 UI 的重绘、动画、窗口创建都会阻塞调用线程，放在音频线程上会直接
    // 推迟音频块。编辑器状态因此只在 GUI 线程内访问。
    struct EditorState
    {
        HWND window = nullptr;
        Steinberg::IPlugView* view = nullptr;
        // 嵌入前的顶层窗口状态，detach 时原样还原。
        HWND originalParent = nullptr;
        RECT originalRect {};
        Steinberg::ViewRect originalViewRect {};
        LONG_PTR originalStyle = 0;
        LONG_PTR originalExStyle = 0;
        bool embedded = false;
    };
    EditorState editor;

    enum class UiCommand : std::uint32_t
    {
        none = 0,
        openEditor,
        closeEditor,
        embedEditor,
        detachEditor,
    };

    struct UiJob
    {
        UiCommand command = UiCommand::none;
        std::uint32_t sequence = 0; // 对应的控制请求序号，用于写回应答
        HWND parent = nullptr;
        int width = 0;
        int height = 0;
    };

    std::mutex uiMutex;
    UiJob pendingJob;
    std::atomic<bool> uiQuit { false };
    HANDLE uiWakeEvent = CreateEventW (nullptr, FALSE, FALSE, nullptr);

    // 音频线程只投递，不等待：GUI 线程完成后自行写回控制应答。
    auto postUiJob = [&] (UiCommand command, std::uint32_t sequence,
                          HWND parent, int width, int height) -> bool
    {
        std::lock_guard<std::mutex> lock (uiMutex);
        if (pendingJob.command != UiCommand::none)
            return false;
        pendingJob = UiJob { command, sequence, parent, width, height };
        SetEvent (uiWakeEvent);
        return true;
    };

    auto openEditor = [&]() -> bool
    {
        if (editor.window != nullptr)
        {
            ShowWindow (editor.window, SW_SHOW);
            return true;
        }

        auto* view = plugin->createEditor();
        if (view == nullptr)
            return false;

        Steinberg::ViewRect rect {};
        view->getSize (&rect);
        editor.originalViewRect = rect;
        const int width = std::max (1, rect.getWidth());
        const int height = std::max (1, rect.getHeight());

        static const wchar_t* className = L"MiniMixerSandboxEditor";
        static bool registered = false;
        if (! registered)
        {
            WNDCLASSEXW windowClass {};
            windowClass.cbSize = sizeof (windowClass);
            windowClass.lpfnWndProc = editorWindowProc;
            windowClass.hInstance = GetModuleHandleW (nullptr);
            windowClass.hCursor = LoadCursorW (nullptr, IDC_ARROW);
            windowClass.hbrBackground = reinterpret_cast<HBRUSH> (COLOR_WINDOW + 1);
            windowClass.lpszClassName = className;
            RegisterClassExW (&windowClass);
            registered = true;
        }

        HWND window = CreateWindowExW (0, className, L"MiniMixer 沙箱插件编辑器",
                                       WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                       width + 16, height + 39, nullptr, nullptr,
                                       GetModuleHandleW (nullptr), nullptr);
        if (window == nullptr)
        {
            view->release();
            return false;
        }
        if (view->attached (window, Steinberg::kPlatformTypeHWND) != Steinberg::kResultOk)
        {
            view->release();
            DestroyWindow (window);
            return false;
        }
        view->onSize (&rect);
        ShowWindow (window, SW_SHOW);
        UpdateWindow (window);
        editor.window = window;
        editor.view = view;
        return true;
    };

    auto closeEditor = [&]()
    {
        if (editor.view != nullptr)
        {
            editor.view->removed();
            editor.view->release();
            editor.view = nullptr;
        }
        if (editor.window != nullptr)
        {
            DestroyWindow (editor.window);
            editor.window = nullptr;
        }
        editor.embedded = false;
    };

    // 跨进程嵌入：直接把宿主里的编辑器窗口 SetParent 到客户端窗口下。
    // 窗口仍由宿主线程创建 / 绘制，任何崩溃都只会让这块区域消失。
    auto embedEditor = [&] (HWND parentWindow, int width, int height) -> bool
    {
        if (editor.window == nullptr || editor.view == nullptr
            || parentWindow == nullptr || ! IsWindow (parentWindow))
            return false;
        if (width <= 0 || height <= 0)
            return false;

        if (! editor.embedded)
        {
            editor.originalParent = GetParent (editor.window);
            editor.originalStyle = GetWindowLongPtrW (editor.window, GWL_STYLE);
            editor.originalExStyle = GetWindowLongPtrW (editor.window, GWL_EXSTYLE);
            GetWindowRect (editor.window, &editor.originalRect);
            editor.embedded = true;
        }

        // 顶层窗口 → 子窗口：去掉边框与标题，只保留 WS_CHILD。
        const LONG_PTR childStyle =
            (editor.originalStyle & ~static_cast<LONG_PTR> (WS_OVERLAPPEDWINDOW))
            | WS_CHILD | WS_CLIPSIBLINGS;
        SetWindowLongPtrW (editor.window, GWL_STYLE, childStyle);
        SetWindowLongPtrW (editor.window, GWL_EXSTYLE,
                           editor.originalExStyle & ~static_cast<LONG_PTR> (WS_EX_APPWINDOW));
        SetParent (editor.window, parentWindow);
        SetWindowPos (editor.window, nullptr, 0, 0, width, height,
                      SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);

        Steinberg::ViewRect rect {};
        rect.right = width;
        rect.bottom = height;
        editor.view->onSize (&rect);
        return GetParent (editor.window) == parentWindow;
    };

    auto detachEditor = [&]() -> bool
    {
        if (editor.window == nullptr || editor.view == nullptr || ! editor.embedded)
            return false;

        SetWindowLongPtrW (editor.window, GWL_STYLE, editor.originalStyle);
        SetWindowLongPtrW (editor.window, GWL_EXSTYLE, editor.originalExStyle);
        SetParent (editor.window, editor.originalParent);
        SetWindowPos (editor.window, nullptr, editor.originalRect.left, editor.originalRect.top,
                      editor.originalRect.right - editor.originalRect.left,
                      editor.originalRect.bottom - editor.originalRect.top,
                      SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        editor.view->onSize (&editor.originalViewRect);
        editor.embedded = false;
        return true;
    };

    // GUI 线程：持续泵消息，收到任务后执行并写回控制应答。
    std::thread uiThread ([&]()
    {
        for (;;)
        {
            MSG message {};
            while (PeekMessageW (&message, nullptr, 0, 0, PM_REMOVE))
            {
                TranslateMessage (&message);
                DispatchMessageW (&message);
            }

            UiJob job;
            {
                std::lock_guard<std::mutex> lock (uiMutex);
                job = pendingJob;
                pendingJob = UiJob {};
            }

            if (job.command != UiCommand::none)
            {
                auto status = ControlStatus::ok;
                std::uint64_t result = 0;
                int viewWidth = 0;
                int viewHeight = 0;

                switch (job.command)
                {
                    case UiCommand::openEditor:
                        if (openEditor())
                        {
                            result = static_cast<std::uint64_t> (
                                reinterpret_cast<std::uintptr_t> (editor.window));
                            // 带回插件自报尺寸，客户端据此决定窗口初始大小。
                            viewWidth = std::max (1, editor.originalViewRect.getWidth());
                            viewHeight = std::max (1, editor.originalViewRect.getHeight());
                        }
                        else
                            status = ControlStatus::failed;
                        break;
                    case UiCommand::closeEditor:
                        closeEditor();
                        break;
                    case UiCommand::embedEditor:
                        if (embedEditor (job.parent, job.width, job.height))
                            result = static_cast<std::uint64_t> (
                                reinterpret_cast<std::uintptr_t> (editor.window));
                        else
                            status = ControlStatus::failed;
                        break;
                    case UiCommand::detachEditor:
                        if (! detachEditor())
                            status = ControlStatus::failed;
                        break;
                    default:
                        break;
                }

                ControlBlock& control = header->control;
                // 客户端已经超时并发起新命令时丢弃本次迟到应答。
                if (control.requestSeq.load (std::memory_order_acquire) == job.sequence)
                {
                    control.result.store (result, std::memory_order_relaxed);
                    control.payloadSize.store (0, std::memory_order_relaxed);
                    control.viewWidth.store (static_cast<std::uint32_t> (viewWidth),
                                             std::memory_order_relaxed);
                    control.viewHeight.store (static_cast<std::uint32_t> (viewHeight),
                                              std::memory_order_relaxed);
                    control.status.store (static_cast<std::uint32_t> (status),
                                          std::memory_order_relaxed);
                    control.responseSeq.store (job.sequence, std::memory_order_release);
                    if (controlResponseEvent != nullptr)
                        SetEvent (controlResponseEvent);
                }
                continue;
            }

            if (uiQuit.load (std::memory_order_acquire))
                break;

            MsgWaitForMultipleObjects (1, &uiWakeEvent, FALSE, 50, QS_ALLINPUT);
        }

        closeEditor();
    });

    // 控制命令就地处理：插件始终只被本线程访问，无需额外加锁。
    auto serviceControl = [&]()
    {
        ControlBlock& control = header->control;
        const std::uint32_t request = control.requestSeq.load (std::memory_order_acquire);
        if (request == lastControlHandled)
            return;
        lastControlHandled = request;

        const auto command = static_cast<ControlCommand> (
            control.command.load (std::memory_order_relaxed));

        // 编辑器命令转交 GUI 线程后立即返回，音频线程不等待窗口创建完成；
        // 应答由 GUI 线程写完后再通知客户端。
        UiCommand uiCommand = UiCommand::none;
        switch (command)
        {
            case ControlCommand::openEditor: uiCommand = UiCommand::openEditor; break;
            case ControlCommand::closeEditor: uiCommand = UiCommand::closeEditor; break;
            case ControlCommand::embedEditor: uiCommand = UiCommand::embedEditor; break;
            case ControlCommand::detachEditor: uiCommand = UiCommand::detachEditor; break;
            default: break;
        }
        if (uiCommand != UiCommand::none)
        {
            const bool queued = postUiJob (
                uiCommand, request,
                reinterpret_cast<HWND> (static_cast<std::uintptr_t> (
                    control.result.load (std::memory_order_relaxed))),
                static_cast<int> (control.viewWidth.load (std::memory_order_relaxed)),
                static_cast<int> (control.viewHeight.load (std::memory_order_relaxed)));
            if (! queued)
            {
                // 上一条编辑器命令尚未完成（客户端已超时）：直接判失败。
                control.result.store (0, std::memory_order_relaxed);
                control.payloadSize.store (0, std::memory_order_relaxed);
                control.status.store (static_cast<std::uint32_t> (ControlStatus::failed),
                                      std::memory_order_relaxed);
                control.responseSeq.store (request, std::memory_order_release);
                if (controlResponseEvent != nullptr)
                    SetEvent (controlResponseEvent);
            }
            return;
        }

        auto status = ControlStatus::ok;
        std::uint32_t payloadSize = 0;
        std::uint64_t result = 0;

        switch (command)
        {
            case ControlCommand::ping:
                break;
            case ControlCommand::setParameter:
                plugin->setParameter (control.paramId.load (std::memory_order_relaxed),
                                      static_cast<double> (control.paramValue.load (std::memory_order_relaxed)));
                break;
            case ControlCommand::getParameterCount:
                result = static_cast<std::uint64_t> (plugin->parameterCount());
                break;
            case ControlCommand::saveState:
            {
                const auto state = plugin->getState();
                if (state.size() > static_cast<std::size_t> (kMaxStateBytes))
                    status = ControlStatus::tooLarge;
                else if (! state.empty())
                {
                    std::memcpy (control.payload, state.data(), state.size());
                    payloadSize = static_cast<std::uint32_t> (state.size());
                }
                break;
            }
            case ControlCommand::loadState:
            {
                const auto size = control.payloadSize.load (std::memory_order_relaxed);
                if (size > static_cast<std::uint32_t> (kMaxStateBytes))
                    status = ControlStatus::invalidArgument;
                else if (! plugin->setState (std::vector<std::uint8_t> (control.payload,
                                                                       control.payload + size)))
                    status = ControlStatus::failed;
                break;
            }
            default:
                status = ControlStatus::unsupported;
                break;
        }

        control.result.store (result, std::memory_order_relaxed);
        control.payloadSize.store (payloadSize, std::memory_order_relaxed);
        control.status.store (static_cast<std::uint32_t> (status), std::memory_order_relaxed);
        control.responseSeq.store (request, std::memory_order_release);
        if (controlResponseEvent != nullptr)
            SetEvent (controlResponseEvent);
    };

    // 宿主私有输入副本：客户端超时后可能复用同一个槽，
    // 先复制再处理可确保读到的始终是本块数据；启动时一次性分配，实时路径零分配。
    std::vector<float> inputCopy[kChannelCount];
    for (int channel = 0; channel < kChannelCount; ++channel)
        inputCopy[channel].assign (static_cast<std::size_t> (maximumBlockSize), 0.0f);

    for (;;)
    {
        if (parent != nullptr && WaitForSingleObject (parent, 0) == WAIT_OBJECT_0)
            break;

        serviceControl();

        std::uint32_t request = header->requestSeq.load (std::memory_order_acquire);
        if (request == lastHandled)
        {
            // 先自旋：处理线程正常情况下在几十微秒内就会被唤醒。
            bool changed = false;
            for (int spin = 0; spin < kHostSpinIterations; ++spin)
            {
                if (header->requestSeq.load (std::memory_order_acquire) != lastHandled
                    || header->control.requestSeq.load (std::memory_order_acquire) != lastControlHandled)
                {
                    changed = true;
                    break;
                }
                _mm_pause();
            }
            if (changed)
                continue;

            HANDLE waitHandles[2] {};
            DWORD waitCount = 0;
            if (requestEvent != nullptr)
                waitHandles[waitCount++] = requestEvent;
            if (controlEvent != nullptr)
                waitHandles[waitCount++] = controlEvent;
            if (waitCount == 0 && parent != nullptr)
            {
                waitHandles[waitCount++] = parent;
            }
            if (waitCount > 0)
                WaitForMultipleObjects (waitCount, waitHandles, FALSE, kHostIdleWaitMs);
            continue;
        }

        lastHandled = request;
        AudioSlot& slot = header->slots[request % kSlotCount];
        if (slot.seq.load (std::memory_order_acquire) != request)
            continue; // 槽尚未写完，等下一轮

        const int numSamples = static_cast<int> (slot.numSamples.load (std::memory_order_acquire));
        if (numSamples <= 0 || numSamples > maximumBlockSize)
        {
            header->responseSeq.store (request, std::memory_order_release);
            if (responseEvent != nullptr)
                SetEvent (responseEvent);
            continue;
        }

        if (options.delayMs > 0)
            Sleep (static_cast<DWORD> (options.delayMs));

        for (int channel = 0; channel < kChannelCount; ++channel)
            std::memcpy (inputCopy[channel].data(), slot.input[channel],
                         sizeof (float) * static_cast<std::size_t> (numSamples));

        const float* inputs[2] = { inputCopy[0].data(), inputCopy[1].data() };
        float* outputs[2] = { slot.output[0], slot.output[1] };

        LARGE_INTEGER start {};
        LARGE_INTEGER finish {};
        QueryPerformanceCounter (&start);
        const bool processed = plugin->process (inputs, outputs, numSamples);
        QueryPerformanceCounter (&finish);

        if (! processed)
        {
            for (int channel = 0; channel < 2; ++channel)
                std::memset (outputs[channel], 0, sizeof (float) * static_cast<std::size_t> (numSamples));
        }

        header->lastProcessUs.store (
            static_cast<std::int64_t> (ticksToUs (finish.QuadPart - start.QuadPart, frequency.QuadPart)),
            std::memory_order_relaxed);
        header->processCount.fetch_add (1, std::memory_order_relaxed);

        header->responseSeq.store (request, std::memory_order_release);
        if (responseEvent != nullptr)
            SetEvent (responseEvent);
    }

    header->stateFlags.fetch_and (~kStateHostReady, std::memory_order_acq_rel);
    header->hostPid.store (0, std::memory_order_release);

    // GUI 线程自己关闭编辑器；必须在销毁插件之前完成。
    uiQuit.store (true, std::memory_order_release);
    if (uiWakeEvent != nullptr)
        SetEvent (uiWakeEvent);
    if (uiThread.joinable())
        uiThread.join();
    if (uiWakeEvent != nullptr)
    {
        CloseHandle (uiWakeEvent);
        uiWakeEvent = nullptr;
    }

    if (requestEvent != nullptr)
        CloseHandle (requestEvent);
    if (responseEvent != nullptr)
        CloseHandle (responseEvent);
    if (controlEvent != nullptr)
        CloseHandle (controlEvent);
    if (controlResponseEvent != nullptr)
        CloseHandle (controlResponseEvent);
    if (parent != nullptr)
        CloseHandle (parent);

    plugin.reset();
    UnmapViewOfFile (header);
    CloseHandle (mapping);
    return 0;
}
