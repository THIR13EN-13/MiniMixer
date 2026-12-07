/*
  ==============================================================================

    MixerTrack.h
    多轨混音台中“单条轨道”的状态聚合。

    把原先散落在 MainComponent 里的单例成员（图节点、通道条 UI、电平原子、
    插件槽位状态/加载状态等）下沉为每轨一份，使 MainComponent 可以持有
    任意数量的轨道，每条轨道各自输出到设备 / ASIOVADPRO / 另一条轨道。

  ==============================================================================
*/

#pragma once

#include <JuceHeader.h>
#include <array>
#include <memory>
#include <vector>
#include "../Components/ChannelStripComponent.h"
#include "../Plugin/PluginSlotState.h"

namespace minimixer
{

//==============================================================================
// 在 MainComponent.cpp 中完整定义；这里仅前置声明，使 MixerTrack 可以持有
// 指向它的 shared_ptr（头文件不依赖实现细节）。
struct PluginLoadSlot;

//==============================================================================
/** 最大轨道数。多轨横向布局的硬上限。 */
static constexpr int maxNumTracks = 16;

//==============================================================================
/** 单条发送：把本轨推子后的信号以指定电平送入目标轨道。 */
struct TrackSend
{
    int targetTrackIndex = -1;
    float gainDb = -6.0f;
    /** 目标轨道上的插件槽索引；-1 表示送入目标轨主输入。 */
    int targetSlotIndex = -1;
    /** 0 = 轨道目标；1 = 物理设备输出；5 = ASIOVADPRO。 */
    int outputDeviceTarget = 0;
    /** 物理设备输出的起始通道；仅 outputDeviceTarget == 1 时使用。 */
    int outputChannelOffset = 0;
    /** 发送声像，-1 = 全左，0 = 居中，1 = 全右。 */
    float pan = 0.0f;
    /** 关闭时保留 gainDb，但发送增益为零。 */
    bool enabled = true;
    /** outputDeviceTarget == 5 时使用的 ASIOVADPRO 端点 ID。 */
    juce::String asioVadProOutputDeviceId;
};

//==============================================================================
/** 轨道在主窗口中的固定位置；centre 表示不固定。 */
enum class TrackPinPosition
{
    centre = 0,
    left = 1,
    right = 2
};

//==============================================================================
/** 单条混音轨道的全部运行时状态。

    由 MainComponent 以 std::unique_ptr<MixerTrack> 持有，禁止拷贝/移动
    （内部含 juce::Atomic 与 unique_ptr 成员）。
*/
struct MixerTrack
{
    int index = 0;
    juce::String name;
    juce::Colour colour { juce::uint32 (0) };

    /** 是否为 BUS 轨（无硬件输入，仅接收其它轨道的发送）。 */
    bool isBus = false;

    /** 是否在主界面隐藏（隐藏后音频处理与发送照常工作）。 */
    bool hidden = false;

    /** 固定到主窗口左侧或右侧；默认位于中间区域。 */
    TrackPinPosition pinPosition = TrackPinPosition::centre;

    /** 每轨发送区高度比例，用于普通拖动时按增量保留单轨调整结果。 */
    float sendRackHeightRatio = 0.25f;

    /** 是否有硬件输入（BUS 轨没有）。 */
    bool hasDeviceInput() const noexcept { return ! isBus; }

    /** 是否为普通音频轨。 */
    bool isAudioTrack() const noexcept { return ! isBus; }

    /** 该轨在输入设备上取用的起始通道索引。 */
    int inputChannelOffset = 0;

    /** 该轨是否按单声道处理（只取 1 路并上混为立体声）。 */
    bool monoInput = false;

    /** 该轨是否使用蓝牙音频作为输入源（而非硬件声卡）。
        为 true 时忽略 inputChannelOffset / monoInput，改用 bluetoothLoopbackNode。 */
    bool useBluetoothInput = false;

    /** 选中的 ASIOVADPRO Speakers WASAPI 端点 ID；空字符串表示不使用。 */
    juce::String asioVadProInputDeviceId;

    /** 选中的蓝牙设备 ID（WinRT DeviceInformation.Id）。 */
    juce::String bluetoothDeviceId;

    // --- 切到蓝牙前的原始输入设置，点"重新选择蓝牙设备..."时恢复 ---
    int  savedInputChannelOffset = 0;
    bool savedMonoInput          = false;

    /** 该轨输出的目标设备起始通道索引。 */
    int outputChannelOffset = 0;

    /** 该轨输出是否为单声道（立体声信号先下混到 1 路）。 */
    bool monoOutput = false;

    /** 直接设备输出：1 = 主设备，4 = 无输出，5 = ASIOVADPRO。 */
    int outputDeviceTarget = 1;

    /** outputDeviceTarget == 5 时使用的 ASIOVADPRO Speakers WASAPI 端点 ID。 */
    juce::String asioVadProOutputDeviceId;

    /** 该轨是否静音（推子后、输出前，同时影响侧链与路由）。 */
    bool muted = false;

    /** 该轨主输出的目标轨道索引；-1 表示直接输出到所选设备目标。 */
    int outputTrackIndex = -1;

    /** 每个插件槽的侧链来源轨道索引（-1 表示不使用侧链）。 */
    std::array<int, maxNumPluginSlots> slotSidechainTracks {};

    /** 发送列表（数量不固定，与 sendNodes 一一对应）。 */
    std::vector<TrackSend> sends;

    //==============================================================================
    // 音频图节点（每轨独立一份）
    juce::AudioProcessorGraph::Node::Ptr inputMeterNode;
    juce::AudioProcessorGraph::Node::Ptr inputTrimNode;
    juce::AudioProcessorGraph::Node::Ptr monoToStereoNode;
    juce::AudioProcessorGraph::Node::Ptr channelStripNode;
    juce::AudioProcessorGraph::Node::Ptr outputMeterNode;
    juce::AudioProcessorGraph::Node::Ptr outputMonoNode;

    /** 同源及发送链路的延迟补偿节点。 */
    juce::AudioProcessorGraph::Node::Ptr inputCompensationNode;
    juce::AudioProcessorGraph::Node::Ptr routeCompensationNode;
    juce::AudioProcessorGraph::Node::Ptr outputCompensationNode;

    /** 录音采集节点（硬件输入之后、输入电平表之前，仅带硬件输入的轨道）。 */
    juce::AudioProcessorGraph::Node::Ptr recordTapNode;

    /** 录音回放节点（输出接到输入电平表输入端，与硬件输入求和）。 */
    juce::AudioProcessorGraph::Node::Ptr playbackNode;

    /** 每条发送对应的增益节点（与 sends 顺序一致）。 */
    std::vector<juce::AudioProcessorGraph::Node::Ptr> sendNodes;

    std::array<juce::AudioProcessorGraph::Node::Ptr, maxNumPluginSlots> pluginSlotNodes {};

    //==============================================================================
    // UI：每条轨一个通道条
    std::unique_ptr<ChannelStripComponent> strip;

    //==============================================================================
    // 电平数据（音频线程写、GUI 线程读，使用原子浮点）
    std::array<juce::Atomic<float>, 2> inPeakDb  { { -60.0f, -60.0f } };
    std::array<juce::Atomic<float>, 2> inRmsDb   { { -60.0f, -60.0f } };
    juce::Atomic<float> inLufsM { -60.0f };
    juce::Atomic<float> inLufsS { -60.0f };

    std::array<juce::Atomic<float>, 2> outPeakDb { { -60.0f, -60.0f } };
    std::array<juce::Atomic<float>, 2> outRmsDb  { { -60.0f, -60.0f } };
    juce::Atomic<float> outLufsM { -60.0f };
    juce::Atomic<float> outLufsS { -60.0f };

    //==============================================================================
    // 插件槽位状态（每轨独立）
    std::array<PluginSlotState, maxNumPluginSlots> slotStates {};
    std::array<PluginSlotBusyState, maxNumPluginSlots> slotBusyState {};
    std::array<juce::String, maxNumPluginSlots> slotBusyPluginName {};
    std::array<bool, maxNumPluginSlots> slotRemovalStatusPending {};
    std::array<std::shared_ptr<PluginLoadSlot>, maxNumPluginSlots> pluginLoadSlots {};

    //==============================================================================
    MixerTrack()
    {
        slotSidechainTracks.fill (-1);
    }

    ~MixerTrack() = default;

    MixerTrack (const MixerTrack&) = delete;
    MixerTrack& operator= (const MixerTrack&) = delete;
    MixerTrack (MixerTrack&&) = delete;
    MixerTrack& operator= (MixerTrack&&) = delete;
};

} // namespace minimixer
