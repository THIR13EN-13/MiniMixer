/*
  ==============================================================================

    PluginNode.h
    插件槽位节点抽象基类。

    插件在宿主进程内运行。MainComponent 通过本基类统一管理内置插件与 VST3 插件。

  ==============================================================================
*/

#pragma once

#include <JuceHeader.h>
#include <atomic>
#include <functional>

namespace minimixer
{

//==============================================================================
/** 插件槽位节点的公共接口（本身是一个 AudioProcessor，可直接加入音频图）。 */
class PluginNode  : public juce::AudioProcessor
{
public:
    //==============================================================================
    class Listener
    {
    public:
        virtual ~Listener() = default;

        /** 插件崩溃或挂起时被调用（消息线程）。 */
        virtual void pluginNodeCrashed (PluginNode* node) = 0;
    };

    //==============================================================================
    explicit PluginNode (const BusesProperties& properties)
        : juce::AudioProcessor (properties)
    {
    }

    ~PluginNode() override = default;

    //==============================================================================
    void addListener (Listener* listener)    { listeners.add (listener); }
    void removeListener (Listener* listener) { listeners.remove (listener); }

    //==============================================================================
    /** 插件是否已经崩溃/挂起。 */
    virtual bool hasCrashed() const = 0;

    /** 返回崩溃/挂起原因。 */
    virtual juce::String getCrashReason() const = 0;

    /** 返回插件是否运行在宿主进程内。 */
    virtual bool isInProcess() const = 0;

    /** 插件是否声明了可用的侧链输入总线。 */
    virtual bool hasSidechainBus() const = 0;

    /** 插件上报的处理延迟（采样）。 */
    virtual int getReportedLatencySamples() const = 0;

    /** 桥接本身引入的缓冲延迟（采样）；进程内模式恒为 0。 */
    virtual int getBridgeLatencySamples() const = 0;

    /** 音频处理耗时占一个音频块时长的百分比（平滑值）。 */
    float getProcessingLoadPercent() const noexcept
    {
        return processingLoadPercent.load (std::memory_order_relaxed);
    }

    //==============================================================================
    /** 主动关闭并释放插件实例。 */
    virtual void shutdown() = 0;

    /** 设置完全关闭后的回调（在消息线程调用），仅消费一次。 */
    virtual void setShutdownCompletionCallback (std::function<void()> callback) = 0;

    /** 挂起/恢复插件处理以节省内存（旁路时由 MainComponent 调用）。
        进程内 VST3 节点会保存状态并销毁实例，恢复时重新创建。必须在消息线程调用。 */
    virtual void setProcessingSuspended (bool /*shouldSuspend*/) {}

    //==============================================================================
    virtual void showEditorWindow (juce::Component* parent = nullptr) = 0;
    virtual void hideEditorWindow() = 0;

protected:
    void updateProcessingLoad (double elapsedSeconds, int numSamples, double sampleRate) noexcept
    {
        if (elapsedSeconds < 0.0 || numSamples <= 0 || sampleRate <= 0.0)
            return;

        const auto blockSeconds = static_cast<double> (numSamples) / sampleRate;
        const auto instantaneous = static_cast<float> (100.0 * elapsedSeconds / blockSeconds);
        const auto previous = processingLoadPercent.load (std::memory_order_relaxed);
        processingLoadPercent.store (previous * 0.85f + instantaneous * 0.15f,
                                     std::memory_order_relaxed);
    }

    juce::ListenerList<Listener> listeners;

private:
    std::atomic<float> processingLoadPercent { 0.0f };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PluginNode)
};

} // namespace minimixer
