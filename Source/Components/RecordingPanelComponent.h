#pragma once

#include <JuceHeader.h>
#include <functional>
#include <memory>
#include <vector>

#include "RecordingWaveformComponent.h"
#include "../LookAndFeel/MixerLookAndFeel.h"

namespace minimixer
{

//==============================================================================
/** 独立的多轨录音窗口。关闭按钮只隐藏窗口，不销毁。 */
class RecordingWindow  : public juce::DocumentWindow
{
public:
    RecordingWindow();
    ~RecordingWindow() override = default;

    void closeButtonPressed() override
    {
        if (onCloseRequested != nullptr)
            onCloseRequested();
    }

    std::function<void()> onCloseRequested;
};

//==============================================================================
/** 录音/停止/播放用的图标按钮（红点 / 方块 / 三角）。 */
class TransportIconButton  : public juce::Button
{
public:
    enum class Icon
    {
        record,
        stop,
        play
    };

    TransportIconButton (Icon iconType, const juce::String& tooltipText);

    void setIcon (Icon newIcon);

    void paintButton (juce::Graphics& g, bool shouldDrawHighlighted, bool shouldDrawDown) override;

private:
    Icon icon;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TransportIconButton)
};

//==============================================================================
/** 横向双条实时电平表（上下两条分别显示所选轨道的左/右声道输入电平）。 */
class HorizontalLevelMeter  : public juce::Component,
                              private juce::Timer
{
public:
    HorizontalLevelMeter();

    void setLevelsDb (float leftDb, float rightDb);

    void paint (juce::Graphics& g) override;

private:
    struct ChannelState
    {
        float displayedDb = minDb;
        float peakDb = minDb;
        float peakHoldSeconds = 0.0f;
    };

    void timerCallback() override;

    static void updateChannel (ChannelState& state, float targetDb);
    static void paintChannel (juce::Graphics& g,
                              juce::Rectangle<float> area,
                              const ChannelState& state);

    static constexpr float minDb = -60.0f;
    static constexpr float maxDb = 6.0f;

    juce::Atomic<float> targetLeftDb { minDb };
    juce::Atomic<float> targetRightDb { minDb };
    ChannelState leftChannel;
    ChannelState rightChannel;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (HorizontalLevelMeter)
};

//==============================================================================
/** 多轨录音面板。

    默认只有一条录音轨，可手动添加/移除录音轨（上限见 maxLanes）。
    每条录音轨由「轨道选择 + 波形」组成，所有操作按钮位于窗口最底部。
*/
class RecordingPanelComponent  : public juce::Component
{
public:
    //==============================================================================
    struct TrackOption
    {
        int index = -1;
        juce::String name;
    };

    static constexpr int maxLanes = 8;

    RecordingPanelComponent();
    ~RecordingPanelComponent() override;

    //==============================================================================
    /** 填充可录音的轨道列表（不含 BUS 轨）。 */
    void setTracks (const std::vector<TrackOption>& options);

    /** 当前录音轨数量（至少 1）。 */
    int getLaneCount() const;

    /** 每条录音轨当前选择的轨道索引；未选择为 -1。 */
    std::vector<int> getSelectedTracks() const;

    /** 更新某条录音轨左侧的输入电平（L/R 声道，dBFS）。 */
    void setLaneLevels (int lane, float leftDb, float rightDb);

    void setFolder (const juce::File& folder);
    juce::File getFolder() const { return currentFolder; }

    //==============================================================================
    /** 设置某条录音轨的波形数据；空指针表示清除。 */
    void setWaveformData (int lane, std::shared_ptr<RecordingWaveformData> data);

    /** 实时录音中：数据新增峰值后通知刷新（自动跟随最新内容）。 */
    void notifyWaveformDataUpdated (int lane);

    void clearWaveforms();

    /** 更新播放头位置（秒）。 */
    void setPlaybackPosition (double seconds);

    /** 回灌录音/回放状态与状态文本。 */
    void setState (bool isRecording, bool isPlaying, bool hasRecording,
                   const juce::String& statusText);

    //==============================================================================
    std::function<void (const std::vector<int>& trackIndices)> onStartRecording;
    std::function<void()> onStopRecording;
    std::function<void()> onPlay;
    std::function<void()> onStopPlayback;
    /** 波形框选变化：start < end 有效，否则表示取消框选。 */
    std::function<void (double startSeconds, double endSeconds)> onLoopRangeChanged;
    std::function<void (const juce::File&)> onFolderChanged;
    std::function<void()> onClose;
    std::function<void (double seconds)> onSeek;
    /** 移除了某条录音轨（轨道索引映射已变化）。 */
    std::function<void()> onLaneRemoved;

    //==============================================================================
    void resized() override;

private:
    struct Lane;

    void addLane();
    void removeLane (Lane* lane);
    void applyTrackOptionsToLane (Lane& lane);
    void layoutLanes();
    void updateLaneControls();
    void updateFolderLabel();

    void zoomBy (double factor, double atSeconds);
    void panBy (double deltaSeconds);
    void seekTo (double seconds);
    void resetView();
    void applyViewToLanes();
    void applySelectionToLanes();
    void clearLoopSelection();
    double getTotalLengthSeconds() const;

    std::vector<TrackOption> trackOptions;
    std::vector<std::unique_ptr<Lane>> lanes;

    juce::File currentFolder;
    std::unique_ptr<juce::FileChooser> fileChooser;

    double viewStart = 0.0;
    double viewLength = 1.0;
    double playheadSeconds = 0.0;
    bool fullView = true;   // 视图是否跟随整段录音（缩放后置 false）
    bool recordingInProgress = false;
    bool playbackInProgress = false;

    double loopRangeStart = -1.0;
    double loopRangeEnd = -1.0;

    juce::Viewport laneViewport;
    juce::Component laneHolder;

    juce::Label folderCaption;
    juce::Label folderLabel;
    juce::Label statusLabel;

    juce::TextButton chooseFolderButton { TRANS ("选择") };
    TransportIconButton recordButton { TransportIconButton::Icon::record, TRANS ("开始录音") };
    TransportIconButton playButton { TransportIconButton::Icon::play, TRANS ("播放") };
    juce::TextButton addLaneButton { TRANS ("+ 添加轨道") };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (RecordingPanelComponent)
};

} // namespace minimixer
