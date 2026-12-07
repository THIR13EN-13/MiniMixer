#pragma once

#include <JuceHeader.h>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>
#include "LookAndFeel/MixerLookAndFeel.h"
#include "Components/ChannelStripComponent.h"
#include "Components/SettingsComponent.h"
#include "Components/PresetBarComponent.h"
#include "Components/RecordingPanelComponent.h"
#include "Components/TrackAdministration.h"
#include "Components/LevelMeterProcessor.h"
#include "Mixer/MixerTrack.h"
#include "Plugin/PluginSlotState.h"
#include "Plugin/PluginEditorWindow.h"
#include "Plugin/PluginArchitecture.h"
#include "Plugin/PluginNode.h"
#include "Settings/KeyboardShortcut.h"
#include "Settings/MidiShortcutInputManager.h"
#include "Settings/HidShortcutInputManager.h"
#include "Bluetooth/BluetoothAudioManager.h"
#include "Bluetooth/BluetoothLoopbackProcessor.h"
#include "AsioVadPro/AsioVadPro.h"

namespace minimixer
{

class PluginSelectorComponent;
class PluginMonitorWindow;
class RecordTapProcessor;
class PlaybackProcessor;

//==============================================================================
/** 将单声道输入上混为立体声的简单处理器。

    用于解决硬件麦克风输入通常为单声道、输出目标为立体声的问题。
*/
class MonoToStereoProcessor  : public juce::AudioProcessor
{
public:
    MonoToStereoProcessor();

    const juce::String getName() const override { return "Mono To Stereo"; }
    void prepareToPlay (double /*sampleRate*/, int /*maximumExpectedSamplesPerBlock*/) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midiMessages*/) override;
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MonoToStereoProcessor)
};

//==============================================================================
/** 将立体声输入下混为单声道的简单处理器（L+R 求和）。

    用于输出设备为单声道时避免静默丢弃 R 声道（与 MonoToStereoProcessor 对称）。
*/
class StereoToMonoProcessor  : public juce::AudioProcessor
{
public:
    StereoToMonoProcessor();

    const juce::String getName() const override { return "Stereo To Mono"; }
    void prepareToPlay (double /*sampleRate*/, int /*maximumExpectedSamplesPerBlock*/) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midiMessages*/) override;
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StereoToMonoProcessor)
};

//==============================================================================
/** 输入增益微调处理器。 */
class InputTrimProcessor  : public juce::AudioProcessor
{
public:
    InputTrimProcessor();

    const juce::String getName() const override { return "Input Trim"; }
    void prepareToPlay (double /*sampleRate*/, int /*maximumExpectedSamplesPerBlock*/) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midiMessages*/) override;
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

    void setTrimDb (float trimDb);
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

private:
    juce::Atomic<float> trimGain { 1.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (InputTrimProcessor)
};

//==============================================================================
/** 可动态调整的整数采样延迟线，用于同源轨道及发送链路补偿。
    扩容在消息线程完成，旧缓冲区保留到节点销毁，音频线程不分配内存。 */
class LatencyCompensationProcessor  : public juce::AudioProcessor
{
public:
    LatencyCompensationProcessor();

    const juce::String getName() const override { return "Latency Compensation"; }
    void prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

    void setDelaySamples (int newDelaySamples);
    int getDelaySamples() const noexcept;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

private:
    struct DelayState;

    std::atomic<DelayState*> currentState { nullptr };
    std::vector<std::unique_ptr<DelayState>> states;
    std::atomic<int> delaySamples { 0 };
    int initialBufferSize = 1024;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LatencyCompensationProcessor)
};

//==============================================================================
/** 发送增益节点：把推子后的信号按发送电平送入目标轨道。 */
class SendGainProcessor  : public LatencyCompensationProcessor
{
public:
    SendGainProcessor();

    const juce::String getName() const override { return "Send Gain"; }
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

    void setGainDb (float gainDb);
    /** 发送声像，-1 = 全左，0 = 居中，1 = 全右。 */
    void setPan (float newPan);
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

private:
    juce::Atomic<float> gain { 1.0f };
    juce::Atomic<float> pan { 0.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SendGainProcessor)
};

//==============================================================================
/** 通道条后级处理器：输出推子与静音。 */
class ChannelStripProcessor  : public juce::AudioProcessor
{
public:
    ChannelStripProcessor();

    const juce::String getName() const override { return "Channel Strip"; }
    void prepareToPlay (double /*sampleRate*/, int /*maximumExpectedSamplesPerBlock*/) override {}
    void releaseResources() override {}
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midiMessages*/) override;
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

    void setOutputDb (float outputDb);
    void setMuted (bool shouldMute);
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

private:
    juce::Atomic<float> outputGain { 1.0f };
    std::atomic<bool> muted { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ChannelStripProcessor)
};

//==============================================================================
/** 插件异步加载的共享槽位状态（完整定义见 MainComponent.cpp）。
    后台线程把结果写入槽位，消息线程的定时器统一取回应用；用 shared_ptr 保证
    即使进程退出时仍有后台任务在途，也不会悬空访问。
*/
struct PluginLoadSlot;

//==============================================================================
/** 插件加载完成时 bypass 的应用策略。 */
enum class SlotBypassPolicy
{
    existingBehavior,   /**< 保持现有逻辑：仅 holdToggle 模式考虑 defaultBypassed。 */
    shortcutDefault,    /**< 强制应用快捷键的 defaultBypassed（preset 加载使用）。 */
    fromState           /**< 直接使用状态里记录的 bypassed（预设带有该属性时）。 */
};

//==============================================================================
/** Minixer 主界面组件（多轨版本）。

    负责：
    - 音频引擎初始化（AudioDeviceManager + AudioProcessorGraph + AudioProcessorPlayer）
    - 多轨管理（增删轨道、每轨独立输入通道/插件链/通道条，各自输出到设备或其它轨道）
    - UI 布局（预设栏、轨道工具栏、横向滚动的多通道条、设备选择器）
    - 实时电平表数据桥接（每轨）
    - 插件槽事件处理、快捷键（作用于当前激活轨）、预设（v4，兼容 v3）
*/
class MainComponent  : public juce::DragAndDropContainer,
                       public juce::Component,
                       public juce::Timer,
                       public juce::KeyListener,
                       public juce::MouseListener,
                       public juce::ChangeListener,
                       public juce::AudioIODeviceCallback,
                       public ChannelStripComponent::Listener,
                       public PresetBarComponent::Listener,
                       public SettingsComponent::Listener,
                       public SendRackComponent::Listener,
                       public PluginEditorWindow::Listener,
                       public PluginNode::Listener,
                       public MidiShortcutInputManager::Listener,
                       public HidShortcutInputManager::Listener,
                       public BluetoothAudioManager::Listener,
                       public TrackAdministration
{
public:
    //==============================================================================
    MainComponent();
    ~MainComponent() override;

    //==============================================================================
    void paint (juce::Graphics& g) override;
    void resized() override;

    //==============================================================================
    // BluetoothAudioManager::Listener
    void bluetoothDevicesChanged() override;
    void bluetoothConnectionStateChanged (const juce::String& deviceId, BluetoothConnectionState newState) override;
    void bluetoothErrorOccurred (const juce::String& message) override;

    //==============================================================================
    // juce::Timer
    void timerCallback() override;

    //==============================================================================
    // juce::KeyListener
    bool keyPressed (const juce::KeyPress& key, juce::Component* originatingComponent) override;
    bool keyStateChanged (bool isKeyDown, juce::Component* originatingComponent) override;

    //==============================================================================
    // juce::MouseListener（点击通道条切换激活轨）
    void mouseDown (const juce::MouseEvent& event) override;
    void mouseDrag (const juce::MouseEvent& event) override;
    void mouseUp (const juce::MouseEvent& event) override;

    //==============================================================================
    // juce::ChangeListener
    void changeListenerCallback (juce::ChangeBroadcaster* source) override;

    //==============================================================================
    // juce::AudioIODeviceCallback
    void audioDeviceIOCallbackWithContext (const float* const* inputChannelData,
                                           int numInputChannels,
                                           float* const* outputChannelData,
                                           int numOutputChannels,
                                           int numSamples,
                                           const juce::AudioIODeviceCallbackContext& context) override;
    void audioDeviceAboutToStart (juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;

    //==============================================================================
    // ChannelStripComponent::Listener
    void channelStripParameterChanged (int trackIndex,
                                       const juce::String& parameterName,
                                       const juce::String& valueText) override;
    void trackRoutingChanged (int trackIndex, int inputId, int outputId) override;
    void trackNameChanged (int trackIndex, const juce::String& newName) override;
    void trackColourChanged (int trackIndex, juce::Colour colour) override;
    void trackMuteChanged (int trackIndex, bool muted) override;
    void pluginRackHeightRatioChanged (int trackIndex, float ratio) override;
    void sendRackHeightRatioChanged (int trackIndex, float ratio, bool onlyThisTrack) override;
    void pluginSlotSidechainRequested (int trackIndex, int slotIndex) override;
    void pluginSlotClicked (int trackIndex, int slotIndex) override;
    void pluginSlotReplaceRequested (int trackIndex, int slotIndex) override;
    void pluginSlotBypassToggled (int trackIndex, int slotIndex, bool shouldBypass) override;
    void pluginSlotDeleteRequested (int trackIndex, int slotIndex) override;
    void pluginSlotCopyRequested (int trackIndex, int slotIndex) override;
    void pluginSlotPasteRequested (int trackIndex, int slotIndex) override;
    void pluginSlotMoveRequested (int fromTrackIndex, int fromSlotIndex,
                                  int toTrackIndex, int toSlotIndex) override;
    void pluginSlotDuplicateRequested (int fromTrackIndex, int fromSlotIndex,
                                       int toTrackIndex, int toSlotIndex) override;
    void pluginSlotLoadCancelRequested (int trackIndex, int slotIndex) override;
    void pluginSlotRenameRequested (int trackIndex, int slotIndex,
                                    const juce::String& newName) override;

    //==============================================================================
    // PresetBarComponent::Listener
    void savePresetRequested (const juce::File& presetFile) override;
    void loadPresetRequested (const juce::File& presetFile) override;
    void deletePresetRequested (const juce::File& presetFile) override;
    void settingsRequested() override;

    //==============================================================================
    // SendRackComponent::Listener
    void sendAddRequested (int trackIndex, const SendRackComponent::Target& target) override;
    void sendTargetChanged (int trackIndex, int sendIndex, const SendRackComponent::Target& target) override;
    void sendLevelChanged (int trackIndex, int sendIndex, float gainDb) override;
    void sendPanChanged (int trackIndex, int sendIndex, float pan) override;
    void sendEnableChanged (int trackIndex, int sendIndex, bool enabled) override;
    void sendOrderChanged (int trackIndex, int fromIndex, int toIndex) override;
    void sendDeleteRequested (int trackIndex, int sendIndex) override;

    //==============================================================================
    // SettingsComponent::Listener
    void audioSettingsChanged() override;
    void preferencesChanged() override;
    void shortcutsChanged() override;

    //==============================================================================
    // PluginEditorWindow::Listener
    void pluginEditorWindowClosed (PluginEditorWindow* window) override;

    //==============================================================================
    // PluginNode::Listener
    void pluginNodeCrashed (PluginNode* node) override;

    //==============================================================================
    // MidiShortcutInputManager::Listener
    void midiShortcutMessageReceived (const juce::MidiMessage& message) override;

    // HidShortcutInputManager::Listener
    void hidShortcutEventReceived (const HidShortcutEvent& event) override;

    //==============================================================================
    // TrackAdministration（轨道管理页）
    juce::Array<TrackAdminInfo> getTrackAdminInfos() const override;
    void setTrackAdminName (int index, const juce::String& newName) override;
    void setTrackAdminHidden (int index, bool hidden) override;
    void setTrackAdminKind (int index, TrackKind kind) override;
    void setTrackAdminRouting (int index, int inputId, int outputId) override;
    void removeTrackAdmin (int index) override;
    void addTrackAdmin (TrackKind kind) override;

    // shutdown 时由外部调用的保存方法（需要在析构链之前落盘）
    void saveAudioDeviceStateToSettings();

    // 预设保存/加载时调用的轨道布局工具方法
    void saveTrackLayoutToFile (const juce::File& file);
    void loadTrackLayoutFromFile (const juce::File& file);

private:
    //==============================================================================
    void setupAudioGraph();
    void reconfigureAudioGraphForCurrentDevice();
    void updateMonoOutputState();
    bool enableAllDeviceChannels();
    int getActiveInputChannelCount() const;
    int getActiveOutputChannelCount() const;
    void toggleSettings();
    void dismissSettingsOverlay();

    /** 首次启动：优先启用 ASIO 设备并弹出音频设置页。 */
    void runFirstLaunchAudioSetup();
    /** 打开覆盖层时临时把主窗口撑到能完整显示覆盖层的尺寸；传 0 表示恢复。 */
    void setOverlayWindowMinimum (int minContentWidth, int minContentHeight);
    void toggleTracksManager();
    void dismissTracksOverlay();

    //==============================================================================
    // 多轨录音
    void toggleRecordingPanel();
    void dismissRecordingOverlay();
    /** 用当前选择开始录音；每个元素对应一条录音轨（-1 表示该轨未选择）。 */
    void startRecordingSession (const std::vector<int>& trackIndices);
    void stopRecordingSession();
    void startPlaybackSession();
    void stopPlaybackSession();
    /** 刷新面板按钮可用状态与状态文本。 */
    void refreshRecordingPanelState();
    /** 重新填充录音面板的轨道下拉（轨道增删/改名后调用）。 */
    void refreshRecordingPanelTracks();
    /** 把已录制的文件读成波形并交给面板显示。 */
    void loadRecordingWaveforms();
    /** 录音过程中把采集节点累计的峰值追加到实时波形。 */
    void updateLiveWaveforms();
    /** 取某轨的录音采集 / 回放节点（可能为空）。 */
    RecordTapProcessor* getRecordTap (int trackIndex) const;
    PlaybackProcessor* getPlayback (int trackIndex) const;

    /** 显示覆盖在主窗口上的通用确认面板。 */
    void showConfirmOverlay (const juce::String& title,
                             const juce::String& message,
                             const juce::String& confirmButtonText,
                             std::function<void()> onConfirm);
    void dismissConfirmOverlay();
    void showRenameOverlay (const juce::String& title, const juce::String& initialName,
                            std::function<void (const juce::String&)> onRename);
    void showLockDialog();
    void dismissLockOverlay();
    void setSettingsLocked (bool shouldLock);

    //==============================================================================
    // 多轨管理
    MixerTrack* getTrack (int index);
    const MixerTrack* getTrack (int index) const;
    MixerTrack* createTrack (int index, const juce::String& name,
                             int inputChannelOffset, bool monoInput,
                             int outputChannelOffset = -1, bool monoOutput = false,
                             TrackKind kind = TrackKind::audio);
    void addTrack (TrackKind kind = TrackKind::audio, int outputSourceTrackIndex = -1);
    void removeTrack (int index);
    void applyTrackType (MixerTrack& track, TrackKind kind);
    void setTrackHidden (int index, bool hidden);
    void setTrackPinPosition (int index, TrackPinPosition position);
    bool isLastVisibleTrack (int index) const;
    void refreshTrackVisibility();
    void syncSendNodes (MixerTrack& track);
    void refreshSendConnections();
    void refreshSendStripUi (MixerTrack& track);
    void refreshAllSendStripUis();
    std::vector<SendRackComponent::Target> buildSendTargetOptions (int sourceTrackIndex);
    void applySends (int trackIndex, const std::vector<TrackSend>& sends,
                     bool allowEnableToggleWhenLocked = false);
    void setActiveTrack (int index);
    void selectTrackWithModifiers (int index, bool ctrlDown, bool shiftDown);
    bool isTrackSelected (int index) const;
    void layoutTrackStrips();
    juce::Component& getTracksContainer (TrackPinPosition position);
    /** 设置面板打开时按需临时扩大窗口，不依据轨道数量调整。 */
    void updateWindowSizeForOverlay();
    void refreshTrackRoutingUi (MixerTrack& track);
    void refreshAllTrackRoutingUis();

    void showTrackMenu();
    void showStudioOneImportDialog();
    void importStudioOneEffects (const juce::File& songFile);
    void togglePluginMonitor();
    void showStripContextMenu (int trackIndex, juce::Point<int> screenPos);
    void showBackgroundContextMenu (juce::Point<int> screenPos);

    /** 判断新增一条“源轨 → 目标轨”的音频依赖是否会形成环路。 */
    bool wouldCreateRoutingCycle (int sourceTrack, int destTrack) const;

    /** 为某个支持侧链的插件槽选择侧链来源轨道。 */
    void showSidechainSourceMenu (int trackIndex, int slotIndex);

    /** 刷新某条轨所有插件槽的侧链支持状态与来源显示。 */
    void refreshPluginSidechainStates (MixerTrack& track);

    /** 计算并刷新底部显示的总延迟（输入缓冲 + 效果链 + 输出缓冲）。 */
    void updateLatencyDisplay();

    /** 按同源输入与发送拓扑计算并应用真实音频延迟补偿。 */
    void updateLatencyCompensation();

    /** 当前所有可闻输出中最长的端到端链路延迟，包含同步补偿。 */
    int getMaxActivePluginChainLatency() const;

    //==============================================================================
    // 蓝牙 loopback 生命周期管理
    /** 至少有一条轨道在使用蓝牙输入时调用，启动 WASAPI loopback capture。 */
    void startBluetoothLoopbackIfNeeded();
    /** 最后一条使用蓝牙输入的轨道切换离开后调用，停止 loopback。 */
    void stopBluetoothLoopbackIfUnused();
    /** 当前是否有任何轨道在使用蓝牙输入。 */
    bool hasAnyBluetoothTrack() const;

    /** 按各轨实际路由启停 ASIOVADPRO 端点，所有使用者共享一个 Attach。 */
    void syncAsioVadProRoutes();

    /** 把某条轨的 UI 通道条参数同步到其音频处理器。 */
    void applyChannelStripParameters (int trackIndex);

    //==============================================================================
    // 快捷键处理（槽位快捷键作用于其绑定的轨道）
    bool handleGlobalShortcut (const juce::KeyPress& key, bool trigger);
    bool handleSlotShortcutPressed (const juce::KeyPress& key, bool trigger);
    bool handleSlotShortcutSourcePressed (const ShortcutInputSource& source);
    bool handleTrackMuteShortcutPressed (const juce::KeyPress& key, bool trigger);
    bool handleTrackMuteSourcePressed (const ShortcutInputSource& source);
    void toggleTrackMuteFromShortcut (int trackIndex);
    void handleGlobalTrackMuteState (int trackIndex, bool isKeyDown);
    void releaseHeldSlotShortcuts();
    void setSlotBypassState (int trackIndex, int slotIndex, bool shouldBypass, bool updateStatus = true);
    void applySlotBypassDefault (int trackIndex, int slotIndex);
    /** 将"旁路时挂起插件"设置应用到所有当前槽位（仅进程内插件）。 */
    void applySuspendOnBypassToAllSlots();
    void applyShortcutDefaultBypass (int trackIndex, int slotIndex, bool updateStatus = true);
    void applyShortcutDefaults();
    bool hasAnyActiveSlot() const;
    void resetGlobalBypassIfNoActiveSlots();

    // 系统全局插槽快捷键（通过定时轮询检测键盘；MIDI/HID 为事件驱动）
    void pollGlobalSlotShortcuts();
    void handleGlobalSlotShortcutState (int trackIndex, int slotIndex, bool isKeyDown);

    // 窗口不在前台时仍生效的全局动作快捷键（轮询键盘状态）
    void pollGlobalShortcutsInBackground();
    bool performGlobalShortcutAction (GlobalShortcutAction action);

    //==============================================================================
    // 插件管理
    void showPluginSelectionMenu (int trackIndex, int slotIndex);
    void closePluginSelector();
    void loadPluginIntoSlot (int trackIndex, int slotIndex,
                             const juce::PluginDescription& description,
                             const std::optional<PluginSlotState>& stateToRestore = {},
                             SlotBypassPolicy bypassPolicy = SlotBypassPolicy::existingBehavior);

    bool startSlotLoad (int trackIndex, int slotIndex,
                        const juce::PluginDescription& description,
                        PluginArchitecture arch, double sampleRate, int bufferSize,
                        const std::optional<PluginSlotState>& stateToRestore,
                        SlotBypassPolicy bypassPolicy);
    void cancelSlotLoadsForSlot (int trackIndex, int slotIndex);
    void processSlotLoadResults();

    void setSlotBusyState (int trackIndex, int slotIndex,
                           PluginSlotBusyState busyState, const juce::String& pluginName = {});
    bool isSlotBusy (int trackIndex, int slotIndex) const noexcept;

    juce::AudioProcessorGraph::Node::Ptr detachSlotNode (int trackIndex, int slotIndex);
    void onSlotNodeFullyShutDown (int trackIndex, int slotIndex);

    void removePluginFromSlot (int trackIndex, int slotIndex, bool rebuildChain);
    void rebuildPluginChain();
    void openPluginEditor (int trackIndex, int slotIndex);
    void closePluginEditorForProcessor (juce::AudioProcessor* processor);
    void closeAllPluginEditors();
    void setBypassForAllPlugins (bool shouldBypass);

    //==============================================================================
    // 预设管理（v4 多轨；兼容 v3 单轨）
    void savePresetStateToXml (juce::XmlElement& parent);
    void loadPresetStateFromXml (const juce::XmlElement& parent, int version);

    void saveTrackStateToXml (const MixerTrack& track, juce::XmlElement& trackXml);
    void loadTrackStateFromXml (MixerTrack& track, const juce::XmlElement& trackXml,
                                SlotBypassPolicy bypassPolicy,
                                bool restoreBypassFromState = false);

    PluginSlotState getSlotState (int trackIndex, int slotIndex);
    void applySlotState (int trackIndex, int slotIndex, const PluginSlotState& state,
                         SlotBypassPolicy bypassPolicy = SlotBypassPolicy::existingBehavior);

    void refreshSlotDisplays (int trackIndex);

    /** 刷新快捷键设置页使用的轨道名与槽位插件名缓存。 */
    void updateShortcutNameCaches();
    void moveSlotContent (int trackIndex, int fromIndex, int toIndex);
    void swapSlotsAcrossTracks (int fromTrackIndex, int fromSlotIndex,
                                int toTrackIndex, int toSlotIndex);

    //==============================================================================
    static void connectNodes (juce::AudioProcessorGraph& graph,
                              juce::AudioProcessorGraph::Node::Ptr source,
                              juce::AudioProcessorGraph::Node::Ptr dest,
                              juce::AudioProcessorGraph::UpdateKind updateKind
                                  = juce::AudioProcessorGraph::UpdateKind::sync);

    /** 从 source 的第 srcOffset 路输出通道开始，连接最多 maxSourceChannels 路到 dest。 */
    static void connectNodesFromOffset (juce::AudioProcessorGraph& graph,
                                        juce::AudioProcessorGraph::Node::Ptr source,
                                        int srcOffset, int maxSourceChannels,
                                        juce::AudioProcessorGraph::Node::Ptr dest,
                                        juce::AudioProcessorGraph::UpdateKind updateKind
                                            = juce::AudioProcessorGraph::UpdateKind::sync);

    //==============================================================================
    MixerLookAndFeel mixerLookAndFeel;

    // 声明在设备管理器之前，确保主音频设备关闭后才释放最后的 Attach。
    AsioVadProRouter asioVadProRouter;
    juce::AudioDeviceManager audioDeviceManager;
    juce::AudioProcessorPlayer processorPlayer;
    std::unique_ptr<juce::AudioProcessorGraph> audioGraph;

    //==============================================================================
    // 蓝牙音频接收（Windows 10 2004+ 的 A2DP Sink）
    BluetoothAudioManager bluetoothManager;
    std::unique_ptr<BluetoothLoopbackProcessor> bluetoothLoopbackProcessor;
    juce::AudioProcessorGraph::Node::Ptr bluetoothLoopbackNode;

    /** 覆盖在主窗口上的半透明设置面板。 */
    std::unique_ptr<juce::Component> settingsOverlay;

    /** 覆盖在主窗口上的半透明轨道管理面板。 */
    std::unique_ptr<juce::Component> tracksOverlay;

    /** 独立的多轨录音窗口（关闭时仅隐藏）。 */
    std::unique_ptr<RecordingWindow> recordingWindow;
    juce::Component::SafePointer<RecordingPanelComponent> recordingPage;

    /** 自绘无标题栏的插件监视器（关闭时仅隐藏）。 */
    std::unique_ptr<PluginMonitorWindow> pluginMonitorWindow;

    /** 录音会话：每条录音轨对应的轨道索引（-1 表示该轨未使用）、文件与写盘器。 */
    static constexpr int maxRecordingLanes = 8;
    int recordingTrackIndices[maxRecordingLanes] { -1, -1, -1, -1, -1, -1, -1, -1 };
    juce::File recordingFiles[maxRecordingLanes];
    std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> recordingWriters[maxRecordingLanes];
    juce::TimeSliceThread recordingWriteThread { "MiniMixer Recording" };
    bool recordingActive = false;
    /** 录音过程中的实时波形缓存（与面板共享）。 */
    std::shared_ptr<RecordingWaveformData> liveWaveformData[maxRecordingLanes];

    /** 已录制并可回放的文件（每条录音轨一个）。 */
    int playbackTrackIndices[maxRecordingLanes] { -1, -1, -1, -1, -1, -1, -1, -1 };
    juce::File playbackFiles[maxRecordingLanes];
    /** 循环播放范围（秒）；end <= start 表示整段循环。 */
    double loopRangeStart = -1.0;
    double loopRangeEnd = -1.0;
    /** 回放播放头（秒）：点击波形定位、播放起点与停止后位置都以此为准。 */
    double recordingPlayheadSeconds = 0.0;

    /** 录音面板记住的保存目录。 */
    juce::File recordingFolder;
    double lastRecordingUiUpdateMs = 0.0;

    /** 覆盖在主窗口上的通用确认面板（如保存预设时是否替换）。 */
    std::unique_ptr<juce::Component> confirmOverlay;

    /** 覆盖在主窗口上的半透明锁定/解锁确认层。 */
    std::unique_ptr<juce::Component> lockOverlay;

    /** 延迟保存布局的时间戳（0 表示无待保存任务，避免拖动时频繁写盘）。 */
    double pendingLayoutSaveTimeMs = 0.0;

    /** 覆盖层打开期间窗口内容区的最小宽度/高度（0 表示无要求）。 */
    int overlayMinContentWidth = 0;
    int overlayMinContentHeight = 0;
    /** 覆盖层关闭后要恢复的窗口内容区高度（0 表示无需恢复）。 */
    int overlayRestoreContentHeight = 0;

    PresetBarComponent presetBar;

    juce::Label statusLabel;
    juce::String lastStatusText;
    double statusHideTimeMs = 0.0;
    juce::Label monoDeviceLabel;

    /** 底部右侧的音频总延迟显示。 */
    juce::Label latencyLabel;
    double lastLatencyUpdateMs = 0.0;
    int activeChainLatencySamples = 0;

    // 顶部菜单按钮（轨道增删等操作集中于此）
    class MenuButton : public juce::Button
    {
    public:
        MenuButton() : juce::Button ("mainMenu") {}
        void paintButton (juce::Graphics& g, bool highlighted, bool down) override;
    };

    MenuButton menuButton;

    /** 打开滑动确认窗口，并显示当前全部设置的锁定状态。 */
    class LockButton  : public juce::Button
    {
    public:
        LockButton() : juce::Button ("settingsLock") {}
        void setLocked (bool shouldBeLocked);
        void paintButton (juce::Graphics& g, bool highlighted, bool down) override;

    private:
        bool locked = false;
    };

    LockButton lockButton;

    /** 左侧或右侧固定区域的显示开关。 */
    class ZoneVisibilityButton : public juce::Button
    {
    public:
        explicit ZoneVisibilityButton (bool isLeft);
        void paintButton (juce::Graphics& g, bool highlighted, bool down) override;

    private:
        bool leftSide;
    };

    ZoneVisibilityButton leftZoneVisibilityButton { true };
    ZoneVisibilityButton rightZoneVisibilityButton { false };

    /** 自绘调音台图标，打开轨道管理页面。 */
    class MixerButton  : public juce::Button
    {
    public:
        MixerButton() : juce::Button ("tracksManager") {}
        void paintButton (juce::Graphics& g, bool highlighted, bool down) override;
    };

    MixerButton mixerButton;

    /** 自绘大号加号，单击添加音频轨。 */
    class AddTrackButton  : public juce::Button
    {
    public:
        AddTrackButton() : juce::Button ("addTrack") {}
        void paintButton (juce::Graphics& g, bool highlighted, bool down) override;
    };

    AddTrackButton addTrackButton;

    /** 自绘关闭按钮：细线条的 X，与整体风格一致。 */
    class CloseButton  : public juce::Button
    {
    public:
        CloseButton() : juce::Button ("close") {}
        void paintButton (juce::Graphics& g, bool highlighted, bool down) override;
    };

    CloseButton closeButton;
    juce::Label appTitleLabel;
    juce::Label presetTitleLabel;

    /** 自绘标题栏的拖动状态。 */
    juce::ComponentDragger windowDragger;
    bool draggingWindow = false;
    static constexpr int topBarHeight = 34;

    void updatePresetTitle();

    // 隐式三区域：左右固定轨道，中间轨道横向滚动
    juce::Viewport leftTracksViewport;
    juce::Component leftTracksContainer;
    juce::Viewport tracksViewport;
    juce::Component tracksContainer;
    juce::Viewport rightTracksViewport;
    juce::Component rightTracksContainer;
    juce::Rectangle<int> trackContentBounds;

    /** 拖动排序时显示的插入位置指示条。 */
    class TrackDropIndicator : public juce::Component
    {
    public:
        void paint (juce::Graphics& g) override;
    };

    TrackDropIndicator trackDropIndicator;

    /** 固定区域与中间区域之间的分隔线。 */
    class TrackZoneDivider : public juce::Component
    {
    public:
        void paint (juce::Graphics& g) override;
    };

    TrackZoneDivider leftTrackZoneDivider;
    TrackZoneDivider rightTrackZoneDivider;

    /** 固定区域宽度；-1 表示尚未手动调整，使用全部固定轨道宽度。 */
    int leftTrackZoneWidth = -1;
    int rightTrackZoneWidth = -1;
    TrackPinPosition resizingTrackZone = TrackPinPosition::centre;
    int zoneResizeStartScreenX = 0;
    int zoneResizeStartWidth = 0;

    /** 拖动排序状态。 */
    int dragTrackSource = -1;
    int dragTrackInsertBefore = -1;
    bool trackDragActive = false;
    juce::Point<int> trackDragStartScreen;
    int pendingColourTrackIndex = -1;
    juce::uint32 colourSelectorOpenTimeMs = 0;

    int computeTrackInsertIndex (juce::Point<int> containerPoint, TrackPinPosition position) const;
    void moveTrackTo (int fromIndex, int insertBeforeIndex);
    void updateTrackDropIndicator();

    std::vector<std::unique_ptr<MixerTrack>> tracks;
    int activeTrackIndex = 0;
    int selectionAnchorTrackIndex = 0;
    std::set<int> selectedTrackIndices;
    bool synchronisingTrackRouting = false;

    /** 锁定后只允许推子、静音、插件旁通，其余设置入口全部禁用。 */
    bool settingsLocked = false;

    //==============================================================================
    static constexpr int trackStripWidth = 84;
    static constexpr int trackStripGap = 2;       // 轨道之间的实际视觉间隔为 2px
    static constexpr int windowEdgeMargin = 6;    // 窗口左右外边距

    /** 普通轨道共用插件＋发送区比例；默认使下方控制区处于最低限制。 */
    float trackPluginRackHeightRatio = 1.0f;
    /** 发送区占插件＋发送区的高度比例，普通轨道统一联动。 */
    float trackSendRackHeightRatio = 0.25f;

    /** 输出电平计量标准（显示在推子上的电平）。 */
    MeterStandard outputMeterStandard = MeterStandard::dBFS;

    // 全局图节点（输入 / 输出；每条轨道按自身路由直接连到输出）
    juce::AudioProcessorGraph::Node::Ptr inputNode;
    juce::AudioProcessorGraph::Node::Ptr outputNode;

    /** 当前设备是否为单声道输出（启用输出通道数为 1）。 */
    bool isMonoOutputDevice = false;

    /** 防止 enableAllDeviceChannels() 中 setAudioDeviceSetup 触发递归。 */
    bool isReconfiguringDevice = false;

    //==============================================================================
    // 插件后台加载线程池（少量并发，UI 线程不参与）
    std::unique_ptr<juce::ThreadPool> pluginLoaderPool;

    // 已打开的插件编辑器窗口
    std::vector<std::unique_ptr<PluginEditorWindow>> pluginEditorWindows;

    // 应用内插件剪贴板（复制/粘贴）
    PluginSlotState copiedSlotState;

    // 所有插件是否被全局旁通
    bool allPluginsBypassed = false;

    // 当前处于 hold 模式且尚未释放的插槽（轨道 + 槽位）
    struct HeldSlot { int trackIndex; int slotIndex; };
    std::vector<HeldSlot> heldSlotShortcuts;

    // 上一帧每条轨道各插槽快捷键的按下状态，避免焦点外重复触发
    std::map<int, std::array<bool, maxNumPluginSlots>> previousGlobalShortcutStates;

    // 上一帧每条轨道静音快捷键的按下状态
    std::map<int, bool> previousTrackMuteShortcutStates;

    // 上一帧各全局动作快捷键的按下状态（窗口不在前台时用于边沿检测）
    std::array<bool, static_cast<size_t> (GlobalShortcutAction::numActions)> previousGlobalActionStates {};

    // 当前按下的键码，用于忽略操作系统自动重复
    juce::Array<int> keyboardKeysDown;

    // 应用内插件选择浮层（以鼠标点击位置为锚点）
    std::unique_ptr<PluginSelectorComponent> pluginSelector;
    std::unique_ptr<juce::Component> selectorBackdrop;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainComponent)
};

} // namespace minimixer
