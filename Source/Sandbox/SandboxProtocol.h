#pragma once

// ==============================================================================
// MiniMixer 沙箱原型 —— 跨进程共享内存音频通道协议
//
// 仅供原型验证使用（独立进程托管插件 + 共享内存 + 自旋同步），
// 不参与主程序构建，也不链接进 MiniMixer。
//
// 布局在两个可执行文件（客户端 / 宿主）之间必须完全一致，因此：
//   * 只使用定长类型；
//   * 不使用指针、std::string、std::vector；
//   * 所有跨进程可见字段均为 std::atomic 且必须无锁。
//
// 同步协议：
//   1) 客户端把音频块写入槽 → requestSeq 自增（release）；
//   2) 宿主自旋等待 requestSeq 变化 → 处理 → responseSeq 写入（release）；
//   3) 双方先自旋（_mm_pause），自旋预算耗尽后才退化为阻塞等待；
//   4) 客户端超时后本块静音并计丢块，迟到结果因 seq 不匹配被自然丢弃。
// ==============================================================================

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace minimixer
{
namespace sandbox
{

constexpr std::uint32_t kMagic = 0x424D534Du; // 'MSMB'
constexpr std::uint32_t kProtocolVersion = 4; // v4：新增插件延迟上报

constexpr int kChannelCount = 2;
constexpr int kMaxBlockSize = 2048;
constexpr int kSlotCount = 2;               // 双槽乒乓
constexpr int kMaxParamPoints = 64;
constexpr int kMaxErrorBytes = 1024;

// SharedHeader::stateFlags 位定义
constexpr std::uint32_t kStateHostReady = 1u << 0;  // 宿主已加载插件并可处理
constexpr std::uint32_t kStateHostFailed = 1u << 1; // 宿主初始化失败
constexpr std::uint32_t kStateBypassed = 1u << 2;   // 客户端处于旁通状态

struct ParamPoint
{
    std::uint32_t id = 0;
    float value = 0.0f;
};

// ---- 控制通道 ---------------------------------------------------------------
// 复用同一块共享内存做请求 / 应答：客户端写请求 → control.requestSeq 自增 →
// 宿主在两个音频块之间就地处理（插件始终只被宿主主线程访问）→ 写回响应。
enum class ControlCommand : std::uint32_t
{
    ping = 1,
    setParameter = 2,
    getParameterCount = 3,
    saveState = 4,
    loadState = 5,
    openEditor = 6,
    closeEditor = 7,
    embedEditor = 8,   // result = 父窗口句柄，viewWidth/viewHeight = 父客户区尺寸
    detachEditor = 9,  // 还原为宿主内的独立顶层窗口
};

enum class ControlStatus : std::uint32_t
{
    ok = 0,
    unsupported = 1,
    invalidArgument = 2,
    tooLarge = 3,
    failed = 4,
};

constexpr int kMaxStateBytes = 1024 * 1024;

struct alignas (64) ControlBlock
{
    std::atomic<std::uint32_t> requestSeq { 0 };
    std::atomic<std::uint32_t> responseSeq { 0 };
    std::atomic<std::uint32_t> command { 0 };
    std::atomic<std::uint32_t> status { 0 };
    std::atomic<std::uint32_t> paramId { 0 };
    std::atomic<float> paramValue { 0.0f };
    std::atomic<std::uint32_t> payloadSize { 0 }; // 请求写入字节数 / 响应返回字节数
    std::atomic<std::uint64_t> result { 0 };      // 整数结果（参数数量、编辑器窗口句柄等）
    std::atomic<std::uint32_t> viewWidth { 0 };   // embedEditor：目标父窗口客户区宽度
    std::atomic<std::uint32_t> viewHeight { 0 };  // embedEditor：目标父窗口客户区高度

    // 双向复用：请求携带状态字节，响应写回状态字节。
    std::uint8_t payload[kMaxStateBytes];
};

// 一个槽在「客户端写满」到「宿主读走」之间由 seq 标记归属。
struct alignas (64) AudioSlot
{
    std::atomic<std::uint32_t> seq { 0 };
    std::atomic<std::uint32_t> numSamples { 0 };
    std::atomic<std::uint32_t> flags { 0 };
    std::atomic<std::uint32_t> paramCount { 0 };
    ParamPoint params[kMaxParamPoints];

    // 输入与输出分开存放：插件 process 需要独立的输入 / 输出缓冲。
    // 处理完由客户端一次 memcpy 拷回，实时线程内零分配。
    float input[kChannelCount][kMaxBlockSize];
    float output[kChannelCount][kMaxBlockSize];
};

struct alignas (64) SharedHeader
{
    std::atomic<std::uint32_t> magic { 0 };
    std::atomic<std::uint32_t> version { 0 };
    std::atomic<std::uint32_t> maxBlockSize { 0 };
    std::atomic<std::uint32_t> stateFlags { 0 };
    std::atomic<std::uint32_t> generation { 0 };    // 宿主重启代数
    std::atomic<std::uint32_t> clientPid { 0 };
    std::atomic<std::uint32_t> hostPid { 0 };
    std::atomic<double> sampleRate { 0.0 };
    std::atomic<std::uint32_t> requestSeq { 0 };    // 客户端最近发出的块序号
    std::atomic<std::uint32_t> responseSeq { 0 };   // 宿主最近完成的块序号
    std::atomic<std::uint64_t> processCount { 0 };  // 宿主累计处理块数
    std::atomic<std::int64_t> lastProcessUs { 0 };  // 宿主侧插件处理耗时（µs）
    std::atomic<std::int32_t> pluginLatencySamples { 0 }; // 插件上报的处理延迟（采样）
    std::atomic<std::uint32_t> errorLength { 0 };   // 宿主失败原因（UTF-8）字节数
    char errorText[kMaxErrorBytes] {};              // 宿主失败原因，客户端据此显示具体错误

    ControlBlock control;                           // 参数 / 状态控制通道
    AudioSlot slots[kSlotCount];
};

static_assert (std::atomic<std::uint32_t>::is_always_lock_free, "需要无锁 32 位原子");
static_assert (std::atomic<std::uint64_t>::is_always_lock_free, "需要无锁 64 位原子");
static_assert (std::atomic<double>::is_always_lock_free, "需要无锁 double 原子");
static_assert (std::atomic<std::int64_t>::is_always_lock_free, "需要无锁 64 位原子");

constexpr std::size_t kSharedRegionSize = sizeof (SharedHeader);

} // namespace sandbox
} // namespace minimixer
