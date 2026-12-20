/*
  ==============================================================================

    SandboxPluginNode.cpp

  ==============================================================================
*/

#include "SandboxPluginNode.h"
#include "../Settings/AppSettings.h"

#include <cmath>
#include <cstring>

namespace minimixer
{

//==============================================================================
namespace
{

using sandbox::SandboxClient;

/** 沙箱诊断日志：写入主程序同目录，便于排查插件在沙箱中的加载问题。 */
void appendSandboxLog (const juce::String& text)
{
    const auto file = juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                          .getParentDirectory().getChildFile ("MiniMixerSandbox.log");
    file.appendText (juce::Time::getCurrentTime().toString (true, true) + "  " + text + "\n");
}

constexpr int kSandboxMaxBlockSize = sandbox::kMaxBlockSize; // 协议里每个槽的固定容量

constexpr std::uint32_t kSandboxStateMagic = 0x33545356u; // 'VST3'

/** 把旧会话里的 JUCE VST3 状态（<VST3PluginState> XML）转换为宿主使用的二进制容器。
    沙箱启用前的会话保存的是 JUCE 格式，直接交给宿主会因魔数不匹配而恢复失败。 */
bool convertLegacyVst3State (const void* data, int sizeInBytes, std::vector<std::uint8_t>& converted)
{
    if (data == nullptr || sizeInBytes < static_cast<int> (sizeof (std::uint32_t)))
        return false;

    std::uint32_t magic = 0;
    std::memcpy (&magic, data, sizeof (magic));

    if (magic == kSandboxStateMagic)
        return false; // 已是沙箱容器

    auto xml = juce::AudioProcessor::getXmlFromBinary (data, sizeInBytes);

    if (xml == nullptr || xml->getTagName() != "VST3PluginState")
        return false;

    juce::MemoryBlock componentState;
    juce::MemoryBlock controllerState;

    if (auto* element = xml->getChildByName ("IComponent"))
        componentState.fromBase64Encoding (element->getAllSubText());

    if (auto* element = xml->getChildByName ("IEditController"))
        controllerState.fromBase64Encoding (element->getAllSubText());

    converted.clear();

    auto appendUint32 = [&converted] (std::uint32_t value)
    {
        const auto offset = converted.size();
        converted.resize (offset + sizeof (value));
        std::memcpy (converted.data() + offset, &value, sizeof (value));
    };

    appendUint32 (kSandboxStateMagic);
    appendUint32 (1);
    appendUint32 (static_cast<std::uint32_t> (componentState.getSize()));
    appendUint32 (static_cast<std::uint32_t> (controllerState.getSize()));

    if (componentState.getSize() > 0)
    {
        const auto* start = static_cast<const std::uint8_t*> (componentState.getData());
        converted.insert (converted.end(), start, start + componentState.getSize());
    }

    if (controllerState.getSize() > 0)
    {
        const auto* start = static_cast<const std::uint8_t*> (controllerState.getData());
        converted.insert (converted.end(), start, start + controllerState.getSize());
    }

    return true;
}

} // anonymous namespace

//==============================================================================
SandboxPluginNode::SandboxPluginNode (const juce::PluginDescription& description)
    : PluginNode (juce::AudioProcessor::BusesProperties()
                      .withInput  ("Input",     juce::AudioChannelSet::stereo(), true)
                      // 第 2 条输入总线为侧链，与进程内节点保持一致
                      .withInput  ("Sidechain", juce::AudioChannelSet::stereo(), true)
                      .withOutput ("Output",    juce::AudioChannelSet::stereo(), true)),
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
bool SandboxPluginNode::isEnabled()
{
    static const bool requestedByEnvironment =
        juce::SystemStats::getEnvironmentVariable ("MINIMIXER_SANDBOX", {}) == "1";

    return requestedByEnvironment || AppSettings::getInstance().getSandboxPlugins();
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
        errorMessage = TRANS ("未找到沙箱宿主：") + hostExecutable.getFullPathName();
        return false;
    }

    if (currentBufferSize > kSandboxMaxBlockSize)
    {
        errorMessage = TRANS ("沙箱原型仅支持不超过 ") + juce::String (kSandboxMaxBlockSize)
                       + TRANS (" 样本的音频块，当前缓冲为 ") + juce::String (currentBufferSize);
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
        errorMessage = TRANS ("插件路径不存在：") + pluginFile.getFullPathName();
        return false;
    }

    // 单块预算取块时长的 75%，重插件由客户端按实测耗时动态放宽；超时即静音旁通，不阻塞音频。
    const double blockMs = 1000.0 * static_cast<double> (currentBufferSize) / currentSampleRate;

    sandbox::ClientOptions options;
    options.hostExecutable = std::wstring (hostExecutable.getFullPathName().toWideCharPointer());
    options.pluginPath     = std::wstring (pluginFile.getFullPathName().toWideCharPointer());
    // 外壳类插件（WaveShell 等）一个文件里包含多个类，必须把目标类名带过去，
    // 否则宿主只能加载外壳里的第一个类，导致加载错误或失败。
    options.pluginClassName = std::wstring (pluginDescription.name.toWideCharPointer());
    options.pluginDisplayName = options.pluginClassName;
    options.sampleRate     = currentSampleRate;
    options.maxBlockSize   = kSandboxMaxBlockSize;
    options.timeoutMs      = static_cast<int> (juce::jlimit (3.0, 20.0, blockMs * 0.75));
    options.maxRestartAttempts = 3;

    std::wstring message;

    if (! client.start (options, message))
    {
        errorMessage = juce::String (message.c_str());
        running.store (false, std::memory_order_relaxed);
        appendSandboxLog (TRANS ("沙箱启动失败 [") + pluginDescription.name + "]：" + errorMessage);
        return false;
    }

    running.store (true, std::memory_order_relaxed);
    crashNotified.store (false, std::memory_order_relaxed);
    appendSandboxLog (TRANS ("沙箱启动成功 [") + pluginDescription.name + TRANS ("] 缓冲 ")
                          + juce::String (currentBufferSize) + TRANS (" 采样 ")
                          + juce::String (currentSampleRate) + TRANS (" Hz 超时 ")
                          + juce::String (options.timeoutMs) + " ms");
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
        juce::Logger::writeToLog (TRANS ("SandboxPluginNode: 恢复沙箱失败：") + error);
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
            juce::Logger::writeToLog (TRANS ("SandboxPluginNode: 采样率切换失败：") + error);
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

    // 侧链来自插件节点的第 2 条输入总线（通道 2/3），由音频图在配置侧链时连接。
    const float* sidechain[2] = { nullptr, nullptr };

    if (numChannels >= 4)
    {
        sidechain[0] = buffer.getReadPointer (2);
        sidechain[1] = buffer.getReadPointer (3);
    }

    // 超时 / 崩溃 / 重启期间客户端会把静音写进 outputs，音频线程不会阻塞。
    const bool processed = client.process (inputs, sidechain, outputs, numSamples);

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

    appendSandboxLog (TRANS ("沙箱插件永久失败 [") + pluginDescription.name + "]："
                          + getCrashReason());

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

    if (editorOpening.exchange (true))
        return;

    // 编辑器以宿主进程内的独立窗口显示。
    // 跨进程 SetParent 在 Windows 上会因 DPI/权限限制失败（错误 5/87/1400），
    // 因此不再尝试把宿主窗口嵌入主程序窗口。
    // 宿主创建插件 UI 可能耗时数秒（UAD / iZotope 的 WebView），
    // 走非阻塞控制请求 + 轮询，避免冻结消息线程。
    if (! client.beginOpenEditor())
    {
        editorOpening.store (false);
        appendSandboxLog (TRANS ("打开沙箱编辑器失败（请求发送失败）[") + pluginDescription.name + "]");
        return;
    }

    pollEditorOpen (0);
}

void SandboxPluginNode::pollEditorOpen (int attempt)
{
    std::weak_ptr<bool> weak = aliveToken;
    SandboxPluginNode* self = this;

    juce::Timer::callAfterDelay (50, [weak, self, attempt]()
    {
        if (weak.expired())
            return;

        std::uint64_t windowHandle = 0;
        int width = 0;
        int height = 0;
        bool finished = false;
        const bool opened = self->client.pollOpenEditorResult (windowHandle, width, height, finished);

        if (! finished)
        {
            if (attempt < 600) // 最长等待 30 秒
            {
                self->pollEditorOpen (attempt + 1);
            }
            else
            {
                self->editorOpening.store (false);
                appendSandboxLog (TRANS ("打开沙箱编辑器超时 [") + self->pluginDescription.name + "]");
            }
            return;
        }

        self->editorOpening.store (false);

        if (! opened)
        {
            juce::Logger::writeToLog ("SandboxPluginNode: 打开沙箱编辑器失败");
            appendSandboxLog (TRANS ("打开沙箱编辑器失败 [") + self->pluginDescription.name + "]");
            return;
        }

        appendSandboxLog (TRANS ("编辑器已打开 [") + self->pluginDescription.name + "] "
                              + juce::String (width) + "x" + juce::String (height));
    });
}

void SandboxPluginNode::hideEditorWindow()
{
    closeEditorWindow();
}

void SandboxPluginNode::closeEditorWindow()
{
    if (! running.load (std::memory_order_relaxed))
        return;

    // 让宿主销毁编辑器窗口与其视图。
    client.closeEditor (2000);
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

    const auto* bytes = static_cast<const std::uint8_t*> (data);
    std::vector<std::uint8_t> payload (bytes, bytes + sizeInBytes);

    // 兼容旧会话：沙箱启用前保存的是 JUCE 的 VST3 状态 XML。
    if (convertLegacyVst3State (data, sizeInBytes, payload))
        appendSandboxLog (TRANS ("已转换旧格式插件状态 [") + pluginDescription.name + "] "
                              + juce::String (sizeInBytes) + TRANS (" 字节"));

    if (! running.load (std::memory_order_relaxed))
    {
        suspendedState.setSize (payload.size());
        std::memcpy (suspendedState.getData(), payload.data(), payload.size());
        return;
    }

    const bool restored = client.loadState (payload);
    if (! restored)
        juce::Logger::writeToLog ("SandboxPluginNode: 恢复插件状态失败");

    appendSandboxLog (TRANS ("恢复插件状态 [") + pluginDescription.name + "] "
                          + juce::String (static_cast<int> (payload.size())) + TRANS (" 字节 ")
                          + (restored ? TRANS ("成功") : TRANS ("失败")));
}

//==============================================================================
bool SandboxPluginNode::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    if (layouts.getMainInputChannelSet()  != juce::AudioChannelSet::stereo())
        return false;

    if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
        return false;

    // 第 2 条输入总线为侧链：允许启用（立体声）或禁用
    const auto& inputBuses = layouts.inputBuses;

    if (inputBuses.size() > 1)
    {
        const auto& sidechain = inputBuses.getReference (1);

        if (! sidechain.isDisabled() && sidechain != juce::AudioChannelSet::stereo())
            return false;
    }

    return true;
}

} // namespace minimixer
