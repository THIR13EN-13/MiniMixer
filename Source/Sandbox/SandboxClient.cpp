#include "SandboxClient.h"

#include <immintrin.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <new>

namespace minimixer
{
namespace sandbox
{

namespace
{
constexpr int kClientSpinIterations = 40000; // 快速路径自旋预算，约 100~250 µs
constexpr std::size_t kMaxLatencySamples = 262144;
constexpr int kHealthyBlocksBeforeReset = 200;

/** 宿主启动并完成插件初始化的等待上限。
    部分采样器类插件加载音色库耗时较长，这里放宽到 30 秒。 */
constexpr int kHostReadyTimeoutMs = 30000;

LONGLONG queryFrequency()
{
    static const LONGLONG frequency = []
    {
        LARGE_INTEGER value {};
        QueryPerformanceFrequency (&value);
        return value.QuadPart > 0 ? value.QuadPart : 1;
    }();
    return frequency;
}

LONGLONG queryTicks()
{
    LARGE_INTEGER value {};
    QueryPerformanceCounter (&value);
    return value.QuadPart;
}

std::wstring formatError (const wchar_t* prefix, DWORD code)
{
    wchar_t buffer[256] {};
    std::swprintf (buffer, 256, L"%ls（错误码 %lu）", prefix, static_cast<unsigned long> (code));
    return buffer;
}

std::wstring utf8ToWide (const std::string& text)
{
    if (text.empty())
        return {};
    const auto size = MultiByteToWideChar (CP_UTF8, 0, text.data(),
                                           static_cast<int> (text.size()), nullptr, 0);
    if (size <= 0)
        return {};
    std::wstring result (static_cast<std::size_t> (size), L'\0');
    MultiByteToWideChar (CP_UTF8, 0, text.data(), static_cast<int> (text.size()),
                         result.data(), size);
    return result;
}

std::wstring safePathComponent (std::wstring text)
{
    for (auto& c : text)
        if (c < 32 || wcschr (L"<>:\"/\\|?*", c) != nullptr)
            c = L'_';

    while (! text.empty() && (text.back() == L' ' || text.back() == L'.'))
        text.pop_back();

    if (text.empty())
        text = L"Plugin";
    if (text.size() > 80)
        text.resize (80);

    return text;
}

bool isSameHostVersion (const wchar_t* first, const wchar_t* second)
{
    WIN32_FILE_ATTRIBUTE_DATA a {}, b {};

    if (! GetFileAttributesExW (first, GetFileExInfoStandard, &a)
        || ! GetFileAttributesExW (second, GetFileExInfoStandard, &b))
    {
        return false;
    }

    const auto sizeA = (static_cast<std::uint64_t> (a.nFileSizeHigh) << 32) | a.nFileSizeLow;
    const auto sizeB = (static_cast<std::uint64_t> (b.nFileSizeHigh) << 32) | b.nFileSizeLow;
    return sizeA == sizeB && CompareFileTime (&a.ftLastWriteTime, &b.ftLastWriteTime) == 0;
}

/** Windows 不支持直接修改运行中进程的映像名；用插件名建立固定路径的缓存副本，
    任务管理器才能按实例显示不同的名称。路径不包含 PID 或启动时间，跨重启保持不变，
    避免插件把宿主识别为新的程序而重复联网验证。 */
std::wstring createPluginHostAlias (const ClientOptions& options)
{
    if (options.pluginDisplayName.empty())
        return {};

    const auto hostSeparator = options.hostExecutable.find_last_of (L"\\/");
    if (hostSeparator == std::wstring::npos)
        return {};

    const std::wstring root = options.hostExecutable.substr (0, hostSeparator)
                              + L"\\MiniMixerSandboxHosts";

    if (CreateDirectoryW (root.c_str(), nullptr) == FALSE
        && GetLastError() != ERROR_ALREADY_EXISTS)
    {
        return {};
    }

    const auto alias = root + L"\\"
                       + safePathComponent (options.pluginDisplayName) + L".exe";

    // 同版本直接复用，不能再因软件重启而创建新文件或改变路径。
    if (isSameHostVersion (options.hostExecutable.c_str(), alias.c_str()))
        return alias;

    // 宿主更新时刷新副本；若正被其他同名插件实例占用，则先复用现有文件。
    if (! CopyFileW (options.hostExecutable.c_str(), alias.c_str(), FALSE)
        && GetFileAttributesW (alias.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        return {};
    }

    return alias;
}

} // namespace

double steadyMicroseconds()
{
    return static_cast<double> (queryTicks()) * 1000000.0
        / static_cast<double> (queryFrequency());
}

SandboxClient::SandboxClient()
{
    latenciesUs.reserve (kMaxLatencySamples);
}

SandboxClient::~SandboxClient()
{
    stop();
}

bool SandboxClient::start (const ClientOptions& clientOptions, std::wstring& error)
{
    stop();
    error.clear();

    if (clientOptions.hostExecutable.empty() || clientOptions.pluginPath.empty())
    {
        error = L"缺少宿主可执行文件或插件路径";
        return false;
    }
    if (clientOptions.maxBlockSize <= 0 || clientOptions.maxBlockSize > kMaxBlockSize)
    {
        error = L"块大小超出协议上限";
        return false;
    }
    if (clientOptions.sampleRate <= 1.0 || clientOptions.timeoutMs <= 0)
    {
        error = L"采样率或超时预算无效";
        return false;
    }

    options = clientOptions;
    clearLatencySamples();
    statistics = {};
    restartCount.store (0);
    sequenceCounter = 0;
    controlSequence = 0;
    openEditorSequence = 0;
    restartAttempts.store (0);
    healthyBlocks.store (0);
    restartRequested.store (false);
    stopRequested.store (false);
    failedPermanently.store (false);
    bypassFlag.store (true);

    if (! createSharedMemory (error) || ! createSyncObjects (error))
    {
        stop();
        return false;
    }

    HANDLE processHandle = nullptr;
    if (! launchHost (processHandle, error) || ! waitForHostReady (processHandle, kHostReadyTimeoutMs, error))
    {
        stop();
        return false;
    }

    bypassFlag.store (false);
    restartThread = std::thread (&SandboxClient::restartLoop, this);
    return true;
}

bool SandboxClient::createSharedMemory (std::wstring& error)
{
    // GetTickCount64 精度约 15.6ms，批量加载多个插件时可能取到相同值；
    // 映射名必须唯一，否则多个沙箱实例会共用一个共享内存，命令互相串台
    // （表现为点一个插件的编辑器却打开多个）。
    static std::atomic<std::uint64_t> instanceCounter { 0 };
    const auto instance = instanceCounter.fetch_add (1, std::memory_order_relaxed);

    mappingName = L"Local\\MiniMixerSandbox-" + std::to_wstring (GetCurrentProcessId()) + L"-"
        + std::to_wstring (GetTickCount64()) + L"-" + std::to_wstring (instance);

    mapHandle = CreateFileMappingW (INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                    static_cast<DWORD> (kSharedRegionSize), mappingName.c_str());
    if (mapHandle == nullptr)
    {
        error = formatError (L"创建共享内存失败", GetLastError());
        return false;
    }

    header = static_cast<SharedHeader*> (
        MapViewOfFile (mapHandle, FILE_MAP_ALL_ACCESS, 0, 0, kSharedRegionSize));
    if (header == nullptr)
    {
        error = formatError (L"映射共享内存失败", GetLastError());
        return false;
    }

    new (header) SharedHeader();
    header->magic.store (kMagic, std::memory_order_release);
    header->version.store (kProtocolVersion, std::memory_order_release);
    header->maxBlockSize.store (static_cast<std::uint32_t> (options.maxBlockSize),
                                std::memory_order_release);
    header->sampleRate.store (options.sampleRate, std::memory_order_release);
    header->clientPid.store (GetCurrentProcessId(), std::memory_order_release);

    // 抬高工作集后尽量锁页；失败只会带来换页风险，不影响正确性。
    SetProcessWorkingSetSize (GetCurrentProcess(), 32 * 1024 * 1024, 128 * 1024 * 1024);
    VirtualLock (header, kSharedRegionSize);
    return true;
}

bool SandboxClient::createSyncObjects (std::wstring& error)
{
    const std::wstring requestName = mappingName + L"-req";
    const std::wstring responseName = mappingName + L"-resp";

    requestEvent = CreateEventW (nullptr, FALSE, FALSE, requestName.c_str());
    responseEvent = CreateEventW (nullptr, FALSE, FALSE, responseName.c_str());
    restartEvent = CreateEventW (nullptr, FALSE, FALSE, nullptr);
    controlEvent = CreateEventW (nullptr, FALSE, FALSE, (mappingName + L"-ctrl").c_str());
    controlResponseEvent = CreateEventW (nullptr, FALSE, FALSE, (mappingName + L"-ctrlresp").c_str());
    if (requestEvent == nullptr || responseEvent == nullptr || restartEvent == nullptr
        || controlEvent == nullptr || controlResponseEvent == nullptr)
    {
        error = formatError (L"创建同步事件失败", GetLastError());
        return false;
    }

    jobHandle = CreateJobObjectW (nullptr, nullptr);
    if (jobHandle != nullptr)
    {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info {};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject (jobHandle, JobObjectExtendedLimitInformation, &info, sizeof (info));
    }
    return true;
}

bool SandboxClient::launchHost (HANDLE& processHandle, std::wstring& error)
{
    processHandle = nullptr;

    if (hostLaunchExecutable.empty()
        || GetFileAttributesW (hostLaunchExecutable.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        hostLaunchExecutable = createPluginHostAlias (options);

        // 缓存副本创建失败不应影响音频功能，退回原宿主路径。
        if (hostLaunchExecutable.empty())
            hostLaunchExecutable = options.hostExecutable;
    }

    std::wstring command = L"\"" + hostLaunchExecutable + L"\" --map \"" + mappingName
        + L"\" --plugin \"" + options.pluginPath + L"\" --parent-pid "
        + std::to_wstring (GetCurrentProcessId());
    if (! options.pluginClassName.empty())
        command += L" --class-name \"" + options.pluginClassName + L"\"";
    if (options.hostDelayMs > 0)
        command += L" --delay-ms " + std::to_wstring (options.hostDelayMs);

    // 缓存副本位于主程序目录的 MiniMixerSandboxHosts 子目录，日志仍写回原宿主目录。
    const auto hostSeparator = options.hostExecutable.find_last_of (L"\\/");
    if (hostSeparator != std::wstring::npos)
        command += L" --log-dir \"" + options.hostExecutable.substr (0, hostSeparator + 1) + L"\"";

    std::vector<wchar_t> commandLine (command.begin(), command.end());
    commandLine.push_back (L'\0');

    STARTUPINFOW startupInfo {};
    startupInfo.cb = sizeof (startupInfo);
    PROCESS_INFORMATION processInfo {};

    const BOOL created = CreateProcessW (hostLaunchExecutable.c_str(), commandLine.data(),
                                         nullptr, nullptr, FALSE,
                                         CREATE_SUSPENDED,
                                         nullptr, nullptr, &startupInfo, &processInfo);
    if (! created)
    {
        error = formatError (L"启动宿主进程失败", GetLastError());
        return false;
    }

    if (jobHandle != nullptr)
        AssignProcessToJobObject (jobHandle, processInfo.hProcess);

    ResumeThread (processInfo.hThread);
    CloseHandle (processInfo.hThread);

    processHandle = processInfo.hProcess;
    childHandle.store (processHandle, std::memory_order_release);
    return true;
}

bool SandboxClient::waitForHostReady (HANDLE processHandle, int timeoutMs, std::wstring& error)
{
    const ULONGLONG deadline = GetTickCount64() + static_cast<ULONGLONG> (timeoutMs);
    for (;;)
    {
        if (stopRequested.load (std::memory_order_relaxed))
        {
            error = L"已停止";
            return false;
        }

        const std::uint32_t flags = header->stateFlags.load (std::memory_order_acquire);
        if ((flags & kStateHostReady) != 0)
            return true;
        if ((flags & kStateHostFailed) != 0)
        {
            const auto length = header->errorLength.load (std::memory_order_acquire);
            const auto clamped = static_cast<std::size_t> (length) < kMaxErrorBytes
                ? static_cast<std::size_t> (length) : static_cast<std::size_t> (kMaxErrorBytes);

            if (clamped > 0)
            {
                const std::string text (header->errorText, clamped);
                error = L"宿主报告插件初始化失败：" + utf8ToWide (text);
            }
            else
            {
                error = L"宿主报告插件初始化失败";
            }
            return false;
        }
        if (processHandle != nullptr && WaitForSingleObject (processHandle, 0) == WAIT_OBJECT_0)
        {
            error = L"宿主进程在就绪前退出（插件加载失败或崩溃）";
            return false;
        }
        if (GetTickCount64() >= deadline)
        {
            error = L"等待宿主就绪超时";
            return false;
        }
        Sleep (1);
    }
}

void SandboxClient::requestRestart()
{
    // exchange 保证每次真实崩溃只提交一次重启请求。
    if (restartRequested.exchange (true))
        return;

    bypassFlag.store (true, std::memory_order_relaxed);
    ++statistics.crashes;
    header->stateFlags.fetch_and (~kStateHostReady, std::memory_order_acq_rel);
    header->hostPid.store (0, std::memory_order_release);
    // 已经被放弃的请求标记为「已处理」，避免新宿主重复处理旧槽。
    header->responseSeq.store (sequenceCounter, std::memory_order_release);
    if (restartEvent != nullptr)
        SetEvent (restartEvent);
}

void SandboxClient::restartLoop()
{
    for (;;)
    {
        WaitForSingleObject (restartEvent, 200);
        if (stopRequested.load (std::memory_order_relaxed))
            return;
        if (! restartRequested.load (std::memory_order_acquire))
            continue;

        while (! stopRequested.load (std::memory_order_relaxed))
        {
            const int attempt = restartAttempts.load (std::memory_order_relaxed);
            if (attempt >= options.maxRestartAttempts)
            {
                failedPermanently.store (true, std::memory_order_relaxed);
                restartRequested.store (false, std::memory_order_release);
                break;
            }

            restartAttempts.store (attempt + 1, std::memory_order_relaxed);
            Sleep (static_cast<DWORD> (20u << attempt)); // 20 / 40 / 80 ms
            if (stopRequested.load (std::memory_order_relaxed))
                return;

            HANDLE processHandle = nullptr;
            std::wstring error;
            if (launchHost (processHandle, error)
                && waitForHostReady (processHandle, kHostReadyTimeoutMs, error))
            {
                restartCount.fetch_add (1, std::memory_order_relaxed);
                bypassFlag.store (false, std::memory_order_release);
                restartRequested.store (false, std::memory_order_release);
                break;
            }

            if (processHandle != nullptr)
            {
                TerminateProcess (processHandle, 0);
                retiredHandles.push_back (processHandle); // 交给 stop() 统一关闭
            }
        }
    }
}

void SandboxClient::mute (float* const* output, int numSamples) const
{
    if (output == nullptr)
        return;
    for (int channel = 0; channel < kChannelCount; ++channel)
        if (output[channel] != nullptr)
            std::memset (output[channel], 0, sizeof (float) * static_cast<std::size_t> (numSamples));
}

bool SandboxClient::process (const float* const* input, float* const* output, int numSamples)
{
    return process (input, nullptr, output, numSamples);
}

bool SandboxClient::process (const float* const* input, const float* const* sidechainInput,
                             float* const* output, int numSamples)
{
    if (numSamples <= 0 || output == nullptr)
        return false;

    if (header == nullptr)
    {
        mute (output, numSamples);
        ++statistics.drops;
        return false;
    }

    // 宿主退出检测：只做一次非阻塞查询，不在此处重启（重启交给后台线程）。
    if (! failedPermanently.load (std::memory_order_relaxed))
    {
        const HANDLE child = childHandle.load (std::memory_order_acquire);
        if (child != nullptr && WaitForSingleObject (child, 0) == WAIT_OBJECT_0)
            requestRestart();
    }

    if (bypassFlag.load (std::memory_order_relaxed))
    {
        mute (output, numSamples);
        ++statistics.drops;
        return false;
    }

    const int maximumBlockSize = static_cast<int> (header->maxBlockSize.load (std::memory_order_relaxed));
    if (numSamples > maximumBlockSize)
    {
        mute (output, numSamples);
        ++statistics.drops;
        return false;
    }

    const std::uint32_t sequence = ++sequenceCounter;
    AudioSlot& slot = header->slots[sequence % kSlotCount];

    for (int channel = 0; channel < kChannelCount; ++channel)
    {
        const float* source = input != nullptr ? input[channel] : nullptr;
        if (source != nullptr)
            std::memcpy (slot.input[channel], source,
                         sizeof (float) * static_cast<std::size_t> (numSamples));
        else
            std::memset (slot.input[channel], 0,
                         sizeof (float) * static_cast<std::size_t> (numSamples));
    }

    for (int channel = 0; channel < kSidechainChannelCount; ++channel)
    {
        const float* source = sidechainInput != nullptr ? sidechainInput[channel] : nullptr;
        if (source != nullptr)
            std::memcpy (slot.sidechain[channel], source,
                         sizeof (float) * static_cast<std::size_t> (numSamples));
        else
            std::memset (slot.sidechain[channel], 0,
                         sizeof (float) * static_cast<std::size_t> (numSamples));
    }
    slot.numSamples.store (static_cast<std::uint32_t> (numSamples), std::memory_order_relaxed);
    slot.flags.store (0, std::memory_order_relaxed);
    slot.seq.store (sequence, std::memory_order_release);

    const double startUs = steadyMicroseconds();
    header->requestSeq.store (sequence, std::memory_order_release);

    // 立即唤醒可能已睡下的宿主：一次性事件信号远比睡眠唤醒粒度便宜，
    // 之后客户端仍在自旋中等待应答（多数情况不会走到事件等待）。
    if (requestEvent != nullptr)
        SetEvent (requestEvent);

    bool answered = false;
    for (int spin = 0; spin < kClientSpinIterations; ++spin)
    {
        if (header->responseSeq.load (std::memory_order_acquire) == sequence)
        {
            answered = true;
            break;
        }
        _mm_pause();
    }

    if (! answered)
    {
        // 处理较重的插件（iZotope 等）单块耗时会明显超过缓冲时长。
        // 按上次实测耗时动态放宽等待预算（上限 50 ms），避免持续输出静音。
        const auto lastProcessUs = static_cast<double> (header->lastProcessUs.load (std::memory_order_relaxed));
        double budgetUs = static_cast<double> (options.timeoutMs) * 1000.0;

        if (lastProcessUs > 0.0)
        {
            const double adaptiveBudgetUs = lastProcessUs * 2.0;
            if (adaptiveBudgetUs > budgetUs)
                budgetUs = adaptiveBudgetUs;
        }

        constexpr double kMaxBudgetUs = 50000.0;
        if (budgetUs > kMaxBudgetUs)
            budgetUs = kMaxBudgetUs;

        const double deadline = startUs + budgetUs;
        while (steadyMicroseconds() < deadline)
        {
            if (header->responseSeq.load (std::memory_order_acquire) == sequence)
            {
                answered = true;
                break;
            }
            const HANDLE child = childHandle.load (std::memory_order_acquire);
            if (child != nullptr && WaitForSingleObject (child, 0) == WAIT_OBJECT_0)
                break;
            WaitForSingleObject (responseEvent, 1);
        }
        answered = answered
            || header->responseSeq.load (std::memory_order_acquire) == sequence;
    }

    const double elapsedUs = steadyMicroseconds() - startUs;

    if (! answered)
    {
        mute (output, numSamples);
        ++statistics.drops;
        ++statistics.timeouts;
        const HANDLE child = childHandle.load (std::memory_order_acquire);
        if (child != nullptr && WaitForSingleObject (child, 0) == WAIT_OBJECT_0)
            requestRestart();
        return false;
    }

    for (int channel = 0; channel < kChannelCount; ++channel)
    {
        if (output[channel] == nullptr)
            continue;
        std::memcpy (output[channel], slot.output[channel],
                     sizeof (float) * static_cast<std::size_t> (numSamples));
    }

    ++statistics.blocks;
    if (healthyBlocks.fetch_add (1, std::memory_order_relaxed) + 1 >= kHealthyBlocksBeforeReset)
    {
        // 连续稳定运行后清空退避计数，避免偶发崩溃永久消耗重启额度。
        restartAttempts.store (0, std::memory_order_relaxed);
        healthyBlocks.store (0, std::memory_order_relaxed);
    }

    recordLatency (elapsedUs);
    return true;
}

void SandboxClient::recordLatency (double microseconds)
{
    if (latenciesUs.size() >= latenciesUs.capacity())
        return;
    latenciesUs.push_back (microseconds);
}

ClientStats SandboxClient::stats() const
{
    ClientStats result = statistics;
    result.restarts = restartCount.load (std::memory_order_relaxed);
    return result;
}

LatencySummary SandboxClient::latencySummary() const
{
    LatencySummary summary;
    if (latenciesUs.empty())
        return summary;

    std::vector<double> sorted = latenciesUs;
    std::sort (sorted.begin(), sorted.end());

    double total = 0.0;
    for (const auto value : sorted)
        total += value;

    auto percentile = [&sorted] (double ratio) -> double
    {
        const double position = ratio * static_cast<double> (sorted.size() - 1);
        const auto index = static_cast<std::size_t> (position);
        return sorted[index];
    };

    summary.count = sorted.size();
    summary.averageUs = total / static_cast<double> (sorted.size());
    summary.p50Us = percentile (0.50);
    summary.p99Us = percentile (0.99);
    summary.maxUs = sorted.back();
    return summary;
}

void SandboxClient::clearLatencySamples()
{
    latenciesUs.clear();
}

void SandboxClient::stop()
{
    stopRequested.store (true);
    if (restartEvent != nullptr)
        SetEvent (restartEvent);
    if (restartThread.joinable())
        restartThread.join();

    const HANDLE child = childHandle.exchange (nullptr);
    if (child != nullptr)
    {
        TerminateProcess (child, 0);
        WaitForSingleObject (child, 200);
        CloseHandle (child);
    }
    for (const HANDLE retired : retiredHandles)
    {
        if (retired == nullptr)
            continue;
        TerminateProcess (retired, 0);
        WaitForSingleObject (retired, 100);
        CloseHandle (retired);
    }
    retiredHandles.clear();

    // 固定路径的缓存副本跨插件卸载和软件重启保留，避免联网授权把宿主识别为新程序。
    hostLaunchExecutable.clear();

    if (jobHandle != nullptr)
    {
        CloseHandle (jobHandle);
        jobHandle = nullptr;
    }
    if (requestEvent != nullptr)
    {
        CloseHandle (requestEvent);
        requestEvent = nullptr;
    }
    if (responseEvent != nullptr)
    {
        CloseHandle (responseEvent);
        responseEvent = nullptr;
    }
    if (restartEvent != nullptr)
    {
        CloseHandle (restartEvent);
        restartEvent = nullptr;
    }
    if (controlEvent != nullptr)
    {
        CloseHandle (controlEvent);
        controlEvent = nullptr;
    }
    if (controlResponseEvent != nullptr)
    {
        CloseHandle (controlResponseEvent);
        controlResponseEvent = nullptr;
    }
    if (header != nullptr)
    {
        VirtualUnlock (header, kSharedRegionSize);
        UnmapViewOfFile (header);
        header = nullptr;
    }
    if (mapHandle != nullptr)
    {
        CloseHandle (mapHandle);
        mapHandle = nullptr;
    }

    bypassFlag.store (true);
}

bool SandboxClient::sendControl (ControlCommand command, std::uint32_t parameterId, float value,
                                 const std::uint8_t* input, std::uint32_t inputSize,
                                 std::uint32_t& status, std::uint64_t& result,
                                 std::vector<std::uint8_t>& output, int timeoutMs)
{
    std::lock_guard<std::mutex> lock (controlMutex);
    output.clear();
    status = static_cast<std::uint32_t> (ControlStatus::failed);
    result = 0;

    if (header == nullptr || controlEvent == nullptr || controlResponseEvent == nullptr)
        return false;
    if (inputSize > static_cast<std::uint32_t> (kMaxStateBytes))
        return false;

    ControlBlock& control = header->control;
    if (input != nullptr && inputSize > 0)
        std::memcpy (control.payload, input, inputSize);
    control.command.store (static_cast<std::uint32_t> (command), std::memory_order_relaxed);
    control.paramId.store (parameterId, std::memory_order_relaxed);
    control.paramValue.store (value, std::memory_order_relaxed);
    control.payloadSize.store (inputSize, std::memory_order_relaxed);

    const std::uint32_t sequence = ++controlSequence;
    control.requestSeq.store (sequence, std::memory_order_release);
    SetEvent (controlEvent);

    bool answered = control.responseSeq.load (std::memory_order_acquire) == sequence;
    const double deadline = steadyMicroseconds() + static_cast<double> (timeoutMs) * 1000.0;
    while (! answered && steadyMicroseconds() < deadline)
    {
        WaitForSingleObject (controlResponseEvent, 5);
        answered = control.responseSeq.load (std::memory_order_acquire) == sequence;
    }
    if (! answered)
        return false;

    status = control.status.load (std::memory_order_relaxed);
    result = control.result.load (std::memory_order_relaxed);
    const std::uint32_t size = control.payloadSize.load (std::memory_order_relaxed);
    if (size > 0 && size <= static_cast<std::uint32_t> (kMaxStateBytes))
        output.assign (control.payload, control.payload + size);
    return status == static_cast<std::uint32_t> (ControlStatus::ok);
}

bool SandboxClient::ping (int timeoutMs)
{
    std::uint32_t status = 0;
    std::uint64_t result = 0;
    std::vector<std::uint8_t> output;
    return sendControl (ControlCommand::ping, 0, 0.0f, nullptr, 0,
                        status, result, output, timeoutMs);
}

bool SandboxClient::setParameter (std::uint32_t parameterId, float normalizedValue)
{
    std::uint32_t status = 0;
    std::uint64_t result = 0;
    std::vector<std::uint8_t> output;
    return sendControl (ControlCommand::setParameter, parameterId, normalizedValue, nullptr, 0,
                        status, result, output, 2000);
}

bool SandboxClient::parameterCount (std::uint32_t& count)
{
    std::uint32_t status = 0;
    std::uint64_t result = 0;
    std::vector<std::uint8_t> output;
    if (! sendControl (ControlCommand::getParameterCount, 0, 0.0f, nullptr, 0,
                       status, result, output, 2000))
        return false;
    count = static_cast<std::uint32_t> (result);
    return true;
}

bool SandboxClient::openEditor (std::uint64_t& windowHandle, int timeoutMs)
{
    std::uint32_t status = 0;
    std::uint64_t result = 0;
    std::vector<std::uint8_t> output;
    if (! sendControl (ControlCommand::openEditor, 0, 0.0f, nullptr, 0,
                       status, result, output, timeoutMs))
        return false;
    windowHandle = result;
    return result != 0;
}

bool SandboxClient::openEditor (std::uint64_t& windowHandle, int& width, int& height, int timeoutMs)
{
    std::uint32_t status = 0;
    std::uint64_t result = 0;
    std::vector<std::uint8_t> output;

    if (! sendControl (ControlCommand::openEditor, 0, 0.0f, nullptr, 0,
                       status, result, output, timeoutMs))
        return false;

    windowHandle = result;
    width = header != nullptr
                ? static_cast<int> (header->control.viewWidth.load (std::memory_order_relaxed))
                : 0;
    height = header != nullptr
                 ? static_cast<int> (header->control.viewHeight.load (std::memory_order_relaxed))
                 : 0;
    return result != 0;
}

bool SandboxClient::beginOpenEditor()
{
    std::lock_guard<std::mutex> lock (controlMutex);

    if (header == nullptr || controlEvent == nullptr)
        return false;

    ControlBlock& control = header->control;
    control.payloadSize.store (0, std::memory_order_relaxed);
    control.viewWidth.store (0, std::memory_order_relaxed);
    control.viewHeight.store (0, std::memory_order_relaxed);
    control.paramId.store (0, std::memory_order_relaxed);
    control.paramValue.store (0.0f, std::memory_order_relaxed);
    control.result.store (0, std::memory_order_relaxed);
    control.status.store (static_cast<std::uint32_t> (ControlStatus::failed),
                          std::memory_order_relaxed);
    control.command.store (static_cast<std::uint32_t> (ControlCommand::openEditor),
                           std::memory_order_relaxed);

    openEditorSequence = ++controlSequence;
    control.requestSeq.store (openEditorSequence, std::memory_order_release);
    SetEvent (controlEvent);
    return true;
}

bool SandboxClient::pollOpenEditorResult (std::uint64_t& windowHandle, int& width,
                                          int& height, bool& finished)
{
    std::lock_guard<std::mutex> lock (controlMutex);

    windowHandle = 0;
    width = 0;
    height = 0;
    finished = true;

    if (header == nullptr || openEditorSequence == 0)
        return false;

    ControlBlock& control = header->control;
    if (control.responseSeq.load (std::memory_order_acquire) != openEditorSequence)
    {
        finished = false;
        return false;
    }

    openEditorSequence = 0;
    windowHandle = control.result.load (std::memory_order_relaxed);
    width = static_cast<int> (control.viewWidth.load (std::memory_order_relaxed));
    height = static_cast<int> (control.viewHeight.load (std::memory_order_relaxed));
    return control.status.load (std::memory_order_relaxed)
           == static_cast<std::uint32_t> (ControlStatus::ok);
}

bool SandboxClient::closeEditor (int timeoutMs)
{
    std::uint32_t status = 0;
    std::uint64_t result = 0;
    std::vector<std::uint8_t> output;
    return sendControl (ControlCommand::closeEditor, 0, 0.0f, nullptr, 0,
                        status, result, output, timeoutMs);
}

bool SandboxClient::saveState (std::vector<std::uint8_t>& state)
{
    std::uint32_t status = 0;
    std::uint64_t result = 0;
    return sendControl (ControlCommand::saveState, 0, 0.0f, nullptr, 0,
                        status, result, state, 5000);
}

bool SandboxClient::loadState (const std::vector<std::uint8_t>& state)
{
    std::uint32_t status = 0;
    std::uint64_t result = 0;
    std::vector<std::uint8_t> output;
    return sendControl (ControlCommand::loadState, 0, 0.0f, state.data(),
                        static_cast<std::uint32_t> (state.size()), status, result, output, 5000);
}

std::uint32_t SandboxClient::hostProcessId() const
{
    return header != nullptr ? header->hostPid.load (std::memory_order_acquire) : 0;
}

std::uint32_t SandboxClient::hostGeneration() const
{
    return header != nullptr ? header->generation.load (std::memory_order_acquire) : 0;
}

std::int64_t SandboxClient::lastHostProcessUs() const
{
    return header != nullptr ? header->lastProcessUs.load (std::memory_order_relaxed) : 0;
}

int SandboxClient::pluginLatencySamples() const
{
    return header != nullptr
        ? static_cast<int> (header->pluginLatencySamples.load (std::memory_order_relaxed))
        : 0;
}

bool SandboxClient::pluginHasSidechainBus() const
{
    return header != nullptr
           && header->pluginHasSidechain.load (std::memory_order_relaxed) != 0;
}

bool SandboxClient::terminateHost() const
{
    const HANDLE child = childHandle.load (std::memory_order_acquire);
    if (child == nullptr)
        return false;
    return TerminateProcess (child, 1) != FALSE;
}

} // namespace sandbox
} // namespace minimixer
