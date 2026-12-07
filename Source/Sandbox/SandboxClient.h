#pragma once

// ==============================================================================
// SandboxClient —— 客户端侧（原型）
//
// 模拟主程序音频线程：把音频块投递给独立进程里的插件，等待结果或超时旁通。
// 宿主退出时由后台线程按指数退避重启（上限 3 次），重启期间音频线程只做
// 静音旁通，不会阻塞；连续稳定运行 200 块后清零退避计数。
// ==============================================================================

#include "SandboxProtocol.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace minimixer
{
namespace sandbox
{

struct ClientOptions
{
    std::wstring hostExecutable;      // MiniMixerSandboxHost.exe 全路径
    std::wstring pluginPath;          // VST3 文件路径
    std::wstring pluginClassName;     // 外壳插件中要加载的类名（可为空）
    double sampleRate = 48000.0;
    int maxBlockSize = 512;
    int timeoutMs = 8;                // 单块往返预算，超时即旁通
    int hostDelayMs = 0;              // 故障注入：转发给宿主的 --delay-ms
    int maxRestartAttempts = 3;
};

struct ClientStats
{
    std::uint64_t blocks = 0;      // 成功往返的块数
    std::uint64_t drops = 0;       // 静音旁通的块数
    std::uint64_t timeouts = 0;    // 其中因超时旁通的数量
    std::uint64_t crashes = 0;     // 观察到的宿主退出次数
    std::uint64_t restarts = 0;    // 成功重启次数
};

struct LatencySummary
{
    double averageUs = 0.0;
    double p50Us = 0.0;
    double p99Us = 0.0;
    double maxUs = 0.0;
    std::size_t count = 0;
};

class SandboxClient
{
public:
    SandboxClient();
    ~SandboxClient();

    SandboxClient (const SandboxClient&) = delete;
    SandboxClient& operator= (const SandboxClient&) = delete;

    bool start (const ClientOptions& options, std::wstring& error);
    void stop();

    // 立体声就地处理：input / output 均为 2 通道。返回 false 表示本块已静音旁通。
    bool process (const float* const* input, float* const* output, int numSamples);

    ClientStats stats() const;
    LatencySummary latencySummary() const;
    void clearLatencySamples();

    std::uint32_t hostProcessId() const;
    std::uint32_t hostGeneration() const;
    std::int64_t lastHostProcessUs() const;
    bool isBypassed() const { return bypassFlag.load (std::memory_order_relaxed); }
    bool hasFailedPermanently() const { return failedPermanently.load (std::memory_order_relaxed); }

    // ---- 控制通道（非实时线程调用）----------------------------------------
    bool ping (int timeoutMs = 1000);
    bool setParameter (std::uint32_t parameterId, float normalizedValue);
    bool parameterCount (std::uint32_t& count);
    bool saveState (std::vector<std::uint8_t>& state);
    bool loadState (const std::vector<std::uint8_t>& state);
    bool openEditor (std::uint64_t& windowHandle, int timeoutMs = 3000);
    // 同时带回插件自报的编辑器尺寸，供宿主窗口决定初始大小。
    bool openEditor (std::uint64_t& windowHandle, int& width, int& height,
                     int timeoutMs = 3000);
    /** 非阻塞打开编辑器：发送请求后由调用方轮询结果，避免冻结消息线程。 */
    bool beginOpenEditor();
    bool pollOpenEditorResult (std::uint64_t& windowHandle, int& width, int& height, bool& finished);
    bool closeEditor (int timeoutMs = 3000);

    // 把宿主进程里的编辑器窗口 SetParent 到 parentWindow 下（跨进程子窗口），
    // 并填满父窗口客户区；重复调用可用于跟随父窗口尺寸变化。
    bool embedEditor (std::uint64_t parentWindow, int width, int height, int timeoutMs = 3000);
    // 还原为宿主内的独立顶层窗口（尺寸回到插件报告的大小）。
    bool detachEditor (int timeoutMs = 3000);

    /** 插件上报的处理延迟（采样）；宿主未就绪时返回 0。 */
    int pluginLatencySamples() const;

    // 测试注入：强杀宿主，模拟插件崩溃。
    bool terminateHost() const;

private:
    bool createSharedMemory (std::wstring& error);
    bool createSyncObjects (std::wstring& error);
    bool launchHost (HANDLE& processHandle, std::wstring& error);
    bool waitForHostReady (HANDLE processHandle, int timeoutMs, std::wstring& error);
    void restartLoop();
    void requestRestart();
    bool sendControl (ControlCommand command, std::uint32_t parameterId, float value,
                      const std::uint8_t* input, std::uint32_t inputSize,
                      std::uint32_t& status, std::uint64_t& result,
                      std::vector<std::uint8_t>& output, int timeoutMs,
                      std::uint32_t viewWidth = 0, std::uint32_t viewHeight = 0,
                      std::uint64_t requestResult = 0);
    void mute (float* const* output, int numSamples) const;
    void recordLatency (double microseconds);

    ClientOptions options;
    std::wstring mappingName;

    HANDLE mapHandle = nullptr;
    HANDLE requestEvent = nullptr;
    HANDLE responseEvent = nullptr;
    HANDLE jobHandle = nullptr;
    HANDLE restartEvent = nullptr;   // 自动重置：音频线程 → 重启线程
    HANDLE controlEvent = nullptr;
    HANDLE controlResponseEvent = nullptr;
    std::vector<HANDLE> retiredHandles; // 只在重启线程 / stop 中访问

    std::atomic<HANDLE> childHandle { nullptr };
    std::thread restartThread;

    SharedHeader* header = nullptr;

    std::uint32_t sequenceCounter = 0;
    std::uint32_t controlSequence = 0;
    std::uint32_t openEditorSequence = 0; // 非阻塞编辑器请求的序号
    std::mutex controlMutex; // 控制请求串行化（可能被多个非实时线程调用）
    std::atomic<bool> bypassFlag { true };
    std::atomic<bool> restartRequested { false };
    std::atomic<bool> stopRequested { false };
    std::atomic<bool> failedPermanently { false };
    std::atomic<int> restartAttempts { 0 };
    std::atomic<int> healthyBlocks { 0 };
    std::atomic<std::uint64_t> restartCount { 0 };

    ClientStats statistics; // 仅音频线程写，stop 之后读取
    std::vector<double> latenciesUs;
};

// 与 QPC 无关的单调微秒时钟，供测试程序计时使用。
double steadyMicroseconds();

} // namespace sandbox
} // namespace minimixer
