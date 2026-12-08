#pragma once

#include <JuceHeader.h>

namespace minimixer
{

//==============================================================================
/** WASAPI Loopback Capture + AudioProcessor 封装。

    蓝牙音频被 Windows 送到某个系统播放端点（默认扬声器/耳机），
    本类用 WASAPI 的 AUDCLNT_STREAMFLAGS_LOOPBACK 模式去"录制"这个
    播放端点的音频流，再以 JUCE AudioProcessor 形式接进音频图。

    graph 连接方式与硬件输入节点完全相同：
        bluetoothLoopbackNode → (track.inputMeterNode / recordTapNode) ...

    线程模型：
    - CaptureThread（JUCE Thread）：CoInitializeEx + WASAPI 循环抓包 + 写入 ring buffer
    - 音频线程（processBlock）：从 ring buffer 读取并输出到 graph

    蓝牙未连接时可保持 capture 运行（抓到的是静音，自动丢弃不耗电），
    也可显式 stopCapture() 彻底停止 WASAPI。
*/

class BluetoothLoopbackProcessor  : public juce::AudioProcessor
{
public:
    //==============================================================================
    BluetoothLoopbackProcessor();
    ~BluetoothLoopbackProcessor() override;

    //==============================================================================
    /** 启动采集。endpointDeviceId 为空时自动选择蓝牙端点；
        deviceNameHint 用于在已配对的多台蓝牙设备中优先匹配目标设备。 */
    bool startCapture (const juce::String& endpointDeviceId = {},
                       const juce::String& deviceNameHint = {});
    void stopCapture();
    bool isCapturing() const { return capturing.load(); }
    bool isFifoReady() const { return fifo != nullptr && ringBuffer != nullptr; }

    //==============================================================================
    // juce::AudioProcessor
    const juce::String getName() const override { return "Bluetooth Loopback"; }
    void prepareToPlay (double sampleRate, int maximumExpectedSamplesPerBlock) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midi*/) override;
    void processBlockInternal (juce::AudioBuffer<float>& buffer);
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
    //==============================================================================
    // WASAPI loopback 后台线程
    class CaptureThread;
    std::unique_ptr<CaptureThread> captureThread;

    // Ring buffer：单写者（WASAPI 线程），单读者（音频线程）
    std::unique_ptr<juce::AbstractFifo> fifo;
    std::unique_ptr<float[]> ringBuffer;
    static constexpr int kRingChannels = 2;   // 固定 stereo

    double graphSampleRate = 44100.0;
    int graphBlockSize = 512;

    std::atomic<double> captureSampleRate { 44100.0 };
    std::atomic<int>    captureNumChannels { 2 };

    std::atomic<bool> capturing { false };
    std::atomic<bool> inputAvailable { false };

    // 供 CaptureThread 调用（内部方法）
    void writeToFifo (const float* src, int numFrames, int numChannels);

    friend class CaptureThread;

    //==============================================================================
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BluetoothLoopbackProcessor)
};

} // namespace minimixer
