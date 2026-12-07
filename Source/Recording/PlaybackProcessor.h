#pragma once

#include <JuceHeader.h>
#include <atomic>
#include <memory>

namespace minimixer
{

//==============================================================================
/** 录音回放节点：无输入、立体声输出，把 WAV 文件送回到所属轨道的输入点。

    输出接到轨道的 inputMeterNode，与硬件输入在图内自动求和，因此回放信号会
    继续经过该轨的输入增益、插件链与通道条。回放始终循环，并支持指定的循环范围。
*/
class PlaybackProcessor  : public juce::AudioProcessor
{
public:
    PlaybackProcessor();
    ~PlaybackProcessor() override;

    //==============================================================================
    void prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override;

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;

    //==============================================================================
    const juce::String getName() const override { return "Recording Playback"; }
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
    /** 加载 WAV 文件（消息线程）。返回是否成功。 */
    bool loadFile (const juce::File& file);

    /** 卸载当前文件并停止回放（消息线程）。 */
    void unload();

    void startPlayback();
    void stopPlayback();

    /** 设置循环范围（秒）；end <= start 表示循环整个文件。 */
    void setLoopRange (double startSeconds, double endSeconds);
    void clearLoopRange();

    /** 跳转到指定位置（秒）。未加载文件时忽略。 */
    void setPositionSeconds (double seconds);

    bool hasFile() const noexcept { return reader != nullptr; }
    bool isPlaying() const noexcept { return playing.load (std::memory_order_acquire); }

    juce::File getLoadedFile() const { return loadedFile; }
    double getLengthSeconds() const;
    double getPositionSeconds() const;

private:
    juce::int64 getEffectiveLoopStart() const;
    juce::int64 getEffectiveLoopEnd() const;

    juce::WavAudioFormat wavFormat;
    std::unique_ptr<juce::AudioFormatReader> reader;
    juce::File loadedFile;

    std::atomic<bool> playing { false };
    std::atomic<juce::int64> position { 0 };
    std::atomic<juce::int64> loopStart { 0 };
    std::atomic<juce::int64> loopEnd { 0 };   // 0 表示未设置 → 循环到文件末尾

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PlaybackProcessor)
};

} // namespace minimixer
