#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>

namespace minimixer
{

//==============================================================================
/** 录音采集节点：透传输入信号，同时把原始输入写入 WAV 写盘器。

    插在硬件输入之后、输入电平表之前，因此录到的是未经 trim 与插件处理的
    原始输入，也不会录到本轨的回放信号。
*/
class RecordTapProcessor  : public juce::AudioProcessor
{
public:
    RecordTapProcessor();
    ~RecordTapProcessor() override = default;

    //==============================================================================
    void prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;

    void processBlock (juce::AudioBuffer<double>&, juce::MidiBuffer&) override
    {
        jassertfalse; // 本项目只使用 float 处理
    }

    //==============================================================================
    const juce::String getName() const override { return "Record Tap"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    bool hasEditor() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

    //==============================================================================
    /** 开始写入：writer 由调用方持有，必须比本节点更长寿。 */
    void setWriter (juce::AudioFormatWriter::ThreadedWriter* newWriter) noexcept;

    /** 停止写入（调用方应持有音频回调锁，确保音频线程不在 processBlock 中）。 */
    void clearWriter() noexcept;

    bool isCapturing() const noexcept { return writer.load (std::memory_order_acquire) != nullptr; }

    //==============================================================================
    /** 实时波形的降采样峰值（每 peakBucketSize 个采样一个）。 */
    struct Peak
    {
        float minValue = 0.0f;
        float maxValue = 0.0f;
    };

    static constexpr int peakBucketSize = 32;

    /** 清空尚未取走的峰值（录音开始前调用）。 */
    void resetPeakAccumulator() noexcept;

    /** 取出累计的峰值（消息线程调用），返回实际取出的数量。 */
    int readPeaks (Peak* dest, int maxCount) noexcept;

private:
    static constexpr int maxQueuedPeaks = 8192;

    void pushPeak (float minValue, float maxValue) noexcept;
    void capturePeaks (const juce::AudioBuffer<float>& buffer) noexcept;

    juce::AbstractFifo peakFifo { maxQueuedPeaks };
    std::array<Peak, static_cast<size_t> (maxQueuedPeaks)> peakStorage {};
    float peakMin = 0.0f;
    float peakMax = 0.0f;
    int peakSamples = 0;

    std::atomic<juce::AudioFormatWriter::ThreadedWriter*> writer { nullptr };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (RecordTapProcessor)
};

} // namespace minimixer
