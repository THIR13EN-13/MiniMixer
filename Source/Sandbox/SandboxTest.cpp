// ==============================================================================
// MiniMixerSandboxTest —— 沙箱原型验证程序
//
// 模拟主程序音频线程：按真实块时长节拍投递音频块，统计往返耗时与丢块，
// 并可注入两种故障验证隔离效果：
//   --host-delay-ms 50   宿主每块额外睡眠 50 ms（触发超时旁通）
//   --kill-at 3          运行 3 秒后强杀宿主（验证崩溃检测与自动重启）
//
// 用法示例：
//   MiniMixerSandboxTest.exe --plugin "...\Plugins\Tone Generator.vst3" --seconds 6
//   MiniMixerSandboxTest.exe --plugin "...\LimiterCompressor.vst3" --embed --seconds 6
//   （--embed：编辑器的窗口跨进程嵌入到测试程序的独立窗口，验证尺寸跟随 / 分离 / 重嵌）
// ==============================================================================

#include "SandboxClient.h"

#include <windows.h>
#include <timeapi.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "winmm.lib")

using minimixer::sandbox::ClientOptions;
using minimixer::sandbox::ClientStats;
using minimixer::sandbox::LatencySummary;
using minimixer::sandbox::SandboxClient;
using minimixer::sandbox::steadyMicroseconds;

namespace
{

struct TestOptions
{
    std::wstring pluginPath;
    std::wstring hostPath;
    double seconds = 6.0;
    int blockSize = 512;
    double sampleRate = 48000.0;
    int timeoutMs = 8;
    int hostDelayMs = 0;
    int maxRestarts = 3;
    double killAtSeconds = -1.0;
    bool editorTest = false;
    bool embedTest = false;
    bool preopenEditor = false;
};

// 模拟主程序的插件面板窗口：独立线程跑消息循环，音频线程继续在主线程跑。
struct EmbedHostWindow
{
    HWND window = nullptr;
    HANDLE ready = nullptr;
    std::thread thread;

    static LRESULT CALLBACK windowProc (HWND window, UINT message, WPARAM wParam, LPARAM lParam)
    {
        if (message == WM_DESTROY)
            PostQuitMessage (0);
        return DefWindowProcW (window, message, wParam, lParam);
    }

    bool create (int width, int height)
    {
        ready = CreateEventW (nullptr, TRUE, FALSE, nullptr);
        thread = std::thread ([this, width, height]()
        {
            static const wchar_t* className = L"MiniMixerSandboxTestWindow";
            WNDCLASSEXW windowClass {};
            windowClass.cbSize = sizeof (windowClass);
            windowClass.lpfnWndProc = &EmbedHostWindow::windowProc;
            windowClass.hInstance = GetModuleHandleW (nullptr);
            windowClass.hCursor = LoadCursorW (nullptr, IDC_ARROW);
            windowClass.hbrBackground = reinterpret_cast<HBRUSH> (COLOR_BTNFACE + 1);
            windowClass.lpszClassName = className;
            RegisterClassExW (&windowClass);

            window = CreateWindowExW (0, className, L"MiniMixer 沙箱编辑器嵌入窗口",
                                      WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                      CW_USEDEFAULT, CW_USEDEFAULT, width, height,
                                      nullptr, nullptr, GetModuleHandleW (nullptr), nullptr);
            SetEvent (ready);

            MSG message {};
            while (GetMessageW (&message, nullptr, 0, 0) > 0)
            {
                TranslateMessage (&message);
                DispatchMessageW (&message);
            }
        });
        WaitForSingleObject (ready, 3000);
        return window != nullptr;
    }

    void resize (int width, int height)
    {
        if (window == nullptr)
            return;
        SetWindowPos (window, nullptr, 0, 0, width, height,
                      SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    bool clientSize (int& width, int& height) const
    {
        RECT rect {};
        if (window == nullptr || ! GetClientRect (window, &rect))
            return false;
        width = rect.right - rect.left;
        height = rect.bottom - rect.top;
        return width > 0 && height > 0;
    }

    void destroy()
    {
        if (window != nullptr)
        {
            PostMessageW (window, WM_CLOSE, 0, 0);
            window = nullptr;
        }
        if (thread.joinable())
            thread.join();
        if (ready != nullptr)
        {
            CloseHandle (ready);
            ready = nullptr;
        }
    }
};

std::string toUtf8 (const std::wstring& text)
{
    if (text.empty())
        return {};
    const int size = WideCharToMultiByte (CP_UTF8, 0, text.data(), static_cast<int> (text.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (size <= 0)
        return {};
    std::string result (static_cast<std::size_t> (size), '\0');
    WideCharToMultiByte (CP_UTF8, 0, text.data(), static_cast<int> (text.size()),
                         result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring executableDirectory()
{
    wchar_t path[MAX_PATH] {};
    const DWORD length = GetModuleFileNameW (nullptr, path, MAX_PATH);
    if (length == 0 || length >= MAX_PATH)
        return {};
    std::wstring result (path, length);
    const auto separator = result.find_last_of (L"\\/");
    return separator == std::wstring::npos ? std::wstring() : result.substr (0, separator);
}

void printUsage()
{
    std::printf (
        "用法: MiniMixerSandboxTest.exe --plugin <VST3 路径> [选项]\n"
        "  --seconds <秒>          运行时长，默认 6\n"
        "  --block <样本数>        块大小，默认 512\n"
        "  --rate <Hz>             采样率，默认 48000\n"
        "  --timeout-ms <毫秒>     单块往返预算，默认 8\n"
        "  --host <路径>           宿主可执行文件，默认与测试程序同目录\n"
        "  --host-delay-ms <毫秒>  故障注入：宿主每块额外延迟\n"
        "  --kill-at <秒>          故障注入：指定时刻强杀宿主\n"
        "  --editor                第 1 秒打开插件编辑器，第 3 秒关闭\n"
        "  --embed                 把编辑器跨进程嵌入测试窗口（隐含 --editor）\n"
        "  --editor-preopen        音频循环开始前就打开（并嵌入）编辑器\n"
        "  --max-restarts <次数>   崩溃重启上限，默认 3\n");
}

bool parseOptions (int argc, wchar_t** argv, TestOptions& options)
{
    for (int index = 1; index < argc; ++index)
    {
        const std::wstring argument = argv[index];
        const wchar_t* value = nullptr;
        auto next = [&]() -> bool
        {
            if (index + 1 >= argc)
                return false;
            value = argv[++index];
            return true;
        };

        if (argument == L"--plugin" && next())
            options.pluginPath = value;
        else if (argument == L"--host" && next())
            options.hostPath = value;
        else if (argument == L"--seconds" && next())
            options.seconds = std::max (0.5, std::wcstod (value, nullptr));
        else if (argument == L"--block" && next())
            options.blockSize = static_cast<int> (std::max (1L, std::wcstol (value, nullptr, 10)));
        else if (argument == L"--rate" && next())
            options.sampleRate = std::wcstod (value, nullptr);
        else if (argument == L"--timeout-ms" && next())
            options.timeoutMs = static_cast<int> (std::max (1L, std::wcstol (value, nullptr, 10)));
        else if (argument == L"--host-delay-ms" && next())
            options.hostDelayMs = static_cast<int> (std::max (0L, std::wcstol (value, nullptr, 10)));
        else if (argument == L"--kill-at" && next())
            options.killAtSeconds = std::max (0.0, std::wcstod (value, nullptr));
        else if (argument == L"--max-restarts" && next())
            options.maxRestarts = static_cast<int> (std::max (0L, std::wcstol (value, nullptr, 10)));
        else if (argument == L"--editor")
            options.editorTest = true;
        else if (argument == L"--embed")
        {
            options.editorTest = true;
            options.embedTest = true;
        }
        else if (argument == L"--editor-preopen")
        {
            options.editorTest = true;
            options.preopenEditor = true;
        }
        else if (argument == L"--help" || argument == L"-h")
        {
            printUsage();
            return false;
        }
    }

    if (options.pluginPath.empty())
    {
        printUsage();
        return false;
    }
    if (options.hostPath.empty())
        options.hostPath = executableDirectory() + L"\\MiniMixerSandboxHost.exe";
    return true;
}

void printSection (const char* title)
{
    std::printf ("\n---- %s ----\n", title);
}

void printStats (const char* label, const SandboxClient& client)
{
    const ClientStats stats = client.stats();
    const LatencySummary latency = client.latencySummary();

    std::printf ("%s\n", label);
    std::printf ("  往返耗时(µs)  平均 %.1f  p50 %.1f  p99 %.1f  最大 %.1f  （样本 %zu）\n",
                 latency.averageUs, latency.p50Us, latency.p99Us, latency.maxUs, latency.count);
    std::printf ("  成功块 %llu  丢块 %llu  其中超时 %llu  宿主退出 %llu  重启 %llu\n",
                 static_cast<unsigned long long> (stats.blocks),
                 static_cast<unsigned long long> (stats.drops),
                 static_cast<unsigned long long> (stats.timeouts),
                 static_cast<unsigned long long> (stats.crashes),
                 static_cast<unsigned long long> (stats.restarts));
    std::printf ("  宿主侧插件耗时(µs) %.1f  宿主代数 %u  宿主 PID %u\n",
                 static_cast<double> (client.lastHostProcessUs()),
                 client.hostGeneration(), client.hostProcessId());
}

} // namespace

int wmain (int argc, wchar_t** argv)
{
    SetConsoleOutputCP (CP_UTF8);
    timeBeginPeriod (1);

    TestOptions options;
    if (! parseOptions (argc, argv, options))
    {
        timeEndPeriod (1);
        return 2;
    }

    std::printf ("=== MiniMixer 插件沙箱原型 ===\n");
    std::printf ("插件: %s\n", toUtf8 (options.pluginPath).c_str());
    std::printf ("宿主: %s\n", toUtf8 (options.hostPath).c_str());
    std::printf ("块大小 %d  采样率 %.0f Hz  超时预算 %d ms  运行 %.1f s\n",
                 options.blockSize, options.sampleRate, options.timeoutMs, options.seconds);
    if (options.hostDelayMs > 0)
        std::printf ("故障注入: 宿主每块额外延迟 %d ms\n", options.hostDelayMs);
    if (options.killAtSeconds >= 0.0)
        std::printf ("故障注入: 第 %.1f 秒强杀宿主\n", options.killAtSeconds);
    if (options.embedTest)
        std::printf ("编辑器测试: 跨进程嵌入到独立测试窗口（缩放 / 分离 / 重嵌 / 关闭）\n");

    ClientOptions clientOptions;
    clientOptions.hostExecutable = options.hostPath;
    clientOptions.pluginPath = options.pluginPath;
    clientOptions.sampleRate = options.sampleRate;
    clientOptions.maxBlockSize = options.blockSize;
    clientOptions.timeoutMs = options.timeoutMs;
    clientOptions.hostDelayMs = options.hostDelayMs;
    clientOptions.maxRestartAttempts = options.maxRestarts;

    SandboxClient client;
    std::wstring error;
    if (! client.start (clientOptions, error))
    {
        std::printf ("启动失败: %s\n", toUtf8 (error).c_str());
        timeEndPeriod (1);
        return 1;
    }

    std::printf ("启动成功，宿主 PID %u\n", client.hostProcessId());

    // ---- 控制通道自检 -------------------------------------------------------
    {
        constexpr int kPingCount = 50;
        int pingOk = 0;
        const double pingStartUs = steadyMicroseconds();
        for (int index = 0; index < kPingCount; ++index)
            if (client.ping (2000))
                ++pingOk;
        const double pingAverageUs = (steadyMicroseconds() - pingStartUs) / kPingCount;
        std::printf ("控制通道: ping 成功 %d/%d，平均 %.1f µs\n",
                     pingOk, kPingCount, pingAverageUs);

        std::uint32_t parameterTotal = 0;
        if (client.parameterCount (parameterTotal))
            std::printf ("  插件参数数量 %u\n", parameterTotal);

        std::vector<std::uint8_t> state;
        if (client.saveState (state))
        {
            std::printf ("  状态导出 %zu 字节，回写%s\n", state.size(),
                         client.loadState (state) ? "成功" : "失败");
        }

        if (parameterTotal > 0)
            std::printf ("  参数写入(id 0) %s\n",
                         client.setParameter (0, 0.5f) ? "成功" : "失败");
    }

    const int blockSize = options.blockSize;
    const double blockSeconds = static_cast<double> (blockSize) / options.sampleRate;
    const double increment = 2.0 * 3.14159265358979323846 * 440.0 / options.sampleRate;

    std::vector<float> inputLeft (static_cast<std::size_t> (blockSize));
    std::vector<float> inputRight (static_cast<std::size_t> (blockSize));
    std::vector<float> outputLeft (static_cast<std::size_t> (blockSize));
    std::vector<float> outputRight (static_cast<std::size_t> (blockSize));

    const float* inputs[2] = { inputLeft.data(), inputRight.data() };
    float* outputs[2] = { outputLeft.data(), outputRight.data() };

    double phase = 0.0;
    long long blocksRun = 0;
    double elapsedSeconds = 0.0;
    bool killed = false;
    bool editorOpened = false;
    bool editorResized = false;
    bool editorDetached = false;
    bool editorReembedded = false;
    bool editorClosed = false;
    std::uint64_t editorHandle = 0;
    float outputPeak = 0.0f;
    float differencePeak = 0.0f;
    double callbackMaxMs = 0.0;
    double callbackTotalMs = 0.0;

    EmbedHostWindow embedWindow;
    if (options.embedTest)
    {
        if (embedWindow.create (760, 520))
            std::printf ("嵌入目标窗口已创建（独立线程消息循环）\n");
        else
            std::printf ("嵌入目标窗口创建失败，退化为 --editor 模式\n");
    }

    auto embedAtCurrentSize = [&] (const char* label)
    {
        int width = 0;
        int height = 0;
        if (! embedWindow.clientSize (width, height))
        {
            std::printf ("  %s 失败：父窗口客户区不可用\n", label);
            return;
        }
        const HWND editorWindow =
            reinterpret_cast<HWND> (static_cast<std::uintptr_t> (editorHandle));
        const bool embedded = client.embedEditor (
            reinterpret_cast<std::uint64_t> (embedWindow.window), width, height);
        RECT rect {};
        GetWindowRect (editorWindow, &rect);
        std::printf ("  %s：%s，父客户区 %dx%d，编辑窗口 %ldx%ld，GetParent=%p（期望 %p）\n",
                     label, embedded ? "成功" : "失败", width, height,
                     rect.right - rect.left, rect.bottom - rect.top,
                     reinterpret_cast<void*> (GetParent (editorWindow)),
                     reinterpret_cast<void*> (embedWindow.window));
    };
    const bool embedding = options.embedTest && embedWindow.window != nullptr;
    const double closeEditorAt = embedding ? 4.5 : 3.0;

    // 预开模式：音频循环开始前就打开（并嵌入）编辑器，
    // 这样统计里只剩「嵌入态持续运行」的开销，不含打开 / 关闭编辑器的代价。
    if (options.preopenEditor && options.editorTest)
    {
        editorOpened = client.openEditor (editorHandle);
        std::printf ("启动前打开编辑器：%s，窗口 0x%llX\n", editorOpened ? "成功" : "失败",
                     static_cast<unsigned long long> (editorHandle));
        if (editorOpened && embedding)
            embedAtCurrentSize ("启动前嵌入");
    }

    const double startUs = steadyMicroseconds();

    while (elapsedSeconds < options.seconds)
    {
        for (int index = 0; index < blockSize; ++index)
        {
            const float sample = 0.25f * static_cast<float> (std::sin (phase));
            phase += increment;
            if (phase > 6.28318530717958647692)
                phase -= 6.28318530717958647692;
            inputLeft[static_cast<std::size_t> (index)] = sample;
            inputRight[static_cast<std::size_t> (index)] = sample;
        }

        const double callbackStartUs = steadyMicroseconds();
        const bool processed = client.process (inputs, outputs, blockSize);
        const double callbackMs = (steadyMicroseconds() - callbackStartUs) / 1000.0;
        callbackTotalMs += callbackMs;
        if (callbackMs > callbackMaxMs)
            callbackMaxMs = callbackMs;

        // 只在成功往返的块上检查音频内容，旁通块的静音不算插件输出。
        if (processed)
        {
            for (int index = 0; index < blockSize; ++index)
            {
                const float value = std::abs (outputLeft[static_cast<std::size_t> (index)]);
                if (value > outputPeak)
                    outputPeak = value;
                const float difference = std::abs (outputLeft[static_cast<std::size_t> (index)]
                                                   - inputLeft[static_cast<std::size_t> (index)]);
                if (difference > differencePeak)
                    differencePeak = difference;
            }
        }

        ++blocksRun;

        if (options.killAtSeconds >= 0.0 && ! killed
            && elapsedSeconds >= options.killAtSeconds)
        {
            killed = true;
            const bool terminated = client.terminateHost();
            std::printf ("[%.1f s] 注入故障：强杀宿主 %s\n", elapsedSeconds,
                         terminated ? "成功" : "失败");
        }

        if (options.editorTest && ! editorOpened && elapsedSeconds >= 1.0)
        {
            editorOpened = client.openEditor (editorHandle);
            std::printf ("[%.1f s] 宿主内创建编辑器：%s，窗口 0x%llX，IsWindow=%d\n",
                         elapsedSeconds, editorOpened ? "成功" : "失败",
                         static_cast<unsigned long long> (editorHandle),
                         editorOpened && IsWindow (reinterpret_cast<HWND> (editorHandle)) ? 1 : 0);
            if (editorOpened && embedding)
                embedAtCurrentSize ("首次嵌入");
        }
        else if (editorOpened && embedding && ! editorResized && elapsedSeconds >= 2.0)
        {
            editorResized = true;
            embedWindow.resize (900, 620);
            embedAtCurrentSize ("父窗口缩放后重新贴合");
        }
        else if (editorOpened && embedding && editorResized && ! editorDetached
                 && elapsedSeconds >= 3.0)
        {
            editorDetached = true;
            const HWND editorWindow =
                reinterpret_cast<HWND> (static_cast<std::uintptr_t> (editorHandle));
            const bool detached = client.detachEditor();
            std::printf ("[%.1f s] 取消嵌入：%s，IsWindow=%d，GetParent=%p\n",
                         elapsedSeconds, detached ? "成功" : "失败",
                         IsWindow (editorWindow) ? 1 : 0,
                         reinterpret_cast<void*> (GetParent (editorWindow)));
        }
        else if (editorOpened && embedding && editorDetached && ! editorReembedded
                 && elapsedSeconds >= 3.5)
        {
            editorReembedded = true;
            embedAtCurrentSize ("重新嵌入");
        }
        else if (options.editorTest && editorOpened && ! editorClosed
                 && elapsedSeconds >= closeEditorAt
                 && (! embedding || editorReembedded))
        {
            editorClosed = true;
            const bool closed = client.closeEditor();
            std::printf ("[%.1f s] 关闭编辑器：%s，IsWindow=%d\n", elapsedSeconds,
                         closed ? "成功" : "失败",
                         IsWindow (reinterpret_cast<HWND> (editorHandle)) ? 1 : 0);
        }

        const double due = static_cast<double> (blocksRun) * blockSeconds;
        elapsedSeconds = (steadyMicroseconds() - startUs) / 1000000.0;
        if (due > elapsedSeconds)
        {
            const double waitMs = (due - elapsedSeconds) * 1000.0;
            if (waitMs >= 1.0)
                Sleep (static_cast<DWORD> (waitMs));
        }
    }

    printSection ("统计");
    printStats ("整体：", client);
    std::printf ("  音频块数 %lld（音频时长 %.2f s，墙钟 %.2f s）\n",
                 blocksRun, static_cast<double> (blocksRun) * blockSeconds, elapsedSeconds);
    std::printf ("  输出峰值 %.4f，输出与输入最大差值 %.4f\n",
                 static_cast<double> (outputPeak), static_cast<double> (differencePeak));
    std::printf ("  音频线程单次占用(ms)  平均 %.3f  最大 %.3f（块时长 %.3f ms）\n",
                 blocksRun > 0 ? callbackTotalMs / static_cast<double> (blocksRun) : 0.0,
                 callbackMaxMs, blockSeconds * 1000.0);

    const ClientStats stats = client.stats();
    const bool healthy = stats.blocks > 0 && stats.drops == 0 && stats.crashes == 0;
    std::printf ("\n结论：%s\n",
                 healthy ? "全程无丢块，画面/音频线程未受影响"
                         : (stats.blocks > 0 ? "发生旁通或崩溃恢复，主流程未中断"
                                             : "全程旁通，插件未成功处理任何音频块"));

    client.stop();
    // 宿主已退出，嵌入的窗口随之消失；父窗口正常关闭即可。
    embedWindow.destroy();
    timeEndPeriod (1);
    return 0;
}
