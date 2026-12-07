#pragma once

#include <JuceHeader.h>
#include <functional>
#include <memory>
#include <vector>

namespace minimixer
{

//==============================================================================
/** 录音波形的降采样峰值缓存（每 bucketSize 个采样保存一次最小/最大值）。 */
struct RecordingWaveformData
{
    struct Peak
    {
        float minValue = 0.0f;
        float maxValue = 0.0f;
    };

    double sampleRate = 48000.0;
    double lengthSeconds = 0.0;
    int bucketSize = 32;
    std::vector<Peak> peaks;

    /** 读取 WAV 并生成峰值缓存；失败返回 nullptr。 */
    static std::shared_ptr<RecordingWaveformData> load (const juce::File& file);
};

//==============================================================================
/** 单条录音轨的波形显示：滚轮缩放、拖动框选循环范围、点击定位，
    双击顶部时间刻度取消框选。 */
class RecordingWaveformComponent  : public juce::Component
{
public:
    RecordingWaveformComponent();
    ~RecordingWaveformComponent() override = default;

    void setData (std::shared_ptr<RecordingWaveformData> newData);
    void clearData();

    /** 当前可见时间窗口（秒）。 */
    void setViewRange (double startSeconds, double lengthSeconds);
    void setPlayhead (double seconds);
    void setShowTimeRuler (bool shouldShow);

    /** 循环范围（秒）；end <= start 表示整个文件。 */
    void setLoopRange (double startSeconds, double endSeconds);
    void clearLoopRange();

    //==============================================================================
    std::function<void (double zoomFactor, double atSeconds)> onZoom;
    std::function<void (double deltaSeconds)> onPan;
    std::function<void (double seconds)> onSeek;
    std::function<void (double startSeconds, double endSeconds)> onSelectionChanged;
    std::function<void()> onSelectionCleared;

    //==============================================================================
    void paint (juce::Graphics& g) override;

    void mouseDown (const juce::MouseEvent& e) override;
    void mouseDrag (const juce::MouseEvent& e) override;
    void mouseUp (const juce::MouseEvent& e) override;
    void mouseDoubleClick (const juce::MouseEvent& e) override;
    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

private:
    enum class DragMode
    {
        none,
        pan,
        selectNew,
        selectStart,
        selectEnd
    };

    double timeAtX (float x) const;
    float xAtTime (double seconds) const;
    juce::Rectangle<float> getWaveArea() const;
    juce::Rectangle<float> getRulerArea() const;
    void commitSelection();

    std::shared_ptr<RecordingWaveformData> data;
    double viewStart = 0.0;
    double viewLength = 1.0;
    double playheadSeconds = 0.0;
    bool showTimeRuler = false;

    double loopStartSeconds = -1.0;
    double loopEndSeconds = -1.0;

    DragMode dragMode = DragMode::none;
    bool dragMoved = false;
    float dragStartX = 0.0f;
    double dragAnchorSeconds = 0.0;
    double dragSelectionStart = 0.0;
    double dragSelectionEnd = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (RecordingWaveformComponent)
};

} // namespace minimixer
