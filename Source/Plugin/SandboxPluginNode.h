/*
  ==============================================================================

    SandboxPluginNode.h
    进程外加载的插件节点（沙箱原型）。

    插件运行在独立宿主进程里，音频块通过共享内存 + 自旋同步往返；
    插件崩溃 / 卡死只会让宿主退出，主程序音频线程按超时静音旁通，
    并由后台线程自动重启宿主。

    通过设置页的「沙箱加载插件」开关启用，或用环境变量
    MINIMIXER_SANDBOX=1 强制启用（宿主路径可用 MINIMIXER_SANDBOX_HOST 覆盖）。

  ==============================================================================
*/

#pragma once

#include <JuceHeader.h>

#include <atomic>
#include <memory>

#include "PluginNode.h"
#include "../Sandbox/SandboxClient.h"

namespace minimixer
{

//==============================================================================
/** 进程外插件节点。

    只支持立体声主输入 / 输出；插件提供辅助输入总线时，第 2 条输入总线
    作为侧链转发给宿主进程。不支持 MIDI 与参数自动化。
    编辑器窗口是主程序里的独立窗口，插件界面由宿主进程绘制后
    通过 SetParent 嵌入到该窗口的 HWND 中。
*/
class SandboxPluginNode  : public PluginNode
{
public:
    //==============================================================================
    explicit SandboxPluginNode (const juce::PluginDescription& description);
    ~SandboxPluginNode() override;

    //==============================================================================
    /** 是否以沙箱方式加载插件：设置页开关或环境变量 MINIMIXER_SANDBOX=1。 */
    static bool isEnabled();

    /** 沙箱宿主可执行文件：优先环境变量，其次主程序同目录。 */
    static juce::File findHostExecutable();

    /** 启动宿主并加载插件（在后台加载线程调用）。 */
    bool initialize (double sampleRate, int bufferSize, juce::String& errorMessage);

    //==============================================================================
    // PluginNode
    bool hasCrashed() const override;
    juce::String getCrashReason() const override;
    bool isInProcess() const override        { return false; }
    /** 宿主上报的插件是否提供侧链输入总线。 */
    bool hasSidechainBus() const override
    {
        return running.load (std::memory_order_relaxed) && client.pluginHasSidechainBus();
    }

    int getReportedLatencySamples() const override { return client.pluginLatencySamples(); }
    int getBridgeLatencySamples() const override   { return 0; }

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

    double getTailLengthSeconds() const override { return 0.0; }

    bool acceptsMidi() const override  { return false; }
    bool producesMidi() const override { return false; }

    // 编辑器由沙箱宿主创建，节点自身不返回编辑器组件。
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
    bool startHost (juce::String& errorMessage);
    void stopHost();
    void closeEditorWindow();
    void notifyCrashed();

    //==============================================================================
    juce::PluginDescription pluginDescription;
    juce::String pluginName;
    juce::File hostExecutable;

    sandbox::SandboxClient client;
    juce::String lastError;

    /** 非阻塞打开编辑器：定时轮询宿主结果，避免冻结消息线程。 */
    void pollEditorOpen (int attempt);
    std::atomic<bool> editorOpening { false };

    /** 用于判断节点是否还活着（窗口关闭回调可能晚于节点销毁）。 */
    std::shared_ptr<bool> aliveToken;

    juce::AudioBuffer<float> monoBuffer;

    /** 旁路挂起期间保留的插件状态，恢复时写回新宿主。 */
    juce::MemoryBlock suspendedState;

    std::atomic<bool> running { false };
    std::atomic<bool> crashNotified { false };

    double currentSampleRate = 48000.0;
    int currentBufferSize = 512;

    std::function<void()> shutdownCompletionCallback;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SandboxPluginNode)
};

} // namespace minimixer
