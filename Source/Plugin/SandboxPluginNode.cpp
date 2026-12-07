/*
  ==============================================================================

    SandboxPluginNode.cpp

  ==============================================================================
*/

#include "SandboxPluginNode.h"

#include <cmath>
#include <cstring>

namespace minimixer
{

//==============================================================================
namespace
{

using sandbox::SandboxClient;

/** 编辑器窗口的内容区：插件界面由宿主进程绘制后嵌入到这里。 */
class SandboxEditorContent final : public juce::Component
{
public:
    std::function<void()> resizedCallback;

    void resized() override
    {
        if (resizedCallback != nullptr)
            resizedCallback();
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff1b1b1b));
    }
};

/** 承载宿主编辑器窗口的顶层窗口。
    关闭时只通知节点，由节点负责让宿主销毁编辑器并回收本窗口。 */
class SandboxEditorWindow final : public juce::DocumentWindow
{
public:
    SandboxEditorWindow (SandboxClient& clientToUse, const juce::String& windowName,
                         int width, int height, std::function<void()> closeCallback)
        : juce::DocumentWindow (windowName, juce::Colour (0xff1b1b1b),
                                juce::DocumentWindow::closeButton),
          client (clientToUse),
          onClose (std::move (closeCallback))
    {
        setUsingNativeTitleBar (true);

        auto* content = new SandboxEditorContent();
        content->resizedCallback = [this] { applyEmbed(); };
        setContentOwned (content, false);
        setResizable (true, false);
        centreWithSize (juce::jmax (240, width), juce::jmax (180, height));
        setVisible (true);

        // 窗口句柄在真正显示之后才存在，下一轮消息循环里完成首次嵌入。
        juce::MessageManager::callAsync (
            [safe = juce::Component::SafePointer<SandboxEditorWindow> (this)]
            {
                if (auto* window = safe.getComponent())
                    window->applyEmbed();
            });
    }

    void closeButtonPressed() override
    {
        if (onClose != nullptr)
            onClose();
    }

    /** 把宿主里的编辑器窗口嵌到本窗口客户区，并跟随内容区尺寸。 */
    void applyEmbed()
    {
        auto* content = getContentComponent();
        auto* peer = getPeer();

        if (content == nullptr || peer == nullptr)
            return;

        const auto handle = static_cast<std::uint64_t> (
            reinterpret_cast<std::uintptr_t> (peer->getNativeHandle()));

        client.embedEditor (handle,
                            juce::jmax (1, content->getWidth()),
                            juce::jmax (1, content->getHeight()));
    }

private:
    SandboxClient& client;
    std::function<void()> onClose;
};

constexpr int kSandboxMaxBlockSize = sandbox::kMaxBlockSize; // 协议里每个槽的固定容量

} // anonymous namespace

//==============================================================================
SandboxPluginNode::SandboxPluginNode (const juce::PluginDescription& description)
    : PluginNode (juce::AudioProcessor::BusesProperties()
                      .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                      .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      pluginDescription (description),
      pluginName (description.name),
      aliveToken (std::make_shared<bool> (true))
{
}

SandboxPluginNode::~SandboxPluginNode()
{
    *aliveToken = false;
    shutdown();
}

//==============================================================================
bool SandboxPluginNode::isRequestedByEnvironment()
{
    static const bool requested =
        juce::SystemStats::getEnvironmentVariable ("MINIMIXER_SANDBOX", {}) == "1";
    return requested;
}

juce::File SandboxPluginNode::findHostExecutable()
{
    const auto overridePath = juce::SystemStats::getEnvironmentVariable ("MINIMIXER_SANDBOX_HOST", {});

    if (overridePath.isNotEmpty())
        return juce::File (overridePath);

    return juce::File::getSpecialLocation (juce::File::currentExecutableFile)
        .getSiblingFile ("MiniMixerSandboxHost.exe");
}

//==============================================================================
bool SandboxPluginNode::initialize (double sampleRate, int bufferSize, juce::String& errorMessage)
{
    currentSampleRate = sampleRate > 1.0 ? sampleRate : 48000.0;
    currentBufferSize = juce::jmax (1, bufferSize);
    hostExecutable = findHostExecutable();

    if (! hostExecutable.existsAsFile())
    {
        errorMessage = "未找到沙箱宿主：" + hostExecutable.getFullPathName();
        return false;
    }

    if (currentBufferSize > kSandboxMaxBlockSize)
    {
        errorMessage = "沙箱原型仅支持不超过 " + juce::String (kSandboxMaxBlockSize)
                       + " 样本的音频块，当前缓冲为 " + juce::String (currentBufferSize);
        return false;
    }

    return startHost (errorMessage);
}

//==============================================================================
bool SandboxPluginNode::startHost (juce::String& errorMessage)
{
    stopHost();

    const juce::File pluginFile (pluginDescription.fileOrIdentifier);

    if (! pluginFile.exists())
    {
        errorMessage = "插件路径不存在：" + pluginFile.getFullPathName();
        return false;
    }

    // 单块预算取块时长的 75%，留出调度余量；超时即静音旁通，不阻塞音频。
    const double blockMs = 1000.0 * static_cast<double> (currentBufferSize) / currentSampleRate;

    sandbox::ClientOptions options;
    options.hostExecutable = std::wstring (hostExecutable.getFullPathName().toWideCharPointer());
    options.pluginPath     = std::wstring (pluginFile.getFullPathName().toWideCharPointer());
    options.sampleRate     = currentSampleRate;
    options.maxBlockSize   = kSandboxMaxBlockSize;
    options.timeoutMs      = static_cast<int> (juce::jlimit (2.0, 10.0, blockMs * 0.75));
    options.maxRestartAttempts = 3;

    std::wstring message;

    if (! client.start (options, message))
    {
        errorMessage = juce::String (message.c_str());
        running.store (false, std::memory_order_relaxed);
        return false;
    }

    running.store (true, std::memory_order_relaxed);
    crashNotified.store (false, std::memory_order_relaxed);
    return true;
}

void SandboxPluginNode::stopHost()
{
    if (running.exchange (false, std::memory_order_acq_rel))
        client.stop();
}

//==============================================================================
bool SandboxPluginNode::hasCrashed() const
{
    return client.hasFailedPermanently();
}

juce::String SandboxPluginNode::getCrashReason() const
{
    return client.hasFailedPermanently() ? TRANS ("沙箱宿主多次启动失败") : juce::String();
}

//==============================================================================
void SandboxPluginNode::setShutdownCompletionCallback (std::function<void()> callback)
{
    shutdownCompletionCallback = std::move (callback);
}

void SandboxPluginNode::shutdown()
{
    closeEditorWindow();

    // 旁路挂起时实例已不存在，但状态仍需在关闭前保留给会话。
    if (running.load (std::memory_order_relaxed) && ! client.hasFailedPermanently()
        && suspendedState.getSize() == 0)
    {
        std::vector<std::uint8_t> state;

        if (client.saveState (state) && ! state.empty())
            suspendedState.replaceAll (state.data(), state.size());
    }

    stopHost();

    auto callback = std::move (shutdownCompletionCallback);
    shutdownCompletionCallback = nullptr;

    if (callback != nullptr)
        juce::MessageManager::callAsync (std::move (callback));
}

//==============================================================================
void SandboxPluginNode::setProcessingSuspended (bool shouldSuspend)
{
    if (shouldSuspend)
    {
        if (! running.load (std::memory_order_relaxed))
            return;

        closeEditorWindow();

        juce::MemoryBlock state;
        std::vector<std::uint8_t> bytes;

        if (client.saveState (bytes) && ! bytes.empty())
            state.replaceAll (bytes.data(), bytes.size());

        suspendedState = state;
        stopHost();
        return;
    }

    if (running.load (std::memory_order_relaxed))
        return;

    juce::String error;

    if (! startHost (error))
    {
        lastError = error;
        juce::Logger::writeToLog ("SandboxPluginNode: 恢复沙箱失败：" + error);
        return;
    }

    if (suspendedState.getSize() > 0)
    {
        const auto* data = static_cast<const std::uint8_t*> (suspendedState.getData());
        std::vector<std::uint8_t> bytes (data, data + suspendedState.getSize());
        client.loadState (bytes);
        suspendedState.reset();
    }
}

//==============================================================================
void SandboxPluginNode::prepareToPlay (double sampleRate, int samplesPerBlockExpected)
{
    const double newSampleRate = sampleRate > 1.0 ? sampleRate : currentSampleRate;
    const int newBufferSize = juce::jmax (1, samplesPerBlockExpected);

    const bool sampleRateChanged = std::abs (newSampleRate - currentSampleRate) > 1.0;

    currentSampleRate = newSampleRate;
    currentBufferSize = newBufferSize;

    // 宿主是按启动时的采样率创建的，只在采样率真正变化时重载。
    if (sampleRateChanged && running.load (std::memory_order_relaxed))
    {
        juce::String error;

        if (! startHost (error))
            juce::Logger::writeToLog ("SandboxPluginNode: 采样率切换失败：" + error);
    }
}

void SandboxPluginNode::releaseResources()
{
    // 宿主生命周期与节点一致：这里不销毁，避免图重建期间反复启停进程。
}

//==============================================================================
void SandboxPluginNode::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    if (! running.load (std::memory_order_relaxed))
    {
        buffer.clear();
        return;
    }

    const int numSamples = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();

    if (numSamples <= 0)
        return;

    float* channels[2] = { nullptr, nullptr };

    if (numChannels >= 2)
    {
        channels[0] = buffer.getWritePointer (0);
        channels[1] = buffer.getWritePointer (1);
    }
    else if (numChannels == 1)
    {
        monoBuffer.setSize (2, numSamples, false, false, true);
        monoBuffer.copyFrom (0, 0, buffer, 0, 0, numSamples);
        monoBuffer.copyFrom (1, 0, buffer, 0, 0, numSamples);
        channels[0] = monoBuffer.getWritePointer (0);
        channels[1] = monoBuffer.getWritePointer (1);
    }
    else
    {
        buffer.clear();
        return;
    }

    const float* inputs[2] = { channels[0], channels[1] };
    float* outputs[2] = { channels[0], channels[1] };

    // 超时 / 崩溃 / 重启期间客户端会把静音写进 outputs，音频线程不会阻塞。
    const bool processed = client.process (inputs, outputs, numSamples);

    if (numChannels == 1)
        buffer.copyFrom (0, 0, monoBuffer, 0, 0, numSamples);
    else if (! processed)
        buffer.clear();

    // 用宿主上报的插件处理耗时估算负载（不含进程往返开销）。
    updateProcessingLoad (static_cast<double> (client.lastHostProcessUs()) / 1000000.0,
                          numSamples, currentSampleRate);

    if (client.hasFailedPermanently())
        notifyCrashed();
}

//==============================================================================
void SandboxPluginNode::notifyCrashed()
{
    if (crashNotified.exchange (true))
        return;

    // 节点销毁与回调都在消息线程，弱引用过期即放弃通知。
    std::weak_ptr<bool> weak = aliveToken;
    SandboxPluginNode* self = this;

    juce::MessageManager::callAsync ([weak, self]()
    {
        if (weak.expired())
            return;

        self->listeners.call ([self] (Listener& listener) { listener.pluginNodeCrashed (self); });
    });
}

//==============================================================================
void SandboxPluginNode::showEditorWindow (juce::Component* /*parent*/)
{
    if (! running.load (std::memory_order_relaxed))
        return;

    if (editorWindow != nullptr)
    {
        editorWindow->setVisible (true);
        editorWindow->toFront (true);
        return;
    }

    std::uint64_t windowHandle = 0;
    int width = 0;
    int height = 0;

    if (! client.openEditor (windowHandle, width, height, 5000))
    {
        juce::Logger::writeToLog ("SandboxPluginNode: 打开沙箱编辑器失败");
        return;
    }

    std::weak_ptr<bool> weak = aliveToken;
    SandboxPluginNode* self = this;

    editorWindow = std::make_unique<SandboxEditorWindow> (
        client, pluginName, width, height,
        [weak, self]()
        {
            if (weak.expired())
                return;

            juce::MessageManager::callAsync ([weak, self]()
            {
                if (! weak.expired())
                    self->closeEditorWindow();
            });
        });
}

void SandboxPluginNode::hideEditorWindow()
{
    closeEditorWindow();
}

void SandboxPluginNode::closeEditorWindow()
{
    if (editorWindow == nullptr)
        return;

    // 先让宿主销毁编辑器（同时解除跨进程父子关系），再销毁本窗口。
    client.closeEditor (2000);
    editorWindow.reset();
}

//==============================================================================
void SandboxPluginNode::getStateInformation (juce::MemoryBlock& destData)
{
    if (! running.load (std::memory_order_relaxed))
    {
        if (suspendedState.getSize() > 0)
            destData = suspendedState;

        return;
    }

    std::vector<std::uint8_t> state;

    if (client.saveState (state) && ! state.empty())
        destData.replaceAll (state.data(), state.size());
}

void SandboxPluginNode::setStateInformation (const void* data, int sizeInBytes)
{
    if (data == nullptr || sizeInBytes <= 0)
        return;

    if (! running.load (std::memory_order_relaxed))
    {
        suspendedState.setSize (static_cast<std::size_t> (sizeInBytes));
        std::memcpy (suspendedState.getData(), data, static_cast<std::size_t> (sizeInBytes));
        return;
    }

    const auto* bytes = static_cast<const std::uint8_t*> (data);

    if (! client.loadState (std::vector<std::uint8_t> (bytes, bytes + sizeInBytes)))
        juce::Logger::writeToLog ("SandboxPluginNode: 恢复插件状态失败");
}

//==============================================================================
bool SandboxPluginNode::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
           && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

} // namespace minimixer
