/*
  ==============================================================================

    LocalPluginNode.cpp

  ==============================================================================
*/

#include "LocalPluginNode.h"
#include "PluginEditorWindow.h"

#include <cstring>

namespace minimixer
{

//==============================================================================
namespace
{

/** 把沙箱宿主的 VST3 二进制容器转换为 JUCE VST3PluginState。 */
bool convertSandboxVst3StateToJuce (const void* data, int sizeInBytes,
                                    juce::MemoryBlock& converted)
{
    constexpr std::uint32_t expectedMagic = 0x33545356u; // 'VST3'
    constexpr std::uint32_t expectedVersion = 1;
    constexpr std::size_t headerSize = sizeof (std::uint32_t) * 4;

    if (data == nullptr || sizeInBytes < static_cast<int> (headerSize))
        return false;

    const auto* bytes = static_cast<const std::uint8_t*> (data);
    std::uint32_t magic = 0, version = 0, componentSize = 0, controllerSize = 0;
    std::memcpy (&magic, bytes, sizeof (magic));
    std::memcpy (&version, bytes + sizeof (std::uint32_t), sizeof (version));
    std::memcpy (&componentSize, bytes + sizeof (std::uint32_t) * 2, sizeof (componentSize));
    std::memcpy (&controllerSize, bytes + sizeof (std::uint32_t) * 3, sizeof (controllerSize));

    if (magic != expectedMagic || version != expectedVersion)
        return false;

    const auto remaining = static_cast<std::size_t> (sizeInBytes) - headerSize;

    if (componentSize > remaining
        || static_cast<std::size_t> (controllerSize) != remaining - componentSize)
        return false;

    const juce::MemoryBlock componentState (bytes + headerSize, componentSize);
    const juce::MemoryBlock controllerState (bytes + headerSize + componentSize, controllerSize);

    juce::XmlElement state ("VST3PluginState");
    state.createNewChildElement ("IComponent")->addTextElement (
        componentState.toBase64Encoding());

    if (controllerState.getSize() > 0)
        state.createNewChildElement ("IEditController")->addTextElement (
            controllerState.toBase64Encoding());

    converted.reset();
    juce::AudioProcessor::copyXmlToBinary (state, converted);
    return converted.getSize() > 0;
}

juce::AudioChannelSet channelSetFromCount (uint32_t numChannels)
{
    switch (numChannels)
    {
        case 0:  return juce::AudioChannelSet::disabled();
        case 1:  return juce::AudioChannelSet::mono();
        case 2:  return juce::AudioChannelSet::stereo();
        default: return juce::AudioChannelSet::discreteChannels (static_cast<int> (numChannels));
    }
}

} // anonymous namespace

//==============================================================================
LocalPluginNode::LocalPluginNode (const juce::PluginDescription& description)
    : PluginNode (juce::AudioProcessor::BusesProperties()
                      .withInput  ("Input",     juce::AudioChannelSet::stereo(), true)
                      // 第 2 条输入总线为侧链
                      .withInput  ("Sidechain", juce::AudioChannelSet::stereo(), true)
                      .withOutput ("Output",    juce::AudioChannelSet::stereo(), true)),
      pluginDescription (description),
      pluginName (description.name)
{
}

LocalPluginNode::~LocalPluginNode()
{
    shutdown();
}

//==============================================================================
bool LocalPluginNode::initialize (double sampleRate, int bufferSize, juce::String& errorMessage)
{
    shutdown();

    currentSampleRate = sampleRate;
    currentBufferSize = juce::jmax (1, bufferSize);

    if (! createPluginInstance (errorMessage))
        return false;

    prepareToPlay (currentSampleRate, currentBufferSize);
    return true;
}

//==============================================================================
bool LocalPluginNode::createPluginInstance (juce::String& errorMessage)
{
    juce::AudioPluginFormatManager formatManager;
    juce::addDefaultFormatsToManager (formatManager);

    juce::AudioPluginFormat* format = nullptr;

    for (int i = 0; i < formatManager.getNumFormats(); ++i)
    {
        auto* candidate = formatManager.getFormat (i);

        if (candidate != nullptr
            && candidate->getName() == pluginDescription.pluginFormatName)
        {
            format = candidate;
            break;
        }
    }

    if (format == nullptr)
    {
        errorMessage = "不支持的插件格式: " + pluginDescription.pluginFormatName;
        return false;
    }

    juce::String instanceError;
    plugin = format->createInstanceFromDescription (pluginDescription,
                                                    currentSampleRate,
                                                    currentBufferSize,
                                                    instanceError);

    // 外壳插件防护：以插件自报名称校验，不符则重建一次。
    if (plugin != nullptr
        && plugin->getName() != pluginDescription.name
        && plugin->getName().isNotEmpty())
    {
        juce::Logger::writeToLog ("VST3 shell mismatch (in-process): requested="
                                  + pluginDescription.name + " got=" + plugin->getName()
                                  + ", retrying once");
        plugin.reset();

        instanceError.clear();
        plugin = format->createInstanceFromDescription (pluginDescription,
                                                        currentSampleRate,
                                                        currentBufferSize,
                                                        instanceError);
    }

    if (plugin == nullptr)
    {
        errorMessage = "创建插件实例失败: " + instanceError;
        return false;
    }

    plugin->enableAllBuses();
    detectedSidechainBusIndex = findSidechainInputBusIndex();

    juce::String layoutError;

    if (! setChannelLayout (2, 2, layoutError))
    {
        // 保持默认总线布局，仍允许插件运行
        juce::Logger::writeToLog ("LocalPluginNode: setChannelLayout failed: " + layoutError);
    }

    return true;
}

//==============================================================================
void LocalPluginNode::setShutdownCompletionCallback (std::function<void()> callback)
{
    shutdownCompletionCallback = std::move (callback);
}

//==============================================================================
void LocalPluginNode::shutdown()
{
    // 必须先销毁编辑器，再销毁插件实例（VST3 要求编辑器先于实例释放）。
    closeEditorWindow();

    if (plugin != nullptr)
    {
        plugin->releaseResources();
        plugin.reset();
    }

    detectedSidechainBusIndex = -1;
    sidechainBusIndex = -1;
    processingSuspended.store (false);
    suspendedState.reset();
    tempBuffer.setSize (0, 0);
    setLatencySamples (0);

    auto callback = std::move (shutdownCompletionCallback);
    shutdownCompletionCallback = nullptr;

    if (callback != nullptr)
        juce::MessageManager::callAsync (std::move (callback));
}

//==============================================================================
void LocalPluginNode::setProcessingSuspended (bool shouldSuspend)
{
    // 与音频图渲染共用同一把 callback lock：持有期间 processBlock 不会被调用，
    // 因此可以安全地保存状态、销毁或重新创建插件实例。
    const juce::ScopedLock sl (getCallbackLock());

    if (shouldSuspend)
    {
        if (plugin == nullptr || processingSuspended.load())
            return;

        processingSuspended.store (true);
        closeEditorWindow();

        suspendedState.reset();
        plugin->getStateInformation (suspendedState);
        plugin->suspendProcessing (true);
        plugin->releaseResources();

        // 仅 releaseResources 不足以保证插件释放内存，销毁实例才会执行完整清理。
        plugin.reset();
        tempBuffer.setSize (0, 0);
        setLatencySamples (0);
        return;
    }

    if (plugin != nullptr && ! processingSuspended.load())
        return;

    juce::String error;

    if (! createPluginInstance (error))
    {
        processingSuspended.store (true);
        juce::Logger::writeToLog ("Failed to restore bypassed plugin '" + pluginName + "': " + error);
        return;
    }

    processingSuspended.store (false);
    prepareToPlay (currentSampleRate, currentBufferSize);

    if (suspendedState.getSize() > 0)
        setStateInformation (suspendedState.getData(), static_cast<int> (suspendedState.getSize()));

    suspendedState.reset();
}

//==============================================================================
void LocalPluginNode::prepareToPlay (double sampleRate, int samplesPerBlockExpected)
{
    currentSampleRate = sampleRate;
    currentBufferSize = juce::jmax (1, samplesPerBlockExpected);

    if (plugin == nullptr)
    {
        setLatencySamples (0);
        return;
    }

    // 旁路挂起期间不重新分配 DSP 资源；恢复时使用这里记录的最新音频配置。
    if (processingSuspended.load())
    {
        plugin->releaseResources();
        tempBuffer.setSize (0, 0);
        setLatencySamples (plugin->getLatencySamples());
        return;
    }

    plugin->prepareToPlay (sampleRate, currentBufferSize);

    const int processChannels = juce::jmax (1, juce::jmax (plugin->getTotalNumInputChannels(),
                                                           plugin->getTotalNumOutputChannels()));
    ensureTempBuffer (processChannels, currentBufferSize);

    setLatencySamples (plugin->getLatencySamples());
}

//==============================================================================
void LocalPluginNode::releaseResources()
{
    if (plugin != nullptr)
        plugin->releaseResources();

    tempBuffer.setSize (0, 0);
}

//==============================================================================
void LocalPluginNode::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
{
    if (plugin == nullptr)
    {
        buffer.clear();
        return;
    }

    const int numSamples = buffer.getNumSamples();

    if (numSamples <= 0)
        return;

    const int pluginIn  = plugin->getTotalNumInputChannels();
    const int pluginOut = plugin->getTotalNumOutputChannels();

    if (pluginIn <= 0 || pluginOut <= 0)
    {
        buffer.clear();
        return;
    }

    const int bufferChannels = buffer.getNumChannels();
    const int processChannels = juce::jmax (pluginIn, pluginOut);

    ensureTempBuffer (processChannels, numSamples);

    juce::AudioBuffer<float> temp (tempBuffer.getArrayOfWritePointers(),
                                   processChannels, numSamples);
    temp.clear();

    // 1. 主输入：节点缓冲 0/1 → 插件输入总线 0
    {
        auto mainBusBuffer = plugin->getBusBuffer (temp, true, 0);
        const int mainChannels = mainBusBuffer.getNumChannels();

        if (mainChannels == 1 && bufferChannels >= 2)
        {
            // mono-in 插件：立体声取平均降混为单声道，避免同相信号叠加后增加 6 dB。
            const float* left  = buffer.getReadPointer (0);
            const float* right = buffer.getReadPointer (1);
            auto* mono = mainBusBuffer.getWritePointer (0);

            for (int i = 0; i < numSamples; ++i)
                mono[i] = 0.5f * (left[i] + right[i]);
        }
        else
        {
            const int n = juce::jmin (mainChannels, juce::jmin (2, bufferChannels));

            for (int ch = 0; ch < n; ++ch)
                mainBusBuffer.copyFrom (ch, 0, buffer, ch, 0, numSamples);
        }
    }

    // 2. 侧链：节点缓冲 2/3 → 插件侧链总线
    if (sidechainBusIndex > 0 && bufferChannels > 2)
    {
        auto sidechainBuffer = plugin->getBusBuffer (temp, true, sidechainBusIndex);
        const int sideChannels = sidechainBuffer.getNumChannels();
        const int available = juce::jmin (2, bufferChannels - 2);

        for (int ch = 0; ch < sideChannels; ++ch)
        {
            if (ch < available)
                sidechainBuffer.copyFrom (ch, 0, buffer, 2 + ch, 0, numSamples);
            else
                sidechainBuffer.clear (ch, 0, numSamples);
        }
    }

    // 3. 处理
    const auto processStartTicks = juce::Time::getHighResolutionTicks();
    plugin->processBlock (temp, midiMessages);

    // 插件可在前瞻等参数改变后更新延迟，及时同步给音频图。
    if (getLatencySamples() != plugin->getLatencySamples())
        setLatencySamples (plugin->getLatencySamples());

    updateProcessingLoad (juce::Time::highResolutionTicksToSeconds (
                              juce::Time::getHighResolutionTicks() - processStartTicks),
                          numSamples, currentSampleRate);

    // 4. 输出：插件输出总线 0 → 节点缓冲 0/1
    {
        auto outputBusBuffer = plugin->getBusBuffer (temp, false, 0);
        const int outChannels = outputBusBuffer.getNumChannels();
        const int n = juce::jmin (outChannels, juce::jmin (2, bufferChannels));

        for (int ch = 0; ch < n; ++ch)
            buffer.copyFrom (ch, 0, outputBusBuffer, ch, 0, numSamples);

        // mono-out 插件：复制到第二个输出通道
        if (outChannels == 1 && bufferChannels >= 2)
            buffer.copyFrom (1, 0, outputBusBuffer, 0, 0, numSamples);
    }
}

//==============================================================================
double LocalPluginNode::getTailLengthSeconds() const
{
    return plugin != nullptr ? plugin->getTailLengthSeconds() : 0.0;
}

//==============================================================================
void LocalPluginNode::getStateInformation (juce::MemoryBlock& destData)
{
    if (plugin != nullptr)
        plugin->getStateInformation (destData);
    else if (processingSuspended.load())
        destData = suspendedState;
}

//==============================================================================
void LocalPluginNode::setStateInformation (const void* data, int sizeInBytes)
{
    if (data == nullptr || sizeInBytes <= 0)
        return;

    // 沙箱与进程内预设互通：沙箱保存的是原生 VST3 容器，JUCE 插件需要 XML 状态。
    juce::MemoryBlock convertedState;

    if (convertSandboxVst3StateToJuce (data, sizeInBytes, convertedState))
    {
        data = convertedState.getData();
        sizeInBytes = static_cast<int> (convertedState.getSize());
    }

    if (plugin != nullptr)
    {
        plugin->setStateInformation (data, sizeInBytes);

        // 部分插件恢复状态后会改变自身延迟（如线性相位模式），同步给音频图
        setLatencySamples (plugin->getLatencySamples());
    }
    else if (processingSuspended.load())
    {
        suspendedState.reset();
        suspendedState.copyFrom (data, 0, sizeInBytes);
    }
}

//==============================================================================
bool LocalPluginNode::isBusesLayoutSupported (const BusesLayout& layouts) const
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

//==============================================================================
int LocalPluginNode::findSidechainInputBusIndex() const
{
    if (plugin == nullptr)
        return -1;

    for (int i = 1; i < plugin->getBusCount (true); ++i)
    {
        if (auto* bus = plugin->getBus (true, i))
        {
            const auto name = bus->getName();

            if (name.containsIgnoreCase ("side") || name.containsIgnoreCase ("aux"))
                return i;
        }
    }

    return -1;
}

//==============================================================================
bool LocalPluginNode::setChannelLayout (uint32_t numInputs, uint32_t numOutputs,
                                        juce::String& error)
{
    if (plugin == nullptr)
    {
        error = "插件未加载";
        return false;
    }

    juce::AudioProcessor::BusesLayout layout;
    const auto mainInputSet  = channelSetFromCount (numInputs);
    const auto mainOutputSet = channelSetFromCount (numOutputs);

    const int numInputBuses  = plugin->getBusCount (true);
    const int numOutputBuses = plugin->getBusCount (false);

    for (int i = 0; i < numInputBuses; ++i)
        layout.inputBuses.add (i == 0 ? mainInputSet : juce::AudioChannelSet::disabled());

    for (int i = 0; i < numOutputBuses; ++i)
        layout.outputBuses.add (i == 0 ? mainOutputSet : juce::AudioChannelSet::disabled());

    const bool trySidechain = detectedSidechainBusIndex > 0
                              && detectedSidechainBusIndex < numInputBuses;

    if (trySidechain)
        layout.inputBuses.set (detectedSidechainBusIndex, juce::AudioChannelSet::stereo());

    sidechainBusIndex = -1;

    if (plugin->setBusesLayout (layout))
    {
        if (trySidechain)
        {
            auto* bus = plugin->getBus (true, detectedSidechainBusIndex);

            if (bus != nullptr && bus->getNumberOfChannels() > 0)
                sidechainBusIndex = detectedSidechainBusIndex;
        }
    }
    else if (trySidechain)
    {
        // 该插件不允许同时启用侧链总线：关闭后按原布局重试
        layout.inputBuses.set (detectedSidechainBusIndex, juce::AudioChannelSet::disabled());

        if (! plugin->setBusesLayout (layout))
        {
            error = "插件不支持所需的通道布局";
            return false;
        }
    }
    else
    {
        error = "插件不支持所需的通道布局";
        return false;
    }

    return true;
}

//==============================================================================
void LocalPluginNode::ensureTempBuffer (int numChannels, int numSamples)
{
    if (tempBuffer.getNumChannels() < numChannels || tempBuffer.getNumSamples() < numSamples)
        tempBuffer.setSize (numChannels, numSamples, false, false, true);
}

//==============================================================================
void LocalPluginNode::showEditorWindow (juce::Component* /*parent*/)
{
    if (plugin == nullptr || ! plugin->hasEditor())
        return;

    if (editorWindow != nullptr)
    {
        editorWindow->setVisible (true);
        editorWindow->toFront (true);
        return;
    }

    editorWindow = std::make_unique<PluginEditorWindow> (plugin.get(), pluginName);
    editorWindow->setVisible (true);
}

//==============================================================================
void LocalPluginNode::hideEditorWindow()
{
    closeEditorWindow();
}

//==============================================================================
void LocalPluginNode::closeEditorWindow()
{
    editorWindow.reset();
}

} // namespace minimixer
