/*
  ==============================================================================

    LocalPluginNode.h
    进程内加载的插件节点。

    直接在宿主进程中创建并运行 AudioPluginInstance，延迟等于插件自身的延迟。
    插件崩溃会直接影响宿主进程。

  ==============================================================================
*/

#pragma once

#include <JuceHeader.h>
#include "PluginNode.h"

namespace minimixer
{

class PluginEditorWindow;

//==============================================================================
/** 进程内插件节点。

    使用主输入 0/1、侧链输入 2/3、输出 0/1 的总线布局，
    供 MainComponent 的图连接与侧链路由使用。
*/
class LocalPluginNode  : public PluginNode
{
public:
    //==============================================================================
    explicit LocalPluginNode (const juce::PluginDescription& description);
    ~LocalPluginNode() override;

    //==============================================================================
    /** 创建插件实例并完成总线配置与准备播放。 */
    bool initialize (double sampleRate, int bufferSize, juce::String& errorMessage);

    //==============================================================================
    // PluginNode
    bool hasCrashed() const override        { return false; }
    juce::String getCrashReason() const override { return {}; }
    bool isInProcess() const override       { return true; }

    bool hasSidechainBus() const override   { return sidechainBusIndex > 0; }

    int getReportedLatencySamples() const override
    {
        return plugin != nullptr ? plugin->getLatencySamples() : 0;
    }

    int getBridgeLatencySamples() const override { return 0; }

    void shutdown() override;
    void setShutdownCompletionCallback (std::function<void()> callback) override;
    void setProcessingSuspended (bool shouldSuspend) override;

    void showEditorWindow (juce::Component* parent = nullptr) override;
    void hideEditorWindow() override;

    //==============================================================================
    // juce::AudioProcessor
    const juce::String getName() const override { return pluginName; }

    void prepareToPlay (double sampleRate, int samplesPerBlockExpected) override;
    void releaseResources() override;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;

    double getTailLengthSeconds() const override;

    bool acceptsMidi() const override  { return false; }
    bool producesMidi() const override { return false; }

    // 编辑器由插件实例自身创建（见 showEditorWindow），本节点不直接返回编辑器，
    // 避免节点与插件同时持有同一个 editor 造成重复释放。
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override     { return false; }

    int getNumPrograms() override                        { return 1; }
    int getCurrentProgram() override                     { return 0; }
    void setCurrentProgram (int) override                {}
    const juce::String getProgramName (int) override     { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

private:
    //==============================================================================
    /** 按插件描述创建实例并配置总线，不分配播放期资源。 */
    bool createPluginInstance (juce::String& errorMessage);

    /** 查找可用的侧链输入总线索引（名称包含 "side"/"aux"），未找到返回 -1。 */
    int findSidechainInputBusIndex() const;

    /** 设置插件主输入/输出通道数，并尽量启用侧链总线。 */
    bool setChannelLayout (uint32_t numInputs, uint32_t numOutputs, juce::String& error);

    /** 确保内部处理缓冲达到指定尺寸。 */
    void ensureTempBuffer (int numChannels, int numSamples);

    /** 销毁编辑器窗口（须在销毁插件实例之前调用）。 */
    void closeEditorWindow();

    //==============================================================================
    juce::PluginDescription pluginDescription;
    juce::String pluginName;

    std::unique_ptr<juce::AudioPluginInstance> plugin;
    std::unique_ptr<PluginEditorWindow> editorWindow;

    /** 旁路销毁实例前保存的插件状态，用于取消旁路及旁路期间保存预设。 */
    juce::MemoryBlock suspendedState;

    /** 内部处理缓冲（按插件实际总线通道数分配）。 */
    juce::AudioBuffer<float> tempBuffer;

    /** 检测到的侧链输入总线索引（-1 表示插件不支持）。 */
    int detectedSidechainBusIndex = -1;

    /** 实际启用的侧链输入总线索引（-1 表示未启用）。 */
    int sidechainBusIndex = -1;

    double currentSampleRate = 44100.0;
    int currentBufferSize = 512;

    /** 关闭完成后的回调（在消息线程执行一次）。 */
    std::function<void()> shutdownCompletionCallback;

    /** 是否已因旁路而挂起并释放插件 DSP 资源。 */
    std::atomic<bool> processingSuspended { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (LocalPluginNode)
};

} // namespace minimixer
