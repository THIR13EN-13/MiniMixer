#include "MainComponent.h"
#include "Plugin/PluginRegistry.h"
#include "Plugin/StudioOneImporter.h"
#include "Plugin/PluginArchitecture.h"
#include "Plugin/LocalPluginNode.h"
#if JUCE_WINDOWS
#include "Plugin/SandboxPluginNode.h"
#endif
#include "Plugin/PluginSelectorComponent.h"
#include "Settings/AppSettings.h"
#include "Settings/VirtualAudioDriver.h"
#include "Components/SlideToConfirmComponent.h"
#include "Components/TracksSettingsComponent.h"
#include "Components/RecordingPanelComponent.h"
#include "Components/PluginMonitorWindow.h"
#include "Recording/RecordTapProcessor.h"
#include "Recording/PlaybackProcessor.h"

#include <algorithm>
#include <mutex>

namespace minimixer
{

//==============================================================================
/** 沙箱诊断日志：写入主程序同目录，便于排查插件在沙箱中的加载/崩溃问题。 */
void appendSandboxLog (const juce::String& text)
{
    const auto file = juce::File::getSpecialLocation (juce::File::currentExecutableFile)
                          .getParentDirectory().getChildFile ("MiniMixerSandbox.log");
    file.appendText (juce::Time::getCurrentTime().toString (true, true) + "  " + text + "\n");
}

//==============================================================================
/** 单个插件槽位的异步加载结果（后台线程 → 消息线程）。 */
struct PluginLoadOutcome
{
    uint64_t generation = 0;                 // 发起加载时的槽位代数
    int trackIndex = -1;                     // 目标轨道
    int slotIndex = -1;                      // 目标槽位
    bool ok = false;
    juce::String error;
    std::unique_ptr<PluginNode> bridge;      // 成功时为已初始化的进程内节点
    juce::PluginDescription description;     // 完成时更新 slotStates 用
    std::optional<PluginSlotState> stateToRestore;
    SlotBypassPolicy bypassPolicy = SlotBypassPolicy::existingBehavior;
};

/** 单个插件槽位的共享加载状态。 */
struct PluginLoadSlot
{
    std::mutex mutex;
    uint64_t generation = 0;                  // 每次新加载/取消递增，作废在途任务
    bool pending = false;
    std::unique_ptr<PluginLoadOutcome> outcome;
};

//==============================================================================
/** 插件槽位的显示名称：优先使用用户自定义名称。 */
static juce::String pluginSlotDisplayName (const PluginSlotState& state)
{
    return state.customName.isNotEmpty() ? state.customName : state.pluginName;
}

//==============================================================================
struct DeviceOutputPair
{
    int channelOffset = 0;
    juce::String label;
};

static juce::String makeStereoPairLabel (const juce::String& a, const juce::String& b)
{
    auto splitTrailingNumber = [] (const juce::String& text, juce::String& head, int& number)
    {
        int i = text.length();

        while (i > 0 && juce::CharacterFunctions::isDigit (text[i - 1]))
            --i;

        if (i == text.length())
            return false;

        head = text.substring (0, i);
        number = text.substring (i).getIntValue();
        return true;
    };

    juce::String headA, headB;
    int numA = 0, numB = 0;

    if (splitTrailingNumber (a, headA, numA)
        && splitTrailingNumber (b, headB, numB)
        && headA == headB && numB == numA + 1)
        return headA + juce::String (numA) + "/" + juce::String (numB);

    return a + " + " + b + TRANS ("（立体声）");
}

static std::vector<DeviceOutputPair> getDeviceOutputPairs (juce::AudioDeviceManager& manager,
                                                           int activeOutputChannels)
{
    std::vector<DeviceOutputPair> pairs;
    auto* device = manager.getCurrentAudioDevice();

    if (device == nullptr)
        return pairs;

    const auto names = device->getOutputChannelNames();
    auto nameAt = [&names] (int index)
    {
        return juce::isPositiveAndBelow (index, names.size())
                   ? names[index]
                   : juce::String (TRANS ("输出 ")) + juce::String (index + 1);
    };

    for (int offset = 0; offset + 1 < activeOutputChannels; offset += 2)
        pairs.push_back ({ offset, makeStereoPairLabel (nameAt (offset), nameAt (offset + 1)) });

    return pairs;
}

static bool isLegacyBundledPluginIdentifier (const juce::String& identifier)
{
    return identifier == "minixer.tonegenerator" || identifier == "minixer.limiter";
}

/** 把旧内置节点的 XML 二进制状态包装为 VST3 控制器状态。 */
static juce::MemoryBlock makeLegacyVst3ControllerState (const juce::MemoryBlock& legacyState)
{
    juce::MemoryBlock result;

    if (legacyState.getSize() == 0)
        return result;

    juce::XmlElement state ("VST3PluginState");
    state.createNewChildElement ("IEditController")->addTextElement (legacyState.toBase64Encoding());
    juce::AudioProcessor::copyXmlToBinary (state, result);
    return result;
}

//==============================================================================
MonoToStereoProcessor::MonoToStereoProcessor()
    : juce::AudioProcessor (juce::AudioProcessor::BusesProperties()
                                .withInput  ("Input",  juce::AudioChannelSet::mono(), true)
                                .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
{
}

void MonoToStereoProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midiMessages*/)
{
    auto numChannels = buffer.getNumChannels();
    auto numSamples = buffer.getNumSamples();

    if (numChannels >= 2 && numSamples > 0)
    {
        // 仅当输入总线实际为单声道、输出为立体声时才上混；
        // 立体声输入时保持原样，避免覆盖右声道。
        if (getBus (true, 0)->getNumberOfChannels() == 1)
            buffer.copyFrom (1, 0, buffer.getReadPointer (0), numSamples);
    }
}

bool MonoToStereoProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    // 仅支持单声道输入、立体声输出，或立体声输入/输出
    if (layouts.getMainOutputChannelSet() != juce::AudioChannelSet::mono()
        && layouts.getMainOutputChannelSet() != juce::AudioChannelSet::stereo())
        return false;

    if (layouts.getMainInputChannelSet() == juce::AudioChannelSet::mono()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo())
        return true;

    if (layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo())
        return true;

    return false;
}

//==============================================================================
StereoToMonoProcessor::StereoToMonoProcessor()
    : juce::AudioProcessor (juce::AudioProcessor::BusesProperties()
                                .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                                .withOutput ("Output", juce::AudioChannelSet::mono(), true))
{
}

void StereoToMonoProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midiMessages*/)
{
    auto numChannels = buffer.getNumChannels();
    auto numSamples = buffer.getNumSamples();

    if (numChannels >= 2 && numSamples > 0)
    {
        // 立体声下混为单声道：L+R 求和写入通道 0（0dB 不缩放，
        // 与 mono-in 插件的求和方式保持一致）。输出总线为 mono，下游只取通道 0。
        const float* left  = buffer.getReadPointer (0);
        const float* right = buffer.getReadPointer (1);
        auto* mono = buffer.getWritePointer (0);

        for (int i = 0; i < numSamples; ++i)
            mono[i] = left[i] + right[i];
    }
}

bool StereoToMonoProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    // 仅支持 mono 或 stereo 输入 + 单声道输出
    return layouts.getMainOutputChannelSet() == juce::AudioChannelSet::mono()
        && (layouts.getMainInputChannelSet() == juce::AudioChannelSet::mono()
            || layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo());
}

//==============================================================================
InputTrimProcessor::InputTrimProcessor()
{
    // 默认总线：立体声输入/立体声输出
    setBusesLayout (juce::AudioProcessor::BusesLayout {
        { juce::AudioChannelSet::stereo() },
        { juce::AudioChannelSet::stereo() }
    });
}

void InputTrimProcessor::setTrimDb (float trimDb)
{
    trimGain.set (juce::Decibels::decibelsToGain (trimDb, -144.0f));
}

void InputTrimProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midiMessages*/)
{
    auto gain = trimGain.get();
    buffer.applyGain (gain);
}

bool InputTrimProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return (layouts.getMainInputChannelSet() == juce::AudioChannelSet::mono()
            || layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo())
        && (layouts.getMainOutputChannelSet() == juce::AudioChannelSet::mono()
            || layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo());
}

//==============================================================================
struct LatencyCompensationProcessor::DelayState
{
    DelayState (int numChannels, int newCapacity)
        : delayBuffer (numChannels, newCapacity), capacity (newCapacity)
    {
        jassert (juce::isPowerOfTwo (capacity));
        delayBuffer.clear();
    }

    juce::AudioBuffer<float> delayBuffer;
    int capacity = 0;
    int writePosition = 0;
};

LatencyCompensationProcessor::LatencyCompensationProcessor()
    : juce::AudioProcessor (juce::AudioProcessor::BusesProperties()
                                .withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                                .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
{
}

void LatencyCompensationProcessor::prepareToPlay (double /*sampleRate*/,
                                                  int maximumExpectedSamplesPerBlock)
{
    initialBufferSize = juce::nextPowerOfTwo (juce::jmax (1024, maximumExpectedSamplesPerBlock * 2));

    const int requestedDelay = delaySamples.load (std::memory_order_acquire);
    const int capacity = requestedDelay > 0
                             ? juce::nextPowerOfTwo (juce::jmax (initialBufferSize, requestedDelay + 1))
                             : initialBufferSize;

    currentState.store (nullptr, std::memory_order_release);
    states.clear();

    auto state = std::make_unique<DelayState> (juce::jmax (2, getTotalNumOutputChannels()), capacity);
    currentState.store (state.get(), std::memory_order_release);
    states.push_back (std::move (state));
}

void LatencyCompensationProcessor::releaseResources()
{
    currentState.store (nullptr, std::memory_order_release);
    states.clear();
}

void LatencyCompensationProcessor::setDelaySamples (int newDelaySamples)
{
    newDelaySamples = juce::jmax (0, newDelaySamples);

    if (delaySamples.load (std::memory_order_relaxed) == newDelaySamples)
        return;

    auto* state = currentState.load (std::memory_order_acquire);

    if (newDelaySamples > 0 && (state == nullptr || newDelaySamples >= state->capacity))
    {
        const int capacity = juce::nextPowerOfTwo (juce::jmax (initialBufferSize, newDelaySamples + 1));
        auto newState = std::make_unique<DelayState> (juce::jmax (2, getTotalNumOutputChannels()), capacity);

        // 先发布足够大的缓冲区，再发布新延迟；旧缓冲区由 states 保留，
        // 即使音频线程正在读取也无需等待或释放内存。
        currentState.store (newState.get(), std::memory_order_release);
        states.push_back (std::move (newState));
    }

    delaySamples.store (newDelaySamples, std::memory_order_release);
}

int LatencyCompensationProcessor::getDelaySamples() const noexcept
{
    return delaySamples.load (std::memory_order_relaxed);
}

void LatencyCompensationProcessor::processBlock (juce::AudioBuffer<float>& buffer,
                                                 juce::MidiBuffer& /*midiMessages*/)
{
    const int delay = delaySamples.load (std::memory_order_acquire);
    auto* state = currentState.load (std::memory_order_acquire);

    if (state == nullptr || buffer.getNumSamples() == 0)
        return;

    jassert (delay >= 0 && delay < state->capacity);

    const int numChannels = juce::jmin (buffer.getNumChannels(), state->delayBuffer.getNumChannels());
    const int numSamples = buffer.getNumSamples();
    const int capacityMask = state->capacity - 1;
    int writePosition = state->writePosition;

    for (int sample = 0; sample < numSamples; ++sample)
    {
        const int readPosition = (writePosition + state->capacity - delay) & capacityMask;

        for (int channel = 0; channel < numChannels; ++channel)
        {
            auto* audio = buffer.getWritePointer (channel);
            auto* history = state->delayBuffer.getWritePointer (channel);
            const auto input = audio[sample];
            history[writePosition] = input;

            if (delay > 0)
                audio[sample] = history[readPosition];
        }

        writePosition = (writePosition + 1) & capacityMask;
    }

    state->writePosition = writePosition;
}

bool LatencyCompensationProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto input = layouts.getMainInputChannelSet();
    const auto output = layouts.getMainOutputChannelSet();

    return input == output
           && (input == juce::AudioChannelSet::mono()
               || input == juce::AudioChannelSet::stereo());
}

//==============================================================================
SendGainProcessor::SendGainProcessor()
{
}

void SendGainProcessor::setGainDb (float gainDb)
{
    if (gainDb <= -59.9f)
        gain.set (0.0f);
    else
        gain.set (juce::Decibels::decibelsToGain (gainDb, -144.0f));
}

void SendGainProcessor::setPan (float newPan)
{
    pan.set (juce::jlimit (-1.0f, 1.0f, newPan));
}

void SendGainProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
{
    LatencyCompensationProcessor::processBlock (buffer, midiMessages);

    const auto sendGain = gain.get();
    const auto p = pan.get();
    const auto leftGain = sendGain * (p <= 0.0f ? 1.0f : 1.0f - p);
    const auto rightGain = sendGain * (p >= 0.0f ? 1.0f : 1.0f + p);
    const int numSamples = buffer.getNumSamples();

    if (buffer.getNumChannels() >= 2)
    {
        buffer.applyGain (0, 0, numSamples, leftGain);
        buffer.applyGain (1, 0, numSamples, rightGain);
    }
    else if (buffer.getNumChannels() == 1)
    {
        buffer.applyGain (sendGain);
    }
}

bool SendGainProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
        && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

//==============================================================================
ChannelStripProcessor::ChannelStripProcessor()
{
    // 默认总线：立体声输入/立体声输出
    setBusesLayout (juce::AudioProcessor::BusesLayout {
        { juce::AudioChannelSet::stereo() },
        { juce::AudioChannelSet::stereo() }
    });
}

void ChannelStripProcessor::setOutputDb (float outputDb)
{
    // 推子拉到底（<= -59.9 dB，显示为 -inf）时完全静音，避免残留极小声音
    if (outputDb <= -59.9f)
        outputGain.set (0.0f);
    else
        outputGain.set (juce::Decibels::decibelsToGain (outputDb, -144.0f));
}

void ChannelStripProcessor::setMuted (bool shouldMute)
{
    muted.store (shouldMute);
}

bool ChannelStripProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    return (layouts.getMainInputChannelSet() == juce::AudioChannelSet::mono()
            || layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo())
        && (layouts.getMainOutputChannelSet() == juce::AudioChannelSet::mono()
            || layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo());
}

void ChannelStripProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& /*midiMessages*/)
{
    auto numSamples = buffer.getNumSamples();

    if (numSamples == 0)
        return;

    // 静音：推子后整体归零（同时影响主输出路由与侧链取点）
    if (muted.load())
    {
        buffer.clear();
        return;
    }

    buffer.applyGain (outputGain.get());
}

//==============================================================================
MainComponent::MainComponent()
{
    // 确保 Logger 写入文件
    juce::FileLogger::createDefaultAppLogger ("MiniMixer", "MiniMixer.log",
                                              "=== MiniMixer launched ===",
                                              1024 * 1024);

    setSize (900, 640);

    // 应用深色主题
    juce::LookAndFeel::setDefaultLookAndFeel (&mixerLookAndFeel);

    // 应用已保存的界面整体色调（需在创建子组件前设置，保证初始配色一致）
    {
        const auto& appSettings = AppSettings::getInstance();
        MixerLookAndFeel::setThemeTint (appSettings.getThemeHue(),
                                        appSettings.getThemeSaturation(),
                                        appSettings.getThemeBrightness());
        mixerLookAndFeel.refreshColourScheme();
    }

    // 状态栏
    statusLabel.setText (TRANS ("就绪"), juce::dontSendNotification);
    statusLabel.setFont (juce::Font (juce::FontOptions (13.0f)));
    statusLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getMutedTextColour());
    statusLabel.setJustificationType (juce::Justification::centredLeft);
    addAndMakeVisible (statusLabel);
    // 状态文字只在有操作时短暂显示
    lastStatusText = statusLabel.getText();
    statusLabel.setVisible (false);

    // 单声道输出提示标签（默认隐藏）
    monoDeviceLabel.setText (TRANS ("单声道输出"), juce::dontSendNotification);
    monoDeviceLabel.setFont (juce::Font (juce::FontOptions (14.0f)).boldened());
    monoDeviceLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getClipColour());
    monoDeviceLabel.setJustificationType (juce::Justification::centredRight);
    monoDeviceLabel.setVisible (false);
    addAndMakeVisible (monoDeviceLabel);

    // 音频状态显示（右下角）：采样率 / 缓冲区 / 设备延迟 / 插件延迟 / 合计
    latencyLabel.setText (TRANS ("音频信息 --"), juce::dontSendNotification);
    latencyLabel.setFont (juce::Font (juce::FontOptions (13.0f)));
    latencyLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getMutedTextColour());
    latencyLabel.setJustificationType (juce::Justification::centredRight);
    latencyLabel.setTooltip (TRANS ("采样率 | 缓冲区大小 | 设备往返(输入+输出) | 最长激活效果链 | 总延迟=输入+链路+输出"));
    addAndMakeVisible (latencyLabel);

    // 预设栏：只保留逻辑（文件对话框/状态），界面入口合并进 ☰ 菜单
    presetBar.addListener (this);
    presetBar.setConfirmHandler ([this] (const juce::String& title,
                                         const juce::String& message,
                                         const juce::String& confirmText,
                                         std::function<void()> onConfirm)
    {
        showConfirmOverlay (title, message, confirmText, std::move (onConfirm));
    });

    // 顶部菜单（轨道操作集中在这里，节省纵向空间）
    menuButton.setTooltip (TRANS ("菜单"));
    menuButton.onClick = [this]() { showTrackMenu(); };
    addAndMakeVisible (menuButton);

    lockButton.setTooltip (TRANS ("锁定所有设置"));
    lockButton.onClick = [this]() { showLockDialog(); };
    addAndMakeVisible (lockButton);

    leftZoneVisibilityButton.setTooltip (TRANS ("开关左侧固定区域显示"));
    leftZoneVisibilityButton.onClick = [this]() { layoutTrackStrips(); };
    addAndMakeVisible (leftZoneVisibilityButton);

    rightZoneVisibilityButton.setTooltip (TRANS ("开关右侧固定区域显示"));
    rightZoneVisibilityButton.onClick = [this]() { layoutTrackStrips(); };
    addAndMakeVisible (rightZoneVisibilityButton);

    mixerButton.setTooltip (TRANS ("轨道管理"));
    mixerButton.onClick = [this]() { toggleTracksManager(); };
    addAndMakeVisible (mixerButton);

    // 菜单右侧的一键添加轨道按钮：单击直接添加音频轨
    addTrackButton.setTooltip (TRANS ("添加轨道（音频轨；可在轨道右键菜单中切换为 BUS 轨）"));
    addTrackButton.onClick = [this]() { addTrack (TrackKind::audio); };
    addAndMakeVisible (addTrackButton);

    // 自绘标题栏：软件名 + 当前预设名 + 关闭按钮
    appTitleLabel.setText ("MiniMixer", juce::dontSendNotification);
    appTitleLabel.setFont (juce::Font (juce::FontOptions (14.0f)).boldened());
    appTitleLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
    appTitleLabel.setJustificationType (juce::Justification::centredLeft);
    appTitleLabel.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (appTitleLabel);

    presetTitleLabel.setFont (juce::Font (juce::FontOptions (14.0f)));
    presetTitleLabel.setColour (juce::Label::textColourId, MixerLookAndFeel::getMutedTextColour());
    presetTitleLabel.setJustificationType (juce::Justification::centredLeft);
    presetTitleLabel.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (presetTitleLabel);

    closeButton.setTooltip (TRANS ("关闭"));
    closeButton.onClick = [this]()
    {
        if (auto* window = findParentComponentOfClass<juce::DocumentWindow>())
            window->closeButtonPressed();
        else
            juce::JUCEApplication::getInstance()->systemRequestedQuit();
    };
    addAndMakeVisible (closeButton);

    updatePresetTitle();

    // 隐式三区域：左右固定轨道，中间轨道保持原有横向浏览方式
    leftTracksViewport.setViewedComponent (&leftTracksContainer, false);
    tracksViewport.setViewedComponent (&tracksContainer, false);
    rightTracksViewport.setViewedComponent (&rightTracksContainer, false);

    for (auto* viewport : { &leftTracksViewport, &tracksViewport, &rightTracksViewport })
    {
        viewport->setScrollBarsShown (false, true);
        viewport->setScrollBarThickness (8);
        viewport->addMouseListener (this, false);
        addAndMakeVisible (*viewport);
    }

    // 空白处右键菜单：接收轨道区域外的点击
    leftTracksContainer.addMouseListener (this, false);
    tracksContainer.addMouseListener (this, false);
    rightTracksContainer.addMouseListener (this, false);

    // 拖动轨道排序时的插入位置指示条
    trackDropIndicator.setVisible (false);
    trackDropIndicator.setInterceptsMouseClicks (false, false);
    tracksContainer.addChildComponent (trackDropIndicator);

    for (auto* divider : { &leftTrackZoneDivider, &rightTrackZoneDivider })
    {
        divider->setInterceptsMouseClicks (true, false);
        divider->setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        divider->addMouseListener (this, false);
        addChildComponent (*divider);
    }

    // 设置窗口按需以弹窗形式创建（见 toggleSettings()）

    // 初始化音频图（仅创建全局节点；轨道节点在 createTrack 中创建）
    setupAudioGraph();

    // 初始化音频设备管理器（优先恢复上次保存的设备设置）
    auto deviceState = AppSettings::getInstance().loadAudioDeviceState();

    // 启动时只恢复设备名/通道，不恢复采样率和缓冲区——完全跟随声卡驱动的当前值，
    // 避免软件把用户在外部声卡控制面板里设好的 48kHz/256 强制改回 44.1kHz/512。
    if (deviceState != nullptr)
    {
        deviceState->removeAttribute ("audioDeviceRate");
        deviceState->removeAttribute ("audioDeviceBufferSize");
    }

    asioVadProRouter.prepareMainDevice (
        deviceState != nullptr ? deviceState->getStringAttribute ("audioInputDeviceName") : juce::String(),
        deviceState != nullptr ? deviceState->getStringAttribute ("audioOutputDeviceName") : juce::String());
    audioDeviceManager.initialise (2, 2, deviceState.get(), true, {}, nullptr);
    asioVadProRouter.finishMainDevice();

    // 必须在 addAudioCallback 之后 setProcessor，这样 AudioProcessorPlayer 才能根据
    // 实际打开的音频设备获得正确的 sampleRate / blockSize，并据此配置 graph 总线。
    // 本对象转发物理回调，确保 Mix 传输发生在整个音频图处理完成之后。
    audioDeviceManager.addAudioCallback (this);
    audioDeviceManager.addChangeListener (this);
    processorPlayer.setProcessor (audioGraph.get());

    // 启用设备上的全部输入/输出通道（多轨独立输入输出）
    isReconfiguringDevice = true;
    enableAllDeviceChannels();
    isReconfiguringDevice = false;

    updateMonoOutputState();

    // 轨道布局只跟预设走——不自动保存/加载上次的状态
    // （轨道是"工程状态"，不是"应用设置"）
    // 默认创建若干空轨，用户手动加载预设时才替换

    // graph 总线已配置完成，建立多轨连接
    rebuildPluginChain();

    // 从保存的布局恢复了蓝牙输入标记后，自动开启接收
    // （如果用户上次关闭时有蓝牙轨道，启动时自动恢复）
    // 但只有硬件支持蓝牙时才这么做——没蓝牙的机器上蓝牙标记无效，直接忽略
    if (bluetoothManager.isSupported() && hasAnyBluetoothTrack())
    {
        juce::String activeBtId;
        for (const auto& t : tracks)
        {
            if (t && t->useBluetoothInput && t->bluetoothDeviceId.isNotEmpty())
            {
                activeBtId = t->bluetoothDeviceId;
                break;
            }
        }

        if (activeBtId.isNotEmpty())
        {
            bluetoothManager.refreshDevices();
            bluetoothManager.startListeningTo (activeBtId);
            startBluetoothLoopbackIfNeeded();
        }
    }

    // 同步各轨的通道条默认参数到音频处理器
    for (int i = 0; i < static_cast<int> (tracks.size()); ++i)
        applyChannelStripParameters (i);

    // 注册窗口内快捷键
    setWantsKeyboardFocus (true);
    addKeyListener (this);

    // 启动定时器更新 UI 电平
    startTimerHz (30);

    // 插件后台加载线程池（少量并发，UI 线程不参与加载/校验）
    pluginLoaderPool = std::make_unique<juce::ThreadPool> (4);

    // 应用各槽位快捷键的 default bypass 初始状态（此时预设通常仍在异步加载）
    applyShortcutDefaults();

    // 注册 MIDI / HID 快捷键监听器
    auto& midi = AppSettings::getInstance().getMidiShortcutInputManager();
    auto& hid  = AppSettings::getInstance().getHidShortcutInputManager();

    midi.addListener (this);
    hid.addListener (this);
    bluetoothManager.addListener (this);

    refreshAllTrackRoutingUis();

    // 启动时自动加载上一次加载过的预设（文件已被删除则忽略）
    if (const auto lastPreset = AppSettings::getInstance().getAutoLoadPresetFile();
        lastPreset.existsAsFile())
    {
        juce::Component::SafePointer<MainComponent> safeThis (this);

        juce::MessageManager::callAsync ([safeThis, lastPreset]
        {
            if (safeThis != nullptr)
                safeThis->loadPresetRequested (lastPreset);
        });
    }

    // 成员子组件可能早于整体色调应用时构造，这里统一把缓存的颜色转换到当前主题
    MixerLookAndFeel::refreshThemeColours (*this);

    // 首次启动：检测 ASIO 设备并弹出音频设置页（延后到消息循环，避免构造期间弹窗）
    if (AppSettings::getInstance().isFirstLaunch())
    {
        juce::Component::SafePointer<MainComponent> safeThis (this);

        juce::MessageManager::callAsync ([safeThis]
        {
            if (safeThis != nullptr)
                safeThis->runFirstLaunchAudioSetup();
        });
    }
}

//==============================================================================
MainComponent::~MainComponent()
{
    // 先销毁带主界面回调的独立监视器，避免定时器继续访问本对象。
    pluginMonitorWindow.reset();

    // 关闭可能仍打开的设置面板，避免其内容回调悬空
    settingsOverlay.reset();

    // 结束录音（等待 WAV 写盘完成）并停止回放
    stopRecordingSession();
    stopPlaybackSession();
    recordingPage = nullptr;
    recordingWindow.reset();

    auto& midi = AppSettings::getInstance().getMidiShortcutInputManager();
    auto& hid  = AppSettings::getInstance().getHidShortcutInputManager();

    midi.removeListener (this);
    hid.removeListener (this);
    bluetoothManager.removeListener (this);

    stopTimer();

    // 析构函数里不做任何阻塞等待——进程退出时操作系统会清理一切。
    // 这里只做信号通知，让后台任务尽快自觉退出。
    if (pluginLoaderPool != nullptr)
        pluginLoaderPool->removeAllJobs (false, 0);

    closeAllPluginEditors();

    // 保存当前音频设备状态
    saveAudioDeviceStateToSettings();

    audioDeviceManager.removeChangeListener (this);
    audioDeviceManager.removeAudioCallback (this);
    processorPlayer.setProcessor (nullptr);

    // 必须先停蓝牙 capture，因为 bluetoothLoopbackProcessor 的所有权在 audioGraph 里
    // （是 graph 的 node 对象），audioGraph->clear() 会 delete 它！
    if (bluetoothLoopbackProcessor != nullptr)
        bluetoothLoopbackProcessor->stopCapture();

    asioVadProRouter.stopAll();
    bluetoothManager.stopAll();

    if (audioGraph != nullptr)
        audioGraph->clear();   // 这里 delete bluetoothLoopbackProcessor

    audioGraph = nullptr;

    juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
}

//==============================================================================
void MainComponent::audioDeviceIOCallbackWithContext (
    const float* const* inputChannelData, int numInputChannels,
    float* const* outputChannelData, int numOutputChannels, int numSamples,
    const juce::AudioIODeviceCallbackContext& context)
{
    processorPlayer.audioDeviceIOCallbackWithContext (inputChannelData, numInputChannels,
                                                      outputChannelData, numOutputChannels,
                                                      numSamples, context);
    asioVadProRouter.transferFromAudioCallback (numSamples);
}

void MainComponent::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    processorPlayer.audioDeviceAboutToStart (device);
}

void MainComponent::audioDeviceStopped()
{
    processorPlayer.audioDeviceStopped();
}

//==============================================================================
void MainComponent::paint (juce::Graphics& g)
{
    g.fillAll (MixerLookAndFeel::getBackgroundColour());
    g.setColour (MixerLookAndFeel::getBorderColour());
    g.drawRect (getLocalBounds(), 1);
}

//==============================================================================
void MainComponent::resized()
{
    auto bounds = getLocalBounds();

    // 自绘标题栏：菜单按钮 / 软件名 / 预设名 / 关闭
    auto topBar = bounds.removeFromTop (topBarHeight);
    menuButton.setBounds (6, 6, 30, 26);
    lockButton.setBounds (40, 6, 30, 26);
    leftZoneVisibilityButton.setBounds (74, 6, 30, 26);
    rightZoneVisibilityButton.setBounds (108, 6, 30, 26);
    mixerButton.setBounds (142, 6, 30, 26);
    addTrackButton.setBounds (176, 6, 30, 26);
    closeButton.setBounds (getWidth() - 36, 6, 30, 26);
    appTitleLabel.setBounds (210, 6, 88, 26);
    presetTitleLabel.setBounds (appTitleLabel.getRight() + 4, 6,
                                juce::jmax (20, closeButton.getX() - appTitleLabel.getRight() - 16), 26);

    // 底部状态栏
    auto statusArea = bounds.removeFromBottom (24);
    auto latencyWidth = juce::jmin (420, statusArea.getWidth() * 2 / 3);
    latencyLabel.setBounds (statusArea.removeFromRight (latencyWidth).reduced (4, 2));
    auto monoLabelWidth = juce::jmin (110, statusArea.getWidth() / 3);
    monoDeviceLabel.setBounds (statusArea.removeFromRight (monoLabelWidth).reduced (4, 2));
    statusLabel.setBounds (statusArea.reduced (4, 0));

    // 设置面板已改为独立弹窗，主区域始终显示轨道
    tracksViewport.setVisible (true);
    menuButton.setVisible (true);

    trackContentBounds = bounds.withTrimmedTop (2).withTrimmedBottom (4);
    tracksViewport.setBounds (trackContentBounds);
    layoutTrackStrips();

    if (selectorBackdrop != nullptr)
        selectorBackdrop->setBounds (getLocalBounds());

    if (settingsOverlay != nullptr)
        settingsOverlay->setBounds (getLocalBounds());

    if (tracksOverlay != nullptr)
        tracksOverlay->setBounds (getLocalBounds());

    if (confirmOverlay != nullptr)
        confirmOverlay->setBounds (getLocalBounds());

    if (lockOverlay != nullptr)
        lockOverlay->setBounds (getLocalBounds());
}

//==============================================================================
void MainComponent::layoutTrackStrips()
{
    int leftCount = 0;
    int centreCount = 0;
    int rightCount = 0;

    for (auto& track : tracks)
    {
        if (track->strip == nullptr)
            continue;

        const bool zoneVisible = track->pinPosition == TrackPinPosition::centre
                                 || (track->pinPosition == TrackPinPosition::left
                                     && leftZoneVisibilityButton.getToggleState())
                                 || (track->pinPosition == TrackPinPosition::right
                                     && rightZoneVisibilityButton.getToggleState());
        const bool visible = ! track->hidden && zoneVisible;
        track->strip->setVisible (visible);

        if (! visible)
            continue;

        switch (track->pinPosition)
        {
            case TrackPinPosition::left:   ++leftCount;   break;
            case TrackPinPosition::right:  ++rightCount;  break;
            case TrackPinPosition::centre: ++centreCount; break;
        }
    }

    auto widthForCount = [] (int count)
    {
        return count > 0 ? count * trackStripWidth + (count - 1) * trackStripGap : 0;
    };

    const int maxLeftWidth = widthForCount (leftCount);
    const int maxRightWidth = widthForCount (rightCount);
    int leftWidth = leftTrackZoneWidth >= 0
                      ? juce::jlimit (0, maxLeftWidth, leftTrackZoneWidth)
                      : maxLeftWidth;
    int rightWidth = rightTrackZoneWidth >= 0
                       ? juce::jlimit (0, maxRightWidth, rightTrackZoneWidth)
                       : maxRightWidth;
    const int totalWidth = trackContentBounds.getWidth();
    const int leftOuterMargin = windowEdgeMargin;
    const int rightOuterMargin = windowEdgeMargin;
    const int centreReserve = centreCount > 0
                                ? juce::jmin (trackStripWidth + trackStripGap, totalWidth)
                                : 0;
    const int availableSideWidth = juce::jmax (0, totalWidth - leftOuterMargin
                                                       - rightOuterMargin - centreReserve);

    // 固定轨道过多时，左右区域各自可独立滚动，并尽量为中间保留一条轨道的宽度。
    if (leftWidth + rightWidth > availableSideWidth)
    {
        const int requestedSideWidth = leftWidth + rightWidth;

        if (requestedSideWidth > 0)
        {
            const int scaledLeftWidth = availableSideWidth * leftWidth / requestedSideWidth;
            leftWidth = scaledLeftWidth;
            rightWidth = availableSideWidth - scaledLeftWidth;
        }
    }

    auto area = trackContentBounds;
    area.removeFromLeft (leftOuterMargin);
    leftTracksViewport.setBounds (area.removeFromLeft (leftWidth));
    area.removeFromRight (rightOuterMargin);
    rightTracksViewport.setBounds (area.removeFromRight (rightWidth));
    tracksViewport.setBounds (area);

    const int height = juce::jmax (0, trackContentBounds.getHeight());
    const int centreRequiredWidth = centreCount > 0
                                      ? windowEdgeMargin + widthForCount (centreCount)
                                      : 0;
    // 三个区域的滚动条均放在轨道底缘下方，不占用轨道本体高度。
    auto placeScrollBarBelowTracks = [height] (juce::Viewport& viewport, int requiredWidth)
    {
        if (requiredWidth > viewport.getMaximumVisibleWidth())
            viewport.setBounds (viewport.getBounds().withHeight (
                height + viewport.getScrollBarThickness()));
    };

    placeScrollBarBelowTracks (leftTracksViewport, maxLeftWidth);
    placeScrollBarBelowTracks (tracksViewport, centreRequiredWidth);
    placeScrollBarBelowTracks (rightTracksViewport, maxRightWidth);

    leftTrackZoneDivider.setVisible (leftCount > 0);
    leftTrackZoneDivider.setBounds (leftTracksViewport.getRight(),
                                    trackContentBounds.getY(), windowEdgeMargin, height);
    rightTrackZoneDivider.setVisible (rightCount > 0);
    rightTrackZoneDivider.setBounds (rightTracksViewport.getX() - windowEdgeMargin,
                                     trackContentBounds.getY(), windowEdgeMargin, height);

    auto layoutZone = [this, height, leftCount] (TrackPinPosition position, juce::Viewport& viewport,
                                      juce::Component& container, int visibleCount)
    {
        int x = position == TrackPinPosition::centre && leftCount > 0 ? windowEdgeMargin : 0;

        for (auto& track : tracks)
        {
            if (track->hidden || track->strip == nullptr || track->pinPosition != position
                || ! track->strip->isVisible())
                continue;

            if (track->strip->getParentComponent() != &container)
                container.addAndMakeVisible (*track->strip);

            track->strip->setBounds (x, 0, trackStripWidth, height);
            x += trackStripWidth + trackStripGap;
        }

        const int requiredWidth = visibleCount > 0 ? x - trackStripGap : 0;
        container.setSize (juce::jmax (requiredWidth, viewport.getMaximumVisibleWidth()), height);
    };

    layoutZone (TrackPinPosition::left, leftTracksViewport, leftTracksContainer, leftCount);
    layoutZone (TrackPinPosition::centre, tracksViewport, tracksContainer, centreCount);
    layoutZone (TrackPinPosition::right, rightTracksViewport, rightTracksContainer, rightCount);
}

//==============================================================================
juce::Component& MainComponent::getTracksContainer (TrackPinPosition position)
{
    switch (position)
    {
        case TrackPinPosition::left:  return leftTracksContainer;
        case TrackPinPosition::right: return rightTracksContainer;
        case TrackPinPosition::centre:
        default:                      return tracksContainer;
    }
}

//==============================================================================
void MainComponent::updateWindowSizeForOverlay()
{
    auto* window = findParentComponentOfClass<juce::DocumentWindow>();

    if (window == nullptr)
        return;

    // 以用户当前窗口尺寸为基础，仅在设置面板放不下时临时扩大。
    int width = getWidth();

    if (overlayMinContentWidth > 0)
        width = juce::jmax (width, overlayMinContentWidth);

    const int chromeW = juce::jmax (0, window->getWidth() - getWidth());
    const int chromeH = juce::jmax (0, window->getHeight() - getHeight());

    int height = window->getHeight();

    if (overlayMinContentHeight > 0 && getHeight() < overlayMinContentHeight)
        height = overlayMinContentHeight + chromeH;

    if (window->getWidth() != width + chromeW || window->getHeight() != height)
        window->setSize (width + chromeW, height);
}

//==============================================================================
void MainComponent::setOverlayWindowMinimum (int minContentWidth, int minContentHeight)
{
    if (minContentWidth <= 0 && minContentHeight <= 0)
    {
        overlayMinContentWidth = 0;
        overlayMinContentHeight = 0;

        auto* window = findParentComponentOfClass<juce::DocumentWindow>();

        if (window != nullptr && overlayRestoreContentHeight > 0)
        {
            const int chromeH = juce::jmax (0, window->getHeight() - getHeight());
            window->setSize (window->getWidth(), overlayRestoreContentHeight + chromeH);
        }

        overlayRestoreContentHeight = 0;
        updateWindowSizeForOverlay();
        return;
    }

    if (overlayRestoreContentHeight == 0)
        overlayRestoreContentHeight = getHeight();

    overlayMinContentWidth  = juce::jmax (overlayMinContentWidth,  minContentWidth);
    overlayMinContentHeight = juce::jmax (overlayMinContentHeight, minContentHeight);

    updateWindowSizeForOverlay();
}

//==============================================================================
bool MainComponent::isLastVisibleTrack (int index) const
{
    juce::ignoreUnused (index);

    int visibleCount = 0;

    for (const auto& track : tracks)
        if (! track->hidden)
            ++visibleCount;

    return visibleCount <= 1;
}

//==============================================================================
void MainComponent::setTrackHidden (int index, bool hidden)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法修改轨道可见性"), juce::dontSendNotification);
        return;
    }

    auto* track = getTrack (index);

    if (track == nullptr || track->hidden == hidden)
        return;

    if (hidden && isLastVisibleTrack (index))
    {
        statusLabel.setText (TRANS ("至少需要保留一条可见轨道"), juce::dontSendNotification);
        return;
    }

    track->hidden = hidden;

    if (hidden)
        selectedTrackIndices.erase (index);

    if (hidden && activeTrackIndex == index)
    {
        for (int i = 0; i < static_cast<int> (tracks.size()); ++i)
        {
            if (i != index && ! tracks[static_cast<size_t> (i)]->hidden)
            {
                setActiveTrack (i);
                break;
            }
        }
    }

    layoutTrackStrips();

    statusLabel.setText (hidden ? (TRANS ("已隐藏 ") + track->name)
                                : (TRANS ("已显示 ") + track->name),
                         juce::dontSendNotification);
}

//==============================================================================
void MainComponent::setTrackPinPosition (int index, TrackPinPosition position)
{
    auto* track = getTrack (index);

    if (track == nullptr || track->pinPosition == position)
        return;

    track->pinPosition = position;
    layoutTrackStrips();

    const auto message = position == TrackPinPosition::left
                           ? TRANS ("已固定在左侧：")
                           : position == TrackPinPosition::right
                               ? TRANS ("已固定在右侧：")
                               : TRANS ("已取消固定：");
    statusLabel.setText (message + track->name, juce::dontSendNotification);
}

//==============================================================================
void MainComponent::refreshTrackVisibility()
{
    for (auto& track : tracks)
        track->strip->setVisible (! track->hidden);

    layoutTrackStrips();
}

//==============================================================================
juce::Array<TrackAdminInfo> MainComponent::getTrackAdminInfos() const
{
    juce::Array<TrackAdminInfo> infos;

    for (const auto& track : tracks)
    {
        TrackAdminInfo info;
        info.index = track->index;
        info.name = track->name;
        info.kind = track->isBus ? TrackKind::bus : TrackKind::audio;
        info.hidden = track->hidden;

        if (track->strip != nullptr)
        {
            auto copyRoutingOptions = [] (juce::ComboBox& combo, juce::StringArray& labels, juce::Array<int>& ids)
            {
                for (int item = 0; item < combo.getNumItems(); ++item)
                {
                    labels.add (combo.getItemText (item));
                    ids.add (combo.getItemId (item));
                }
            };

            auto& inputCombo = track->strip->getInputRoutingCombo();
            auto& outputCombo = track->strip->getOutputRoutingCombo();
            copyRoutingOptions (inputCombo, info.inputLabels, info.inputIds);
            copyRoutingOptions (outputCombo, info.outputLabels, info.outputIds);
            info.selectedInputId = inputCombo.getSelectedId();
            info.selectedOutputId = outputCombo.getSelectedId();
        }

        infos.add (info);
    }

    return infos;
}

//==============================================================================
void MainComponent::setTrackAdminName (int index, const juce::String& newName)
{
    trackNameChanged (index, newName);
}

//==============================================================================
void MainComponent::setTrackAdminHidden (int index, bool hidden)
{
    setTrackHidden (index, hidden);
}

//==============================================================================
void MainComponent::setTrackAdminKind (int index, TrackKind kind)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法修改轨道类型"), juce::dontSendNotification);
        return;
    }

    auto* track = getTrack (index);

    if (track == nullptr)
        return;

    const bool sameKind = (track->isBus == (kind == TrackKind::bus));

    if (sameKind)
        return;

    applyTrackType (*track, kind);

    rebuildPluginChain();
    refreshAllTrackRoutingUis();

    statusLabel.setText (TRANS ("已更新轨道类型：") + track->name, juce::dontSendNotification);
}

//==============================================================================
void MainComponent::setTrackAdminRouting (int index, int inputId, int outputId)
{
    trackRoutingChanged (index, inputId, outputId);
}

//==============================================================================
void MainComponent::addTrackAdmin (TrackKind kind)
{
    addTrack (kind);
}

//==============================================================================
void MainComponent::removeTrackAdmin (int index)
{
    removeTrack (index);
}

//==============================================================================
void MainComponent::mouseDown (const juce::MouseEvent& event)
{
    auto* comp = event.eventComponent;

    if (pendingColourTrackIndex >= 0
        && (comp == nullptr || comp->getComponentID() != "TrackNameLabel"))
        pendingColourTrackIndex = -1;

    if (event.mods.isLeftButtonDown()
        && (comp == this
            || comp == &leftTracksViewport || comp == &leftTracksContainer
            || comp == &tracksViewport || comp == &tracksContainer
            || comp == &rightTracksViewport || comp == &rightTracksContainer))
    {
        selectedTrackIndices.clear();
        refreshAllTrackRoutingUis();
        statusLabel.setText (TRANS ("已取消轨道选择"), juce::dontSendNotification);
    }

    // 顶部空白区域：拖动窗口（自绘标题栏）
    if (! event.mods.isPopupMenu()
        && comp == this
        && event.y < topBarHeight)
    {
        draggingWindow = true;
        windowDragger.startDraggingComponent (getTopLevelComponent(), event);
        return;
    }

    if (event.mods.isLeftButtonDown()
        && (comp == &leftTrackZoneDivider || comp == &rightTrackZoneDivider))
    {
        resizingTrackZone = comp == &leftTrackZoneDivider ? TrackPinPosition::left
                                                          : TrackPinPosition::right;
        zoneResizeStartScreenX = event.getScreenPosition().x;
        zoneResizeStartWidth = resizingTrackZone == TrackPinPosition::left
                                 ? leftTracksViewport.getWidth()
                                 : rightTracksViewport.getWidth();
        return;
    }

    // 向上查找所属轨道
    ChannelStripComponent* strip = nullptr;

    for (auto* c = comp; c != nullptr; c = c->getParentComponent())
    {
        if (auto* s = dynamic_cast<ChannelStripComponent*> (c))
        {
            strip = s;
            break;
        }
    }

    // 点击轨道内文本编辑框以外的位置时结束输入；空白背景本身不主动申请焦点，
    // 否则插件重命名框会一直保留键盘焦点。
    if (! event.mods.isPopupMenu() && strip != nullptr)
    {
        if (auto* focused = juce::Component::getCurrentlyFocusedComponent();
            dynamic_cast<juce::TextEditor*> (focused) != nullptr)
        {
            bool clickedInsideEditor = false;

            for (auto* c = comp; c != nullptr; c = c->getParentComponent())
            {
                if (c == focused)
                {
                    clickedInsideEditor = true;
                    break;
                }
            }

            if (! clickedInsideEditor)
                focused->giveAwayKeyboardFocus();
        }
    }

    if (event.mods.isPopupMenu())
    {
        if (strip != nullptr)
        {
            bool blankArea = (comp == strip);

            // 推子区域：只有落在滑块上才算控件，其余（轨道、背景、数值）视为轨道空白
            if (! blankArea)
            {
                auto& fader = strip->getOutputFader();

                for (auto* c = comp; c != nullptr; c = c->getParentComponent())
                {
                    if (c == &fader)
                    {
                        const bool onThumb = (comp == &fader.getSlider())
                                                 && fader.isPointOnThumb (event.getPosition());
                        blankArea = ! onThumb;
                        break;
                    }
                }
            }

            if (blankArea)
            {
                const int trackIndex = strip->getTrackIndex();
                setActiveTrack (trackIndex);
                showStripContextMenu (trackIndex, event.getScreenPosition());
            }

            return;
        }

        if (comp == this
            || comp == &leftTracksViewport || comp == &leftTracksContainer
            || comp == &tracksViewport || comp == &tracksContainer
            || comp == &rightTracksViewport || comp == &rightTracksContainer)
            showBackgroundContextMenu (event.getScreenPosition());

        return;
    }

    if (strip != nullptr)
    {
        const bool ctrlDown = event.mods.isCtrlDown();
        const bool shiftDown = event.mods.isShiftDown();

        if (ctrlDown || shiftDown)
            selectTrackWithModifiers (strip->getTrackIndex(), ctrlDown, shiftDown);
        else
            setActiveTrack (strip->getTrackIndex());
    }

    // 按住轨道名或轨道条空白处可拖动排序（双击轨道名仍是就地改名）；锁定时禁止拖动
    if (! settingsLocked
        && ! event.mods.isPopupMenu()
        && comp != nullptr
        && (comp->getComponentID() == "TrackNameLabel" || comp == strip))
    {
        for (auto* c = comp; c != nullptr; c = c->getParentComponent())
        {
            if (auto* s = dynamic_cast<ChannelStripComponent*> (c))
            {
                if (s->getTrackIndex() >= 0)
                {
                    dragTrackSource = s->getTrackIndex();
                    dragTrackInsertBefore = -1;
                    trackDragActive = false;
                    trackDragStartScreen = event.getScreenPosition();

                    // 只有单击轨道名才进入“稍后弹颜色选择器”的待发状态；点轨道条空白处
                    // 仅用于选中 / 拖动排序，不应触发颜色选择器，否则每次选中轨道都会弹出色盘。
                    if (comp->getComponentID() == "TrackNameLabel")
                    {
                        if (event.getNumberOfClicks() > 1)
                        {
                            pendingColourTrackIndex = -1;
                        }
                        else
                        {
                            pendingColourTrackIndex = s->getTrackIndex();
                            colourSelectorOpenTimeMs = juce::Time::getMillisecondCounter()
                                                       + static_cast<juce::uint32> (juce::MouseEvent::getDoubleClickTimeout());
                        }
                    }
                }

                break;
            }
        }
    }
}

//==============================================================================
static void paintToolbarButtonBackground (juce::Graphics& g, const juce::Component& button,
                                          bool highlighted, bool down)
{
    auto colour = MixerLookAndFeel::getElevatedColour();

    if (down)
        colour = colour.darker (0.2f);
    else if (highlighted)
        colour = colour.brighter (0.1f);

    g.setColour (colour);
    g.fillRoundedRectangle (button.getLocalBounds().toFloat().reduced (1.0f), 5.0f);
}

static void drawToolbarLine (juce::Graphics& g, juce::Point<float> start, juce::Point<float> end,
                             float thickness = 1.5f)
{
    juce::Path path;
    path.startNewSubPath (start);
    path.lineTo (end);
    g.strokePath (path, juce::PathStrokeType (thickness, juce::PathStrokeType::curved,
                                              juce::PathStrokeType::rounded));
}

//==============================================================================
void MainComponent::MenuButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    paintToolbarButtonBackground (g, *this, highlighted, down);

    const auto centre = getLocalBounds().toFloat().getCentre();
    g.setColour (highlighted ? MixerLookAndFeel::getTextColour()
                             : MixerLookAndFeel::getMutedTextColour());

    for (const float y : { -5.0f, 0.0f, 5.0f })
        drawToolbarLine (g, { centre.x - 7.0f, centre.y + y },
                         { centre.x + 7.0f, centre.y + y });
}

//==============================================================================
void MainComponent::AddTrackButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    paintToolbarButtonBackground (g, *this, highlighted, down);

    const auto centre = getLocalBounds().toFloat().getCentre();
    constexpr float arm = 6.5f;
    g.setColour (highlighted ? MixerLookAndFeel::getTextColour()
                             : MixerLookAndFeel::getMutedTextColour());
    drawToolbarLine (g, { centre.x - arm, centre.y }, { centre.x + arm, centre.y });
    drawToolbarLine (g, { centre.x, centre.y - arm }, { centre.x, centre.y + arm });
}

//==============================================================================
MainComponent::ZoneVisibilityButton::ZoneVisibilityButton (bool isLeft)
    : juce::Button (isLeft ? "leftZoneVisibility" : "rightZoneVisibility"), leftSide (isLeft)
{
    setClickingTogglesState (true);
    setToggleState (true, juce::dontSendNotification);
}

void MainComponent::ZoneVisibilityButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    paintToolbarButtonBackground (g, *this, highlighted, down);

    const auto centre = getLocalBounds().toFloat().getCentre();
    juce::Rectangle<float> frame (centre.x - 7.0f, centre.y - 7.0f, 14.0f, 14.0f);
    const bool zoneVisible = getToggleState();
    const auto colour = zoneVisible ? MixerLookAndFeel::getAccentColour()
                                    : highlighted ? MixerLookAndFeel::getTextColour()
                                                  : MixerLookAndFeel::getMutedTextColour();

    g.setColour (colour);

    auto panel = leftSide ? frame.removeFromLeft (6.0f) : frame.removeFromRight (6.0f);
    g.fillRoundedRectangle (panel.reduced (1.0f, 1.0f), 2.0f);

    // 展开时箭头朝内，收起时箭头朝外。
    const bool pointsRight = leftSide ? zoneVisible : ! zoneVisible;
    const float arrowX = frame.getCentreX();
    const float arrowY = frame.getCentreY();
    constexpr float halfWidth = 2.5f;
    constexpr float halfHeight = 3.5f;

    juce::Path arrow;

    if (pointsRight)
    {
        arrow.startNewSubPath (arrowX - halfWidth, arrowY - halfHeight);
        arrow.lineTo (arrowX + halfWidth, arrowY);
        arrow.lineTo (arrowX - halfWidth, arrowY + halfHeight);
    }
    else
    {
        arrow.startNewSubPath (arrowX + halfWidth, arrowY - halfHeight);
        arrow.lineTo (arrowX - halfWidth, arrowY);
        arrow.lineTo (arrowX + halfWidth, arrowY + halfHeight);
    }

    arrow.closeSubPath();
    g.fillPath (arrow);
    g.strokePath (arrow, juce::PathStrokeType (0.8f, juce::PathStrokeType::curved,
                                               juce::PathStrokeType::rounded));
}

//==============================================================================
void MainComponent::MixerButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    paintToolbarButtonBackground (g, *this, highlighted, down);

    const auto centre = getLocalBounds().toFloat().getCentre();
    g.setColour (highlighted ? MixerLookAndFeel::getTextColour()
                             : MixerLookAndFeel::getMutedTextColour());

    constexpr float offsets[] { -4.5f, 0.0f, 4.5f };
    constexpr float handlePositions[] { -2.0f, 3.0f, -4.0f };

    for (int i = 0; i < 3; ++i)
    {
        const auto x = centre.x + offsets[i];
        drawToolbarLine (g, { x, centre.y - 7.0f }, { x, centre.y + 7.0f });
        g.fillRoundedRectangle (x - 2.25f, centre.y + handlePositions[i] - 1.5f, 4.5f, 3.0f, 1.5f);
    }
}

//==============================================================================
void MainComponent::LockButton::setLocked (bool shouldBeLocked)
{
    if (locked == shouldBeLocked)
        return;

    locked = shouldBeLocked;
    setTooltip (locked ? TRANS ("解锁所有设置") : TRANS ("锁定所有设置"));
    repaint();
}

void MainComponent::LockButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    paintToolbarButtonBackground (g, *this, highlighted, down);

    const auto centre = getLocalBounds().toFloat().getCentre();
    const auto colour = locked ? MixerLookAndFeel::getAccentColour()
                               : highlighted ? MixerLookAndFeel::getTextColour()
                                             : MixerLookAndFeel::getMutedTextColour();

    juce::Path shackle;
    shackle.startNewSubPath (centre.x - 4.0f, centre.y - 2.0f);
    shackle.lineTo (centre.x - 4.0f, centre.y - 4.0f);
    shackle.cubicTo (centre.x - 4.0f, centre.y - 7.0f,
                     centre.x + 4.0f, centre.y - 7.0f,
                     centre.x + 4.0f, centre.y - 4.0f);
    shackle.lineTo (centre.x + 4.0f, centre.y + (locked ? -2.0f : -5.0f));

    g.setColour (colour);
    g.strokePath (shackle, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved,
                                                 juce::PathStrokeType::rounded));

    const juce::Rectangle<float> body (centre.x - 5.5f, centre.y - 2.0f, 11.0f, 9.0f);
    g.fillRoundedRectangle (body, 3.0f);
    g.setColour (MixerLookAndFeel::getBackgroundColour());
    g.fillEllipse (centre.x - 1.0f, centre.y, 2.0f, 2.0f);
    drawToolbarLine (g, { centre.x, centre.y + 2.0f }, { centre.x, centre.y + 4.0f }, 1.2f);
}

//==============================================================================
void MainComponent::CloseButton::paintButton (juce::Graphics& g, bool highlighted, bool down)
{
    if (highlighted || down)
    {
        g.setColour (MixerLookAndFeel::getElevatedColour().withAlpha (down ? 0.95f : 0.75f));
        g.fillRoundedRectangle (getLocalBounds().toFloat(), 3.0f);
    }

    const auto centre = getLocalBounds().toFloat().getCentre();
    const auto arm = 5.0f;

    g.setColour (highlighted ? MixerLookAndFeel::getTextColour()
                             : MixerLookAndFeel::getMutedTextColour());
    g.drawLine (centre.x - arm, centre.y - arm, centre.x + arm, centre.y + arm, 1.4f);
    g.drawLine (centre.x - arm, centre.y + arm, centre.x + arm, centre.y - arm, 1.4f);
}

//==============================================================================
void MainComponent::TrackDropIndicator::paint (juce::Graphics& g)
{
    g.setColour (MixerLookAndFeel::getAccentColour());
    g.fillRoundedRectangle (getLocalBounds().toFloat(), 2.0f);
}

//==============================================================================
void MainComponent::TrackZoneDivider::paint (juce::Graphics& g)
{
    g.fillAll (MixerLookAndFeel::getBackgroundColour());
}

//==============================================================================
void MainComponent::mouseDrag (const juce::MouseEvent& event)
{
    if (draggingWindow)
        windowDragger.dragComponent (getTopLevelComponent(), event, nullptr);

    if (resizingTrackZone != TrackPinPosition::centre)
    {
        const int delta = event.getScreenPosition().x - zoneResizeStartScreenX;
        const bool resizingLeft = resizingTrackZone == TrackPinPosition::left;
        const int maxWidth = resizingLeft ? leftTracksContainer.getWidth()
                                          : rightTracksContainer.getWidth();
        const int newWidth = juce::jlimit (0, maxWidth,
                                           zoneResizeStartWidth + (resizingLeft ? delta : -delta));

        if (resizingLeft)
            leftTrackZoneWidth = newWidth;
        else
            rightTrackZoneWidth = newWidth;

        layoutTrackStrips();
        return;
    }

    if (dragTrackSource < 0)
        return;

    const auto* sourceTrack = getTrack (dragTrackSource);

    if (sourceTrack == nullptr)
        return;

    const auto position = sourceTrack->pinPosition;
    auto& container = getTracksContainer (position);

    if (! trackDragActive
        && event.getScreenPosition().getDistanceFrom (trackDragStartScreen) > 5)
    {
        trackDragActive = true;
        pendingColourTrackIndex = -1;

        if (trackDropIndicator.getParentComponent() != &container)
            container.addChildComponent (trackDropIndicator);

        trackDropIndicator.setVisible (true);
        trackDropIndicator.toFront (false);
    }

    if (! trackDragActive)
        return;

    auto local = container.getLocalPoint (nullptr, event.getScreenPosition());
    dragTrackInsertBefore = computeTrackInsertIndex (local, position);
    updateTrackDropIndicator();
}

//==============================================================================
void MainComponent::mouseUp (const juce::MouseEvent&)
{
    draggingWindow = false;

    if (resizingTrackZone != TrackPinPosition::centre)
    {
        resizingTrackZone = TrackPinPosition::centre;
        return;
    }

    if (dragTrackSource >= 0)
    {
        const int source = dragTrackSource;
        const int insertBefore = dragTrackInsertBefore;

        dragTrackSource = -1;
        dragTrackInsertBefore = -1;
        trackDragActive = false;
        trackDropIndicator.setVisible (false);

        if (source >= 0 && insertBefore >= 0)
            moveTrackTo (source, insertBefore);
    }
}

//==============================================================================
int MainComponent::computeTrackInsertIndex (juce::Point<int> containerPoint,
                                            TrackPinPosition position) const
{
    int lastVisibleIndex = -1;

    for (int i = 0; i < static_cast<int> (tracks.size()); ++i)
    {
        const auto& track = tracks[static_cast<size_t> (i)];

        if (track->hidden || track->strip == nullptr || track->pinPosition != position)
            continue;

        if (containerPoint.x < track->strip->getBounds().getCentreX())
            return i;

        lastVisibleIndex = i;
    }

    return lastVisibleIndex + 1;
}

//==============================================================================
void MainComponent::updateTrackDropIndicator()
{
    const auto* sourceTrack = getTrack (dragTrackSource);

    if (sourceTrack == nullptr)
        return;

    const auto position = sourceTrack->pinPosition;
    auto& container = getTracksContainer (position);
    const int edge = position == TrackPinPosition::centre ? windowEdgeMargin : 0;
    int x = edge;
    int lastVisibleRight = edge;
    bool found = false;

    for (int i = 0; i < static_cast<int> (tracks.size()); ++i)
    {
        const auto& track = tracks[static_cast<size_t> (i)];

        if (track->hidden || track->strip == nullptr || track->pinPosition != position)
            continue;

        if (i == dragTrackInsertBefore)
        {
            x = track->strip->getX() - 4;
            found = true;
            break;
        }

        lastVisibleRight = track->strip->getRight() + 2;
    }

    if (! found)
        x = lastVisibleRight;

    trackDropIndicator.setBounds (x, 4, 4, juce::jmax (10, container.getHeight() - 8));
}

//==============================================================================
void MainComponent::moveTrackTo (int fromIndex, int insertBeforeIndex)
{
    const int count = static_cast<int> (tracks.size());

    if (fromIndex < 0 || fromIndex >= count
        || insertBeforeIndex < 0 || insertBeforeIndex > count)
        return;

    int finalPosition = insertBeforeIndex;

    if (fromIndex < finalPosition)
        --finalPosition;

    if (finalPosition == fromIndex)
        return;

    auto moving = std::move (tracks[static_cast<size_t> (fromIndex)]);
    tracks.erase (tracks.begin() + fromIndex);
    tracks.insert (tracks.begin() + finalPosition, std::move (moving));

    // 旧索引 → 新索引
    std::vector<int> oldToNew (static_cast<size_t> (count), 0);

    for (int newIndex = 0; newIndex < count; ++newIndex)
    {
        auto oldIndex = tracks[static_cast<size_t> (newIndex)]->index;

        if (oldIndex >= 0 && oldIndex < count)
            oldToNew[static_cast<size_t> (oldIndex)] = newIndex;
    }

    auto remapIndex = [count, &oldToNew] (int index)
    {
        return (index >= 0 && index < count) ? oldToNew[static_cast<size_t> (index)] : index;
    };

    // 先重映射所有跨轨引用，再更新每条轨自己的索引
    for (auto& track : tracks)
    {
        track->outputTrackIndex = remapIndex (track->outputTrackIndex);

        for (auto& sidechain : track->slotSidechainTracks)
            sidechain = remapIndex (sidechain);

        for (auto& send : track->sends)
            send.targetTrackIndex = remapIndex (send.targetTrackIndex);
    }

    for (int newIndex = 0; newIndex < count; ++newIndex)
    {
        auto& track = *tracks[static_cast<size_t> (newIndex)];
        track.index = newIndex;

        if (track.strip != nullptr)
            track.strip->setTrackIndex (newIndex);
    }

    activeTrackIndex = juce::jlimit (0, juce::jmax (0, count - 1), remapIndex (activeTrackIndex));
    selectionAnchorTrackIndex = remapIndex (selectionAnchorTrackIndex);

    std::set<int> remappedSelection;
    for (const int selectedIndex : selectedTrackIndices)
        remappedSelection.insert (remapIndex (selectedIndex));
    selectedTrackIndices = std::move (remappedSelection);

    // 快捷键配置跟随轨道顺序
    AppSettings::getInstance().getShortcutSettings().moveTrack (fromIndex, finalPosition);
    AppSettings::getInstance().saveShortcutSettings();

    heldSlotShortcuts.clear();
    previousGlobalShortcutStates.clear();
    previousTrackMuteShortcutStates.clear();

    rebuildPluginChain();
    refreshAllTrackRoutingUis();
    layoutTrackStrips();

    statusLabel.setText (TRANS ("已调整轨道顺序：") + tracks[static_cast<size_t> (finalPosition)]->name,
                         juce::dontSendNotification);
}

//==============================================================================
void MainComponent::updatePresetTitle()
{
    const auto name = presetBar.getCurrentPresetName();
    presetTitleLabel.setText (name.isNotEmpty() ? name : juce::String (TRANS ("未命名预设")),
                              juce::dontSendNotification);
}

//==============================================================================
// BluetoothAudioManager::Listener
//==============================================================================
void MainComponent::bluetoothDevicesChanged()
{
    // 设备列表变了（新配对 / 取消配对）→ 刷新所有通道条的输入下拉
    refreshAllTrackRoutingUis();
}

void MainComponent::bluetoothConnectionStateChanged (const juce::String& /*deviceId*/, BluetoothConnectionState /*newState*/)
{
    // 某台设备状态变了（等待连接 → 正在接收）→ 刷新下拉显示状态文字
    // 但不要刷得太频繁：只刷蓝牙下拉里有 "✓接收中" / "等待连接" 文字
    juce::MessageManager::callAsync ([this]()
    {
        refreshAllTrackRoutingUis();
    });
}

void MainComponent::bluetoothErrorOccurred (const juce::String& message)
{
    statusLabel.setText (TRANS ("蓝牙错误: ") + message, juce::dontSendNotification);
}

//==============================================================================
void MainComponent::timerCallback()
{
    // 正在拖动排序（已产生位移）时不要弹出颜色选择器，否则会打断拖动；
    // 仅按下未移动的“长按”仍应允许弹出色盘。
    if (pendingColourTrackIndex >= 0
        && ! trackDragActive
        && juce::Time::getMillisecondCounter() >= colourSelectorOpenTimeMs)
    {
        const int trackIndex = pendingColourTrackIndex;
        pendingColourTrackIndex = -1;

        if (auto* track = getTrack (trackIndex))
            if (track->strip != nullptr)
                track->strip->showTrackColourSelector();
    }

    // 状态文字：有操作时显示，3 秒后自动隐藏
    {
        const auto currentStatus = statusLabel.getText();

        if (currentStatus != lastStatusText)
        {
            lastStatusText = currentStatus;

            if (currentStatus.isNotEmpty())
            {
                statusHideTimeMs = juce::Time::getMillisecondCounterHiRes() + 3000.0;
                statusLabel.setVisible (true);
            }
        }
        else if (statusLabel.isVisible()
                 && statusHideTimeMs > 0.0
                 && juce::Time::getMillisecondCounterHiRes() >= statusHideTimeMs)
        {
            statusHideTimeMs = 0.0;
            statusLabel.setVisible (false);
            statusLabel.setText ({}, juce::dontSendNotification);
            lastStatusText = {};
        }
    }

    // 延迟写盘：发送电平拖动结束后再保存一次布局
    if (pendingLayoutSaveTimeMs > 0.0
        && juce::Time::getMillisecondCounterHiRes() >= pendingLayoutSaveTimeMs)
    {
        pendingLayoutSaveTimeMs = 0.0;
    }

    // 录音面板：更新播放头与状态文字（状态文字按 5Hz 刷新即可）
    if (recordingPage != nullptr)
    {
        if (recordingActive)
        {
            updateLiveWaveforms();
        }
        else
        {
            for (int i = 0; i < maxRecordingLanes; ++i)
                if (auto* playback = getPlayback (playbackTrackIndices[i]))
                    if (playback->hasFile() && playback->getLoadedFile() == playbackFiles[i])
                    {
                        recordingPlayheadSeconds = playback->getPositionSeconds();
                        recordingPage->setPlaybackPosition (recordingPlayheadSeconds);
                        break;
                    }
        }

        const auto nowMs = juce::Time::getMillisecondCounterHiRes();

        // 各录音轨左侧的实时输入电平
        const auto laneTracks = recordingPage->getSelectedTracks();

        for (size_t lane = 0; lane < laneTracks.size(); ++lane)
        {
            float leftDb = -60.0f;
            float rightDb = -60.0f;

            if (auto* track = getTrack (laneTracks[lane]))
            {
                leftDb = track->inPeakDb[0].get();
                rightDb = track->inPeakDb[1].get();
            }

            recordingPage->setLaneLevels (static_cast<int> (lane), leftDb, rightDb);
        }

        if (nowMs - lastRecordingUiUpdateMs >= 200.0)
        {
            lastRecordingUiUpdateMs = nowMs;
            refreshRecordingPanelState();
        }
    }

    auto computeMeterLevels = [] (MeterStandard standard,
                                  const juce::Atomic<float>* peakDb,
                                  const juce::Atomic<float>* rmsDb,
                                  juce::Atomic<float>& lufsM,
                                  juce::Atomic<float>& lufsS,
                                  bool mono) -> std::pair<float, float>
    {
        float left = -60.0f, right = -60.0f;

        switch (standard)
        {
            case MeterStandard::RMS:
                left  = rmsDb[0].get();
                right = rmsDb[1].get();
                break;

            case MeterStandard::LUFS_Momentary:
                left = right = lufsM.get();
                break;

            case MeterStandard::LUFS_ShortTerm:
                left = right = lufsS.get();
                break;

            case MeterStandard::dBFS:
            default:
                left  = peakDb[0].get();
                right = peakDb[1].get();
                break;
        }

        if (mono)
            right = left;

        return { left, right };
    };

    // 每轨的输出电平直接显示在推子轨道上
    for (auto& track : tracks)
    {
        const auto levels = computeMeterLevels (outputMeterStandard,
                                                track->outPeakDb.data(),
                                                track->outRmsDb.data(),
                                                track->outLufsM,
                                                track->outLufsS,
                                                false);

        track->strip->getOutputFader().setLevels (levels.first, levels.second);
    }

    // 检测焦点外的系统全局插槽快捷键
    pollGlobalSlotShortcuts();
    // 窗口不在前台时仍然生效的全局动作快捷键
    pollGlobalShortcutsInBackground();

    // 取回后台线程完成的插件桥接加载结果（消息线程执行图操作）
    processSlotLoadResults();

    // 总延迟显示：限流到约 500ms 刷新一次
    const auto nowMs = juce::Time::getMillisecondCounterHiRes();

    if (nowMs - lastLatencyUpdateMs >= 500.0)
    {
        lastLatencyUpdateMs = nowMs;
        updateLatencyDisplay();
    }
}

//==============================================================================
void MainComponent::updateLatencyCompensation()
{
    const int numTracks = static_cast<int> (tracks.size());
    activeChainLatencySamples = 0;

    if (numTracks == 0)
        return;

    auto setNodeDelay = [] (const juce::AudioProcessorGraph::Node::Ptr& node, int samples)
    {
        if (node != nullptr)
            if (auto* delay = dynamic_cast<LatencyCompensationProcessor*> (node->getProcessor()))
                delay->setDelaySamples (samples);
    };

    std::vector<int> ownLatency (static_cast<size_t> (numTracks), 0);
    std::vector<int> arrivalLatency (static_cast<size_t> (numTracks), 0);
    std::vector<int> inputTargetLatency (static_cast<size_t> (numTracks), 0);
    std::vector<int> mainRouteDestination (static_cast<size_t> (numTracks), -1);
    std::vector<std::vector<int>> incoming (static_cast<size_t> (numTracks));
    std::vector<std::vector<int>> outgoing (static_cast<size_t> (numTracks));
    std::vector<int> inDegree (static_cast<size_t> (numTracks), 0);
    std::vector<int> parents (static_cast<size_t> (numTracks));

    for (int i = 0; i < numTracks; ++i)
    {
        parents[static_cast<size_t> (i)] = i;
        const auto& track = *tracks[static_cast<size_t> (i)];

        for (int slot = 0; slot < maxNumPluginSlots; ++slot)
        {
            const auto& slotNode = track.pluginSlotNodes[static_cast<size_t> (slot)];

            if (slotNode == nullptr || track.slotStates[static_cast<size_t> (slot)].bypassed)
                continue;

            if (auto* plugin = dynamic_cast<PluginNode*> (slotNode->getProcessor()))
            {
                if (! plugin->hasCrashed())
                    ownLatency[static_cast<size_t> (i)] += plugin->getReportedLatencySamples()
                                                          + plugin->getBridgeLatencySamples();
            }
        }
    }

    auto findRoot = [&parents] (int index)
    {
        while (parents[static_cast<size_t> (index)] != index)
        {
            parents[static_cast<size_t> (index)] = parents[static_cast<size_t> (parents[static_cast<size_t> (index)])];
            index = parents[static_cast<size_t> (index)];
        }

        return index;
    };

    auto unite = [&] (int a, int b)
    {
        a = findRoot (a);
        b = findRoot (b);

        if (a != b)
            parents[static_cast<size_t> (b)] = a;
    };

    auto hasSameInput = [] (const MixerTrack& a, const MixerTrack& b)
    {
        if (! a.hasDeviceInput() || ! b.hasDeviceInput())
            return false;

        if (a.asioVadProInputDeviceId.isNotEmpty() || b.asioVadProInputDeviceId.isNotEmpty())
            return a.asioVadProInputDeviceId.isNotEmpty()
                   && a.asioVadProInputDeviceId == b.asioVadProInputDeviceId;

        if (a.useBluetoothInput || b.useBluetoothInput)
            return a.useBluetoothInput && b.useBluetoothInput
                   && a.bluetoothDeviceId == b.bluetoothDeviceId;

        return a.inputChannelOffset == b.inputChannelOffset
               && a.monoInput == b.monoInput;
    };

    for (int a = 0; a < numTracks; ++a)
        for (int b = a + 1; b < numTracks; ++b)
            if (hasSameInput (*tracks[static_cast<size_t> (a)], *tracks[static_cast<size_t> (b)]))
                unite (a, b);

    auto isTrackRouteConnected = [&] (int source, int destination)
    {
        return source >= 0 && destination >= 0
               && source < numTracks && destination < numTracks
               && source != destination
               && ! wouldCreateRoutingCycle (source, destination);
    };

    auto addRoute = [&] (int source, int destination, bool carriesAudio)
    {
        outgoing[static_cast<size_t> (source)].push_back (destination);
        ++inDegree[static_cast<size_t> (destination)];

        if (carriesAudio)
        {
            incoming[static_cast<size_t> (destination)].push_back (source);
            unite (source, destination);
        }
    };

    for (int source = 0; source < numTracks; ++source)
    {
        const auto& track = *tracks[static_cast<size_t> (source)];
        const int mainDestination = track.outputTrackIndex;

        if (isTrackRouteConnected (source, mainDestination))
        {
            mainRouteDestination[static_cast<size_t> (source)] = mainDestination;
            addRoute (source, mainDestination, true);
        }

        for (const auto& send : track.sends)
        {
            if (send.outputDeviceTarget != 0 || send.targetSlotIndex >= 0)
                continue;

            if (isTrackRouteConnected (source, send.targetTrackIndex))
                addRoute (source, send.targetTrackIndex, send.enabled);
        }
    }

    std::vector<int> order;
    order.reserve (static_cast<size_t> (numTracks));
    std::vector<int> ready;

    for (int i = 0; i < numTracks; ++i)
        if (inDegree[static_cast<size_t> (i)] == 0)
            ready.push_back (i);

    while (! ready.empty())
    {
        const int current = ready.back();
        ready.pop_back();
        order.push_back (current);

        for (const int destination : outgoing[static_cast<size_t> (current)])
            if (--inDegree[static_cast<size_t> (destination)] == 0)
                ready.push_back (destination);
    }

    if (static_cast<int> (order.size()) != numTracks)
    {
        for (const auto& track : tracks)
        {
            setNodeDelay (track->inputCompensationNode, 0);
            setNodeDelay (track->routeCompensationNode, 0);
            setNodeDelay (track->outputCompensationNode, 0);

            for (const auto& sendNode : track->sendNodes)
                setNodeDelay (sendNode, 0);
        }

        return;
    }

    std::vector<bool> hasSignal (static_cast<size_t> (numTracks), false);

    for (const int index : order)
    {
        const auto& track = *tracks[static_cast<size_t> (index)];
        bool hasInputSignal = track.hasDeviceInput();
        int inputTarget = 0;

        for (const int source : incoming[static_cast<size_t> (index)])
        {
            if (! hasSignal[static_cast<size_t> (source)])
                continue;

            hasInputSignal = true;
            inputTarget = juce::jmax (inputTarget, arrivalLatency[static_cast<size_t> (source)]);
        }

        inputTargetLatency[static_cast<size_t> (index)] = inputTarget;
        arrivalLatency[static_cast<size_t> (index)] = inputTarget + ownLatency[static_cast<size_t> (index)];
        hasSignal[static_cast<size_t> (index)] = hasInputSignal && ! track.muted;
    }

    auto isMainDeviceOutputConnected = [&] (const MixerTrack& track)
    {
        if (track.outputDeviceTarget == 4)
            return false;

        auto destination = track.outputDeviceTarget == 5
                               ? asioVadProRouter.getOutputNode (track.asioVadProOutputDeviceId)
                               : outputNode;

        if (destination == nullptr)
            return false;

        const int offset = track.outputDeviceTarget == 1 ? track.outputChannelOffset : 0;
        const int channels = track.monoOutput ? 1 : 2;
        return offset >= 0 && offset + channels <= destination->getProcessor()->getTotalNumInputChannels();
    };

    auto isSendDeviceOutputConnected = [&] (const TrackSend& send)
    {
        auto destination = send.outputDeviceTarget == 1 ? outputNode
                           : send.outputDeviceTarget == 5
                               ? asioVadProRouter.getOutputNode (send.asioVadProOutputDeviceId)
                               : juce::AudioProcessorGraph::Node::Ptr {};

        if (destination == nullptr)
            return false;

        const int offset = send.outputDeviceTarget == 1 ? send.outputChannelOffset : 0;
        return offset >= 0 && offset + 1 < destination->getProcessor()->getTotalNumInputChannels();
    };

    std::vector<int> groupTargetLatency (static_cast<size_t> (numTracks), 0);
    int longestChain = 0;

    auto includeOutput = [&] (int index)
    {
        if (! hasSignal[static_cast<size_t> (index)])
            return;

        const int root = findRoot (index);
        auto& target = groupTargetLatency[static_cast<size_t> (root)];
        target = juce::jmax (target, arrivalLatency[static_cast<size_t> (index)]);
        longestChain = juce::jmax (longestChain, target);
    };

    for (int i = 0; i < numTracks; ++i)
    {
        const auto& track = *tracks[static_cast<size_t> (i)];

        if (mainRouteDestination[static_cast<size_t> (i)] < 0
            && isMainDeviceOutputConnected (track))
            includeOutput (i);

        for (const auto& send : track.sends)
            if (send.enabled && send.outputDeviceTarget != 0 && isSendDeviceOutputConnected (send))
                includeOutput (i);
    }

    for (int i = 0; i < numTracks; ++i)
    {
        const auto& track = *tracks[static_cast<size_t> (i)];
        const int root = findRoot (i);
        const int groupTarget = groupTargetLatency[static_cast<size_t> (root)];

        setNodeDelay (track.inputCompensationNode,
                      track.hasDeviceInput() ? inputTargetLatency[static_cast<size_t> (i)] : 0);

        int outputDelay = 0;

        if (hasSignal[static_cast<size_t> (i)]
            && mainRouteDestination[static_cast<size_t> (i)] < 0
            && isMainDeviceOutputConnected (track))
            outputDelay = groupTarget - arrivalLatency[static_cast<size_t> (i)];

        setNodeDelay (track.outputCompensationNode, juce::jmax (0, outputDelay));

        int routeDelay = 0;
        const int mainDestination = mainRouteDestination[static_cast<size_t> (i)];

        if (mainDestination >= 0 && hasSignal[static_cast<size_t> (i)])
            routeDelay = inputTargetLatency[static_cast<size_t> (mainDestination)]
                         - arrivalLatency[static_cast<size_t> (i)];

        setNodeDelay (track.routeCompensationNode, juce::jmax (0, routeDelay));

        for (size_t s = 0; s < track.sends.size() && s < track.sendNodes.size(); ++s)
        {
            const auto& send = track.sends[s];
            int sendDelay = 0;

            if (send.enabled && hasSignal[static_cast<size_t> (i)])
            {
                if (send.outputDeviceTarget != 0)
                {
                    if (isSendDeviceOutputConnected (send))
                        sendDelay = groupTarget - arrivalLatency[static_cast<size_t> (i)];
                }
                else if (send.targetSlotIndex < 0
                         && isTrackRouteConnected (i, send.targetTrackIndex))
                {
                    sendDelay = inputTargetLatency[static_cast<size_t> (send.targetTrackIndex)]
                                - arrivalLatency[static_cast<size_t> (i)];
                }
            }

            setNodeDelay (track.sendNodes[s], juce::jmax (0, sendDelay));
        }
    }

    activeChainLatencySamples = longestChain;
}

int MainComponent::getMaxActivePluginChainLatency() const
{
    return activeChainLatencySamples;
}

//==============================================================================
void MainComponent::updateLatencyDisplay()
{
    updateLatencyCompensation();

    auto* device = audioDeviceManager.getCurrentAudioDevice();
    auto sampleRate = device != nullptr ? device->getCurrentSampleRate() : 44100.0;

    if (sampleRate <= 0.0)
        sampleRate = 44100.0;

    // 真实往返 = 输入缓冲 + 最长激活效果链 + 输出缓冲
    const int inputSamples  = device != nullptr ? device->getInputLatencyInSamples()  : 0;
    const int outputSamples = device != nullptr ? device->getOutputLatencyInSamples() : 0;
    const int chainSamples  = getMaxActivePluginChainLatency();
    const int totalSamples  = inputSamples + chainSamples + outputSamples;

    const auto deviceMs = static_cast<double> (inputSamples + outputSamples) * 1000.0 / sampleRate;
    const auto chainMs  = static_cast<double> (chainSamples) * 1000.0 / sampleRate;
    const auto totalMs  = static_cast<double> (totalSamples) * 1000.0 / sampleRate;

    const auto sampleRateText = device != nullptr
                                    ? juce::String (sampleRate / 1000.0, 1) + "kHz"
                                    : juce::String ("--");
    const auto bufferSizeText = device != nullptr
                                    ? juce::String (device->getCurrentBufferSizeSamples())
                                    : juce::String ("--");

    latencyLabel.setText (sampleRateText + " | " + bufferSizeText
                              + " | " + TRANS ("设备") + " " + juce::String (deviceMs, 1) + "ms"
                              + " | " + TRANS ("链路") + " " + juce::String (chainMs, 1) + "ms"
                              + " | " + TRANS ("合计") + " " + juce::String (totalMs, 1) + "ms",
                          juce::dontSendNotification);
}

//==============================================================================
void MainComponent::changeListenerCallback (juce::ChangeBroadcaster* source)
{
    if (source == &audioDeviceManager)
    {
        if (isReconfiguringDevice)
            return;

        isReconfiguringDevice = true;

        // 设备变化前先结束录音与回放，避免采样率/声道数与文件不一致
        stopRecordingSession();
        stopPlaybackSession();

        enableAllDeviceChannels();
        updateMonoOutputState();

        // 设备设置改变后，AudioProcessorPlayer 会重新配置 graph 总线，
        // 需要重建连接以匹配新的通道布局。
        rebuildPluginChain();
        refreshAllTrackRoutingUis();

        isReconfiguringDevice = false;
    }
}

//==============================================================================
int MainComponent::getActiveInputChannelCount() const
{
    auto* device = audioDeviceManager.getCurrentAudioDevice();

    if (device == nullptr)
        return 2;

    const int physical = device->getInputChannelNames().size();
    const int enabled  = audioDeviceManager.getAudioDeviceSetup()
                             .inputChannels.countNumberOfSetBits();

    // ASIO 下实际可用通道数取决于已启用的位图（JUCE 按前 N 路映射）
    return enabled > 0 ? juce::jmin (physical, enabled) : physical;
}

//==============================================================================
void MainComponent::updateMonoOutputState()
{
    auto setup = audioDeviceManager.getAudioDeviceSetup();
    isMonoOutputDevice = (setup.outputChannels.countNumberOfSetBits() == 1);
    monoDeviceLabel.setVisible (isMonoOutputDevice);
}

//==============================================================================
int MainComponent::getActiveOutputChannelCount() const
{
    auto* device = audioDeviceManager.getCurrentAudioDevice();

    if (device == nullptr)
        return 2;

    const int physical = device->getOutputChannelNames().size();
    const int enabled  = audioDeviceManager.getAudioDeviceSetup()
                             .outputChannels.countNumberOfSetBits();

    return enabled > 0 ? juce::jmin (physical, enabled) : physical;
}

//==============================================================================
bool MainComponent::enableAllDeviceChannels()
{
    auto* device = audioDeviceManager.getCurrentAudioDevice();
    if (device == nullptr)
        return false;

    auto setup = audioDeviceManager.getAudioDeviceSetup();

    const auto maxInputChannels  = device->getInputChannelNames().size();
    const auto maxOutputChannels = device->getOutputChannelNames().size();

    if (maxInputChannels <= 0 && maxOutputChannels <= 0)
        return false;

    // 直接启用设备暴露的全部通道，轨道再各自选择输入/输出。
    juce::BigInteger inputs, outputs;

    for (int i = 0; i < maxInputChannels; ++i)
        inputs.setBit (i);

    for (int i = 0; i < maxOutputChannels; ++i)
        outputs.setBit (i);

    if (inputs == setup.inputChannels && outputs == setup.outputChannels)
        return false;

    setup.useDefaultInputChannels  = false;
    setup.useDefaultOutputChannels = false;
    setup.inputChannels  = inputs;
    setup.outputChannels = outputs;

    auto error = audioDeviceManager.setAudioDeviceSetup (setup, true);

    if (error.isNotEmpty())
    {
        statusLabel.setText (TRANS ("音频设备设置错误：") + error,
                             juce::dontSendNotification);
        return false;
    }

    return true;
}

//==============================================================================
namespace
{
    /** 覆盖在主窗口上的半透明遮罩：中央显示内容面板，点击遮罩或按 Esc 关闭。 */
    class ModalOverlayComponent  : public juce::Component
    {
    public:
        ModalOverlayComponent()
        {
            setWantsKeyboardFocus (true);

            closeButton.onClick = [this]
            {
                if (onDismissed != nullptr)
                    onDismissed();
            };
            addAndMakeVisible (closeButton);
        }

        std::function<void()> onDismissed;

        void setContent (std::unique_ptr<juce::Component> newContent,
                         int preferredWidth, int preferredHeight)
        {
            content = std::move (newContent);
            contentWidth  = preferredWidth;
            contentHeight = preferredHeight;

            addAndMakeVisible (*content);

            // 关闭按钮始终显示在内容之上，避免被内容面板遮住
            closeButton.toFront (false);
            resized();
        }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (juce::Colours::black.withAlpha (0.55f));

            g.setColour (MixerLookAndFeel::getBackgroundColour());
            g.fillRoundedRectangle (panelArea.toFloat(), 10.0f);
        }

        void paintOverChildren (juce::Graphics& g) override
        {
            g.setColour (MixerLookAndFeel::getBorderColour());
            g.drawRoundedRectangle (panelArea.toFloat(), 10.0f, 1.0f);
        }

        void resized() override
        {
            const auto w = juce::jmin (contentWidth,  juce::jmax (200, getWidth() - 48));
            const auto h = juce::jmin (contentHeight, juce::jmax (120, getHeight() - 48));

            panelArea = { (getWidth() - w) / 2, (getHeight() - h) / 2, w, h };

            // 内容向内收进一圈，避免其直角背景盖住面板圆角
            if (content != nullptr)
                content->setBounds (panelArea.reduced (8));

            closeButton.setBounds (panelArea.getRight() - 34, panelArea.getY() + 8, 26, 26);
        }

        void mouseDown (const juce::MouseEvent& event) override
        {
            if (! panelArea.contains (event.getPosition()) && onDismissed != nullptr)
                onDismissed();
        }

        bool keyPressed (const juce::KeyPress& key) override
        {
            if (key == juce::KeyPress::escapeKey)
            {
                if (onDismissed != nullptr)
                    onDismissed();

                return true;
            }

            return false;
        }

    private:
        /** 面板右上角的关闭按钮（自绘 X，风格与工具栏关闭按钮一致）。 */
        class CloseButton  : public juce::Button
        {
        public:
            CloseButton() : juce::Button ("closeOverlay")
            {
                setTooltip (TRANS ("关闭"));
            }

            void paintButton (juce::Graphics& g, bool highlighted, bool down) override
            {
                auto bounds = getLocalBounds().toFloat().reduced (2.0f);

                g.setColour (down ? MixerLookAndFeel::getAccentColour()
                                  : highlighted ? MixerLookAndFeel::getElevatedColour()
                                                : juce::Colours::transparentBlack);
                g.fillRoundedRectangle (bounds, 4.0f);

                g.setColour (highlighted ? MixerLookAndFeel::getTextColour()
                                         : MixerLookAndFeel::getMutedTextColour());

                const auto centre = bounds.getCentre();
                constexpr float extent = 5.0f;
                g.drawLine (centre.x - extent, centre.y - extent,
                            centre.x + extent, centre.y + extent, 1.4f);
                g.drawLine (centre.x + extent, centre.y - extent,
                            centre.x - extent, centre.y + extent, 1.4f);
            }
        };

        std::unique_ptr<juce::Component> content;
        juce::Rectangle<int> panelArea;
        int contentWidth = 400;
        int contentHeight = 300;
        CloseButton closeButton;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ModalOverlayComponent)
    };

    //==============================================================================
    /** 通用确认面板内容（用于覆盖在主窗口上的「是否替换」等确认）。 */
    class ConfirmOverlayContent  : public juce::Component
    {
    public:
        ConfirmOverlayContent (const juce::String& titleText,
                               const juce::String& messageText,
                               const juce::String& confirmButtonText)
            : message (messageText)
        {
            title.setText (titleText, juce::dontSendNotification);
            title.setFont (juce::Font (juce::FontOptions (16.0f)).boldened());
            title.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
            title.setJustificationType (juce::Justification::centredLeft);
            addAndMakeVisible (title);

            setupButton (cancelButton, TRANS ("取消"));
            setupButton (confirmButton, confirmButtonText);

            cancelButton.onClick  = [this] { if (onCancel  != nullptr) onCancel(); };
            confirmButton.onClick = [this] { if (onConfirm != nullptr) onConfirm(); };

            setSize (400, 170);
        }

        std::function<void()> onConfirm;
        std::function<void()> onCancel;

        void paint (juce::Graphics& g) override
        {
            g.setColour (MixerLookAndFeel::getMutedTextColour());
            g.setFont (juce::Font (juce::FontOptions (13.0f)));
            g.drawFittedText (message, messageArea, juce::Justification::topLeft, 3);
        }

        void resized() override
        {
            auto area = getLocalBounds().reduced (4);

            title.setBounds (area.removeFromTop (26));
            area.removeFromTop (6);

            auto buttonsRow = area.removeFromBottom (30);
            confirmButton.setBounds (buttonsRow.removeFromRight (88));
            buttonsRow.removeFromRight (10);
            cancelButton.setBounds (buttonsRow.removeFromRight (88));

            area.removeFromBottom (10);
            messageArea = area;
        }

    private:
        void setupButton (juce::TextButton& button, const juce::String& text)
        {
            button.setButtonText (text);
            button.setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getElevatedColour());
            button.setColour (juce::TextButton::textColourOffId, MixerLookAndFeel::getTextColour());
            addAndMakeVisible (button);
        }

        juce::Label title;
        juce::String message;
        juce::Rectangle<int> messageArea;
        juce::TextButton cancelButton;
        juce::TextButton confirmButton;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (ConfirmOverlayContent)
    };

    //==============================================================================
    class RenameOverlayContent  : public juce::Component
    {
    public:
        RenameOverlayContent (const juce::String& titleText, const juce::String& initialName)
        {
            title.setText (titleText, juce::dontSendNotification);
            title.setFont (juce::Font (juce::FontOptions (16.0f)).boldened());
            title.setColour (juce::Label::textColourId, MixerLookAndFeel::getTextColour());
            addAndMakeVisible (title);

            nameEditor.setMultiLine (false);
            nameEditor.setReturnKeyStartsNewLine (false);
            nameEditor.setInputRestrictions (60);
            nameEditor.setText (initialName, juce::dontSendNotification);
            nameEditor.setColour (juce::TextEditor::backgroundColourId, MixerLookAndFeel::getElevatedColour());
            nameEditor.setColour (juce::TextEditor::textColourId, MixerLookAndFeel::getTextColour());
            nameEditor.setColour (juce::TextEditor::outlineColourId, MixerLookAndFeel::getBorderColour());
            nameEditor.setColour (juce::TextEditor::focusedOutlineColourId, MixerLookAndFeel::getAccentColour());
            nameEditor.onReturnKey = [this] { submit(); };
            nameEditor.onEscapeKey = [this] { if (onCancel != nullptr) onCancel(); };
            addAndMakeVisible (nameEditor);

            setupButton (cancelButton, TRANS ("取消"));
            setupButton (confirmButton, TRANS ("重命名"));
            cancelButton.onClick = [this] { if (onCancel != nullptr) onCancel(); };
            confirmButton.onClick = [this] { submit(); };

            setSize (400, 170);
        }

        std::function<void (const juce::String&)> onConfirm;
        std::function<void()> onCancel;

        void focusNameEditor()
        {
            nameEditor.grabKeyboardFocus();
            nameEditor.selectAll();
        }

        void resized() override
        {
            auto area = getLocalBounds().reduced (4);
            title.setBounds (area.removeFromTop (26));
            area.removeFromTop (12);

            auto buttonsRow = area.removeFromBottom (30);
            confirmButton.setBounds (buttonsRow.removeFromRight (88));
            buttonsRow.removeFromRight (10);
            cancelButton.setBounds (buttonsRow.removeFromRight (88));

            area.removeFromBottom (12);
            nameEditor.setBounds (area.removeFromTop (32));
        }

    private:
        void setupButton (juce::TextButton& button, const juce::String& text)
        {
            button.setButtonText (text);
            button.setColour (juce::TextButton::buttonColourId, MixerLookAndFeel::getElevatedColour());
            button.setColour (juce::TextButton::textColourOffId, MixerLookAndFeel::getTextColour());
            addAndMakeVisible (button);
        }

        void submit()
        {
            if (onConfirm != nullptr)
                onConfirm (nameEditor.getText());
        }

        juce::Label title;
        juce::TextEditor nameEditor;
        juce::TextButton cancelButton;
        juce::TextButton confirmButton;
    };
}

//==============================================================================
void MainComponent::runFirstLaunchAudioSetup()
{
    AppSettings::getInstance().markFirstLaunchCompleted();

    // 自动检测 ASIO：存在 ASIO 驱动且至少有一个可用设备时，默认切换到 ASIO
    for (auto* type : audioDeviceManager.getAvailableDeviceTypes())
    {
        if (type == nullptr || type->getTypeName() != "ASIO")
            continue;

        type->scanForDevices();
        const auto deviceNames = type->getDeviceNames();

        if (! deviceNames.isEmpty())
        {
            // 多个 ASIO 设备时跳过 FL Studio ASIO（虚拟驱动，延迟高且不适合作为主设备）
            auto chosen = deviceNames[0];

            if (deviceNames.size() > 1)
            {
                for (const auto& name : deviceNames)
                {
                    if (! name.containsIgnoreCase ("FL Studio"))
                    {
                        chosen = name;
                        break;
                    }
                }
            }

            audioDeviceManager.setCurrentAudioDeviceType ("ASIO", false);

            juce::AudioDeviceManager::AudioDeviceSetup setup;
            setup.outputDeviceName = chosen;    // ASIO 输入/输出必须同属一个驱动
            setup.inputDeviceName  = chosen;
            setup.useDefaultInputChannels  = true;
            setup.useDefaultOutputChannels = true;

            audioDeviceManager.setAudioDeviceSetup (setup, true);
            saveAudioDeviceStateToSettings();
        }

        break;
    }

    // 打开设置弹窗（默认就是“音频”页），便于用户确认设备
    if (settingsOverlay == nullptr)
        toggleSettings();
}

//==============================================================================
void MainComponent::toggleSettings()
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法修改设置"), juce::dontSendNotification);
        return;
    }

    // 已打开时置前，不重复创建
    if (settingsOverlay != nullptr)
    {
        settingsOverlay->toFront (true);
        return;
    }

    updateShortcutNameCaches();

    auto content = std::make_unique<SettingsComponent> (audioDeviceManager, bluetoothManager,
                                                        asioVadProRouter);
    content->addListener (this);

    auto* contentPtr = content.get();
    auto overlay = std::make_unique<ModalOverlayComponent>();
    overlay->setContent (std::move (content), 648, 560);

    overlay->onDismissed = [safeThis = juce::Component::SafePointer<MainComponent> (this)]
    {
        juce::MessageManager::callAsync ([safeThis]
        {
            if (safeThis != nullptr)
                safeThis->dismissSettingsOverlay();
        });
    };

    addAndMakeVisible (*overlay);
    settingsOverlay = std::move (overlay);
    settingsOverlay->setBounds (getLocalBounds());
    settingsOverlay->toFront (true);
    settingsOverlay->grabKeyboardFocus();
    contentPtr->grabInitialFocus();

    // 面板 648×560，覆盖层两侧各留 24px，主窗口临时撑到能完整显示
    setOverlayWindowMinimum (648 + 48, 560 + 48);
}

//==============================================================================
void MainComponent::dismissSettingsOverlay()
{
    if (settingsOverlay == nullptr)
        return;

    removeChildComponent (settingsOverlay.get());
    settingsOverlay.reset();

    if (audioGraph != nullptr)
    {
        const std::vector<AsioVadProRouter::Endpoint> oldEndpoints = asioVadProRouter.getEndpoints();
        asioVadProRouter.initialise (*audioGraph);
        const auto& newEndpoints = asioVadProRouter.getEndpoints();
        bool endpointsChanged = oldEndpoints.size() != newEndpoints.size();

        for (size_t i = 0; ! endpointsChanged && i < oldEndpoints.size(); ++i)
            endpointsChanged = oldEndpoints[i].id != newEndpoints[i].id;

        if (endpointsChanged)
        {
            rebuildPluginChain();
            refreshAllTrackRoutingUis();
            refreshAllSendStripUis();
        }
    }

    setOverlayWindowMinimum (0, 0);
}

//==============================================================================
void MainComponent::toggleTracksManager()
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法管理轨道"), juce::dontSendNotification);
        return;
    }

    if (tracksOverlay != nullptr)
    {
        tracksOverlay->toFront (true);
        return;
    }

    auto content = std::make_unique<TracksSettingsComponent> (*this);
    const int contentWidth = content->getWidth();
    const int contentHeight = content->getHeight();

    auto overlay = std::make_unique<ModalOverlayComponent>();
    overlay->setContent (std::move (content), contentWidth + 16, contentHeight + 16);

    overlay->onDismissed = [safeThis = juce::Component::SafePointer<MainComponent> (this)]
    {
        juce::MessageManager::callAsync ([safeThis]
        {
            if (safeThis != nullptr)
                safeThis->dismissTracksOverlay();
        });
    };

    addAndMakeVisible (*overlay);
    tracksOverlay = std::move (overlay);
    tracksOverlay->setBounds (getLocalBounds());
    tracksOverlay->toFront (true);
    tracksOverlay->grabKeyboardFocus();

    setOverlayWindowMinimum (contentWidth + 16 + 48, contentHeight + 16 + 48);
}

//==============================================================================
void MainComponent::dismissTracksOverlay()
{
    if (tracksOverlay == nullptr)
        return;

    removeChildComponent (tracksOverlay.get());
    tracksOverlay.reset();

    setOverlayWindowMinimum (0, 0);
}

//==============================================================================
void MainComponent::toggleRecordingPanel()
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法录音"), juce::dontSendNotification);
        return;
    }

    if (recordingWindow == nullptr)
    {
        auto content = std::make_unique<RecordingPanelComponent>();

        content->setFolder (recordingFolder);

        content->onFolderChanged = [this] (const juce::File& folder) { recordingFolder = folder; };
        content->onStartRecording = [this] (const std::vector<int>& trackIndices)
        {
            startRecordingSession (trackIndices);
        };
        content->onStopRecording = [this] { stopRecordingSession(); };
        content->onStopPlayback = [this] { stopPlaybackSession(); };
        content->onPlay = [this] { startPlaybackSession(); };
        content->onLoopRangeChanged = [this] (double startSeconds, double endSeconds)
        {
            loopRangeStart = startSeconds;
            loopRangeEnd = endSeconds;

            for (int i = 0; i < maxRecordingLanes; ++i)
                if (auto* playback = getPlayback (playbackTrackIndices[i]))
                {
                    if (endSeconds > startSeconds)
                        playback->setLoopRange (startSeconds, endSeconds);
                    else
                        playback->clearLoopRange();
                }

            // 播放头不在框选范围内时移动到起点
            if (endSeconds > startSeconds
                && (recordingPlayheadSeconds < startSeconds || recordingPlayheadSeconds >= endSeconds))
            {
                recordingPlayheadSeconds = startSeconds;

                if (recordingPage != nullptr)
                    recordingPage->setPlaybackPosition (recordingPlayheadSeconds);
            }

            refreshRecordingPanelState();
        };
        content->onClose = [this]
        {
            if (recordingWindow != nullptr)
                recordingWindow->setVisible (false);
        };
        content->onLaneRemoved = [this]
        {
            if (recordingActive)
                return;

            stopPlaybackSession();

            // 录音轨与轨道索引的对应关系已变化，清空回放绑定避免错位
            for (int i = 0; i < maxRecordingLanes; ++i)
            {
                playbackTrackIndices[i] = -1;
                playbackFiles[i] = {};
            }

            recordingPlayheadSeconds = 0.0;
            loadRecordingWaveforms();
            refreshRecordingPanelState();
        };
        content->onSeek = [this] (double seconds)
        {
            recordingPlayheadSeconds = seconds;

            for (int i = 0; i < maxRecordingLanes; ++i)
                if (auto* playback = getPlayback (playbackTrackIndices[i]))
                    playback->setPositionSeconds (seconds);

            if (recordingPage != nullptr)
                recordingPage->setPlaybackPosition (seconds);
        };

        auto* contentPtr = content.get();

        auto window = std::make_unique<RecordingWindow>();
        window->setContentOwned (content.release(), true);
        window->centreWithSize (920, 600);
        window->onCloseRequested = [this]
        {
            if (recordingWindow != nullptr)
                recordingWindow->setVisible (false);
        };

        recordingWindow = std::move (window);
        recordingPage = contentPtr;

        refreshRecordingPanelTracks();
        loadRecordingWaveforms();
    }
    else
    {
        refreshRecordingPanelTracks();
    }

    recordingWindow->setVisible (true);
    recordingWindow->toFront (true);
    refreshRecordingPanelState();
}

//==============================================================================
void MainComponent::togglePluginMonitor()
{
    if (pluginMonitorWindow == nullptr)
    {
        auto window = std::make_unique<PluginMonitorWindow>();
        auto& content = window->getMonitorContent();

        content.onRefreshRequested = [this]()
        {
            PluginMonitorSnapshot snapshot;
            auto* device = audioDeviceManager.getCurrentAudioDevice();
            snapshot.sampleRate = device != nullptr ? device->getCurrentSampleRate() : 44100.0;

            if (snapshot.sampleRate <= 0.0)
                snapshot.sampleRate = 44100.0;

            snapshot.deviceLatencySamples = device != nullptr
                                                ? device->getOutputLatencyInSamples()
                                                : 0;
            snapshot.inputLatencySamples = device != nullptr
                                               ? device->getInputLatencyInSamples()
                                               : 0;
            snapshot.maxActiveChainLatencySamples = getMaxActivePluginChainLatency();

            auto appendTrack = [&snapshot] (const MixerTrack& track)
            {
                for (int slotIndex = 0; slotIndex < maxNumPluginSlots; ++slotIndex)
                {
                    const auto& graphNode = track.pluginSlotNodes[slotIndex];
                    const auto& state = track.slotStates[slotIndex];

                    if (graphNode == nullptr || ! state.isValid())
                        continue;

                    auto* plugin = dynamic_cast<PluginNode*> (graphNode->getProcessor());

                    if (plugin == nullptr)
                        continue;

                    PluginMonitorEntry entry;
                    entry.trackIndex = track.index;
                    entry.slotIndex = slotIndex;
                    entry.trackName = track.name;
                    entry.pluginName = pluginSlotDisplayName (state);

                    if (entry.pluginName.isEmpty())
                        entry.pluginName = plugin->getName();

                    entry.bypassed = state.bypassed;
                    entry.cpuPercent = ! entry.bypassed && ! plugin->hasCrashed()
                                           ? juce::jmax (0.0f, plugin->getProcessingLoadPercent())
                                           : 0.0f;
                    entry.latencySamples = plugin->getReportedLatencySamples()
                                           + plugin->getBridgeLatencySamples();
                    snapshot.entries.push_back (std::move (entry));
                }
            };

            for (const auto& track : tracks)
                if (track != nullptr)
                    appendTrack (*track);

            return snapshot;
        };

        content.onBypassChanged = [this] (int trackIndex, int slotIndex, bool shouldBypass)
        {
            setSlotBypassState (trackIndex, slotIndex, shouldBypass);
        };

        window->onCloseRequested = [this]
        {
            if (pluginMonitorWindow != nullptr)
                pluginMonitorWindow->setVisible (false);
        };
        content.onCloseRequested = [this]
        {
            if (pluginMonitorWindow != nullptr)
                pluginMonitorWindow->setVisible (false);
        };

        pluginMonitorWindow = std::move (window);
    }

    pluginMonitorWindow->setVisible (true);
    pluginMonitorWindow->toFront (true);
    pluginMonitorWindow->getMonitorContent().refreshNow();
}

//==============================================================================
void MainComponent::dismissRecordingOverlay()
{
    if (recordingWindow == nullptr)
        return;

    stopRecordingSession();
    stopPlaybackSession();

    recordingPage = nullptr;
    recordingWindow.reset();
}

//==============================================================================
RecordTapProcessor* MainComponent::getRecordTap (int trackIndex) const
{
    auto* track = getTrack (trackIndex);

    if (track == nullptr || track->recordTapNode == nullptr)
        return nullptr;

    return dynamic_cast<RecordTapProcessor*> (track->recordTapNode->getProcessor());
}

PlaybackProcessor* MainComponent::getPlayback (int trackIndex) const
{
    auto* track = getTrack (trackIndex);

    if (track == nullptr || track->playbackNode == nullptr)
        return nullptr;

    return dynamic_cast<PlaybackProcessor*> (track->playbackNode->getProcessor());
}

//==============================================================================
void MainComponent::startRecordingSession (const std::vector<int>& trackIndices)
{
    if (recordingActive || audioGraph == nullptr)
        return;

    // 每个元素对应一条录音轨；校验轨道有效且不重复
    std::vector<MixerTrack*> selected;
    selected.reserve (trackIndices.size());

    for (int trackIndex : trackIndices)
    {
        auto* track = getTrack (trackIndex);

        if (track == nullptr || ! track->hasDeviceInput())
            continue;

        const bool duplicate = std::any_of (selected.begin(), selected.end(),
                                            [track] (const MixerTrack* existing)
                                            {
                                                return existing == track;
                                            });

        if (! duplicate)
            selected.push_back (track);

        if (static_cast<int> (selected.size()) >= maxRecordingLanes)
            break;
    }

    if (selected.empty())
    {
        statusLabel.setText (TRANS ("请先选择录音轨道"), juce::dontSendNotification);
        refreshRecordingPanelState();
        return;
    }

    if (recordingFolder == juce::File() || ! recordingFolder.isDirectory())
    {
        statusLabel.setText (TRANS ("请先选择录音保存文件夹"), juce::dontSendNotification);
        refreshRecordingPanelState();
        return;
    }

    // 录音期间停止回放，避免把自己的回放录进去
    stopPlaybackSession();

    double sampleRate = audioGraph->getSampleRate();

    if (sampleRate <= 0.0)
        sampleRate = 48000.0;

    recordingWriteThread.startThread();

    for (int i = 0; i < maxRecordingLanes; ++i)
    {
        recordingTrackIndices[i] = -1;
        recordingFiles[i] = {};
    }

    const auto stamp = juce::Time::getCurrentTime().formatted ("%Y%m%d_%H%M%S");
    bool started = true;

    for (size_t i = 0; i < selected.size() && started; ++i)
    {
        auto* track = selected[i];

        auto* tap = getRecordTap (track->index);

        if (tap == nullptr)
        {
            started = false;
            break;
        }

        tap->resetPeakAccumulator();

        const int numChannels = track->monoInput ? 1 : 2;
        const auto baseName = TRANS ("录音") + "_" + stamp + "_"
                                + juce::File::createLegalFileName (track->name);
        auto file = recordingFolder.getChildFile (baseName + ".wav");

        if (file.existsAsFile())
            file = file.getNonexistentSibling (false);

        std::unique_ptr<juce::OutputStream> stream (file.createOutputStream());

        if (stream == nullptr)
        {
            started = false;
            break;
        }

        juce::WavAudioFormat wavFormat;
        const auto options = juce::AudioFormatWriterOptions{}
                                 .withSampleRate (sampleRate)
                                 .withNumChannels (numChannels)
                                 .withBitsPerSample (24);

        auto writer = wavFormat.createWriterFor (stream, options);

        if (writer == nullptr)
        {
            started = false;
            break;
        }

        const int bufferSamples = juce::jmax (8192, static_cast<int> (sampleRate * 2.0));
        auto threaded = std::make_unique<juce::AudioFormatWriter::ThreadedWriter> (
            writer.release(), recordingWriteThread, bufferSamples);

        {
            const juce::ScopedLock sl (audioGraph->getCallbackLock());
            tap->setWriter (threaded.get());
        }

        recordingWriters[i] = std::move (threaded);
        recordingTrackIndices[i] = track->index;
        recordingFiles[i] = file;
    }

    if (! started)
    {
        // 回滚已启动的部分
        for (int i = 0; i < maxRecordingLanes; ++i)
        {
            if (auto* tap = getRecordTap (recordingTrackIndices[i]))
            {
                const juce::ScopedLock sl (audioGraph->getCallbackLock());
                tap->clearWriter();
            }

            recordingWriters[i].reset();

            if (recordingFiles[i] != juce::File())
                recordingFiles[i].deleteFile();

            recordingTrackIndices[i] = -1;
            recordingFiles[i] = {};
        }

        recordingWriteThread.stopThread (2000);
        statusLabel.setText (TRANS ("录音启动失败：无法创建录音文件"), juce::dontSendNotification);
        refreshRecordingPanelState();
        return;
    }

    recordingActive = true;
    loopRangeStart = -1.0;
    loopRangeEnd = -1.0;

    for (int i = 0; i < maxRecordingLanes; ++i)
    {
        playbackTrackIndices[i] = recordingTrackIndices[i];
        playbackFiles[i] = recordingFiles[i];
    }

    if (recordingPage != nullptr)
    {
        for (int i = 0; i < maxRecordingLanes; ++i)
        {
            if (recordingTrackIndices[i] >= 0)
            {
                // 录音过程中实时追加峰值，与面板共享同一份数据
                auto data = std::make_shared<RecordingWaveformData>();
                data->sampleRate = sampleRate;
                data->bucketSize = RecordTapProcessor::peakBucketSize;

                liveWaveformData[i] = data;
                recordingPage->setWaveformData (i, data);
            }
            else
            {
                liveWaveformData[i].reset();
                recordingPage->setWaveformData (i, nullptr);
            }
        }

        recordingPage->setPlaybackPosition (0.0);
    }

    refreshRecordingPanelState();
}

//==============================================================================
void MainComponent::stopRecordingSession()
{
    const bool anyWriterActive = std::any_of (recordingWriters, recordingWriters + maxRecordingLanes,
                                              [] (const auto& writer) { return writer != nullptr; });

    if (! recordingActive && ! anyWriterActive)
        return;

    // 先把音频线程对写盘器的引用摘掉，再释放（析构即 flush + 关闭文件）
    if (audioGraph != nullptr)
        for (int i = 0; i < maxRecordingLanes; ++i)
            if (auto* tap = getRecordTap (recordingTrackIndices[i]))
            {
                const juce::ScopedLock sl (audioGraph->getCallbackLock());
                tap->clearWriter();
            }

    for (auto& writer : recordingWriters)
        writer.reset();

    recordingWriteThread.stopThread (2000);
    recordingActive = false;

    for (int i = 0; i < maxRecordingLanes; ++i)
    {
        playbackTrackIndices[i] = recordingTrackIndices[i];
        playbackFiles[i] = recordingFiles[i];
    }

    loadRecordingWaveforms();

    for (auto& data : liveWaveformData)
        data.reset();

    refreshRecordingPanelState();
}

//==============================================================================
void MainComponent::refreshRecordingPanelTracks()
{
    if (recordingPage == nullptr)
        return;

    std::vector<RecordingPanelComponent::TrackOption> options;

    for (auto& track : tracks)
        if (track->hasDeviceInput())
            options.push_back ({ track->index, track->name });

    recordingPage->setTracks (options);
}

//==============================================================================
void MainComponent::loadRecordingWaveforms()
{
    if (recordingPage == nullptr)
        return;

    const int laneCount = recordingPage->getLaneCount();

    for (int i = 0; i < maxRecordingLanes; ++i)
    {
        const bool valid = i < laneCount
                        && playbackTrackIndices[i] >= 0
                        && playbackFiles[i].existsAsFile();

        recordingPage->setWaveformData (i, valid ? RecordingWaveformData::load (playbackFiles[i])
                                                 : nullptr);
    }

    recordingPlayheadSeconds = 0.0;
    loopRangeStart = -1.0;
    loopRangeEnd = -1.0;
    recordingPage->setPlaybackPosition (0.0);
}

//==============================================================================
void MainComponent::updateLiveWaveforms()
{
    if (recordingPage == nullptr)
        return;

    constexpr int maxPeaksPerTick = 4096;
    static std::vector<RecordTapProcessor::Peak> scratch (static_cast<size_t> (maxPeaksPerTick));

    double recordedLength = 0.0;

    for (int lane = 0; lane < maxRecordingLanes; ++lane)
    {
        auto* tap = getRecordTap (recordingTrackIndices[lane]);
        auto& data = liveWaveformData[lane];

        if (tap == nullptr || data == nullptr)
            continue;

        bool appended = false;

        while (true)
        {
            const int count = tap->readPeaks (scratch.data(), maxPeaksPerTick);

            for (int i = 0; i < count; ++i)
                data->peaks.push_back ({ scratch[static_cast<size_t> (i)].minValue,
                                         scratch[static_cast<size_t> (i)].maxValue });

            if (count == 0)
                break;

            appended = true;

            if (count < maxPeaksPerTick)
                break;
        }

        if (appended)
        {
            data->lengthSeconds = static_cast<double> (data->peaks.size()) * data->bucketSize
                                    / juce::jmax (1.0, data->sampleRate);

            recordingPage->notifyWaveformDataUpdated (lane);
        }

        recordedLength = juce::jmax (recordedLength, data->lengthSeconds);
    }

    // 录音时播放头跟随录到的位置
    recordingPage->setPlaybackPosition (recordedLength);
}

//==============================================================================
void MainComponent::startPlaybackSession()
{
    if (recordingActive)
        return;

    bool startedAny = false;

    for (int i = 0; i < maxRecordingLanes; ++i)
    {
        const int trackIndex = playbackTrackIndices[i];

        if (trackIndex < 0 || ! playbackFiles[i].existsAsFile())
            continue;

        auto* playback = getPlayback (trackIndex);

        if (playback == nullptr)
            continue;

        if (! playback->hasFile() || playback->getLoadedFile() != playbackFiles[i])
            if (! playback->loadFile (playbackFiles[i]))
                continue;

        if (loopRangeEnd > loopRangeStart)
            playback->setLoopRange (loopRangeStart, loopRangeEnd);
        else
            playback->clearLoopRange();

        double startSeconds = recordingPlayheadSeconds;

        if (loopRangeEnd > loopRangeStart
            && (startSeconds < loopRangeStart || startSeconds >= loopRangeEnd))
            startSeconds = loopRangeStart;

        recordingPlayheadSeconds = startSeconds;

        playback->setPositionSeconds (startSeconds);
        playback->startPlayback();
        startedAny = true;
    }

    if (! startedAny)
        statusLabel.setText (TRANS ("没有可回放的录音"), juce::dontSendNotification);

    refreshRecordingPanelState();
}

//==============================================================================
void MainComponent::stopPlaybackSession()
{
    for (int i = 0; i < maxRecordingLanes; ++i)
        if (auto* playback = getPlayback (playbackTrackIndices[i]))
        {
            playback->stopPlayback();

            if (playback->hasFile())
            {
                recordingPlayheadSeconds = playback->getPositionSeconds();

                if (recordingPage != nullptr)
                    recordingPage->setPlaybackPosition (recordingPlayheadSeconds);
            }
        }

    refreshRecordingPanelState();
}

//==============================================================================
void MainComponent::refreshRecordingPanelState()
{
    if (recordingPage == nullptr)
        return;

    const int laneCount = recordingPage->getLaneCount();

    bool playing = false;
    double position = 0.0;
    double length = 0.0;
    bool hasRecording = false;
    int recordingLaneCount = 0;
    juce::File firstFile;

    for (int i = 0; i < juce::jmin (laneCount, maxRecordingLanes); ++i)
    {
        if (playbackTrackIndices[i] >= 0 && playbackFiles[i].existsAsFile())
        {
            hasRecording = true;
            ++recordingLaneCount;

            if (firstFile == juce::File())
                firstFile = playbackFiles[i];
        }

        if (auto* playback = getPlayback (playbackTrackIndices[i]))
        {
            playing = playing || playback->isPlaying();

            if (length <= 0.0)
            {
                position = playback->getPositionSeconds();
                length = playback->getLengthSeconds();
            }
        }
    }

    auto formatTime = [] (double seconds)
    {
        const int total = juce::jmax (0, static_cast<int> (seconds));
        return juce::String::formatted ("%d:%02d", total / 60, total % 60);
    };

    juce::String status;

    if (recordingActive)
    {
        status = TRANS ("录音中…");
    }
    else if (playing)
    {
        status = TRANS ("回放中 ") + formatTime (position) + " / " + formatTime (length);
    }
    else if (hasRecording)
    {
        status = TRANS ("录音就绪：") + firstFile.getFileName()
                    + (recordingLaneCount > 1 ? " " + TRANS ("（多轨）") : juce::String());
    }
    else
    {
        status = TRANS ("选择轨道与保存文件夹后开始录音");
    }

    recordingPage->setState (recordingActive, playing, hasRecording, status);
}

//==============================================================================
void MainComponent::showConfirmOverlay (const juce::String& title,
                                        const juce::String& message,
                                        const juce::String& confirmButtonText,
                                        std::function<void()> onConfirm)
{
    if (confirmOverlay != nullptr)
        return;

    auto content = std::make_unique<ConfirmOverlayContent> (title, message, confirmButtonText);

    juce::Component::SafePointer<MainComponent> safeThis (this);

    content->onCancel = [safeThis]
    {
        juce::MessageManager::callAsync ([safeThis]
        {
            if (safeThis != nullptr)
                safeThis->dismissConfirmOverlay();
        });
    };

    content->onConfirm = [safeThis, onConfirm = std::move (onConfirm)]
    {
        juce::MessageManager::callAsync ([safeThis, onConfirm]
        {
            if (safeThis != nullptr)
                safeThis->dismissConfirmOverlay();

            onConfirm();
        });
    };

    auto overlay = std::make_unique<ModalOverlayComponent>();
    overlay->setContent (std::move (content), 400, 170);
    overlay->onDismissed = [safeThis]
    {
        juce::MessageManager::callAsync ([safeThis]
        {
            if (safeThis != nullptr)
                safeThis->dismissConfirmOverlay();
        });
    };

    addAndMakeVisible (*overlay);
    confirmOverlay = std::move (overlay);
    confirmOverlay->setBounds (getLocalBounds());
    confirmOverlay->toFront (true);
    confirmOverlay->grabKeyboardFocus();

    setOverlayWindowMinimum (400 + 48, 170 + 48);
}

//==============================================================================
void MainComponent::dismissConfirmOverlay()
{
    if (confirmOverlay == nullptr)
        return;

    removeChildComponent (confirmOverlay.get());
    confirmOverlay.reset();

    setOverlayWindowMinimum (0, 0);
}

//==============================================================================
void MainComponent::showRenameOverlay (const juce::String& title, const juce::String& initialName,
                                     std::function<void (const juce::String&)> onRename)
{
    if (confirmOverlay != nullptr)
        return;

    auto content = std::make_unique<RenameOverlayContent> (title, initialName);
    auto* contentPtr = content.get();
    juce::Component::SafePointer<MainComponent> safeThis (this);

    content->onCancel = [safeThis]
    {
        juce::MessageManager::callAsync ([safeThis]
        {
            if (safeThis != nullptr)
                safeThis->dismissConfirmOverlay();
        });
    };

    content->onConfirm = [safeThis, onRename = std::move (onRename)] (const juce::String& newName)
    {
        juce::MessageManager::callAsync ([safeThis, onRename, newName]
        {
            if (safeThis != nullptr)
                safeThis->dismissConfirmOverlay();

            onRename (newName);
        });
    };

    auto overlay = std::make_unique<ModalOverlayComponent>();
    overlay->setContent (std::move (content), 400, 170);
    overlay->onDismissed = [safeThis]
    {
        juce::MessageManager::callAsync ([safeThis]
        {
            if (safeThis != nullptr)
                safeThis->dismissConfirmOverlay();
        });
    };

    addAndMakeVisible (*overlay);
    confirmOverlay = std::move (overlay);
    confirmOverlay->setBounds (getLocalBounds());
    confirmOverlay->toFront (true);
    contentPtr->focusNameEditor();

    setOverlayWindowMinimum (400 + 48, 170 + 48);
}

//==============================================================================
void MainComponent::showLockDialog()
{
    if (lockOverlay != nullptr)
        return;

    const bool unlocking = settingsLocked;

    auto content = std::make_unique<SlideToConfirmComponent> (
        unlocking ? TRANS ("解锁所有设置") : TRANS ("锁定所有设置"),
        unlocking ? TRANS ("向右滑动以解锁所有设置")
                  : TRANS ("向右滑动以锁定所有设置"));

    auto* slider = content.get();

    auto overlay = std::make_unique<ModalOverlayComponent>();
    overlay->setContent (std::move (content), 420, 190);

    slider->onConfirmed = [safeThis = juce::Component::SafePointer<MainComponent> (this)]
    {
        if (safeThis == nullptr)
            return;

        safeThis->setSettingsLocked (! safeThis->settingsLocked);

        juce::MessageManager::callAsync ([safeThis]
        {
            if (safeThis != nullptr)
                safeThis->dismissLockOverlay();
        });
    };

    overlay->onDismissed = [safeThis = juce::Component::SafePointer<MainComponent> (this)]
    {
        juce::MessageManager::callAsync ([safeThis]
        {
            if (safeThis != nullptr)
                safeThis->dismissLockOverlay();
        });
    };

    addAndMakeVisible (*overlay);
    lockOverlay = std::move (overlay);
    lockOverlay->setBounds (getLocalBounds());
    lockOverlay->toFront (true);
    lockOverlay->grabKeyboardFocus();
}

//==============================================================================
void MainComponent::dismissLockOverlay()
{
    if (lockOverlay == nullptr)
        return;

    removeChildComponent (lockOverlay.get());
    lockOverlay.reset();
}

//==============================================================================
void MainComponent::setSettingsLocked (bool shouldLock)
{
    if (settingsLocked == shouldLock)
        return;

    settingsLocked = shouldLock;
    lockButton.setLocked (shouldLock);

    for (auto& track : tracks)
        if (track != nullptr && track->strip != nullptr)
            track->strip->setSettingsLocked (shouldLock);

    // 锁定时关闭已打开的设置/插件编辑器窗口，避免绕过锁定继续修改
    if (shouldLock)
    {
        closeAllPluginEditors();

        settingsOverlay.reset();
        tracksOverlay.reset();
        setOverlayWindowMinimum (0, 0);

    }

    statusLabel.setText (shouldLock ? TRANS ("已锁定所有设置")
                                    : TRANS ("已解锁所有设置"),
                         juce::dontSendNotification);
}

//==============================================================================
MixerTrack* MainComponent::getTrack (int index)
{
    if (juce::isPositiveAndBelow (index, static_cast<int> (tracks.size())))
        return tracks[static_cast<size_t> (index)].get();

    return nullptr;
}

const MixerTrack* MainComponent::getTrack (int index) const
{
    if (juce::isPositiveAndBelow (index, static_cast<int> (tracks.size())))
        return tracks[static_cast<size_t> (index)].get();

    return nullptr;
}

//==============================================================================
MixerTrack* MainComponent::createTrack (int index, const juce::String& name,
                                        int inputChannelOffset, bool monoInput,
                                        int outputChannelOffset, bool monoOutput,
                                        TrackKind kind)
{
    if (audioGraph == nullptr)
        return nullptr;

    auto track = std::make_unique<MixerTrack>();
    track->index = index;
    track->name = name;
    track->isBus = (kind == TrackKind::bus);
    track->inputChannelOffset = inputChannelOffset;
    track->monoInput = monoInput;
    // 未指定输出偏移时默认使用设备的第一对立体声输出（通道 1/2），
    // 而不是按轨道序号依次占用后续输出通道。
    track->outputChannelOffset = (outputChannelOffset >= 0) ? outputChannelOffset : 0;
    track->monoOutput = monoOutput;
    track->muted = false;
    track->outputTrackIndex = -1;
    track->slotSidechainTracks.fill (-1);

    // 若设备已打开，按实际可用通道数校正该轨的输入/输出配置
    if (audioDeviceManager.getCurrentAudioDevice() != nullptr)
    {
        // BUS 轨没有硬件输入，不需要校正输入通道
        if (track->hasDeviceInput())
        {
            const int maxIn = getActiveInputChannelCount();
            const int needed = track->inputChannelOffset + (track->monoInput ? 1 : 2);

            if (maxIn <= 0)
            {
                track->inputChannelOffset = 0;
                track->monoInput = true;
            }
            else if (needed > maxIn)
            {
                // 设备通道数不足以容纳默认的立体声对时，退化为“每轨独占一路单声道”，
                // 这样 2 进设备上也能得到两条彼此独立、分别计量的轨道。
                track->inputChannelOffset = (index < maxIn) ? index : (index % maxIn);
                track->monoInput = true;
            }
        }

        // 输出侧：设备输出不足时默认并入主输出对（多轨求和），
        // 而不是强行拆成单声道分散到不同输出口。
        const int maxOut = getActiveOutputChannelCount();
        const int neededOut = track->outputChannelOffset + (track->monoOutput ? 1 : 2);

        if (maxOut <= 0)
        {
            track->outputChannelOffset = 0;
            track->monoOutput = true;
        }
        else if (neededOut > maxOut)
        {
            track->outputChannelOffset = 0;
            track->monoOutput = (maxOut <= 1);
        }
    }

    auto* trackPtr = track.get();

    track->inputMeterNode = audioGraph->addNode (std::make_unique<LevelMeterProcessor> (
        [trackPtr] (const LevelMeterProcessor::MeterData& data)
        {
            trackPtr->inPeakDb[0].set (data.dbfs[0]);
            trackPtr->inPeakDb[1].set (data.dbfs[1]);
            trackPtr->inRmsDb[0].set (data.rms[0]);
            trackPtr->inRmsDb[1].set (data.rms[1]);
            trackPtr->inLufsM.set (data.lufsM);
            trackPtr->inLufsS.set (data.lufsS);
        }));

    track->inputTrimNode = audioGraph->addNode (std::make_unique<InputTrimProcessor>());
    track->monoToStereoNode = audioGraph->addNode (std::make_unique<MonoToStereoProcessor>());
    track->routeCompensationNode = audioGraph->addNode (std::make_unique<LatencyCompensationProcessor>());
    track->outputCompensationNode = audioGraph->addNode (std::make_unique<LatencyCompensationProcessor>());

    // 录音采集 / 回放节点：仅带硬件输入的轨道需要
    if (track->hasDeviceInput())
    {
        track->recordTapNode = audioGraph->addNode (std::make_unique<RecordTapProcessor>());
        track->playbackNode = audioGraph->addNode (std::make_unique<PlaybackProcessor>());
        track->inputCompensationNode = audioGraph->addNode (std::make_unique<LatencyCompensationProcessor>());
    }

    track->outputMeterNode = audioGraph->addNode (std::make_unique<LevelMeterProcessor> (
        [trackPtr] (const LevelMeterProcessor::MeterData& data)
        {
            trackPtr->outPeakDb[0].set (data.dbfs[0]);
            trackPtr->outPeakDb[1].set (data.dbfs[1]);
            trackPtr->outRmsDb[0].set (data.rms[0]);
            trackPtr->outRmsDb[1].set (data.rms[1]);
            trackPtr->outLufsM.set (data.lufsM);
            trackPtr->outLufsS.set (data.lufsS);
        }));

    track->channelStripNode = audioGraph->addNode (std::make_unique<ChannelStripProcessor>());

    // 单声道输出时用于把立体声下混成 1 路
    track->outputMonoNode = audioGraph->addNode (std::make_unique<StereoToMonoProcessor>());

    // UI
    track->strip = std::make_unique<ChannelStripComponent> (name);
    track->strip->setFaderMaximumDb (AppSettings::getInstance().getFaderMaximumDb());
    track->strip->setTrackIndex (index);
    track->strip->setChannelName (name);
    track->strip->setTrackKind (track->isBus);
    track->strip->setTrackColour (track->colour);
    track->strip->setRoutingHidden (AppSettings::getInstance().getHideTrackRouting());

    if (trackPluginRackHeightRatio >= 0.0f)
        track->strip->setPluginRackHeightRatio (trackPluginRackHeightRatio);

    track->sendRackHeightRatio = trackSendRackHeightRatio;
    track->strip->setSendRackHeightRatio (trackSendRackHeightRatio);
    track->strip->addListener (this);
    track->strip->getSendRack().addListener (this);
    track->strip->addMouseListener (this, true);
    tracksContainer.addAndMakeVisible (*track->strip);

    // 每轨的异步加载槽位
    for (auto& slot : track->pluginLoadSlots)
        slot = std::make_shared<PluginLoadSlot>();

    tracks.push_back (std::move (track));
    refreshRecordingPanelTracks();
    return trackPtr;
}

//==============================================================================
void MainComponent::addTrack (TrackKind kind, int outputSourceTrackIndex)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法添加轨道"), juce::dontSendNotification);
        return;
    }

    if (static_cast<int> (tracks.size()) >= maxNumTracks)
    {
        statusLabel.setText (TRANS ("已达到最大轨道数"),
                             juce::dontSendNotification);
        return;
    }

    auto index = static_cast<int> (tracks.size());
    juce::String name;

    switch (kind)
    {
        case TrackKind::bus:
            name = juce::String ("BUS ") + juce::String (index + 1);
            break;

        case TrackKind::audio:
        default:
            name = juce::String (TRANS ("轨道 ")) + juce::String (index + 1);
            break;
    }

    bool mono = false;
    if (kind == TrackKind::audio)
        if (auto* device = audioDeviceManager.getCurrentAudioDevice())
            mono = (device->getInputChannelNames().size() <= 1);

    const bool routeAllSelectedTracks = outputSourceTrackIndex >= 0
                                        && isTrackSelected (outputSourceTrackIndex);
    const auto sourceTrackIndices = routeAllSelectedTracks
                                      ? selectedTrackIndices
                                      : std::set<int> { outputSourceTrackIndex };

    createTrack (index, name, index * 2, mono, -1, false, kind);

    for (const int sourceIndex : sourceTrackIndices)
    {
        if (sourceIndex < 0 || sourceIndex == index)
            continue;

        if (auto* sourceTrack = getTrack (sourceIndex))
        {
            sourceTrack->outputTrackIndex = index;
            sourceTrack->outputDeviceTarget = 1;
        }
    }

    setActiveTrack (index);
    rebuildPluginChain();
    resized();

    statusLabel.setText (TRANS ("已添加 ") + name, juce::dontSendNotification);
}

//==============================================================================
void MainComponent::applyTrackType (MixerTrack& track, TrackKind kind)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法修改轨道类型"), juce::dontSendNotification);
        return;
    }

    track.isBus = (kind == TrackKind::bus);

    if (track.strip != nullptr)
        track.strip->setTrackKind (track.isBus);
}

//==============================================================================
void MainComponent::syncSendNodes (MixerTrack& track)
{
    if (audioGraph == nullptr || track.strip == nullptr)
        return;

    // 节点数量与发送列表一致：多退少补
    while (track.sendNodes.size() < track.sends.size())
        track.sendNodes.push_back (audioGraph->addNode (std::make_unique<SendGainProcessor>()));

    while (track.sendNodes.size() > track.sends.size())
    {
        audioGraph->removeNode (track.sendNodes.back()->nodeID);
        track.sendNodes.pop_back();
    }

    for (size_t i = 0; i < track.sends.size(); ++i)
        if (auto* processor = dynamic_cast<SendGainProcessor*> (track.sendNodes[i]->getProcessor()))
        {
            processor->setGainDb (track.sends[i].enabled ? track.sends[i].gainDb : -60.0f);
            processor->setPan (track.sends[i].pan);
        }
}

//==============================================================================
void MainComponent::removeTrack (int index)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法移除轨道"), juce::dontSendNotification);
        return;
    }

    auto* track = getTrack (index);

    // 允许自由删除，包括最后一条轨道
    if (track == nullptr)
        return;

    // 录音/回放同样与轨道索引绑定，删除前先结束并清空绑定（索引会随删除变化）
    stopRecordingSession();
    stopPlaybackSession();
    for (int i = 0; i < maxRecordingLanes; ++i)
    {
        recordingTrackIndices[i] = -1;
        recordingFiles[i] = {};
        playbackTrackIndices[i] = -1;
        playbackFiles[i] = {};
    }

    // 作废该轨全部在途加载
    for (int i = 0; i < maxNumPluginSlots; ++i)
        cancelSlotLoadsForSlot (index, i);

    // 关闭该轨的插件编辑器，并从图中摘除全部节点
    for (int i = 0; i < maxNumPluginSlots; ++i)
    {
        if (track->pluginSlotNodes[i] != nullptr)
        {
            if (auto* processor = track->pluginSlotNodes[i]->getProcessor())
                closePluginEditorForProcessor (processor);

            audioGraph->removeNode (track->pluginSlotNodes[i]->nodeID);
            track->pluginSlotNodes[i] = nullptr;
        }
    }

    audioGraph->removeNode (track->inputMeterNode->nodeID);
    audioGraph->removeNode (track->inputTrimNode->nodeID);
    audioGraph->removeNode (track->monoToStereoNode->nodeID);
    audioGraph->removeNode (track->channelStripNode->nodeID);
    audioGraph->removeNode (track->outputMeterNode->nodeID);
    audioGraph->removeNode (track->outputMonoNode->nodeID);
    audioGraph->removeNode (track->routeCompensationNode->nodeID);
    audioGraph->removeNode (track->outputCompensationNode->nodeID);

    if (track->inputCompensationNode != nullptr)
        audioGraph->removeNode (track->inputCompensationNode->nodeID);

    // 录音采集 / 回放节点（删除轨道前已停止相关录音与回放）
    if (track->recordTapNode != nullptr)
        audioGraph->removeNode (track->recordTapNode->nodeID);

    if (track->playbackNode != nullptr)
        audioGraph->removeNode (track->playbackNode->nodeID);

    // 摘除该轨的发送增益节点
    for (auto& sendNode : track->sendNodes)
        if (sendNode != nullptr)
            audioGraph->removeNode (sendNode->nodeID);

    track->sendNodes.clear();

    if (auto* parent = track->strip->getParentComponent())
        parent->removeChildComponent (track->strip.get());

    tracks.erase (tracks.begin() + index);

    refreshRecordingPanelTracks();

    // 重新编号剩余轨道
    for (int i = 0; i < static_cast<int> (tracks.size()); ++i)
    {
        tracks[static_cast<size_t> (i)]->index = i;
        tracks[static_cast<size_t> (i)]->strip->setTrackIndex (i);
    }

    // 快捷键配置随轨道索引前移，并同步按下状态与长按记录
    {
        auto& shortcutSettings = AppSettings::getInstance().getShortcutSettings();
        shortcutSettings.removeTrack (index);
        AppSettings::getInstance().saveShortcutSettings();

        std::map<int, std::array<bool, maxNumPluginSlots>> shiftedStates;

        for (auto& entry : previousGlobalShortcutStates)
            if (entry.first != index)
                shiftedStates[entry.first > index ? entry.first - 1 : entry.first] = entry.second;

        previousGlobalShortcutStates = std::move (shiftedStates);

        std::map<int, bool> shiftedMuteStates;

        for (auto& entry : previousTrackMuteShortcutStates)
            if (entry.first != index)
                shiftedMuteStates[entry.first > index ? entry.first - 1 : entry.first] = entry.second;

        previousTrackMuteShortcutStates = std::move (shiftedMuteStates);

        for (int i = static_cast<int> (heldSlotShortcuts.size()) - 1; i >= 0; --i)
        {
            auto& held = heldSlotShortcuts[static_cast<size_t> (i)];

            if (held.trackIndex == index)
                heldSlotShortcuts.erase (heldSlotShortcuts.begin() + i);
            else if (held.trackIndex > index)
                --held.trackIndex;
        }
    }

    // 修正指向被删轨道的输出路由与侧链来源（索引整体前移一位）
    for (auto& remaining : tracks)
    {
        if (remaining->outputTrackIndex == index)
            remaining->outputTrackIndex = -1;
        else if (remaining->outputTrackIndex > index)
            --remaining->outputTrackIndex;

        for (auto& sc : remaining->slotSidechainTracks)
        {
            if (sc == index)
                sc = -1;
            else if (sc > index)
                --sc;
        }

        // 发送目标同样需要修正：指向被删轨道则移除该发送，否则索引前移
        for (auto it = remaining->sends.begin(); it != remaining->sends.end();)
        {
            if (it->targetTrackIndex == index)
                it = remaining->sends.erase (it);
            else
            {
                if (it->targetTrackIndex > index)
                    --it->targetTrackIndex;

                ++it;
            }
        }

        syncSendNodes (*remaining);

        refreshPluginSidechainStates (*remaining);
    }

    if (activeTrackIndex >= static_cast<int> (tracks.size()))
        activeTrackIndex = static_cast<int> (tracks.size()) - 1;

    std::set<int> shiftedSelection;
    for (const int selectedIndex : selectedTrackIndices)
        if (selectedIndex != index)
            shiftedSelection.insert (selectedIndex > index ? selectedIndex - 1 : selectedIndex);
    selectedTrackIndices = std::move (shiftedSelection);

    if (selectionAnchorTrackIndex == index)
        selectionAnchorTrackIndex = activeTrackIndex;
    else if (selectionAnchorTrackIndex > index)
        --selectionAnchorTrackIndex;

    if (selectedTrackIndices.empty() && juce::isPositiveAndBelow (activeTrackIndex,
                                                                  static_cast<int> (tracks.size())))
        selectedTrackIndices.insert (activeTrackIndex);

    rebuildPluginChain();
    refreshAllTrackRoutingUis();
    resized();

    resetGlobalBypassIfNoActiveSlots();

    statusLabel.setText (TRANS ("轨道已移除"), juce::dontSendNotification);
}

//==============================================================================
void MainComponent::setActiveTrack (int index)
{
    if (! juce::isPositiveAndBelow (index, static_cast<int> (tracks.size())))
        return;

    if (! isTrackSelected (index))
    {
        selectedTrackIndices.clear();
        selectedTrackIndices.insert (index);
    }

    activeTrackIndex = index;
    selectionAnchorTrackIndex = index;
    refreshAllTrackRoutingUis();
}

void MainComponent::selectTrackWithModifiers (int index, bool ctrlDown, bool shiftDown)
{
    if (! juce::isPositiveAndBelow (index, static_cast<int> (tracks.size())))
        return;

    if (shiftDown)
    {
        const int anchor = juce::isPositiveAndBelow (selectionAnchorTrackIndex,
                                                     static_cast<int> (tracks.size()))
                             ? selectionAnchorTrackIndex : index;
        selectedTrackIndices.clear();

        for (int i = juce::jmin (anchor, index); i <= juce::jmax (anchor, index); ++i)
            if (tracks[static_cast<size_t> (i)] != nullptr && ! tracks[static_cast<size_t> (i)]->hidden)
                selectedTrackIndices.insert (i);

        activeTrackIndex = index;
    }
    else if (ctrlDown)
    {
        if (isTrackSelected (index))
        {
            if (selectedTrackIndices.size() > 1)
                selectedTrackIndices.erase (index);
        }
        else
        {
            selectedTrackIndices.insert (index);
        }

        if (isTrackSelected (index))
            activeTrackIndex = index;
        else if (activeTrackIndex == index && ! selectedTrackIndices.empty())
            activeTrackIndex = *selectedTrackIndices.begin();

        selectionAnchorTrackIndex = activeTrackIndex;
    }
    else
    {
        setActiveTrack (index);
        return;
    }

    refreshAllTrackRoutingUis();
    statusLabel.setText (TRANS ("已选择 ") + juce::String (static_cast<int> (selectedTrackIndices.size()))
                         + TRANS (" 条轨道"), juce::dontSendNotification);
}

bool MainComponent::isTrackSelected (int index) const
{
    return selectedTrackIndices.count (index) > 0;
}

//==============================================================================
void MainComponent::refreshTrackRoutingUi (MixerTrack& track)
{
    auto* device = audioDeviceManager.getCurrentAudioDevice();
    juce::StringArray inNames;

    if (device != nullptr)
        inNames = device->getInputChannelNames();

    const auto maxIn = getActiveInputChannelCount();
    const auto outputPairs = getDeviceOutputPairs (audioDeviceManager, getActiveOutputChannelCount());

    auto inNameAt = [&inNames] (int i) -> juce::String
    {
        return juce::isPositiveAndBelow (i, inNames.size())
                   ? inNames[i]
                   : (juce::String (TRANS ("输入 ")) + juce::String (i + 1));
    };

    juce::StringArray inLabels, outLabels;
    juce::Array<int> inIds, outIds;

    // 主设备输入：id = offset * 2 + 1（立体声），offset * 2 + 2（单声道）。
    for (int i = 0; i + 1 < maxIn; i += 2)
    {
        inLabels.add (makeStereoPairLabel (inNameAt (i), inNameAt (i + 1)));
        inIds.add (i * 2 + 1);
    }

    for (int i = 0; i < maxIn; ++i)
    {
        inLabels.add (inNameAt (i));
        inIds.add (i * 2 + 2);
    }

    // 蓝牙音频输入
    if (bluetoothManager.isSupported())
    {
        if (hasAnyBluetoothTrack() && bluetoothManager.getPairedDevices().isEmpty())
            bluetoothManager.refreshDevices();

        inLabels.add ("-");
        inIds.add (0);

        if (! bluetoothManager.isBluetoothAvailable())
        {
            inLabels.add (TRANS ("蓝牙音频（点击刷新设备）"));
            inIds.add (9500);
        }
        else
        {
            const auto devices = bluetoothManager.getPairedDevices();

            // 1. 先看有没有轨道在用蓝牙设备 → 锁定那一台
            juce::String lockedDeviceId;
            for (const auto& t : tracks)
            {
                if (t && t->useBluetoothInput && t->bluetoothDeviceId.isNotEmpty())
                {
                    lockedDeviceId = t->bluetoothDeviceId;
                    break;
                }
            }

            if (lockedDeviceId.isNotEmpty())
            {
                // ===== 锁定模式：只显示当前那一台 =====
                // 找索引
                int lockedIdx = -1;
                for (int i = 0; i < devices.size(); ++i)
                    if (devices[i].id == lockedDeviceId) { lockedIdx = i; break; }

                juce::String label = devices[juce::jmax (0, lockedIdx)].name;

                inLabels.add (label);
                inIds.add (9501 + juce::jmax (0, lockedIdx));

                // "重置蓝牙" — 让其他轨道能选别的设备
                inLabels.add ("-");
                inIds.add (0);
                inLabels.add (juce::String (juce::CharPointer_UTF8 ("\xf0\x9f\x94\x84 ")) + TRANS ("重新选择蓝牙设备..."));
                inIds.add (9600);   // 哨兵 ID：trackRoutingChanged 里处理
            }
            else if (devices.isEmpty())
            {
                inLabels.add (TRANS ("蓝牙设备（搜索中...）"));
                inIds.add (9500);
            }
            else
            {
                // ===== 自由模式：显示所有已配对蓝牙设备 =====
                for (int i = 0; i < devices.size(); ++i)
                {
                    juce::String label = devices[i].name;

                    inLabels.add (label);
                    inIds.add (9501 + i);
                }
            }
        }
    }

    // ASIOVADPRO 输入：对 Speakers 端点做 WASAPI loopback，其他程序播放的声音进入轨道。
    const auto& vadEndpoints = asioVadProRouter.getEndpoints();
    if (! vadEndpoints.empty())
    {
        inLabels.add ("-");
        inIds.add (0);
        for (size_t i = 0; i < vadEndpoints.size(); ++i)
        {
            inLabels.add ("ASIOVADPRO " + vadEndpoints[i].name);
            inIds.add (7000 + static_cast<int> (i));
        }
    }

    // 直接主设备输出：与发送菜单共用同一组输出对及标签。
    if (! outputPairs.empty())
    {
        for (const auto& pair : outputPairs)
        {
            outLabels.add (pair.label);
            outIds.add (5000 + pair.channelOffset * 2);
        }
    }

    // 输出界面显示配对的 Mix 录音端点；底层仍向对应 Speakers 渲染。
    if (! vadEndpoints.empty())
    {
        if (! outLabels.isEmpty())
        {
            outLabels.add ("-");
            outIds.add (0);
        }
        for (size_t i = 0; i < vadEndpoints.size(); ++i)
        {
            const auto& endpoint = vadEndpoints[i];
            outLabels.add ("ASIOVADPRO "
                           + (endpoint.mixName.isNotEmpty() ? endpoint.mixName : endpoint.name));
            outIds.add (7000 + static_cast<int> (i));
        }
    }

    // 主输出还可指向另一条轨道（1000 + 目标轨索引；不做自环）
    const int selectedTrackTarget = track.outputTrackIndex;

    bool hasTrackTargets = false;
    juce::StringArray trackTargetLabels;
    juce::Array<int> trackTargetIds;

    const bool excludeSelectedTargets = selectedTrackIndices.size() > 1
                                        && isTrackSelected (track.index);

    for (int i = 0; i < static_cast<int> (tracks.size()); ++i)
    {
        if (i == track.index || (excludeSelectedTargets && isTrackSelected (i)))
            continue;

        auto* other = getTrack (i);

        if (other == nullptr)
            continue;

        trackTargetLabels.add (juce::String (juce::CharPointer_UTF8 ("\xe2\x86\x92 ")) + other->name);
        trackTargetIds.add (1000 + i);
        hasTrackTargets = true;
    }

    if (hasTrackTargets)
    {
        if (! outLabels.isEmpty())
        {
            outLabels.add ("-");
            outIds.add (0);
        }

        outLabels.addArray (trackTargetLabels);
        outIds.addArray (trackTargetIds);
    }

    // 无输出：轨道照常处理（电平表、插件、发送仍然工作），只是不送到任何设备或轨道
    if (! outLabels.isEmpty())
    {
        outLabels.add ("-");
        outIds.add (0);
    }

    outLabels.add (TRANS ("无输出"));
    outIds.add (9900);

    // 选中的输出：轨间路由优先，其余按设备目标显示主设备 / 虚拟麦克风
    int selectedOutputId = 5000 + track.outputChannelOffset * 2;

    if (selectedTrackTarget >= 0 && selectedTrackTarget < static_cast<int> (tracks.size()))
        selectedOutputId = 1000 + selectedTrackTarget;
    else if (track.outputDeviceTarget == 4)
        selectedOutputId = 9900;
    else if (track.outputDeviceTarget == 5)
    {
        for (size_t i = 0; i < vadEndpoints.size(); ++i)
            if (vadEndpoints[i].id == track.asioVadProOutputDeviceId)
                selectedOutputId = 7000 + static_cast<int> (i);
    }

    int selectedInputId = track.useBluetoothInput ? 9500
        : track.inputChannelOffset * 2 + (track.monoInput ? 2 : 1);

    // 蓝牙输入：根据 bluetoothDeviceId 找设备索引
    if (track.useBluetoothInput && track.bluetoothDeviceId.isNotEmpty())
    {
        const auto devices = bluetoothManager.getPairedDevices();
        for (int i = 0; i < devices.size(); ++i)
        {
            if (devices[i].id == track.bluetoothDeviceId)
            {
                selectedInputId = 9501 + i;
                break;
            }
        }
    }

    if (track.asioVadProInputDeviceId.isNotEmpty())
    {
        for (size_t i = 0; i < vadEndpoints.size(); ++i)
            if (vadEndpoints[i].id == track.asioVadProInputDeviceId)
                selectedInputId = 7000 + static_cast<int> (i);
    }

    track.strip->setRoutingOptions (inLabels, inIds,
                                    selectedInputId,
                                    outLabels, outIds,
                                    selectedOutputId);
}

//==============================================================================
void MainComponent::refreshAllTrackRoutingUis()
{
    for (auto& track : tracks)
        if (track->strip != nullptr)
        {
            track->strip->setTrackSelected (isTrackSelected (track->index));
            refreshTrackRoutingUi (*track);
        }

    refreshAllSendStripUis();
}

//==============================================================================
void MainComponent::showTrackMenu()
{
    juce::PopupMenu menu;

    menu.addItem (13, TRANS ("保存"));
    menu.addItem (1, TRANS ("另存为"));
    menu.addItem (2, TRANS ("加载"), ! settingsLocked);
    menu.addItem (12, TRANS ("从Studio One导入效果"), ! settingsLocked);
    menu.addItem (10, TRANS ("录音"), ! settingsLocked);
    menu.addItem (11, TRANS ("插件监视器"));
    menu.addItem (4, TRANS ("设置"), ! settingsLocked);

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&menuButton),
                        [this] (int result)
                        {
                            switch (result)
                            {
                                case 13: presetBar.saveCurrentPreset(); break;
                                case 1: presetBar.savePreset();   break;
                                case 2: presetBar.loadPreset();   break;
                                case 12: showStudioOneImportDialog(); break;
                                case 4: toggleSettings();         break;
                                case 10: toggleRecordingPanel();  break;
                                case 11: togglePluginMonitor();   break;
                                default: break;
                            }
                        });
}

//==============================================================================
void MainComponent::showStudioOneImportDialog()
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法导入效果"), juce::dontSendNotification);
        return;
    }

    // 优先打开上次导入时的目录，未记录过时回退到“文档”目录
    auto initialDirectory = AppSettings::getInstance().getLastStudioOneImportDirectory();

    if (! initialDirectory.isDirectory())
        initialDirectory = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);

    auto chooser = std::make_shared<juce::FileChooser> (
        TRANS ("从 Studio One 导入效果"),
        initialDirectory,
        "*.song", true);

    juce::Component::SafePointer<MainComponent> safeThis (this);
    chooser->launchAsync (juce::FileBrowserComponent::openMode
                              | juce::FileBrowserComponent::canSelectFiles,
                          [safeThis, chooser] (const juce::FileChooser& fc)
                          {
                              const auto file = fc.getResult();

                              if (safeThis == nullptr || ! file.existsAsFile())
                                  return;

                              AppSettings::getInstance().setLastStudioOneImportDirectory (file.getParentDirectory());
                              safeThis->importStudioOneEffects (file);
                          });
}

//==============================================================================
void MainComponent::importStudioOneEffects (const juce::File& songFile)
{
    StudioOneSong song;
    juce::String error;

    if (! loadStudioOneSong (songFile, song, error))
    {
        juce::AlertWindow::showMessageBoxAsync (juce::MessageBoxIconType::WarningIcon,
                                                TRANS ("导入 Studio One 效果"), error);
        return;
    }

    const auto& descriptions = PluginRegistry::getInstance().getKnownPluginList().getTypes();
    auto findDescription = [&descriptions] (const StudioOneEffect& effect)
                            -> const juce::PluginDescription*
    {
        if (const auto uniqueId = getStudioOneVst3UniqueId (effect.classId))
        {
            for (const auto& description : descriptions)
            {
                if (description.pluginFormatName == "VST3"
                    && description.uniqueId == *uniqueId)
                    return &description;
            }
        }

        // 兼容旧版扫描数据；只有类 ID 未命中时才使用精确名称匹配。
        for (const auto& description : descriptions)
        {
            if (description.pluginFormatName == "VST3"
                && description.name.trim().equalsIgnoreCase (effect.name.trim()))
                return &description;
        }

        return nullptr;
    };

    struct PendingEffect
    {
        const StudioOneEffect* effect = nullptr;
        const juce::PluginDescription* description = nullptr;
    };

    auto problems = song.warnings;
    int importedTrackCount = 0;
    int importedEffectCount = 0;
    int createdTrackCount = 0;
    int createdBusTrackCount = 0;

    for (const auto& channel : song.channels)
    {
        int trackIndex = -1;

        for (const auto& track : tracks)
        {
            if (track->name.trim().equalsIgnoreCase (channel.name))
            {
                trackIndex = track->index;
                break;
            }
        }

        if (trackIndex < 0)
        {
            if (static_cast<int> (tracks.size()) >= maxNumTracks)
            {
                problems.add (TRANS ("已达到最大轨道数，无法创建：") + channel.name);
                continue;
            }

            const auto previousTrackCount = tracks.size();
            const auto kind = channel.isBus ? TrackKind::bus : TrackKind::audio;
            addTrack (kind);

            if (tracks.size() == previousTrackCount)
            {
                problems.add (TRANS ("创建轨道失败：") + channel.name);
                continue;
            }

            trackIndex = static_cast<int> (tracks.size()) - 1;
            setTrackAdminName (trackIndex, channel.name);
            ++createdTrackCount;

            if (channel.isBus)
                ++createdBusTrackCount;
        }

        std::vector<PendingEffect> pendingEffects;

        for (const auto& effect : channel.effects)
        {
            if (! effect.isVst3)
                continue;

            if (effect.pluginState.getSize() == 0)
                continue;

            if (auto* description = findDescription (effect))
                pendingEffects.push_back ({ &effect, description });
            else
                problems.add (channel.name + " / " + effect.name
                              + TRANS ("：本机插件列表中未找到该 VST3"));
        }

        // 没有任何可导入的 VST3 时保留该轨原有效果链。
        if (pendingEffects.empty())
            continue;

        for (int slot = 0; slot < maxNumPluginSlots; ++slot)
            removePluginFromSlot (trackIndex, slot, false);

        rebuildPluginChain();

        int targetSlot = 0;
        for (const auto& pending : pendingEffects)
        {
            if (targetSlot >= maxNumPluginSlots)
            {
                problems.add (channel.name + TRANS ("：超出 32 个插件槽，其余效果未导入"));
                break;
            }

            PluginSlotState state;
            state.pluginIdentifier = pending.description->createIdentifierString();
            state.pluginName = pending.description->name;
            state.pluginState = pending.effect->pluginState;

            loadPluginIntoSlot (trackIndex, targetSlot, *pending.description, state,
                                SlotBypassPolicy::existingBehavior);
            ++targetSlot;
            ++importedEffectCount;
        }

        ++importedTrackCount;
    }

    juce::String summary = TRANS ("已导入 ") + juce::String (importedEffectCount)
                           + TRANS (" 个 VST3 效果到 ") + juce::String (importedTrackCount)
                           + TRANS (" 条同名轨道。");

    if (createdTrackCount > 0)
        summary += "\n" + TRANS ("已创建 ") + juce::String (createdTrackCount)
                   + TRANS (" 条缺失轨道，其中 BUS 轨 ")
                   + juce::String (createdBusTrackCount) + TRANS (" 条。");

    if (song.builtInEffectCount > 0)
        summary += "\n" + TRANS ("已跳过 ") + juce::String (song.builtInEffectCount)
                   + TRANS (" 个 Studio One 内置效果，不会加载 MiniMixer 内置插件替代。");

    if (! problems.isEmpty())
        summary += "\n\n" + problems.joinIntoString ("\n");

    statusLabel.setText (TRANS ("Studio One 效果导入完成：")
                             + juce::String (importedEffectCount) + TRANS (" 个效果"),
                         juce::dontSendNotification);

    juce::AlertWindow::showMessageBoxAsync (importedEffectCount > 0
                                                ? juce::MessageBoxIconType::InfoIcon
                                                : juce::MessageBoxIconType::WarningIcon,
                                            TRANS ("导入 Studio One 效果"), summary);
}

//==============================================================================
void MainComponent::showStripContextMenu (int trackIndex, juce::Point<int> screenPos)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法修改轨道设置"), juce::dontSendNotification);
        return;
    }

    juce::PopupMenu menu;
    const auto* track = getTrack (trackIndex);
    const bool isBusTrack = (track != nullptr && track->isBus);
    const bool pinnedLeft = (track != nullptr && track->pinPosition == TrackPinPosition::left);
    const bool pinnedRight = (track != nullptr && track->pinPosition == TrackPinPosition::right);

    menu.addItem (60, TRANS ("添加音频轨"));
    menu.addItem (61, TRANS ("添加 BUS 轨"));
    menu.addItem (62, TRANS ("根据所选轨道创建BUS轨"), track != nullptr);
    menu.addSeparator();
    menu.addItem (65, pinnedLeft ? TRANS ("取消固定") : TRANS ("固定到左侧"), track != nullptr);
    menu.addItem (66, pinnedRight ? TRANS ("取消固定") : TRANS ("固定到右侧"), track != nullptr);
    menu.addSeparator();

    // 轨道类型自由切换：音频轨 <-> BUS 轨
    menu.addItem (64, isBusTrack ? TRANS ("切换为音频轨") : TRANS ("切换为 BUS 轨"),
                  track != nullptr);
    menu.addSeparator();
    menu.addItem (63, TRANS ("隐藏当前轨道"), ! isLastVisibleTrack (trackIndex));
    menu.addItem (7, TRANS ("移除当前轨"), true);

    menu.showMenuAsync (juce::PopupMenu::Options()
                            .withTargetScreenArea ({ screenPos.x, screenPos.y, 1, 1 }),
                        [this, trackIndex, isBusTrack, pinnedLeft, pinnedRight] (int result)
                        {
                            switch (result)
                            {
                                case 60: addTrack (TrackKind::audio);   break;
                                case 61: addTrack (TrackKind::bus);     break;
                                case 62: addTrack (TrackKind::bus, trackIndex); break;
                                case 65: setTrackPinPosition (trackIndex, pinnedLeft ? TrackPinPosition::centre
                                                                                     : TrackPinPosition::left);
                                         break;
                                case 66: setTrackPinPosition (trackIndex, pinnedRight ? TrackPinPosition::centre
                                                                                      : TrackPinPosition::right);
                                         break;
                                case 64: setTrackAdminKind (trackIndex, isBusTrack ? TrackKind::audio
                                                                                   : TrackKind::bus);
                                         break;
                                case 63: setTrackHidden (trackIndex, true); break;
                                case 7:  removeTrack (trackIndex);      break;
                                default: break;
                            }
                        });
}

//==============================================================================
void MainComponent::showBackgroundContextMenu (juce::Point<int> screenPos)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法添加轨道"), juce::dontSendNotification);
        return;
    }

    juce::PopupMenu menu;
    menu.addItem (60, TRANS ("添加音频轨"));
    menu.addItem (61, TRANS ("添加 BUS 轨"));

    menu.showMenuAsync (juce::PopupMenu::Options()
                            .withTargetScreenArea ({ screenPos.x, screenPos.y, 1, 1 }),
                        [this] (int result)
                        {
                            if (result == 60)      addTrack (TrackKind::audio);
                            else if (result == 61) addTrack (TrackKind::bus);
                        });
}

//==============================================================================
void MainComponent::refreshSendConnections()
{
    if (audioGraph == nullptr)
        return;

    // 与 rebuildPluginChain 一样批量修改，避免逐条连接重建造成卡顿
    const auto updateKind = juce::AudioProcessorGraph::UpdateKind::none;

    // 先移除所有与发送节点相关的旧连接
    std::vector<juce::AudioProcessorGraph::NodeID> sendNodeIds;

    for (auto& track : tracks)
        for (auto& node : track->sendNodes)
            if (node != nullptr)
                sendNodeIds.push_back (node->nodeID);

    auto connections = audioGraph->getConnections();

    for (auto& c : connections)
    {
        bool involvesSend = false;

        for (auto& id : sendNodeIds)
        {
            if (c.source.nodeID == id || c.destination.nodeID == id)
            {
                involvesSend = true;
                break;
            }
        }

        if (involvesSend)
            audioGraph->removeConnection (c, updateKind);
    }

    // 再按当前发送列表重连（带环路检测）
    for (auto& track : tracks)
    {
        for (size_t s = 0; s < track->sends.size() && s < track->sendNodes.size(); ++s)
        {
            const auto& send = track->sends[s];

            if (send.outputDeviceTarget != 0 && track->sendNodes[s] != nullptr)
            {
                auto destNode = send.outputDeviceTarget == 1 ? outputNode
                                : send.outputDeviceTarget == 5
                                    ? asioVadProRouter.getOutputNode (send.asioVadProOutputDeviceId)
                                    : nullptr;

                if (destNode == nullptr)
                    continue;

                connectNodes (*audioGraph, track->outputMeterNode, track->sendNodes[s], updateKind);

                const int destOffset = send.outputDeviceTarget == 1 ? send.outputChannelOffset : 0;
                const int destChannels = destNode->getProcessor()->getTotalNumInputChannels();

                if (destOffset >= 0 && destOffset + 1 < destChannels)
                {
                    audioGraph->addConnection ({{ track->sendNodes[s]->nodeID, 0 },
                                                { destNode->nodeID, destOffset }}, updateKind);
                    audioGraph->addConnection ({{ track->sendNodes[s]->nodeID, 1 },
                                                { destNode->nodeID, destOffset + 1 }}, updateKind);
                }

                continue;
            }

            const int dest = send.targetTrackIndex;
            auto* destTrack = getTrack (dest);

            if (destTrack == nullptr || dest == track->index || track->sendNodes[s] == nullptr)
                continue;

            if (wouldCreateRoutingCycle (track->index, dest))
                continue;

            connectNodes (*audioGraph, track->outputMeterNode, track->sendNodes[s], updateKind);

            if (send.targetSlotIndex >= 0)
            {
                juce::AudioProcessorGraph::Node::Ptr slotNode;

                if (juce::isPositiveAndBelow (send.targetSlotIndex, maxNumPluginSlots))
                    slotNode = destTrack->pluginSlotNodes[static_cast<size_t> (send.targetSlotIndex)];

                auto* pluginNode = slotNode != nullptr
                                       ? dynamic_cast<PluginNode*> (slotNode->getProcessor())
                                       : nullptr;

                if (pluginNode != nullptr && pluginNode->hasSidechainBus())
                {
                    audioGraph->addConnection ({{ track->sendNodes[s]->nodeID, 0 },
                                                { slotNode->nodeID, 2 }}, updateKind);
                    audioGraph->addConnection ({{ track->sendNodes[s]->nodeID, 1 },
                                                { slotNode->nodeID, 3 }}, updateKind);
                }

                continue;
            }

            connectNodes (*audioGraph, track->sendNodes[s], destTrack->inputMeterNode, updateKind);
        }
    }

    updateLatencyCompensation();
    audioGraph->rebuild();
}

//==============================================================================
std::vector<SendRackComponent::Target> MainComponent::buildSendTargetOptions (int sourceTrackIndex)
{
    std::vector<SendRackComponent::Target> targets;

    // 其它轨道的主输入与支持侧链的插件槽。
    for (auto& track : tracks)
    {
        if (track->index == sourceTrackIndex)
            continue;

        const auto trackName = track->name.isNotEmpty()
                                   ? track->name
                                   : (juce::String (TRANS ("轨道 ")) + juce::String (track->index + 1));

        targets.push_back ({ track->index, -1, 0, 0, trackName });

        for (int i = 0; i < maxNumPluginSlots; ++i)
        {
            auto& slotNode = track->pluginSlotNodes[static_cast<size_t> (i)];

            if (slotNode == nullptr)
                continue;

            auto* pluginNode = dynamic_cast<PluginNode*> (slotNode->getProcessor());

            if (pluginNode == nullptr || ! pluginNode->hasSidechainBus())
                continue;

            const auto& state = track->slotStates[static_cast<size_t> (i)];
            auto pluginName = pluginSlotDisplayName (state);

            if (pluginName.isEmpty())
                pluginName = TRANS ("插件 ") + juce::String (i + 1);

            targets.push_back ({ track->index, i, 0, 0,
                                 trackName + " · " + pluginName + TRANS ("（侧链）") });
        }
    }

    // 与轨道输出选择共用同一组设备输出对。
    for (const auto& pair : getDeviceOutputPairs (audioDeviceManager, getActiveOutputChannelCount()))
        targets.push_back ({ -1, -1, 1, pair.channelOffset, pair.label });

    // ASIOVADPRO 发送目标显示为四个 Mix 录音端点。
    for (const auto& endpoint : asioVadProRouter.getEndpoints())
    {
        SendRackComponent::Target target { -1, -1, 5, 0,
            "ASIOVADPRO " + (endpoint.mixName.isNotEmpty() ? endpoint.mixName : endpoint.name) };
        target.asioVadProOutputDeviceId = endpoint.id;
        targets.push_back (std::move (target));
    }

    return targets;
}

//==============================================================================
static std::vector<TrackSend> copyTrackSendEntries (const MixerTrack& track)
{
    return track.sends;
}

void MainComponent::refreshSendStripUi (MixerTrack& track)
{
    if (track.strip == nullptr)
        return;

    const auto options = buildSendTargetOptions (track.index);
    track.strip->getSendRack().setTargetOptions (options);

    std::vector<SendRackComponent::Entry> entries;
    entries.reserve (track.sends.size());

    for (const auto& send : track.sends)
    {
        SendRackComponent::Target target { send.targetTrackIndex, send.targetSlotIndex,
                                           send.outputDeviceTarget, send.outputChannelOffset, {} };
        target.asioVadProOutputDeviceId = send.asioVadProOutputDeviceId;

        for (const auto& option : options)
        {
            if (option.matches (target))
            {
                target.label = option.label;
                break;
            }
        }

        if (target.label.isEmpty())
        {
            if (send.outputDeviceTarget == 1)
                target.label = TRANS ("设备输出 ") + juce::String (send.outputChannelOffset + 1)
                               + "/" + juce::String (send.outputChannelOffset + 2);
            else if (send.outputDeviceTarget == 5)
                target.label = "ASIOVADPRO";
            else if (auto* targetTrack = getTrack (send.targetTrackIndex))
                target.label = targetTrack->name;
            else
                target.label = TRANS ("无效目标");
        }

        const bool blocked = send.outputDeviceTarget == 0
                             && wouldCreateRoutingCycle (track.index, send.targetTrackIndex);
        entries.push_back ({ target, send.gainDb, send.pan, blocked, send.enabled });
    }

    track.strip->getSendRack().setEntries (entries);
}

void MainComponent::refreshAllSendStripUis()
{
    for (auto& track : tracks)
        if (track != nullptr)
            refreshSendStripUi (*track);
}

//==============================================================================
void MainComponent::sendAddRequested (int trackIndex, const SendRackComponent::Target& target)
{
    auto* track = getTrack (trackIndex);

    if (track == nullptr)
        return;

    auto entries = copyTrackSendEntries (*track);
    TrackSend newSend { target.targetTrackIndex, -6.0f, target.targetSlotIndex,
                        target.outputDeviceTarget, target.outputChannelOffset };
    newSend.asioVadProOutputDeviceId = target.asioVadProOutputDeviceId;
    entries.push_back (std::move (newSend));
    applySends (trackIndex, entries);
}

void MainComponent::sendTargetChanged (int trackIndex, int sendIndex,
                                       const SendRackComponent::Target& target)
{
    auto* track = getTrack (trackIndex);

    if (track == nullptr || ! juce::isPositiveAndBelow (sendIndex, static_cast<int> (track->sends.size())))
        return;

    auto entries = copyTrackSendEntries (*track);
    auto& entry = entries[static_cast<size_t> (sendIndex)];
    entry.targetTrackIndex = target.targetTrackIndex;
    entry.targetSlotIndex = target.targetSlotIndex;
    entry.outputDeviceTarget = target.outputDeviceTarget;
    entry.outputChannelOffset = target.outputChannelOffset;
    entry.asioVadProOutputDeviceId = target.asioVadProOutputDeviceId;
    applySends (trackIndex, entries);
}

void MainComponent::sendLevelChanged (int trackIndex, int sendIndex, float gainDb)
{
    auto* track = getTrack (trackIndex);

    if (track == nullptr || ! juce::isPositiveAndBelow (sendIndex, static_cast<int> (track->sends.size())))
        return;

    auto entries = copyTrackSendEntries (*track);
    entries[static_cast<size_t> (sendIndex)].gainDb = gainDb;
    applySends (trackIndex, entries);
}

void MainComponent::sendPanChanged (int trackIndex, int sendIndex, float pan)
{
    auto* track = getTrack (trackIndex);

    if (track == nullptr || ! juce::isPositiveAndBelow (sendIndex, static_cast<int> (track->sends.size())))
        return;

    auto entries = copyTrackSendEntries (*track);
    entries[static_cast<size_t> (sendIndex)].pan = juce::jlimit (-1.0f, 1.0f, pan);
    applySends (trackIndex, entries);
}

void MainComponent::sendEnableChanged (int trackIndex, int sendIndex, bool enabled)
{
    auto* track = getTrack (trackIndex);

    if (track == nullptr || ! juce::isPositiveAndBelow (sendIndex, static_cast<int> (track->sends.size())))
        return;

    auto entries = copyTrackSendEntries (*track);
    entries[static_cast<size_t> (sendIndex)].enabled = enabled;
    applySends (trackIndex, entries, true);
}

void MainComponent::sendOrderChanged (int trackIndex, int fromIndex, int toIndex)
{
    auto* track = getTrack (trackIndex);

    if (track == nullptr
        || ! juce::isPositiveAndBelow (fromIndex, static_cast<int> (track->sends.size()))
        || ! juce::isPositiveAndBelow (toIndex, static_cast<int> (track->sends.size()))
        || fromIndex == toIndex)
        return;

    auto entries = copyTrackSendEntries (*track);
    const auto moved = entries[static_cast<size_t> (fromIndex)];
    entries.erase (entries.begin() + fromIndex);
    entries.insert (entries.begin() + toIndex, moved);
    applySends (trackIndex, entries);
}

void MainComponent::sendDeleteRequested (int trackIndex, int sendIndex)
{
    auto* track = getTrack (trackIndex);

    if (track == nullptr || ! juce::isPositiveAndBelow (sendIndex, static_cast<int> (track->sends.size())))
        return;

    auto entries = copyTrackSendEntries (*track);
    entries.erase (entries.begin() + sendIndex);
    applySends (trackIndex, entries);
}

//==============================================================================
void MainComponent::applySends (int trackIndex, const std::vector<TrackSend>& sends,
                                bool allowEnableToggleWhenLocked)
{
    if (settingsLocked && ! allowEnableToggleWhenLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法修改发送"), juce::dontSendNotification);

        if (auto* lockedTrack = getTrack (trackIndex))
            refreshSendStripUi (*lockedTrack);

        return;
    }

    auto* track = getTrack (trackIndex);
    if (track == nullptr)
        return;

    // 仅调电平时不重建音频图，避免播放中频繁增删节点导致卡顿/崩溃
    bool structureChanged = (track->sends.size() != sends.size());

    for (size_t i = 0; i < track->sends.size() && i < sends.size(); ++i)
        if (track->sends[i].targetTrackIndex != sends[i].targetTrackIndex
            || track->sends[i].targetSlotIndex != sends[i].targetSlotIndex
            || track->sends[i].outputDeviceTarget != sends[i].outputDeviceTarget
            || track->sends[i].outputChannelOffset != sends[i].outputChannelOffset
            || track->sends[i].asioVadProOutputDeviceId != sends[i].asioVadProOutputDeviceId)
            structureChanged = true;

    track->sends.clear();

    for (const auto& entry : sends)
    {
        if (entry.outputDeviceTarget == 1)
        {
            const int outputChannels = outputNode != nullptr
                                           ? outputNode->getProcessor()->getTotalNumInputChannels() : 0;

            if (entry.outputChannelOffset < 0
                || entry.outputChannelOffset + 1 >= outputChannels)
                continue;

            track->sends.push_back ({ -1, entry.gainDb, -1, 1, entry.outputChannelOffset, entry.pan, entry.enabled });
            continue;
        }

        if (entry.outputDeviceTarget == 5)
        {
            if (asioVadProRouter.getOutputNode (entry.asioVadProOutputDeviceId) != nullptr)
            {
                TrackSend send { -1, entry.gainDb, -1, 5, 0, entry.pan, entry.enabled };
                send.asioVadProOutputDeviceId = entry.asioVadProOutputDeviceId;
                track->sends.push_back (std::move (send));
            }

            continue;
        }

        if (entry.targetTrackIndex < 0
            || entry.targetTrackIndex >= static_cast<int> (tracks.size())
            || entry.targetTrackIndex == trackIndex)
            continue;

        int slotIndex = -1;

        if (entry.targetSlotIndex >= 0)
        {
            if (! juce::isPositiveAndBelow (entry.targetSlotIndex, maxNumPluginSlots))
                continue;

            auto* destTrack = getTrack (entry.targetTrackIndex);
            auto& slotNode = destTrack->pluginSlotNodes[static_cast<size_t> (entry.targetSlotIndex)];
            auto* pluginNode = slotNode != nullptr
                                   ? dynamic_cast<PluginNode*> (slotNode->getProcessor())
                                   : nullptr;

            // 目标插件已卸载或不支持侧链时跳过该发送
            if (pluginNode == nullptr || ! pluginNode->hasSidechainBus())
                continue;

            slotIndex = entry.targetSlotIndex;
        }

        track->sends.push_back ({ entry.targetTrackIndex, entry.gainDb, slotIndex, 0, 0, entry.pan, entry.enabled });
    }

    if (structureChanged)
    {
        syncSendNodes (*track);
        refreshSendConnections();
    }
    else
    {
        for (size_t i = 0; i < track->sends.size() && i < track->sendNodes.size(); ++i)
            if (auto* processor = dynamic_cast<SendGainProcessor*> (track->sendNodes[i]->getProcessor()))
            {
                processor->setGainDb (track->sends[i].enabled ? track->sends[i].gainDb : -60.0f);
                processor->setPan (track->sends[i].pan);
            }
    }

    // 拖动电平期间不立即写盘，稍后统一保存
    pendingLayoutSaveTimeMs = juce::Time::getMillisecondCounterHiRes() + 800.0;
    updateLatencyCompensation();

    int blockedCount = 0;

    for (auto& send : track->sends)
        if (send.outputDeviceTarget == 0
            && wouldCreateRoutingCycle (track->index, send.targetTrackIndex))
            ++blockedCount;

    statusLabel.setText (blockedCount > 0
                             ? (track->name + TRANS ("：") + juce::String (blockedCount)
                                + TRANS (" 条发送因反馈环路未连接"))
                             : (track->name + TRANS ("：发送已更新")),
                         juce::dontSendNotification);

    refreshSendStripUi (*track);
}

//==============================================================================
void MainComponent::trackRoutingChanged (int trackIndex, int inputId, int outputId)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法修改路由"), juce::dontSendNotification);
        refreshAllTrackRoutingUis();
        return;
    }

    auto* track = getTrack (trackIndex);
    if (track == nullptr) {
        return;
    }

    const auto& vadEndpoints = asioVadProRouter.getEndpoints();

    if (! synchronisingTrackRouting && isTrackSelected (trackIndex)
        && selectedTrackIndices.size() > 1)
    {
        synchronisingTrackRouting = true;
        const auto selection = selectedTrackIndices;
        const bool synchroniseInput = inputId > 0 && inputId != 9500 && inputId != 9600;

        for (const int selectedIndex : selection)
        {
            if (selectedIndex == trackIndex)
                continue;

            auto* selectedTrack = getTrack (selectedIndex);
            if (selectedTrack == nullptr)
                continue;

            const int selectedInputId = synchroniseInput && ! selectedTrack->isBus ? inputId : 0;
            trackRoutingChanged (selectedIndex, selectedInputId, outputId);
        }

        synchronisingTrackRouting = false;
    }

    if (inputId > 0)
    {
        // 蓝牙设备 ID 范围：
        //  9500 = 占位（搜索中 / 无蓝牙）
        //  9501 + index = 具体蓝牙设备
        //  9600 = "重新选择蓝牙设备..."（解锁下拉）
        const bool isBluetooth = bluetoothManager.isSupported()
                                  && (inputId == 9500
                                      || (inputId >= 9501 && inputId < 9700));

        const int vadInputIndex = inputId - 7000;
        const bool isAsioVadProInput = vadInputIndex >= 0
                                       && vadInputIndex < static_cast<int> (vadEndpoints.size());

        // ASIOVADPRO Speakers 端点的 WASAPI loopback 输入
        if (isAsioVadProInput)
        {
            const bool wasBluetooth = track->useBluetoothInput;
            const auto& endpoint = vadEndpoints[static_cast<size_t> (vadInputIndex)];

            track->asioVadProInputDeviceId = endpoint.id;
            track->useBluetoothInput = false;
            track->bluetoothDeviceId.clear();
            track->inputChannelOffset = 0;
            track->monoInput = false;

            if (wasBluetooth)
            {
                if (! hasAnyBluetoothTrack())
                    bluetoothManager.stopAll();
                stopBluetoothLoopbackIfUnused();
            }

            statusLabel.setText (TRANS ("输入已切换到 ASIOVADPRO：") + endpoint.name,
                                 juce::dontSendNotification);
        }

        else if (bluetoothManager.isSupported() && inputId == 9600)
        {
            // ===== 重置蓝牙：清掉所有轨道的 useBluetoothInput，让下拉回到自由模式 =====
            // 同时把每个轨道的硬件输入设置恢复到"切蓝牙前"的状态
            for (auto& t : tracks)
            {
                if (t && t->useBluetoothInput)
                {
                    t->useBluetoothInput = false;
                    t->bluetoothDeviceId.clear();
                    // 恢复切蓝牙前保存的硬件输入设置
                    t->inputChannelOffset = t->savedInputChannelOffset;
                    t->monoInput          = t->savedMonoInput;
                }
            }
            bluetoothManager.stopAll();
            stopBluetoothLoopbackIfUnused();
            statusLabel.setText (TRANS ("已解锁蓝牙选择，可在任意轨道选择新设备"), juce::dontSendNotification);
            refreshAllTrackRoutingUis();
            return;   // 后面的 rebuildPluginChain 由 save 触发
        }

        if (isBluetooth && inputId >= 9501)
        {
            // 蓝牙设备输入
            const int devIdx = inputId - 9501;
            const auto devices = bluetoothManager.getPairedDevices();
            const juce::String chosenDeviceId = (devIdx >= 0 && devIdx < devices.size()) ? devices[devIdx].id : juce::String();

            // 检查当前已经在监听哪台（可能其他轨道已经用同一台了）
            const auto activeDeviceId = bluetoothManager.getActiveDeviceId();

            // 只在"从硬件切到蓝牙"时保存原始硬件设置
            // （同一个轨道换蓝牙设备 → 不用重复保存原始值）
            if (! track->useBluetoothInput)
            {
                track->savedInputChannelOffset = track->inputChannelOffset;
                track->savedMonoInput          = track->monoInput;
            }

            track->asioVadProInputDeviceId.clear();
            track->useBluetoothInput = true;
            track->bluetoothDeviceId = chosenDeviceId;
            track->inputChannelOffset = 0;
            track->monoInput = false;

            // 如果选的是新设备（不是 activeDevice），先停旧的再开新的。
            // 同时把所有其他蓝牙轨道的 bluetoothDeviceId 也同步过来——
            // 因为 AudioPlaybackConnection 只支持一台活跃设备，多轨道共用时必须全局一致。
            if (chosenDeviceId.isNotEmpty() && chosenDeviceId != activeDeviceId)
            {
                bluetoothManager.stopAll();
                bluetoothManager.startListeningTo (chosenDeviceId);

                for (auto& t : tracks)
                    if (t && t.get() != track && t->useBluetoothInput)
                        t->bluetoothDeviceId = chosenDeviceId;
            }

            startBluetoothLoopbackIfNeeded();

            juce::String msg = TRANS ("输入已切换到蓝牙设备");
            if (devIdx >= 0 && devIdx < devices.size())
                msg += ": " + devices[devIdx].name;
            statusLabel.setText (msg, juce::dontSendNotification);
        }
        else if (inputId == 9500)
        {
            // 首次使用蓝牙时才初始化 WinRT 设备枚举，避免空启动加载蓝牙栈。
            statusLabel.setText (TRANS ("正在刷新蓝牙设备"), juce::dontSendNotification);
            bluetoothManager.refreshDevices();
            refreshAllTrackRoutingUis();
        }
        else if (! isAsioVadProInput)
        {
            // 常规硬件通道（恢复模式）；9800 已在上面单独处理，不能在这里被重置
            const bool wasBluetooth = track->useBluetoothInput;

            track->asioVadProInputDeviceId.clear();
            track->useBluetoothInput = false;
            track->bluetoothDeviceId.clear();
            const int decoded = inputId - 1;
            track->inputChannelOffset = decoded >> 1;
            track->monoInput = (decoded & 1) != 0;

            if (wasBluetooth)
            {
                // 只有当前轨道是最后一条蓝牙轨道时才真正停止蓝牙连接，
                // 否则其他共用该蓝牙的轨道仍然需要它
                if (! hasAnyBluetoothTrack())
                    bluetoothManager.stopAll();

                statusLabel.setText (TRANS ("输入已切换到硬件通道"), juce::dontSendNotification);
                stopBluetoothLoopbackIfUnused();
            }
        }
    }

    if (outputId == 9900)
    {
        // 无输出：断开本轨的主输出连接，其它处理（发送、侧链）保持不变
        track->outputTrackIndex = -1;
        track->outputDeviceTarget = 4;
        track->asioVadProOutputDeviceId.clear();
        track->outputChannelOffset = 0;
        track->monoOutput = false;
        statusLabel.setText (TRANS ("输出已关闭：无输出"), juce::dontSendNotification);
    }
    else if (outputId >= 7000 && outputId < 7000 + static_cast<int> (vadEndpoints.size()))
    {
        const auto& endpoint = vadEndpoints[static_cast<size_t> (outputId - 7000)];
        track->outputTrackIndex = -1;
        track->outputDeviceTarget = 5;
        track->asioVadProOutputDeviceId = endpoint.id;
        track->outputChannelOffset = 0;
        track->monoOutput = false;
        statusLabel.setText (TRANS ("输出已路由到 ASIOVADPRO：")
                                 + (endpoint.mixName.isNotEmpty() ? endpoint.mixName : endpoint.name),
                             juce::dontSendNotification);
    }
    else if (outputId >= 5000 && outputId < 7000)
    {
        const int decoded = outputId - 5000;
        track->outputTrackIndex = -1;
        track->outputDeviceTarget = 1;
        track->asioVadProOutputDeviceId.clear();
        track->outputChannelOffset = decoded >> 1;
        track->monoOutput = (decoded & 1) != 0;
        statusLabel.setText (TRANS ("输出已路由到主设备通道"),
                             juce::dontSendNotification);
    }
    else if (outputId >= 1000 && outputId < 5000)
    {
        // 轨间路由：1000 + 目标轨索引
        const int dest = outputId - 1000;

        if (dest == trackIndex || getTrack (dest) == nullptr)
        {
            refreshAllTrackRoutingUis();
            return;
        }

        if (wouldCreateRoutingCycle (trackIndex, dest))
        {
            statusLabel.setText (TRANS ("无法路由：反馈环路"), juce::dontSendNotification);
            refreshAllTrackRoutingUis();
            return;
        }

        track->outputTrackIndex = dest;
        track->outputDeviceTarget = 1;
        track->asioVadProOutputDeviceId.clear();
        statusLabel.setText (TRANS ("输出已路由到 ") + getTrack (dest)->name,
                             juce::dontSendNotification);
    }

    if (! synchronisingTrackRouting)
    {
        updateMonoOutputState();
        rebuildPluginChain();
        refreshAllTrackRoutingUis();
    }
}

//==============================================================================
bool MainComponent::wouldCreateRoutingCycle (int sourceTrack, int destTrack) const
{
    if (sourceTrack < 0 || destTrack < 0 || sourceTrack == destTrack)
        return true;

    // 从目标轨开始沿“被谁取用”的方向前进，若能回到源轨则成环。
    std::vector<int> stack { destTrack };
    std::vector<bool> visited (tracks.size(), false);

    while (! stack.empty())
    {
        const int current = stack.back();
        stack.pop_back();

        if (current == sourceTrack)
            return true;

        if (! juce::isPositiveAndBelow (current, static_cast<int> (tracks.size())) || visited[static_cast<size_t> (current)])
            continue;

        visited[static_cast<size_t> (current)] = true;

        const auto* track = getTrack (current);
        if (track == nullptr)
            continue;

        if (track->outputTrackIndex >= 0)
            stack.push_back (track->outputTrackIndex);

        // 该轨的发送目标同样位于下游
        for (const auto& send : track->sends)
            if (send.targetTrackIndex >= 0 && send.targetTrackIndex != current)
                stack.push_back (send.targetTrackIndex);

        // 其它轨道把该轨作为侧链来源 → 该轨的信号也流入了那些轨道
        for (auto& other : tracks)
        {
            if (other.get() == track)
                continue;

            for (auto sc : other->slotSidechainTracks)
            {
                if (sc == current)
                {
                    stack.push_back (other->index);
                    break;
                }
            }
        }
    }

    return false;
}

//==============================================================================
void MainComponent::trackMuteChanged (int trackIndex, bool muted)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr)
        return;

    track->muted = muted;

    if (track->channelStripNode != nullptr)
    {
        if (auto* stripProcessor = dynamic_cast<ChannelStripProcessor*> (track->channelStripNode->getProcessor()))
            stripProcessor->setMuted (muted);
    }

    updateLatencyCompensation();
}

//==============================================================================
void MainComponent::pluginRackHeightRatioChanged (int trackIndex, float ratio)
{
    trackPluginRackHeightRatio = ratio;

    for (auto& track : tracks)
        if (track != nullptr && track->index != trackIndex && track->strip != nullptr)
            track->strip->setPluginRackHeightRatio (ratio);
}

void MainComponent::sendRackHeightRatioChanged (int trackIndex, float ratio, bool onlyThisTrack)
{
    auto* source = getTrack (trackIndex);
    if (source == nullptr)
        return;

    const float delta = ratio - source->sendRackHeightRatio;
    source->sendRackHeightRatio = ratio;

    if (onlyThisTrack)
        return;

    trackSendRackHeightRatio = ratio;

    for (auto& track : tracks)
    {
        if (track == nullptr || track->index == trackIndex || track->strip == nullptr)
            continue;

        const float newRatio = juce::jlimit (0.0f, 1.0f, track->sendRackHeightRatio + delta);
        track->strip->setSendRackHeightRatio (newRatio);
        track->sendRackHeightRatio = track->strip->getSendRackHeightRatio();
    }
}

//==============================================================================
void MainComponent::trackNameChanged (int trackIndex, const juce::String& newName)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr)
        return;

    if (settingsLocked)
    {
        // 锁定期间拒绝改名，并把界面上被改动的名称恢复原值
        if (track->strip != nullptr)
            track->strip->setChannelName (track->name);

        statusLabel.setText (TRANS ("已锁定：无法修改轨道名称"), juce::dontSendNotification);
        return;
    }

    auto trimmed = newName.trim();

    if (trimmed.isEmpty())
        return;

    track->name = trimmed;
    track->strip->setChannelName (trimmed);

    // 其它轨道可能把该轨作为侧链来源/输出目标，刷新它们的选择项与标签
    for (auto& other : tracks)
    {
        refreshTrackRoutingUi (*other);
        refreshPluginSidechainStates (*other);
    }

    refreshAllSendStripUis();

    statusLabel.setText (TRANS ("轨道已重命名为 ") + trimmed, juce::dontSendNotification);
}

void MainComponent::trackColourChanged (int trackIndex, juce::Colour colour)
{
    if (auto* track = getTrack (trackIndex))
        track->colour = colour;
}

//==============================================================================
void MainComponent::saveAudioDeviceStateToSettings()
{
    if (auto xml = audioDeviceManager.createStateXml())
    {
        AppSettings::getInstance().saveAudioDeviceState (*xml);
    }
}

//==============================================================================
void MainComponent::updateShortcutNameCaches()
{
    juce::StringArray names;
    std::vector<juce::StringArray> slotNames;
    names.ensureStorageAllocated (static_cast<int> (tracks.size()));
    slotNames.reserve (tracks.size());

    for (const auto& track : tracks)
    {
        names.add (track->name);

        juce::StringArray slots;
        slots.ensureStorageAllocated (maxNumPluginSlots);

        for (int i = 0; i < maxNumPluginSlots; ++i)
        {
            const auto& state = track->slotStates[static_cast<size_t> (i)];
            slots.add (state.pluginIdentifier.isNotEmpty() ? pluginSlotDisplayName (state)
                                                           : juce::String());
        }

        slotNames.push_back (slots);
    }

    auto& settings = AppSettings::getInstance();
    settings.setCurrentTrackNames (names);
    settings.setCurrentSlotPluginNames (slotNames);
}

void MainComponent::saveTrackLayoutToFile (const juce::File& file)
{
    juce::XmlElement xml ("TrackLayout");

    for (const auto& track : tracks)
    {
        auto* t = xml.createNewChildElement ("Track");
        t->setAttribute ("name", track->name);
        t->setAttribute ("colour", track->colour.toString());
        t->setAttribute ("bus", track->isBus ? 1 : 0);
        t->setAttribute ("kind", track->isBus ? 1 : 0);
        t->setAttribute ("hidden", track->hidden ? 1 : 0);
        t->setAttribute ("pinPosition", static_cast<int> (track->pinPosition));
        t->setAttribute ("inputOffset", track->inputChannelOffset);
        t->setAttribute ("mono", track->monoInput ? 1 : 0);
        t->setAttribute ("useBluetoothInput", track->useBluetoothInput ? 1 : 0);
        t->setAttribute ("bluetoothDeviceId", track->bluetoothDeviceId);
        t->setAttribute ("asioVadProInputDeviceId", track->asioVadProInputDeviceId);
        t->setAttribute ("outputOffset", track->outputChannelOffset);
        t->setAttribute ("monoOut", track->monoOutput ? 1 : 0);
        t->setAttribute ("outputDeviceTarget", track->outputDeviceTarget);
        t->setAttribute ("asioVadProOutputDeviceId", track->asioVadProOutputDeviceId);
        t->setAttribute ("mute", track->muted ? 1 : 0);
        t->setAttribute ("outputTrack", track->outputTrackIndex);
        t->setAttribute ("fader", track->strip->getOutputFader().getSlider().getValue());

        for (const auto& send : track->sends)
        {
            auto* sendXml = t->createNewChildElement ("Send");
            sendXml->setAttribute ("target", send.targetTrackIndex);
            sendXml->setAttribute ("gain", send.gainDb);
            sendXml->setAttribute ("enabled", send.enabled);
            sendXml->setAttribute ("slot", send.targetSlotIndex);
            sendXml->setAttribute ("deviceTarget", send.outputDeviceTarget);
            sendXml->setAttribute ("deviceOffset", send.outputChannelOffset);
            sendXml->setAttribute ("asioVadProOutputDeviceId", send.asioVadProOutputDeviceId);
            sendXml->setAttribute ("pan", static_cast<double> (send.pan));
        }
    }

    xml.writeTo (file);

    // 轨道名称/槽位插件名缓存（UI 快捷访问）
    updateShortcutNameCaches();
}

//==============================================================================
void MainComponent::loadTrackLayoutFromFile (const juce::File& file)
{
    tracks.clear();

    // 从指定 XML 文件加载（预设/会话格式通用）
    auto xml = juce::XmlDocument::parse (file);

    int count = 0;

    if (xml != nullptr && xml->hasTagName ("TrackLayout"))
    {
        for (auto* child = xml->getFirstChildElement(); child != nullptr;
             child = child->getNextElement())
        {
            if (! child->hasTagName ("Track"))
                continue;

            auto name = child->getStringAttribute ("name", juce::String (TRANS ("轨道 ")) + juce::String (count + 1));
            auto offset = child->getIntAttribute ("inputOffset", count * 2);
            auto mono = child->getBoolAttribute ("mono", false);
            auto outOffset = child->getIntAttribute ("outputOffset", count * 2);
            auto bus = child->getBoolAttribute ("bus", false);
            // 旧预设中的接收轨（kind=2）迁移为 BUS 轨
            const int kindValue = child->getIntAttribute ("kind", bus ? 1 : 0);
            const auto kind = (kindValue == 1 || kindValue == 2) ? TrackKind::bus
                                                                 : TrackKind::audio;

            // 单声道输出选项已移除，输出一律按立体声对处理
            createTrack (count, name, offset, mono, outOffset, false, kind);

            if (auto* created = getTrack (count))
            {
                created->colour = juce::Colour::fromString (
                    child->getStringAttribute ("colour", "00000000"));
                created->strip->setTrackColour (created->colour);
                created->hidden = child->getBoolAttribute ("hidden", false);
                created->strip->setVisible (! created->hidden);
                created->pinPosition = static_cast<TrackPinPosition> (
                    juce::jlimit (0, 2, child->getIntAttribute ("pinPosition", 0)));
                created->muted = child->getBoolAttribute ("mute", false);
                created->strip->setMuted (created->muted);

                // 蓝牙输入状态
                created->useBluetoothInput = child->getBoolAttribute ("useBluetoothInput", false);
                created->bluetoothDeviceId = child->getStringAttribute ("bluetoothDeviceId", juce::String());
                created->asioVadProInputDeviceId = child->getStringAttribute ("asioVadProInputDeviceId");
                created->asioVadProOutputDeviceId = child->getStringAttribute ("asioVadProOutputDeviceId");
                const int savedTarget = child->getIntAttribute ("outputDeviceTarget", 0);
                // 0 = 旧版本里的汇总输出标记、2 = 已移除的“从设备”输出：
                // 两者统一回退到主设备，且不再沿用旧的通道偏移
                if (savedTarget == 5)
                {
                    created->outputDeviceTarget = 5;
                    created->outputChannelOffset = 0;
                }
                else if (savedTarget == 4)
                {
                    created->outputDeviceTarget = 4;
                    created->outputChannelOffset = 0;
                }
                else
                {
                    created->outputDeviceTarget = 1;

                    if (savedTarget != 1)
                        created->outputChannelOffset = 0;
                }

                if (auto* stripProcessor = dynamic_cast<ChannelStripProcessor*> (created->channelStripNode->getProcessor()))
                    stripProcessor->setMuted (created->muted);

                const int outTrack = child->getIntAttribute ("outputTrack", -1);
                created->outputTrackIndex = (outTrack >= 0 && outTrack < maxNumTracks) ? outTrack : -1;

                // 恢复上次关闭时的轨道音量
                created->strip->getOutputFader().getSlider().setValue (
                    child->getDoubleAttribute ("fader", 0.0), juce::sendNotificationSync);

                // 恢复发送列表
                created->sends.clear();

                for (auto* sendXml = child->getFirstChildElement(); sendXml != nullptr;
                     sendXml = sendXml->getNextElement())
                {
                    if (! sendXml->hasTagName ("Send"))
                        continue;

                    const int target = sendXml->getIntAttribute ("target", -1);
                    const int slot = sendXml->getIntAttribute ("slot", -1);
                    const int deviceTarget = sendXml->getIntAttribute ("deviceTarget", 0);
                    const int deviceOffset = sendXml->getIntAttribute ("deviceOffset", 0);
                    const auto vadOutputId = sendXml->getStringAttribute ("asioVadProOutputDeviceId");
                    const auto gain = static_cast<float> (sendXml->getDoubleAttribute ("gain", 0.0));
                    const auto pan = static_cast<float> (sendXml->getDoubleAttribute ("pan", 0.0));
                    const bool enabled = sendXml->getBoolAttribute ("enabled", true);

                    if (deviceTarget == 1 || deviceTarget == 5)
                    {
                        TrackSend send { -1, gain, -1, deviceTarget, deviceOffset, pan, enabled };
                        send.asioVadProOutputDeviceId = vadOutputId;
                        created->sends.push_back (std::move (send));
                    }
                    else if (target >= 0 && target != count)
                        created->sends.push_back (
                            { target, gain,
                              juce::isPositiveAndBelow (slot, maxNumPluginSlots) ? slot : -1, 0, 0, pan, enabled });
                }

                syncSendNodes (*created);
            }

            ++count;

            if (count >= maxNumTracks)
                break;
        }
    }

    // 无保存或解析失败时默认创建 1 条轨
    if (count == 0)
        createTrack (0, TRANS ("轨道 1"), 0, false);

    updateShortcutNameCaches();

    activeTrackIndex = 0;
    selectionAnchorTrackIndex = 0;
    selectedTrackIndices.clear();
    selectedTrackIndices.insert (0);

    // 恢复输出电平计量标准
    auto& settings = AppSettings::getInstance();
    outputMeterStandard = static_cast<MeterStandard> (
        juce::jlimit (0, 3, settings.getOutputMeterStandard()));
}

//==============================================================================
void MainComponent::setupAudioGraph()
{
    audioGraph = std::make_unique<juce::AudioProcessorGraph>();

    inputNode = audioGraph->addNode (std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor>
                                        (juce::AudioProcessorGraph::AudioGraphIOProcessor::audioInputNode));

    outputNode = audioGraph->addNode (std::make_unique<juce::AudioProcessorGraph::AudioGraphIOProcessor>
                                         (juce::AudioProcessorGraph::AudioGraphIOProcessor::audioOutputNode));

    // 蓝牙音频虚拟输入节点（stereo 输出；graph 里作为硬件输入的并行来源）
    bluetoothLoopbackProcessor = std::make_unique<BluetoothLoopbackProcessor>();
    bluetoothLoopbackNode = audioGraph->addNode (std::move (bluetoothLoopbackProcessor));
    // 重新取回（unique_ptr 被 move 走了，但 AudioProcessorGraph 里持有一份；
    // 我们再通过 node->getProcessor() 拿回来）
    bluetoothLoopbackProcessor.reset (dynamic_cast<BluetoothLoopbackProcessor*>
                                          (bluetoothLoopbackNode->getProcessor()));

    // 每个 ASIOVADPRO Speakers 端点提供共享的 loopback 输入与 WASAPI 输出节点。
    asioVadProRouter.initialise (*audioGraph);
}

//==============================================================================
void MainComponent::reconfigureAudioGraphForCurrentDevice()
{
    if (audioGraph == nullptr)
        return;

    rebuildPluginChain();
}

//==============================================================================
bool MainComponent::hasAnyBluetoothTrack() const
{
    for (const auto& t : tracks)
        if (t->useBluetoothInput)
            return true;
    return false;
}

void MainComponent::startBluetoothLoopbackIfNeeded()
{
    if (bluetoothLoopbackProcessor == nullptr)
        return;

    if (bluetoothLoopbackProcessor->isCapturing())
        return;

    // 取当前蓝牙轨使用的设备名，便于在多台已配对设备中选到正确的端点。
    juce::String deviceName;

    for (const auto& track : tracks)
    {
        if (track == nullptr || ! track->useBluetoothInput || track->bluetoothDeviceId.isEmpty())
            continue;

        for (const auto& device : bluetoothManager.getPairedDevices())
        {
            if (device.id == track->bluetoothDeviceId)
            {
                deviceName = device.name;
                break;
            }
        }

        break;
    }

    bluetoothLoopbackProcessor->startCapture ({}, deviceName);
}

void MainComponent::stopBluetoothLoopbackIfUnused()
{
    if (bluetoothLoopbackProcessor == nullptr)
        return;

    if (hasAnyBluetoothTrack())
        return;

    bluetoothLoopbackProcessor->stopCapture();
}

//==============================================================================
void MainComponent::syncAsioVadProRoutes()
{
    if (auto* device = audioDeviceManager.getCurrentAudioDevice())
        asioVadProRouter.syncDeviceFormat (*device);

    for (const auto& endpoint : asioVadProRouter.getEndpoints())
    {
        bool inputActive = false;
        bool outputActive = false;

        for (const auto& track : tracks)
        {
            if (track->hasDeviceInput() && track->asioVadProInputDeviceId == endpoint.id)
                inputActive = true;

            if (track->outputTrackIndex < 0 && track->outputDeviceTarget == 5
                && track->asioVadProOutputDeviceId == endpoint.id)
                outputActive = true;

            for (const auto& send : track->sends)
                if (send.outputDeviceTarget == 5 && send.asioVadProOutputDeviceId == endpoint.id)
                    outputActive = true;

            if (inputActive && outputActive)
                break;
        }

        asioVadProRouter.setEndpointActive (endpoint.id, inputActive, outputActive);
    }
}

//==============================================================================
void MainComponent::connectNodes (juce::AudioProcessorGraph& graph,
                                  juce::AudioProcessorGraph::Node::Ptr source,
                                  juce::AudioProcessorGraph::Node::Ptr dest,
                                  juce::AudioProcessorGraph::UpdateKind updateKind)
{
    connectNodesFromOffset (graph, source, 0, 2, dest, updateKind);
}

//==============================================================================
void MainComponent::connectNodesFromOffset (juce::AudioProcessorGraph& graph,
                                            juce::AudioProcessorGraph::Node::Ptr source,
                                            int srcOffset, int maxSourceChannels,
                                            juce::AudioProcessorGraph::Node::Ptr dest,
                                            juce::AudioProcessorGraph::UpdateKind updateKind)
{
    if (source == nullptr || dest == nullptr || srcOffset < 0)
        return;

    auto available = source->getProcessor()->getTotalNumOutputChannels() - srcOffset;
    if (available <= 0)
        return;

    auto sourceCh = juce::jmin (maxSourceChannels, available);
    auto destCh   = juce::jmin (maxSourceChannels, dest->getProcessor()->getTotalNumInputChannels());

    auto commonCh = juce::jmin (sourceCh, destCh);
    for (int ch = 0; ch < commonCh; ++ch)
        graph.addConnection ({ { source->nodeID, srcOffset + ch }, { dest->nodeID, ch } }, updateKind);

    // 单声道源 → 立体声目标：把唯一通道复制到目标右声道
    if (sourceCh == 1 && destCh == 2)
        graph.addConnection ({ { source->nodeID, srcOffset }, { dest->nodeID, 1 } }, updateKind);
}

//==============================================================================
void MainComponent::rebuildPluginChain()
{
    if (audioGraph == nullptr)
        return;

    // 批量修改连接：先关闭自动重建，最后统一重建一次。
    // 否则每删/加一条连接都会同步重建整个渲染序列，音频线程会连续听到
    // 中间的“断连”状态，表现为加载插件或改路由时的卡顿/爆音。
    const auto updateKind = juce::AudioProcessorGraph::UpdateKind::none;

    // 清除全部连接（保留节点）
    auto connections = audioGraph->getConnections();
    for (auto& c : connections)
        audioGraph->removeConnection (c, updateKind);

    // 先修正无效/成环的路由，避免图中出现反馈
    for (auto& track : tracks)
    {
        if (track->outputTrackIndex >= static_cast<int> (tracks.size())
            || track->outputTrackIndex == track->index)
            track->outputTrackIndex = -1;

        for (auto& sc : track->slotSidechainTracks)
            if (sc < 0 || sc >= static_cast<int> (tracks.size()) || sc == track->index)
                sc = -1;
    }

    for (int pass = 0; pass < 2; ++pass)
    {
        for (auto& track : tracks)
        {
            if (track->outputTrackIndex >= 0)
            {
                const int dest = track->outputTrackIndex;
                track->outputTrackIndex = -1;

                if (! wouldCreateRoutingCycle (track->index, dest))
                    track->outputTrackIndex = dest;
            }

            for (auto& sc : track->slotSidechainTracks)
            {
                if (sc < 0)
                    continue;

                const int source = sc;
                sc = -1;

                if (! wouldCreateRoutingCycle (source, track->index))
                    sc = source;
            }
        }
    }

    // 每条轨：输入 → 输入电平表 → 输入增益 → (单声道上混) → 插件链 → 通道条 → 输出电平表 → 输出目标
    for (auto& track : tracks)
    {
        const int srcCh = track->monoInput ? 1 : 2;

        // BUS 轨没有硬件输入，只接收其它轨道的发送
        if (track->hasDeviceInput())
        {
            auto inputDestination = track->inputCompensationNode != nullptr
                                        ? track->inputCompensationNode
                                        : track->inputMeterNode;

            if (track->asioVadProInputDeviceId.isNotEmpty())
            {
                auto vadInputNode = asioVadProRouter.getInputNode (track->asioVadProInputDeviceId);
                if (vadInputNode != nullptr)
                {
                    if (track->recordTapNode != nullptr)
                    {
                        connectNodes (*audioGraph, vadInputNode, track->recordTapNode, updateKind);
                        connectNodes (*audioGraph, track->recordTapNode, inputDestination, updateKind);
                    }
                    else
                    {
                        connectNodes (*audioGraph, vadInputNode, inputDestination, updateKind);
                    }
                }
            }
            else if (track->useBluetoothInput)
            {
                // 蓝牙音频输入：从 bluetoothLoopbackNode（stereo）接进 recordTapNode 或输入补偿节点
                if (bluetoothLoopbackNode != nullptr)
                {
                    if (track->recordTapNode != nullptr)
                    {
                        connectNodes (*audioGraph, bluetoothLoopbackNode, track->recordTapNode, updateKind);
                        connectNodes (*audioGraph, track->recordTapNode, inputDestination, updateKind);
                    }
                    else
                    {
                        connectNodes (*audioGraph, bluetoothLoopbackNode, inputDestination, updateKind);
                    }
                }
                else if (track->recordTapNode != nullptr)
                {
                    // bluetoothLoopbackNode 还没就绪时，暂时用空节点占位（不连接）
                }
            }
            else if (track->recordTapNode != nullptr)
            {
                connectNodesFromOffset (*audioGraph, inputNode, track->inputChannelOffset, srcCh,
                                        track->recordTapNode, updateKind);
                connectNodes (*audioGraph, track->recordTapNode, inputDestination, updateKind);
            }
            else
            {
                connectNodesFromOffset (*audioGraph, inputNode, track->inputChannelOffset, srcCh,
                                        inputDestination, updateKind);
            }

            if (track->inputCompensationNode != nullptr)
                connectNodes (*audioGraph, track->inputCompensationNode, track->inputMeterNode, updateKind);
        }

        // 录音回放与硬件输入在输入电平表处求和，之后继续经过 trim 与插件链
        if (track->playbackNode != nullptr)
        {
            auto playbackDestination = track->inputCompensationNode != nullptr
                                           ? track->inputCompensationNode
                                           : track->inputMeterNode;
            audioGraph->addConnection ({{ track->playbackNode->nodeID, 0 },
                                        { playbackDestination->nodeID, 0 }}, updateKind);
            audioGraph->addConnection ({{ track->playbackNode->nodeID, srcCh > 1 ? 1 : 0 },
                                        { playbackDestination->nodeID, 1 }}, updateKind);
        }

        connectNodes (*audioGraph, track->inputMeterNode, track->inputTrimNode, updateKind);

        juce::AudioProcessorGraph::Node::Ptr previousNode;

        if (track->monoInput)
        {
            connectNodes (*audioGraph, track->inputTrimNode, track->monoToStereoNode, updateKind);
            previousNode = track->monoToStereoNode;
        }
        else
        {
            previousNode = track->inputTrimNode;
        }

        for (int slotIndex = 0; slotIndex < maxNumPluginSlots; ++slotIndex)
        {
            auto& slotNode = track->pluginSlotNodes[static_cast<size_t> (slotIndex)];

            if (slotNode == nullptr)
                continue;

            connectNodes (*audioGraph, previousNode, slotNode, updateKind);
            previousNode = slotNode;

            // 侧链：来源轨推子后的输出 → 插件桥接节点的第 2 条输入总线（通道 2/3）
            const int sourceTrackIndex = track->slotSidechainTracks[static_cast<size_t> (slotIndex)];

            if (sourceTrackIndex >= 0)
            {
                auto* sourceTrack = getTrack (sourceTrackIndex);
                auto* bridge = dynamic_cast<PluginNode*> (slotNode->getProcessor());

                if (sourceTrack != nullptr && sourceTrack->outputMeterNode != nullptr
                    && bridge != nullptr && bridge->hasSidechainBus())
                {
                    audioGraph->addConnection ({{ sourceTrack->outputMeterNode->nodeID, 0 },
                                                { slotNode->nodeID, 2 }}, updateKind);
                    audioGraph->addConnection ({{ sourceTrack->outputMeterNode->nodeID, 1 },
                                                { slotNode->nodeID, 3 }}, updateKind);
                }
            }
        }

        connectNodes (*audioGraph, previousNode, track->channelStripNode, updateKind);
        connectNodes (*audioGraph, track->channelStripNode, track->outputMeterNode, updateKind);

        // 发送：推子后信号 → 发送增益 → 目标轨链首或目标插件的侧链输入
        for (size_t s = 0; s < track->sends.size() && s < track->sendNodes.size(); ++s)
        {
            const auto& send = track->sends[s];

            if (send.outputDeviceTarget != 0 && track->sendNodes[s] != nullptr)
            {
                auto destNode = send.outputDeviceTarget == 1 ? outputNode
                                : send.outputDeviceTarget == 5
                                    ? asioVadProRouter.getOutputNode (send.asioVadProOutputDeviceId)
                                    : nullptr;

                if (destNode == nullptr)
                    continue;

                connectNodes (*audioGraph, track->outputMeterNode, track->sendNodes[s], updateKind);

                const int destOffset = send.outputDeviceTarget == 1 ? send.outputChannelOffset : 0;
                const int destChannels = destNode->getProcessor()->getTotalNumInputChannels();

                if (destOffset >= 0 && destOffset + 1 < destChannels)
                {
                    audioGraph->addConnection ({{ track->sendNodes[s]->nodeID, 0 },
                                                { destNode->nodeID, destOffset }}, updateKind);
                    audioGraph->addConnection ({{ track->sendNodes[s]->nodeID, 1 },
                                                { destNode->nodeID, destOffset + 1 }}, updateKind);
                }

                continue;
            }

            const int dest = send.targetTrackIndex;
            auto* destTrack = getTrack (dest);

            if (destTrack == nullptr || dest == track->index || track->sendNodes[s] == nullptr)
                continue;

            if (wouldCreateRoutingCycle (track->index, dest))
                continue;

            connectNodes (*audioGraph, track->outputMeterNode, track->sendNodes[s], updateKind);

            // 侧链发送：只进入目标插件的第 2 条输入总线（通道 2/3）
            if (send.targetSlotIndex >= 0)
            {
                juce::AudioProcessorGraph::Node::Ptr slotNode;

                if (juce::isPositiveAndBelow (send.targetSlotIndex, maxNumPluginSlots))
                    slotNode = destTrack->pluginSlotNodes[static_cast<size_t> (send.targetSlotIndex)];

                auto* pluginNode = slotNode != nullptr
                                       ? dynamic_cast<PluginNode*> (slotNode->getProcessor())
                                       : nullptr;

                if (pluginNode != nullptr && pluginNode->hasSidechainBus())
                {
                    audioGraph->addConnection ({{ track->sendNodes[s]->nodeID, 0 },
                                                { slotNode->nodeID, 2 }}, updateKind);
                    audioGraph->addConnection ({{ track->sendNodes[s]->nodeID, 1 },
                                                { slotNode->nodeID, 3 }}, updateKind);
                }

                continue;
            }

            connectNodes (*audioGraph, track->sendNodes[s], destTrack->inputMeterNode, updateKind);
        }

        // 主输出：优先路由到另一条轨道
        if (track->outputTrackIndex >= 0)
        {
            auto* destTrack = getTrack (track->outputTrackIndex);

            if (destTrack != nullptr)
            {
                connectNodes (*audioGraph, track->outputMeterNode,
                              track->routeCompensationNode, updateKind);
                connectNodes (*audioGraph, track->routeCompensationNode,
                              destTrack->inputMeterNode, updateKind);
                continue;
            }
        }

        // 无输出：只保留轨道自身处理，不连接到任何设备或轨道
        if (track->outputDeviceTarget == 4)
            continue;

        // 未路由到其它轨道时直接输出：5 = ASIOVADPRO，其余为主设备。
        // 主设备沿用轨道输出偏移，旧值 0 使用偏移 0。
        auto destNode = track->outputDeviceTarget == 5
                            ? asioVadProRouter.getOutputNode (track->asioVadProOutputDeviceId)
                            : outputNode;

        if (destNode != nullptr)
        {
            connectNodes (*audioGraph, track->outputMeterNode,
                          track->outputCompensationNode, updateKind);
            auto sourceNode = track->outputCompensationNode;
            const int numChannels = track->monoOutput ? 1 : 2;

            if (track->monoOutput)
            {
                connectNodes (*audioGraph, track->outputCompensationNode,
                              track->outputMonoNode, updateKind);
                sourceNode = track->outputMonoNode;
            }

            const int destOffset = track->outputDeviceTarget == 1 ? track->outputChannelOffset : 0;
            const int destChannels = destNode->getProcessor()->getTotalNumInputChannels();

            if (destOffset >= 0 && destOffset + numChannels <= destChannels)
            {
                for (int ch = 0; ch < numChannels; ++ch)
                {
                    audioGraph->addConnection ({{ sourceNode->nodeID, ch },
                                                { destNode->nodeID, destOffset + ch }}, updateKind);
                }

            }
        }
    }

    // 所有连接修改完成后一次性重建渲染序列
    updateLatencyCompensation();
    audioGraph->rebuild();
    syncAsioVadProRoutes();
}

//==============================================================================
void MainComponent::applyChannelStripParameters (int trackIndex)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr)
        return;

    auto& strip = *track->strip;

    auto outputDb    = static_cast<float> (strip.getOutputFader().getSlider().getValue());

    if (auto* stripProcessor = dynamic_cast<ChannelStripProcessor*> (track->channelStripNode->getProcessor()))
    {
        stripProcessor->setOutputDb (outputDb);
        stripProcessor->setMuted (track->muted);
    }
}

//==============================================================================
void MainComponent::channelStripParameterChanged (int trackIndex,
                                                  const juce::String& parameterName,
                                                  const juce::String& valueText)
{
    applyChannelStripParameters (trackIndex);

    if (auto* track = getTrack (trackIndex))
        statusLabel.setText (track->name + " | " + parameterName + " " + valueText,
                             juce::dontSendNotification);
}

//==============================================================================
void MainComponent::pollGlobalSlotShortcuts()
{
    auto& shortcutSettings = AppSettings::getInstance().getShortcutSettings();
    const bool isForeground = juce::Process::isForegroundProcess();
    const auto keyboardMask = juce::ModifierKeys::allKeyboardModifiers;
    const auto currentMods  = juce::ModifierKeys::getCurrentModifiersRealtime();

    for (int t = 0; t < static_cast<int> (tracks.size()); ++t)
    {
        auto& previousStates = previousGlobalShortcutStates[t];

        for (int i = 0; i < maxNumPluginSlots; ++i)
        {
            const auto& shortcut = shortcutSettings.getSlotShortcut (t, i);

            if (! shortcut.inputSource.isKeyboard())
            {
                previousStates[i] = false;
                continue;
            }

            const auto& keyPress = shortcut.inputSource.keyPress;

            if (! keyPress.isValid())
            {
                previousStates[i] = false;
                continue;
            }

            const bool keyDown   = juce::KeyPress::isKeyCurrentlyDown (keyPress.getKeyCode());
            const bool modsMatch = ((currentMods.getRawFlags() & keyboardMask)
                                    == (keyPress.getModifiers().getRawFlags() & keyboardMask));
            const bool isDown    = keyDown && modsMatch;

            if (! isForeground && isDown != previousStates[i])
                handleGlobalSlotShortcutState (t, i, isDown);

            previousStates[i] = isDown;
        }

        // 静音快捷键（边沿检测，按下即切换）
        const auto& muteSource = shortcutSettings.getTrackMuteShortcut (t);
        bool muteDown = false;

        if (muteSource.isKeyboard() && muteSource.keyPress.isValid())
        {
            const bool keyDown   = juce::KeyPress::isKeyCurrentlyDown (muteSource.keyPress.getKeyCode());
            const bool modsMatch = ((currentMods.getRawFlags() & keyboardMask)
                                    == (muteSource.keyPress.getModifiers().getRawFlags() & keyboardMask));
            muteDown = keyDown && modsMatch;
        }

        bool& previousMuteDown = previousTrackMuteShortcutStates[t];

        if (! isForeground && muteDown != previousMuteDown)
            handleGlobalTrackMuteState (t, muteDown);

        previousMuteDown = muteDown;
    }
}

//==============================================================================
void MainComponent::handleGlobalSlotShortcutState (int trackIndex, int slotIndex, bool isKeyDown)
{
    if (trackIndex < 0 || slotIndex < 0 || slotIndex >= maxNumPluginSlots)
        return;

    if (allPluginsBypassed)
        return;

    auto& shortcut = AppSettings::getInstance().getShortcutSettings().getSlotShortcut (trackIndex, slotIndex);

    if (shortcut.mode == SlotShortcutMode::cycleToggle)
    {
        if (isKeyDown)
        {
            auto* track = getTrack (trackIndex);
            if (track != nullptr)
                setSlotBypassState (trackIndex, slotIndex, ! track->slotStates[slotIndex].bypassed);
        }
    }
    else if (shortcut.mode == SlotShortcutMode::holdToggle)
    {
        if (isKeyDown)
            setSlotBypassState (trackIndex, slotIndex, ! shortcut.defaultBypassed);
        else
            setSlotBypassState (trackIndex, slotIndex, shortcut.defaultBypassed);
    }
}

//==============================================================================
bool MainComponent::handleTrackMuteShortcutPressed (const juce::KeyPress& key, bool trigger)
{
    if (! key.isValid())
        return false;

    auto& shortcutSettings = AppSettings::getInstance().getShortcutSettings();
    const auto source = ShortcutInputSource (key);

    if (shortcutSettings.findTrackMuteMatches (source).isEmpty())
        return false;

    // 自动重复的按键不再触发动作，但要吞掉事件
    if (! trigger)
        return true;

    return handleTrackMuteSourcePressed (ShortcutInputSource (key));
}

//==============================================================================
bool MainComponent::handleTrackMuteSourcePressed (const ShortcutInputSource& source)
{
    auto& shortcutSettings = AppSettings::getInstance().getShortcutSettings();
    const auto matchedTracks = shortcutSettings.findTrackMuteMatches (source);

    if (matchedTracks.isEmpty())
        return false;

    for (auto trackIndex : matchedTracks)
        toggleTrackMuteFromShortcut (trackIndex);

    return true;
}

//==============================================================================
void MainComponent::toggleTrackMuteFromShortcut (int trackIndex)
{
    auto* track = getTrack (trackIndex);

    if (track == nullptr)
        return;

    const bool newMuted = ! track->muted;

    // 先同步按钮显示，再走与点击按钮一致的处理路径
    track->strip->setMuted (newMuted);
    trackMuteChanged (trackIndex, newMuted);

    statusLabel.setText ((newMuted ? TRANS ("已静音：") : TRANS ("已取消静音：")) + track->name,
                         juce::dontSendNotification);
}

//==============================================================================
void MainComponent::handleGlobalTrackMuteState (int trackIndex, bool isKeyDown)
{
    // 仅在按下的边沿切换一次
    if (isKeyDown)
        toggleTrackMuteFromShortcut (trackIndex);
}

//==============================================================================
bool MainComponent::keyPressed (const juce::KeyPress& key, juce::Component* /*originatingComponent*/)
{
    // 记录按下的键，忽略系统自动重复（否则“切换”类快捷键会被连续触发）
    const auto keyCode = key.getKeyCode();
    const bool isRepeat = keyboardKeysDown.contains (keyCode);

    if (! isRepeat)
        keyboardKeysDown.add (keyCode);

    const bool trigger = ! isRepeat;

    if (handleGlobalShortcut (key, trigger))
        return true;

    if (handleSlotShortcutPressed (key, trigger))
        return true;

    if (handleTrackMuteShortcutPressed (key, trigger))
        return true;

    return false;
}

//==============================================================================
bool MainComponent::keyStateChanged (bool isKeyDown, juce::Component* /*originatingComponent*/)
{
    if (! isKeyDown)
    {
        keyboardKeysDown.clear();
        releaseHeldSlotShortcuts();
    }

    return false;
}

//==============================================================================
bool MainComponent::handleGlobalShortcut (const juce::KeyPress& key, bool trigger)
{
    auto& shortcutSettings = AppSettings::getInstance().getShortcutSettings();

    for (size_t i = 0; i < static_cast<size_t> (GlobalShortcutAction::numActions); ++i)
    {
        const auto action = static_cast<GlobalShortcutAction> (i);
        const auto shortcut = shortcutSettings.getGlobalShortcut (action);

        if (! shortcut.isValid() || key != shortcut)
            continue;

        if (trigger && ! performGlobalShortcutAction (action))
            return false;

        return true;
    }

    return false;
}

//==============================================================================
bool MainComponent::performGlobalShortcutAction (GlobalShortcutAction action)
{
    switch (action)
    {
        case GlobalShortcutAction::bringWindowToFront:
        {
            if (auto* window = findParentComponentOfClass<juce::DocumentWindow>())
            {
                window->setVisible (true);
                window->setMinimised (false);
                window->toFront (true);
            }
            else if (auto* topLevel = getTopLevelComponent())
            {
                topLevel->setVisible (true);
                topLevel->toFront (true);
            }

            statusLabel.setText (TRANS ("快捷键：将窗口置于前台"), juce::dontSendNotification);
            return true;
        }

        case GlobalShortcutAction::numActions:
        default:
            break;
    }

    return false;
}

//==============================================================================
void MainComponent::pollGlobalShortcutsInBackground()
{
    // 清理已松开的按键记录，避免焦点切换后残留导致快捷键被当成自动重复
    for (int i = keyboardKeysDown.size(); --i >= 0;)
    {
        if (! juce::KeyPress::isKeyCurrentlyDown (keyboardKeysDown[i]))
            keyboardKeysDown.remove (i);
    }

    const bool isForeground = juce::Process::isForegroundProcess();
    const auto keyboardMask = juce::ModifierKeys::allKeyboardModifiers;
    const auto currentMods  = juce::ModifierKeys::getCurrentModifiersRealtime();
    auto& shortcutSettings = AppSettings::getInstance().getShortcutSettings();

    for (size_t i = 0; i < static_cast<size_t> (GlobalShortcutAction::numActions); ++i)
    {
        const auto action = static_cast<GlobalShortcutAction> (i);
        const auto shortcut = shortcutSettings.getGlobalShortcut (action);

        bool isDown = false;

        if (shortcut.isValid())
        {
            const bool keyDown   = juce::KeyPress::isKeyCurrentlyDown (shortcut.getKeyCode());
            const bool modsMatch = ((currentMods.getRawFlags() & keyboardMask)
                                    == (shortcut.getModifiers().getRawFlags() & keyboardMask));
            isDown = keyDown && modsMatch;
        }

        // 仅在前台之外处理：后台呼出窗口
        if (! isForeground && isDown && ! previousGlobalActionStates[i])
            performGlobalShortcutAction (action);

        previousGlobalActionStates[i] = isDown;
    }
}

//==============================================================================
bool MainComponent::handleSlotShortcutPressed (const juce::KeyPress& key, bool trigger)
{
    if (! key.isValid())
        return false;

    auto& shortcutSettings = AppSettings::getInstance().getShortcutSettings();
    const auto matched = shortcutSettings.findSlotMatchesForInputSource (ShortcutInputSource (key));

    if (matched.isEmpty())
        return false;

    // 自动重复的按键不再触发动作，但要吞掉事件
    if (! trigger)
        return true;

    return handleSlotShortcutSourcePressed (ShortcutInputSource (key));
}

//==============================================================================
bool MainComponent::handleSlotShortcutSourcePressed (const ShortcutInputSource& source)
{
    if (allPluginsBypassed)
        return false;

    auto& shortcutSettings = AppSettings::getInstance().getShortcutSettings();
    auto matchedIndices = shortcutSettings.findSlotMatchesForInputSource (source);

    if (matchedIndices.isEmpty())
        return false;

    bool anyHandled = false;

    for (const auto& match : matchedIndices)
    {
        const int trackIndex = match.trackIndex;
        const int slotIndex  = match.slotIndex;
        auto& shortcut = shortcutSettings.getSlotShortcut (trackIndex, slotIndex);

        if (shortcut.mode == SlotShortcutMode::cycleToggle)
        {
            auto* track = getTrack (trackIndex);
            if (track != nullptr)
                setSlotBypassState (trackIndex, slotIndex, ! track->slotStates[slotIndex].bypassed);
            anyHandled = true;
        }
        else if (shortcut.mode == SlotShortcutMode::holdToggle)
        {
            bool alreadyHeld = false;
            for (auto& h : heldSlotShortcuts)
            {
                if (h.trackIndex == trackIndex && h.slotIndex == slotIndex)
                {
                    alreadyHeld = true;
                    break;
                }
            }

            if (! alreadyHeld)
            {
                heldSlotShortcuts.push_back ({ trackIndex, slotIndex });
                setSlotBypassState (trackIndex, slotIndex, ! shortcut.defaultBypassed);
                anyHandled = true;

                if (! source.isKeyboard())
                {
                    // 捕获触发时的目标轨，避免 200ms 内用户切换轨道导致释放错位
                    const int fireTrack = trackIndex;

                    juce::Timer::callAfterDelay (200, [this, fireTrack, slotIndex]()
                    {
                        auto matches = [fireTrack, slotIndex] (const HeldSlot& h)
                        {
                            return h.trackIndex == fireTrack && h.slotIndex == slotIndex;
                        };

                        if (allPluginsBypassed)
                        {
                            heldSlotShortcuts.erase (
                                std::remove_if (heldSlotShortcuts.begin(), heldSlotShortcuts.end(), matches),
                                heldSlotShortcuts.end());
                            return;
                        }

                        auto& sc = AppSettings::getInstance().getShortcutSettings().getSlotShortcut (fireTrack, slotIndex);
                        setSlotBypassState (fireTrack, slotIndex, sc.defaultBypassed);

                        heldSlotShortcuts.erase (
                            std::remove_if (heldSlotShortcuts.begin(), heldSlotShortcuts.end(), matches),
                            heldSlotShortcuts.end());
                    });
                }
            }
        }
    }

    return anyHandled;
}

//==============================================================================
void MainComponent::releaseHeldSlotShortcuts()
{
    if (allPluginsBypassed)
        return;

    auto& shortcutSettings = AppSettings::getInstance().getShortcutSettings();

    for (int i = static_cast<int> (heldSlotShortcuts.size()) - 1; i >= 0; --i)
    {
        auto& held = heldSlotShortcuts[static_cast<size_t> (i)];
        auto& shortcut = shortcutSettings.getSlotShortcut (held.trackIndex, held.slotIndex);

        if (! shortcut.inputSource.isKeyboard())
        {
            setSlotBypassState (held.trackIndex, held.slotIndex, shortcut.defaultBypassed);
            heldSlotShortcuts.erase (heldSlotShortcuts.begin() + i);
            continue;
        }

        if (! juce::KeyPress::isKeyCurrentlyDown (shortcut.inputSource.keyPress.getKeyCode()))
        {
            setSlotBypassState (held.trackIndex, held.slotIndex, shortcut.defaultBypassed);
            heldSlotShortcuts.erase (heldSlotShortcuts.begin() + i);
        }
    }
}

//==============================================================================
void MainComponent::setSlotBypassState (int trackIndex, int slotIndex, bool shouldBypass, bool updateStatus)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    track->slotStates[slotIndex].bypassed = shouldBypass;

    if (track->pluginSlotNodes[slotIndex] != nullptr)
    {
        auto& slotNode = track->pluginSlotNodes[slotIndex];
        slotNode->setBypassed (shouldBypass);

        // 旁路时销毁插件实例以释放内存；取消旁路时恢复。即使功能已被关闭，
        // 取消旁路也必须恢复此前已释放的实例。
        if (auto* pluginNode = dynamic_cast<PluginNode*> (slotNode->getProcessor()))
        {
            if (pluginNode->isInProcess()
                && (AppSettings::getInstance().getSuspendPluginsOnBypass() || ! shouldBypass))
                pluginNode->setProcessingSuspended (shouldBypass);
        }
    }

    if (track->slotStates[slotIndex].pluginIdentifier.isNotEmpty())
        track->strip->setPluginSlotInfo (slotIndex,
                                         pluginSlotDisplayName (track->slotStates[slotIndex]),
                                         shouldBypass);

    if (updateStatus)
    {
        auto text = track->name + TRANS (" 槽位 ") + juce::String (slotIndex + 1)
                    + (shouldBypass ? TRANS (" 旁通：开启") : TRANS (" 旁通：关闭"));
        statusLabel.setText (text, juce::dontSendNotification);
    }

    updateLatencyCompensation();
}

//==============================================================================
void MainComponent::applySuspendOnBypassToAllSlots()
{
    const bool enabled = AppSettings::getInstance().getSuspendPluginsOnBypass();

    auto applyToTrack = [&] (MixerTrack* track)
    {
        if (track == nullptr)
            return;

        for (int i = 0; i < maxNumPluginSlots; ++i)
        {
            auto& slotNode = track->pluginSlotNodes[static_cast<size_t> (i)];

            if (slotNode == nullptr)
                continue;

            auto* pluginNode = dynamic_cast<PluginNode*> (slotNode->getProcessor());

            if (pluginNode == nullptr || ! pluginNode->isInProcess())
                continue;

            const bool shouldSuspend = enabled && track->slotStates[i].bypassed;
            pluginNode->setProcessingSuspended (shouldSuspend);
        }
    };

    for (auto& track : tracks)
        applyToTrack (track.get());
}

//==============================================================================
void MainComponent::applySlotBypassDefault (int trackIndex, int slotIndex)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    if (track->slotStates[slotIndex].pluginIdentifier.isEmpty())
        return;

    bool shouldBypass = allPluginsBypassed;

    auto& shortcut = AppSettings::getInstance().getShortcutSettings().getSlotShortcut (trackIndex, slotIndex);

    if (shortcut.mode == SlotShortcutMode::holdToggle)
        shouldBypass = shouldBypass || shortcut.defaultBypassed;

    setSlotBypassState (trackIndex, slotIndex, shouldBypass);
}

//==============================================================================
void MainComponent::applyShortcutDefaultBypass (int trackIndex, int slotIndex, bool updateStatus)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    if (track->slotStates[slotIndex].pluginIdentifier.isEmpty())
        return;

    auto& shortcut = AppSettings::getInstance().getShortcutSettings().getSlotShortcut (trackIndex, slotIndex);

    setSlotBypassState (trackIndex, slotIndex,
                        allPluginsBypassed || shortcut.defaultBypassed, updateStatus);
}

//==============================================================================
void MainComponent::applyShortcutDefaults()
{
    auto& shortcutSettings = AppSettings::getInstance().getShortcutSettings();

    for (int t = 0; t < static_cast<int> (tracks.size()); ++t)
    {
        for (int i = 0; i < maxNumPluginSlots; ++i)
        {
            // 只有真正绑定了快捷键的槽位才有“默认旁通态”需要应用；未绑定快捷键的
            // 槽位保持用户手动 / 预设恢复的旁通状态。否则每次在设置页应用快捷键，
            // 都会把那些没设快捷键、但被手动旁通的插件强制打开。
            if (! shortcutSettings.getSlotShortcut (t, i).isAssigned())
                continue;

            applyShortcutDefaultBypass (t, i, false);
        }
    }
}

//==============================================================================
bool MainComponent::hasAnyActiveSlot() const
{
    for (const auto& track : tracks)
    {
        for (int i = 0; i < maxNumPluginSlots; ++i)
        {
            if (track->slotStates[i].pluginIdentifier.isNotEmpty())
                return true;

            if (track->slotBusyState[i] == PluginSlotBusyState::loading)
                return true;
        }
    }

    return false;
}

//==============================================================================
void MainComponent::resetGlobalBypassIfNoActiveSlots()
{
    if (allPluginsBypassed && ! hasAnyActiveSlot())
        allPluginsBypassed = false;
}

//==============================================================================
void MainComponent::midiShortcutMessageReceived (const juce::MidiMessage& message)
{
    if (message.isNoteOn() && message.getVelocity() == 0)
        return;

    if (allPluginsBypassed)
        return;

    auto& shortcutSettings = AppSettings::getInstance().getShortcutSettings();

    for (int t = 0; t < static_cast<int> (tracks.size()); ++t)
    {
        for (int i = 0; i < maxNumPluginSlots; ++i)
        {
            auto& shortcut = shortcutSettings.getSlotShortcut (t, i);

            if (shortcut.inputSource.matchesMidiMessage (message))
            {
                if (shortcut.mode == SlotShortcutMode::cycleToggle)
                {
                    auto* track = getTrack (t);
                    if (track != nullptr)
                        setSlotBypassState (t, i, ! track->slotStates[i].bypassed);
                }
                else if (shortcut.mode == SlotShortcutMode::holdToggle)
                {
                    setSlotBypassState (t, i, ! shortcut.defaultBypassed);

                    juce::Timer::callAfterDelay (200, [this, t, i]()
                    {
                        if (allPluginsBypassed)
                            return;

                        auto& sc = AppSettings::getInstance().getShortcutSettings().getSlotShortcut (t, i);
                        setSlotBypassState (t, i, sc.defaultBypassed);
                    });
                }
            }
        }
    }

    // 静音快捷键
    for (int t = 0; t < static_cast<int> (tracks.size()); ++t)
        if (shortcutSettings.getTrackMuteShortcut (t).matchesMidiMessage (message))
            toggleTrackMuteFromShortcut (t);
}

//==============================================================================
void MainComponent::hidShortcutEventReceived (const HidShortcutEvent& event)
{
    if (! event.isPressed)
        return;

    auto source = ShortcutInputSource::hidButton (event.vendorId, event.productId,
                                                   event.usagePage, event.usage,
                                                   event.controlId);

    handleSlotShortcutSourcePressed (source);
    handleTrackMuteSourcePressed (source);
}

//==============================================================================
void MainComponent::pluginSlotClicked (int trackIndex, int slotIndex)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法加载或编辑插件"), juce::dontSendNotification);
        return;
    }

    auto* track = getTrack (trackIndex);
    if (track == nullptr)
        return;

    if (! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    if (isSlotBusy (trackIndex, slotIndex))
        return;

    if (trackIndex != activeTrackIndex)
        setActiveTrack (trackIndex);

    if (track->pluginSlotNodes[slotIndex] != nullptr)
        openPluginEditor (trackIndex, slotIndex);
    else
        showPluginSelectionMenu (trackIndex, slotIndex);
}

//==============================================================================
void MainComponent::pluginSlotReplaceRequested (int trackIndex, int slotIndex)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法替换插件"), juce::dontSendNotification);
        return;
    }

    if (isSlotBusy (trackIndex, slotIndex))
        return;

    showPluginSelectionMenu (trackIndex, slotIndex);
}

//==============================================================================
void MainComponent::pluginSlotLoadCancelRequested (int trackIndex, int slotIndex)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    if (track->slotBusyState[slotIndex] != PluginSlotBusyState::loading)
        return;

    cancelSlotLoadsForSlot (trackIndex, slotIndex);

    statusLabel.setText (TRANS ("已取消槽位 ") + juce::String (slotIndex + 1) + TRANS (" 的加载"),
                         juce::dontSendNotification);
}

//==============================================================================
void MainComponent::pluginSlotRenameRequested (int trackIndex, int slotIndex,
                                               const juce::String& newName)
{
    if (settingsLocked)
        return;

    auto* track = getTrack (trackIndex);

    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    auto& state = track->slotStates[slotIndex];

    if (state.pluginIdentifier.isEmpty())
        return;

    const auto trimmed = newName.trim();
    state.customName = (trimmed.isEmpty() || trimmed == state.pluginName) ? juce::String()
                                                                         : trimmed;

    track->strip->setPluginSlotInfo (slotIndex, pluginSlotDisplayName (state), state.bypassed);
    refreshPluginSidechainStates (*track);
    refreshAllSendStripUis();

    statusLabel.setText (trimmed.isEmpty()
                             ? TRANS ("已恢复插件原名")
                             : TRANS ("已重命名槽位为 ") + trimmed,
                         juce::dontSendNotification);
}

//==============================================================================
void MainComponent::pluginSlotBypassToggled (int trackIndex, int slotIndex, bool shouldBypass)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || slotIndex < 0 || slotIndex >= maxNumPluginSlots)
        return;

    if (allPluginsBypassed && track->slotStates[slotIndex].pluginIdentifier.isNotEmpty())
    {
        allPluginsBypassed = false;
        setBypassForAllPlugins (false);

        statusLabel.setText (TRANS ("已清除全局旁通"), juce::dontSendNotification);
        return;
    }

    setSlotBypassState (trackIndex, slotIndex, shouldBypass);
}

//==============================================================================
void MainComponent::pluginSlotDeleteRequested (int trackIndex, int slotIndex)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法删除插件"), juce::dontSendNotification);
        return;
    }

    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    if (track->slotBusyState[slotIndex] == PluginSlotBusyState::removing)
    {
        statusLabel.setText (TRANS ("槽位 ") + juce::String (slotIndex + 1)
                             + TRANS (" 仍在卸载中"),
                             juce::dontSendNotification);
        return;
    }

    const auto removedName = track->slotStates[slotIndex].pluginName;
    track->slotRemovalStatusPending[slotIndex] = true;

    removePluginFromSlot (trackIndex, slotIndex, true);

    statusLabel.setText (removedName.isNotEmpty()
                             ? TRANS ("正在移除 ") + removedName
                                   + TRANS ("（槽位 ") + juce::String (slotIndex + 1) + TRANS ("）...")
                             : juce::String::formatted (TRANS ("槽位 %d 已清除"), slotIndex + 1),
                         juce::dontSendNotification);
}

//==============================================================================
void MainComponent::pluginSlotCopyRequested (int trackIndex, int slotIndex)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法复制插件"), juce::dontSendNotification);
        return;
    }

    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    if (isSlotBusy (trackIndex, slotIndex))
    {
        statusLabel.setText (TRANS ("槽位 ") + juce::String (slotIndex + 1)
                             + (track->slotBusyState[slotIndex] == PluginSlotBusyState::removing
                                    ? TRANS (" 仍在卸载中")
                                    : TRANS (" 仍在加载中")),
                             juce::dontSendNotification);
        return;
    }

    auto& slot = track->strip->getPluginSlot (slotIndex);

    if (slot.hasPlugin())
    {
        copiedSlotState = getSlotState (trackIndex, slotIndex);

        juce::SystemClipboard::copyTextToClipboard ("MiniMixerPlugin:" + copiedSlotState.pluginName
                                                    + ":" + juce::String (copiedSlotState.bypassed ? 1 : 0));

        statusLabel.setText (TRANS ("已复制 ") + copiedSlotState.pluginName + TRANS ("（来源槽位 ")
                             + juce::String (slotIndex + 1) + TRANS ("）"),
                             juce::dontSendNotification);
    }
    else
    {
        statusLabel.setText (TRANS ("槽位 ") + juce::String (slotIndex + 1) + TRANS (" 为空"),
                             juce::dontSendNotification);
    }
}

//==============================================================================
void MainComponent::pluginSlotPasteRequested (int trackIndex, int slotIndex)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法粘贴插件"), juce::dontSendNotification);
        return;
    }

    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots)
        || isSlotBusy (trackIndex, slotIndex))
        return;

    auto text = juce::SystemClipboard::getTextFromClipboard();

    if (text.startsWith ("MiniMixerPlugin:"))
    {
        const auto payload = text.substring (14);
        const auto separator = payload.lastIndexOfChar (':');

        auto name = separator >= 0 ? payload.substring (0, separator) : payload;
        auto bypassed = separator >= 0 && payload.substring (separator + 1).getIntValue() != 0;

        if (name.isNotEmpty())
        {
            auto& knownList = PluginRegistry::getInstance().getKnownPluginList();
            auto types = knownList.getTypes();
            const juce::PluginDescription* matchedDesc = nullptr;

            for (auto& desc : types)
            {
                if (desc.name == name)
                {
                    matchedDesc = &desc;
                    break;
                }
            }

            if (matchedDesc != nullptr)
            {
                PluginSlotState state;
                state.pluginIdentifier = matchedDesc->createIdentifierString();
                state.pluginName       = matchedDesc->name;
                state.bypassed         = bypassed;

                applySlotState (trackIndex, slotIndex, state);
                statusLabel.setText (TRANS ("已粘贴 ") + name + TRANS (" 到槽位 ")
                                     + juce::String (slotIndex + 1),
                                     juce::dontSendNotification);
            }
            else
            {
                statusLabel.setText (TRANS ("插件 '") + name + TRANS ("' 未在扫描列表中找到"),
                                     juce::dontSendNotification);
            }

            return;
        }
    }

    if (copiedSlotState.isValid())
    {
        applySlotState (trackIndex, slotIndex, copiedSlotState);
        statusLabel.setText (TRANS ("已粘贴 ") + copiedSlotState.pluginName + TRANS (" 到槽位 ")
                             + juce::String (slotIndex + 1),
                             juce::dontSendNotification);
    }
    else
    {
        statusLabel.setText (TRANS ("剪贴板中没有插件"), juce::dontSendNotification);
    }
}

//==============================================================================
void MainComponent::pluginSlotMoveRequested (int fromTrackIndex, int fromSlotIndex,
                                             int toTrackIndex, int toSlotIndex)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法移动插件"), juce::dontSendNotification);
        return;
    }

    auto* fromTrack = getTrack (fromTrackIndex);
    auto* toTrack   = getTrack (toTrackIndex);

    if (fromTrack == nullptr || toTrack == nullptr)
        return;

    if (! juce::isPositiveAndBelow (fromSlotIndex, maxNumPluginSlots)
        || ! juce::isPositiveAndBelow (toSlotIndex, maxNumPluginSlots))
        return;

    if (fromTrackIndex == toTrackIndex && fromSlotIndex == toSlotIndex)
        return;

    if (fromTrack->slotStates[fromSlotIndex].pluginIdentifier.isEmpty())
        return;

    // 同轨：保持原有的顺序插入（拖动重排）
    if (fromTrackIndex == toTrackIndex)
    {
        moveSlotContent (fromTrackIndex, fromSlotIndex, toSlotIndex);
        refreshSlotDisplays (fromTrackIndex);
        rebuildPluginChain();

        applySlotBypassDefault (fromTrackIndex, toSlotIndex);

        statusLabel.setText (TRANS ("已移动 ") + fromTrack->slotStates[toSlotIndex].pluginName
                             + TRANS ("，从槽位 ") + juce::String (fromSlotIndex + 1)
                             + TRANS (" 到槽位 ") + juce::String (toSlotIndex + 1),
                             juce::dontSendNotification);
        return;
    }

    // 跨轨：目标为空则直接移入，目标已有插件则交换两槽内容
    if (isSlotBusy (toTrackIndex, toSlotIndex))
        return;

    const auto movedName = pluginSlotDisplayName (fromTrack->slotStates[fromSlotIndex]);

    swapSlotsAcrossTracks (fromTrackIndex, fromSlotIndex, toTrackIndex, toSlotIndex);

    refreshSlotDisplays (fromTrackIndex);
    refreshSlotDisplays (toTrackIndex);
    rebuildPluginChain();

    applySlotBypassDefault (fromTrackIndex, fromSlotIndex);
    applySlotBypassDefault (toTrackIndex, toSlotIndex);

    statusLabel.setText (TRANS ("已移动 ") + movedName
                         + TRANS ("，从 ") + fromTrack->name + TRANS (" 槽位 ")
                         + juce::String (fromSlotIndex + 1)
                         + TRANS (" 到 ") + toTrack->name + TRANS (" 槽位 ")
                         + juce::String (toSlotIndex + 1),
                         juce::dontSendNotification);
}

//==============================================================================
void MainComponent::pluginSlotDuplicateRequested (int fromTrackIndex, int fromSlotIndex,
                                                  int toTrackIndex, int toSlotIndex)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法复制插件"), juce::dontSendNotification);
        return;
    }

    auto* fromTrack = getTrack (fromTrackIndex);
    auto* toTrack = getTrack (toTrackIndex);

    if (fromTrack == nullptr || toTrack == nullptr
        || ! juce::isPositiveAndBelow (fromSlotIndex, maxNumPluginSlots)
        || ! juce::isPositiveAndBelow (toSlotIndex, maxNumPluginSlots)
        || isSlotBusy (fromTrackIndex, fromSlotIndex)
        || isSlotBusy (toTrackIndex, toSlotIndex))
        return;

    if (fromTrack->slotStates[fromSlotIndex].pluginIdentifier.isEmpty())
        return;

    const auto copiedState = getSlotState (fromTrackIndex, fromSlotIndex);

    if (! copiedState.isValid())
        return;

    const auto copiedName = pluginSlotDisplayName (copiedState);
    applySlotState (toTrackIndex, toSlotIndex, copiedState);

    statusLabel.setText (TRANS ("已复制 ") + copiedName + TRANS ("，从 ")
                         + fromTrack->name + TRANS (" 到 ") + toTrack->name
                         + TRANS (" 槽位 ") + juce::String (toSlotIndex + 1),
                         juce::dontSendNotification);
}

//==============================================================================
void MainComponent::refreshSlotDisplays (int trackIndex)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr)
        return;

    for (int i = 0; i < maxNumPluginSlots; ++i)
    {
        if (track->slotStates[i].pluginIdentifier.isNotEmpty())
            track->strip->setPluginSlotInfo (i, pluginSlotDisplayName (track->slotStates[i]),
                                             track->slotStates[i].bypassed);
        else
            track->strip->setPluginSlotInfo (i, {}, false);
    }

    refreshPluginSidechainStates (*track);

    updateShortcutNameCaches();
}

//==============================================================================
void MainComponent::refreshPluginSidechainStates (MixerTrack& track)
{
    for (int i = 0; i < maxNumPluginSlots; ++i)
    {
        bool supported = false;

        if (auto& node = track.pluginSlotNodes[static_cast<size_t> (i)])
            if (auto* bridge = dynamic_cast<PluginNode*> (node->getProcessor()))
                supported = bridge->hasSidechainBus();

        const int sourceTrackIndex = track.slotSidechainTracks[static_cast<size_t> (i)];
        juce::String label;

        if (supported && sourceTrackIndex >= 0)
            if (auto* source = getTrack (sourceTrackIndex))
                label = source->name;

        track.strip->setPluginSidechainState (i, supported, label);
    }
}

//==============================================================================
void MainComponent::pluginSlotSidechainRequested (int trackIndex, int slotIndex)
{
    showSidechainSourceMenu (trackIndex, slotIndex);
}

//==============================================================================
void MainComponent::showSidechainSourceMenu (int trackIndex, int slotIndex)
{
    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法修改侧链"), juce::dontSendNotification);
        return;
    }

    auto* track = getTrack (trackIndex);

    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    auto& node = track->pluginSlotNodes[static_cast<size_t> (slotIndex)];
    auto* bridge = node != nullptr ? dynamic_cast<PluginNode*> (node->getProcessor()) : nullptr;

    if (bridge == nullptr || ! bridge->hasSidechainBus())
    {
        statusLabel.setText (TRANS ("此插件没有侧链输入"), juce::dontSendNotification);
        return;
    }

    const int current = track->slotSidechainTracks[static_cast<size_t> (slotIndex)];

    juce::PopupMenu menu;
    menu.addItem (1, TRANS ("无"), true, current < 0);

    for (int i = 0; i < static_cast<int> (tracks.size()); ++i)
    {
        if (i == trackIndex)
            continue;

        if (wouldCreateRoutingCycle (i, trackIndex))
            continue;

        menu.addItem (100 + i, tracks[static_cast<size_t> (i)]->name, true, i == current);
    }

    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (track->strip.get())
                                                  .withMinimumWidth (160),
                        [this, trackIndex, slotIndex] (int result)
    {
        auto* targetTrack = getTrack (trackIndex);

        if (targetTrack == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
            return;

        int source = -1;

        if (result >= 100)
            source = result - 100;
        else if (result != 1)
            return;

        if (source >= 0 && wouldCreateRoutingCycle (source, trackIndex))
        {
            statusLabel.setText (TRANS ("无法使用侧链：反馈环路"), juce::dontSendNotification);
            return;
        }

        targetTrack->slotSidechainTracks[static_cast<size_t> (slotIndex)] = source;
        refreshPluginSidechainStates (*targetTrack);
        rebuildPluginChain();

        if (source >= 0)
            statusLabel.setText (TRANS ("侧链来源：") + tracks[static_cast<size_t> (source)]->name,
                                 juce::dontSendNotification);
        else
            statusLabel.setText (TRANS ("侧链已禁用"), juce::dontSendNotification);
    });
}

//==============================================================================
void MainComponent::moveSlotContent (int trackIndex, int fromIndex, int toIndex)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr)
        return;

    const auto firstIndex = juce::jmin (fromIndex, toIndex);
    const auto lastIndex  = juce::jmax (fromIndex, toIndex);

    for (int i = firstIndex; i <= lastIndex; ++i)
        cancelSlotLoadsForSlot (trackIndex, i);

    auto sourceState = track->slotStates[fromIndex];
    auto sourceNode  = track->pluginSlotNodes[fromIndex];
    const int sourceSidechain = track->slotSidechainTracks[static_cast<size_t> (fromIndex)];

    if (fromIndex < toIndex)
    {
        for (int i = fromIndex; i < toIndex; ++i)
        {
            track->slotStates[i]      = track->slotStates[i + 1];
            track->pluginSlotNodes[i] = track->pluginSlotNodes[i + 1];
            track->slotSidechainTracks[static_cast<size_t> (i)] = track->slotSidechainTracks[static_cast<size_t> (i + 1)];
        }
    }
    else
    {
        for (int i = fromIndex; i > toIndex; --i)
        {
            track->slotStates[i]      = track->slotStates[i - 1];
            track->pluginSlotNodes[i] = track->pluginSlotNodes[i - 1];
            track->slotSidechainTracks[static_cast<size_t> (i)] = track->slotSidechainTracks[static_cast<size_t> (i - 1)];
        }
    }

    track->slotStates[toIndex]      = sourceState;
    track->pluginSlotNodes[toIndex] = sourceNode;
    track->slotSidechainTracks[static_cast<size_t> (toIndex)] = sourceSidechain;
}

//==============================================================================
void MainComponent::swapSlotsAcrossTracks (int fromTrackIndex, int fromSlotIndex,
                                           int toTrackIndex, int toSlotIndex)
{
    auto* fromTrack = getTrack (fromTrackIndex);
    auto* toTrack   = getTrack (toTrackIndex);

    if (fromTrack == nullptr || toTrack == nullptr || fromTrack == toTrack)
        return;

    // 取消两个槽位上可能存在的在途加载，避免结果写回旧位置
    cancelSlotLoadsForSlot (fromTrackIndex, fromSlotIndex);
    cancelSlotLoadsForSlot (toTrackIndex, toSlotIndex);

    std::swap (fromTrack->slotStates[fromSlotIndex], toTrack->slotStates[toSlotIndex]);
    std::swap (fromTrack->pluginSlotNodes[fromSlotIndex], toTrack->pluginSlotNodes[toSlotIndex]);
    std::swap (fromTrack->slotSidechainTracks[static_cast<size_t> (fromSlotIndex)],
               toTrack->slotSidechainTracks[static_cast<size_t> (toSlotIndex)]);
}

//==============================================================================
namespace
{
    /** 插件选择浮层的点击外部关闭层（透明，覆盖主窗口）。 */
    struct SelectorBackdrop  : public juce::Component
    {
        std::function<void()> onClick;

        void mouseDown (const juce::MouseEvent&) override
        {
            if (onClick != nullptr)
                onClick();
        }
    };
}

//==============================================================================
void MainComponent::showPluginSelectionMenu (int trackIndex, int slotIndex)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots)
        || isSlotBusy (trackIndex, slotIndex))
        return;

    juce::Array<juce::PluginDescription> enabledTypes;

    const auto types = PluginRegistry::getInstance().getKnownPluginList().getTypes();

    for (const auto& desc : types)
        if (PluginRegistry::getInstance().isPluginEnabled (desc.createIdentifierString()))
            enabledTypes.add (desc);

    closePluginSelector();

    auto* selector = new PluginSelectorComponent (
        std::move (enabledTypes),
        track->slotStates[slotIndex].pluginIdentifier,
        [this, trackIndex, slotIndex] (juce::PluginDescription desc)
        {
            loadPluginIntoSlot (trackIndex, slotIndex, desc);
        },
        &mixerLookAndFeel);

    selector->onDismiss = [this] { closePluginSelector(); };
    pluginSelector.reset (selector);

    auto* backdrop = new SelectorBackdrop();
    backdrop->onClick = [this] { closePluginSelector(); };
    selectorBackdrop.reset (backdrop);

    addAndMakeVisible (backdrop);
    backdrop->setBounds (getLocalBounds());

    addAndMakeVisible (selector);

    // 以鼠标点击位置为锚点，并限制在主窗口内部
    const int popupWidth  = juce::jmin (460, juce::jmax (320, getWidth() - 24));
    const int popupHeight = juce::jmin (520, juce::jmax (240, getHeight() - 24));

    auto mouseScreenPos = juce::Desktop::getInstance().getMainMouseSource()
                              .getScreenPosition().roundToInt();
    auto anchor = getLocalPoint (nullptr, mouseScreenPos);

    if (! getLocalBounds().contains (anchor))
        anchor = getLocalBounds().getCentre();

    auto popupBounds = juce::Rectangle<int> (anchor.x, anchor.y, popupWidth, popupHeight)
                           .constrainedWithin (getLocalBounds().reduced (8));
    selector->setBounds (popupBounds);
    selector->toFront (true);
}

//==============================================================================
void MainComponent::closePluginSelector()
{
    auto selector = std::move (pluginSelector);
    auto backdrop = std::move (selectorBackdrop);

    if (selector != nullptr)
        removeChildComponent (selector.get());

    if (backdrop != nullptr)
        removeChildComponent (backdrop.get());

    if (selector != nullptr || backdrop != nullptr)
    {
        // 延迟销毁，避免在组件自身的鼠标/按键回调中 delete
        juce::MessageManager::callAsync (
            [s = std::move (selector), b = std::move (backdrop)]() mutable
            {
                s.reset();
                b.reset();
            });
    }
}

//==============================================================================
void MainComponent::loadPluginIntoSlot (int trackIndex, int slotIndex,
                                        const juce::PluginDescription& description,
                                        const std::optional<PluginSlotState>& stateToRestore,
                                        SlotBypassPolicy bypassPolicy)
{
    if (audioGraph == nullptr)
        return;

    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    auto sampleRate = audioDeviceManager.getCurrentAudioDevice() != nullptr
                          ? audioDeviceManager.getCurrentAudioDevice()->getCurrentSampleRate()
                          : 44100.0;

    auto bufferSize = audioDeviceManager.getCurrentAudioDevice() != nullptr
                          ? audioDeviceManager.getCurrentAudioDevice()->getCurrentBufferSizeSamples()
                          : 512;

    const auto arch = detectPluginArchitecture (juce::File (description.fileOrIdentifier));

    if (! startSlotLoad (trackIndex, slotIndex, description, arch, sampleRate, bufferSize,
                         stateToRestore, bypassPolicy))
        return;

    setSlotBusyState (trackIndex, slotIndex, PluginSlotBusyState::loading, description.name);

    statusLabel.setText (TRANS ("正在加载 ") + description.name + TRANS ("..."),
                         juce::dontSendNotification);
}

//==============================================================================
bool MainComponent::startSlotLoad (int trackIndex, int slotIndex,
                                   const juce::PluginDescription& description,
                                   PluginArchitecture arch, double sampleRate, int bufferSize,
                                   const std::optional<PluginSlotState>& stateToRestore,
                                   SlotBypassPolicy bypassPolicy)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return false;

    auto slot = track->pluginLoadSlots[slotIndex];

    if (slot == nullptr || pluginLoaderPool == nullptr)
    {
        statusLabel.setText (TRANS ("加载插件失败：内部错误"),
                             juce::dontSendNotification);
        return false;
    }

    uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock (slot->mutex);

        ++slot->generation;
        generation = slot->generation;

        slot->outcome.reset();
        slot->pending = false;
    }

    auto loadTask = [slot, generation, trackIndex, slotIndex, description, arch,
                     sampleRate, bufferSize, stateToRestore, bypassPolicy]() -> juce::ThreadPoolJob::JobStatus
    {
        auto outcome = std::make_unique<PluginLoadOutcome>();
        outcome->generation     = generation;
        outcome->trackIndex     = trackIndex;
        outcome->slotIndex      = slotIndex;
        outcome->description    = description;
        outcome->stateToRestore = stateToRestore;
        outcome->bypassPolicy   = bypassPolicy;

        if (! canHostLoadArchitectureDirectly (arch))
        {
            outcome->error = TRANS ("仅支持加载与当前程序架构一致的 VST3 插件");
        }
#if JUCE_WINDOWS
        else if (SandboxPluginNode::isEnabled())
        {
            // 沙箱原型：插件跑在独立宿主进程里，崩溃不会影响主程序。
            auto sandbox = std::make_unique<SandboxPluginNode> (description);

            if (sandbox->initialize (sampleRate, bufferSize, outcome->error))
            {
                outcome->bridge = std::move (sandbox);
            }
            else
            {
                sandbox->shutdown();
            }
        }
#endif
        else
        {
            auto local = std::make_unique<LocalPluginNode> (description);

            if (local->initialize (sampleRate, bufferSize, outcome->error))
            {
                outcome->bridge = std::move (local);
            }
            else
            {
                local->shutdown();
            }
        }

        outcome->ok = (outcome->bridge != nullptr);

        {
            std::lock_guard<std::mutex> lock (slot->mutex);
            slot->outcome = std::move (outcome);
            slot->pending = true;
        }

        return juce::ThreadPoolJob::jobHasFinished;
    };

    pluginLoaderPool->addJob (std::function<juce::ThreadPoolJob::JobStatus()> (std::move (loadTask)));

    return true;
}

//==============================================================================
void MainComponent::setSlotBusyState (int trackIndex, int slotIndex,
                                      PluginSlotBusyState busyState, const juce::String& pluginName)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    if (track->slotBusyState[slotIndex] == busyState
        && (busyState == PluginSlotBusyState::none || track->slotBusyPluginName[slotIndex] == pluginName))
        return;

    track->slotBusyState[slotIndex] = busyState;
    track->slotBusyPluginName[slotIndex] = busyState == PluginSlotBusyState::none ? juce::String() : pluginName;

    track->strip->setPluginSlotBusyState (slotIndex, busyState, pluginName);
}

//==============================================================================
bool MainComponent::isSlotBusy (int trackIndex, int slotIndex) const noexcept
{
    auto* track = getTrack (trackIndex);
    return track != nullptr
           && juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots)
           && track->slotBusyState[slotIndex] != PluginSlotBusyState::none;
}

//==============================================================================
juce::AudioProcessorGraph::Node::Ptr MainComponent::detachSlotNode (int trackIndex, int slotIndex)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return {};

    auto node = track->pluginSlotNodes[slotIndex];

    if (node == nullptr)
        return {};

    if (auto* bridge = dynamic_cast<PluginNode*> (node->getProcessor()))
    {
        bridge->removeListener (this);

        juce::Component::SafePointer<MainComponent> safeThis (this);
        bridge->setShutdownCompletionCallback ([safeThis, trackIndex, slotIndex]()
        {
            if (safeThis != nullptr)
                safeThis->onSlotNodeFullyShutDown (trackIndex, slotIndex);
        });
    }

    closePluginEditorForProcessor (node->getProcessor());
    audioGraph->removeNode (node->nodeID);
    track->pluginSlotNodes[slotIndex] = nullptr;

    return node;
}

//==============================================================================
void MainComponent::onSlotNodeFullyShutDown (int trackIndex, int slotIndex)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    const bool reportToStatusBar = track->slotRemovalStatusPending[slotIndex];
    track->slotRemovalStatusPending[slotIndex] = false;

    if (track->slotBusyState[slotIndex] != PluginSlotBusyState::removing)
        return;

    setSlotBusyState (trackIndex, slotIndex, PluginSlotBusyState::none);

    if (track->slotStates[slotIndex].pluginIdentifier.isEmpty())
    {
        track->strip->setPluginSlotInfo (slotIndex, {}, false);

        if (reportToStatusBar)
            statusLabel.setText (juce::String::formatted (TRANS ("槽位 %d 已清除"), slotIndex + 1),
                                 juce::dontSendNotification);
    }
}

//==============================================================================
void MainComponent::cancelSlotLoadsForSlot (int trackIndex, int slotIndex)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    auto slot = track->pluginLoadSlots[slotIndex];
    if (slot == nullptr)
        return;

    {
        std::lock_guard<std::mutex> lock (slot->mutex);

        ++slot->generation;
        slot->outcome.reset();
        slot->pending = false;
    }

    if (track->slotBusyState[slotIndex] == PluginSlotBusyState::loading)
        setSlotBusyState (trackIndex, slotIndex, PluginSlotBusyState::none);

    resetGlobalBypassIfNoActiveSlots();
}

//==============================================================================
void MainComponent::processSlotLoadResults()
{
    auto processTrack = [this] (MixerTrack& trackRef)
    {
        auto* track = &trackRef;
        const int trackIndex = track->index;

        for (int slotIndex = 0; slotIndex < maxNumPluginSlots; ++slotIndex)
        {
            auto slot = track->pluginLoadSlots[slotIndex];
            if (slot == nullptr)
                continue;

            std::unique_ptr<PluginLoadOutcome> outcome;
            uint64_t currentGeneration = 0;

            {
                std::lock_guard<std::mutex> lock (slot->mutex);

                if (! slot->pending)
                    continue;

                outcome = std::move (slot->outcome);
                slot->outcome.reset();
                slot->pending = false;
                currentGeneration = slot->generation;
            }

            if (outcome == nullptr)
                continue;

            if (outcome->generation != currentGeneration)
            {
                if (outcome->bridge != nullptr)
                    outcome->bridge->shutdown();
                continue;
            }

            if (! outcome->ok)
            {
                setSlotBusyState (trackIndex, slotIndex, PluginSlotBusyState::none);
                resetGlobalBypassIfNoActiveSlots();

                statusLabel.setText (TRANS ("加载桥接插件失败：") + outcome->error,
                                     juce::dontSendNotification);
                appendSandboxLog ("加载失败 track " + juce::String (trackIndex + 1)
                                      + " slot " + juce::String (slotIndex + 1)
                                      + "：" + outcome->error);
                continue;
            }

            auto* bridge = outcome->bridge.get();

            bridge->addListener (this);

            const auto sampleRate = audioDeviceManager.getCurrentAudioDevice() != nullptr
                                        ? audioDeviceManager.getCurrentAudioDevice()->getCurrentSampleRate()
                                        : 44100.0;

            const auto bufferSize = audioDeviceManager.getCurrentAudioDevice() != nullptr
                                        ? audioDeviceManager.getCurrentAudioDevice()->getCurrentBufferSizeSamples()
                                        : 512;

            bridge->prepareToPlay (sampleRate, bufferSize);

            // 在加入音频图之前恢复插件状态：此时还没有音频线程访问该实例，
            // 加载采样/IR 等重操作不会与实时处理争抢而导致卡顿。
            // 状态来源已由 applySlotState 按标识符解析到本插件，这里直接应用。
            if (outcome->stateToRestore.has_value()
                && outcome->stateToRestore->pluginState.getSize() > 0)
            {
                bridge->setStateInformation (outcome->stateToRestore->pluginState.getData(),
                                             static_cast<int> (outcome->stateToRestore->pluginState.getSize()));
            }

            auto node = audioGraph->addNode (std::move (outcome->bridge));

            if (node == nullptr)
            {
                setSlotBusyState (trackIndex, slotIndex, PluginSlotBusyState::none);
                resetGlobalBypassIfNoActiveSlots();

                statusLabel.setText (TRANS ("将插件添加到音频图失败"),
                                     juce::dontSendNotification);
                continue;
            }

            if (auto oldNode = detachSlotNode (trackIndex, slotIndex))
                oldNode.reset();

            track->pluginSlotNodes[slotIndex] = node;

            auto* processor = node->getProcessor();

            auto& slotState = track->slotStates[slotIndex];
            const auto loadedIdentifier = outcome->description.createIdentifierString();

            slotState.pluginIdentifier = loadedIdentifier;
            slotState.pluginName       = outcome->description.name.isEmpty()
                                             ? processor->getName()
                                             : outcome->description.name;

            // 预设恢复时保留自定义名称；换成新插件时清除旧的槽位名称
            if (outcome->stateToRestore.has_value()
                && outcome->stateToRestore->pluginIdentifier == loadedIdentifier)
                slotState.customName = outcome->stateToRestore->customName;
            else
                slotState.customName.clear();

            setSlotBusyState (trackIndex, slotIndex, PluginSlotBusyState::none);

            if (outcome->bypassPolicy == SlotBypassPolicy::fromState)
                setSlotBypassState (trackIndex, slotIndex,
                                    outcome->stateToRestore.has_value()
                                        && outcome->stateToRestore->bypassed);
            else if (outcome->bypassPolicy == SlotBypassPolicy::shortcutDefault)
                applyShortcutDefaultBypass (trackIndex, slotIndex);
            else
                applySlotBypassDefault (trackIndex, slotIndex);

            rebuildPluginChain();
            refreshPluginSidechainStates (*track);

            statusLabel.setText (TRANS ("已加载 ") + track->slotStates[slotIndex].pluginName
                                 + TRANS (" 到槽位 ") + juce::String (slotIndex + 1),
                                 juce::dontSendNotification);
        }
    };

    for (auto& track : tracks)
        if (track != nullptr)
            processTrack (*track);
}

//==============================================================================
void MainComponent::removePluginFromSlot (int trackIndex, int slotIndex, bool rebuildChain)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || ! juce::isPositiveAndBelow (slotIndex, maxNumPluginSlots))
        return;

    cancelSlotLoadsForSlot (trackIndex, slotIndex);

    const auto removedName = track->slotStates[slotIndex].pluginName;

    auto node = detachSlotNode (trackIndex, slotIndex);

    track->slotStates[slotIndex].clear();
    track->slotSidechainTracks[static_cast<size_t> (slotIndex)] = -1;

    if (node != nullptr)
    {
        setSlotBusyState (trackIndex, slotIndex, PluginSlotBusyState::removing, removedName);
        node.reset();
    }
    else
    {
        track->strip->setPluginSlotInfo (slotIndex, {}, false);
    }

    refreshPluginSidechainStates (*track);

    if (rebuildChain)
        rebuildPluginChain();

    resetGlobalBypassIfNoActiveSlots();
}

//==============================================================================
void MainComponent::openPluginEditor (int trackIndex, int slotIndex)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || slotIndex < 0 || slotIndex >= maxNumPluginSlots)
        return;

    auto node = track->pluginSlotNodes[slotIndex];
    if (node == nullptr)
        return;

    auto* processor = node->getProcessor();

    if (auto* bridge = dynamic_cast<PluginNode*> (processor))
    {
        bridge->showEditorWindow (this);
        return;
    }

    for (auto& window : pluginEditorWindows)
    {
        if (window->getProcessor() == processor)
        {
            window->toFront (true);
            return;
        }
    }

    auto window = std::make_unique<PluginEditorWindow> (processor,
                                                        track->slotStates[slotIndex].pluginName);
    window->addListener (this);
    window->setVisible (true);
    pluginEditorWindows.push_back (std::move (window));
}

//==============================================================================
void MainComponent::closePluginEditorForProcessor (juce::AudioProcessor* processor)
{
    if (processor == nullptr)
        return;

    pluginEditorWindows.erase (
        std::remove_if (pluginEditorWindows.begin(),
                        pluginEditorWindows.end(),
                        [processor] (const std::unique_ptr<PluginEditorWindow>& w)
        {
            return w->getProcessor() == processor;
        }),
        pluginEditorWindows.end());
}

//==============================================================================
void MainComponent::closeAllPluginEditors()
{
    pluginEditorWindows.clear();
}

//==============================================================================
void MainComponent::setBypassForAllPlugins (bool shouldBypass)
{
    for (int t = 0; t < static_cast<int> (tracks.size()); ++t)
    {
        for (int i = 0; i < maxNumPluginSlots; ++i)
        {
            auto* track = getTrack (t);
            if (track == nullptr)
                continue;

            if (track->slotStates[i].pluginIdentifier.isEmpty())
            {
                track->slotStates[i].bypassed = false;
                continue;
            }

            if (shouldBypass)
                setSlotBypassState (t, i, true, false);
            else
                applyShortcutDefaultBypass (t, i, false);
        }
    }
}

//==============================================================================
void MainComponent::pluginEditorWindowClosed (PluginEditorWindow* window)
{
    pluginEditorWindows.erase (
        std::remove_if (pluginEditorWindows.begin(),
                        pluginEditorWindows.end(),
                        [window] (const std::unique_ptr<PluginEditorWindow>& w)
        {
            return w.get() == window;
        }),
        pluginEditorWindows.end());

    if (auto* mainWindow = findParentComponentOfClass<juce::DocumentWindow>())
        mainWindow->toFront (true);

    grabKeyboardFocus();
}

//==============================================================================
void MainComponent::pluginNodeCrashed (PluginNode* node)
{
    if (node == nullptr)
        return;

    for (int t = 0; t < static_cast<int> (tracks.size()); ++t)
    {
        auto* track = getTrack (t);
        if (track == nullptr)
            continue;

        for (int i = 0; i < maxNumPluginSlots; ++i)
        {
            if (track->pluginSlotNodes[i] == nullptr)
                continue;

            if (track->pluginSlotNodes[i]->getProcessor() != node)
                continue;

            setSlotBypassState (t, i, true);

            auto reason = node->getCrashReason();
            juce::String statusText = track->name + TRANS (" 槽位 ") + juce::String (i + 1)
                                      + TRANS (" 已崩溃");

            if (reason.isNotEmpty())
                statusText += " (" + reason + ")";

            appendSandboxLog (statusText);

            statusLabel.setText (statusText, juce::dontSendNotification);
            return;
        }
    }
}

//==============================================================================
PluginSlotState MainComponent::getSlotState (int trackIndex, int slotIndex)
{
    auto* track = getTrack (trackIndex);
    PluginSlotState state;

    if (track == nullptr)
        return state;

    state = track->slotStates[slotIndex];

    if (track->pluginSlotNodes[slotIndex] != nullptr)
    {
        auto* processor = track->pluginSlotNodes[slotIndex]->getProcessor();
        processor->getStateInformation (state.pluginState);
    }

    return state;
}

//==============================================================================
void MainComponent::applySlotState (int trackIndex, int slotIndex, const PluginSlotState& state,
                                    SlotBypassPolicy bypassPolicy)
{
    auto* track = getTrack (trackIndex);
    if (track == nullptr || slotIndex < 0 || slotIndex >= maxNumPluginSlots)
        return;

    if (! state.isValid())
    {
        removePluginFromSlot (trackIndex, slotIndex, true);
        return;
    }

    if (track->pluginSlotNodes[slotIndex] != nullptr
        && track->slotStates[slotIndex].pluginIdentifier == state.pluginIdentifier)
    {
        auto* processor = track->pluginSlotNodes[slotIndex]->getProcessor();

        if (state.pluginState.getSize() > 0)
        {
            processor->setStateInformation (state.pluginState.getData(),
                                            static_cast<int> (state.pluginState.getSize()));
        }

        track->slotStates[slotIndex] = state;

        if (bypassPolicy == SlotBypassPolicy::fromState)
            setSlotBypassState (trackIndex, slotIndex, state.bypassed);
        else if (bypassPolicy == SlotBypassPolicy::shortcutDefault)
            applyShortcutDefaultBypass (trackIndex, slotIndex);
        else
            applySlotBypassDefault (trackIndex, slotIndex);
        return;
    }

    const bool isLegacyBundledPlugin = isLegacyBundledPluginIdentifier (state.pluginIdentifier);
    auto desc = PluginRegistry::getInstance().findDescriptionForIdentifier (state.pluginIdentifier);

    if (desc == nullptr)
    {
        statusLabel.setText (TRANS ("槽位 ") + juce::String (slotIndex + 1)
                             + TRANS (" 未找到插件：") + state.pluginName,
                             juce::dontSendNotification);
        return;
    }

    auto stateToLoad = state;

    if (isLegacyBundledPlugin)
    {
        stateToLoad.pluginIdentifier = desc->createIdentifierString();
        stateToLoad.pluginName = desc->name;
        stateToLoad.pluginState = makeLegacyVst3ControllerState (state.pluginState);
    }

    loadPluginIntoSlot (trackIndex, slotIndex, *desc, stateToLoad, bypassPolicy);
}

//==============================================================================
void MainComponent::saveTrackStateToXml (const MixerTrack& track, juce::XmlElement& trackXml)
{
    auto channelXml = std::make_unique<juce::XmlElement> ("ChannelStrip");
    channelXml->setAttribute ("outputFader",      track.strip->getOutputFader().getSlider().getValue());
    channelXml->setAttribute ("mute",             track.muted ? 1 : 0);
    trackXml.addChildElement (channelXml.release());

    trackXml.setAttribute ("outputTrack", track.outputTrackIndex);
    trackXml.setAttribute ("bus", track.isBus ? 1 : 0);
    trackXml.setAttribute ("kind", track.isBus ? 1 : 0);
    trackXml.setAttribute ("hidden", track.hidden ? 1 : 0);
    trackXml.setAttribute ("pinPosition", static_cast<int> (track.pinPosition));

    if (! track.sends.empty())
    {
        auto* sendsXml = trackXml.createNewChildElement ("Sends");

        for (const auto& send : track.sends)
        {
            auto* sendXml = sendsXml->createNewChildElement ("Send");
            sendXml->setAttribute ("target", send.targetTrackIndex);
            sendXml->setAttribute ("gain", send.gainDb);
            sendXml->setAttribute ("enabled", send.enabled);
            sendXml->setAttribute ("slot", send.targetSlotIndex);
            sendXml->setAttribute ("deviceTarget", send.outputDeviceTarget);
            sendXml->setAttribute ("deviceOffset", send.outputChannelOffset);
            sendXml->setAttribute ("asioVadProOutputDeviceId", send.asioVadProOutputDeviceId);
            sendXml->setAttribute ("pan", static_cast<double> (send.pan));
        }
    }

    auto* slotsXml = trackXml.createNewChildElement ("Slots");

    for (int i = 0; i < maxNumPluginSlots; ++i)
    {
        auto state = getSlotState (track.index, i);

        if (state.isValid())
        {
            auto slotXml = state.toXml();
            slotXml->setAttribute ("index", i);
            slotXml->setAttribute ("sidechain", track.slotSidechainTracks[static_cast<size_t> (i)]);
            slotsXml->addChildElement (slotXml.release());
        }
    }
}

//==============================================================================
void MainComponent::loadTrackStateFromXml (MixerTrack& track, const juce::XmlElement& trackXml,
                                           SlotBypassPolicy bypassPolicy,
                                           bool restoreBypassFromState)
{
    if (auto* channelXml = trackXml.getChildByName ("ChannelStrip"))
    {
        track.muted = channelXml->getBoolAttribute ("mute", false);
        track.strip->setMuted (track.muted);

        if (auto* stripProcessor = dynamic_cast<ChannelStripProcessor*> (track.channelStripNode->getProcessor()))
            stripProcessor->setMuted (track.muted);

        track.strip->getOutputFader().getSlider().setValue (
            channelXml->getDoubleAttribute ("outputFader", 0.0), juce::sendNotificationSync);
    }
    else
    {
        track.muted = false;
        track.strip->setMuted (false);

        if (auto* stripProcessor = dynamic_cast<ChannelStripProcessor*> (track.channelStripNode->getProcessor()))
            stripProcessor->setMuted (false);

        track.strip->getOutputFader().getSlider().setValue (0.0, juce::sendNotificationSync);
    }

    track.outputTrackIndex = trackXml.getIntAttribute ("outputTrack", -1);

    // 轨道类型与发送
    const bool legacyBus = trackXml.getBoolAttribute ("bus", false);
    // 旧预设中的接收轨（kind=2）迁移为 BUS 轨
    const int kindValue = trackXml.getIntAttribute ("kind", legacyBus ? 1 : 0);
    const auto kind = (kindValue == 1 || kindValue == 2) ? TrackKind::bus
                                                         : TrackKind::audio;

    applyTrackType (track, kind);
    track.hidden = trackXml.getBoolAttribute ("hidden", false);
    track.pinPosition = static_cast<TrackPinPosition> (
        juce::jlimit (0, 2, trackXml.getIntAttribute ("pinPosition", 0)));
    track.sends.clear();

    if (auto* sendsXml = trackXml.getChildByName ("Sends"))
    {
        for (auto* sendXml = sendsXml->getFirstChildElement(); sendXml != nullptr;
             sendXml = sendXml->getNextElement())
        {
            if (! sendXml->hasTagName ("Send"))
                continue;

            const int target = sendXml->getIntAttribute ("target", -1);
            const int slot = sendXml->getIntAttribute ("slot", -1);
            const int deviceTarget = sendXml->getIntAttribute ("deviceTarget", 0);
            const int deviceOffset = sendXml->getIntAttribute ("deviceOffset", 0);
            const auto vadOutputId = sendXml->getStringAttribute ("asioVadProOutputDeviceId");
            const auto gain = static_cast<float> (sendXml->getDoubleAttribute ("gain", 0.0));
            const auto pan = static_cast<float> (sendXml->getDoubleAttribute ("pan", 0.0));
            const bool enabled = sendXml->getBoolAttribute ("enabled", true);

            if (deviceTarget == 1 || deviceTarget == 5)
            {
                TrackSend send { -1, gain, -1, deviceTarget, deviceOffset, pan, enabled };
                send.asioVadProOutputDeviceId = vadOutputId;
                track.sends.push_back (std::move (send));
            }
            else if (target >= 0 && target != track.index && target < static_cast<int> (tracks.size()))
                track.sends.push_back (
                    { target, gain,
                      juce::isPositiveAndBelow (slot, maxNumPluginSlots) ? slot : -1, 0, 0, pan, enabled });
        }
    }

    syncSendNodes (track);
    refreshSendStripUi (track);

    // 先清空该轨所有槽位
    for (int i = 0; i < maxNumPluginSlots; ++i)
        removePluginFromSlot (track.index, i, false);

    rebuildPluginChain();

    if (auto* slotsXml = trackXml.getChildByName ("Slots"))
    {
        for (auto* child = slotsXml->getFirstChildElement(); child != nullptr;
             child = child->getNextElement())
        {
            if (! child->hasTagName ("Slot"))
                continue;

            auto index = child->getIntAttribute ("index", -1);

            if (juce::isPositiveAndBelow (index, maxNumPluginSlots))
            {
                PluginSlotState state;

                if (state.fromXml (*child))
                    applySlotState (track.index, index, state,
                                    restoreBypassFromState && child->hasAttribute ("bypassed")
                                        ? SlotBypassPolicy::fromState
                                        : bypassPolicy);

                const int sidechainSource = child->getIntAttribute ("sidechain", -1);
                track.slotSidechainTracks[static_cast<size_t> (index)] =
                    (sidechainSource >= 0 && sidechainSource != track.index
                     && sidechainSource < static_cast<int> (tracks.size()))
                        ? sidechainSource
                        : -1;
            }
        }
    }
}

//==============================================================================
void MainComponent::savePresetStateToXml (juce::XmlElement& parent)
{
    // 推子区 / 发送区高度比例随预设保存
    parent.setAttribute ("pluginRackHeightRatio", trackPluginRackHeightRatio);
    parent.setAttribute ("sendRackHeightRatio", trackSendRackHeightRatio);

    auto* tracksXml = parent.createNewChildElement ("Tracks");

    for (const auto& track : tracks)
    {
        auto trackXml = std::make_unique<juce::XmlElement> ("Track");
        trackXml->setAttribute ("index", track->index);
        trackXml->setAttribute ("name", track->name);
        trackXml->setAttribute ("inputOffset", track->inputChannelOffset);
        trackXml->setAttribute ("mono", track->monoInput ? 1 : 0);
        trackXml->setAttribute ("useBluetoothInput", track->useBluetoothInput ? 1 : 0);
        trackXml->setAttribute ("bluetoothDeviceId", track->bluetoothDeviceId);
        trackXml->setAttribute ("asioVadProInputDeviceId", track->asioVadProInputDeviceId);
        trackXml->setAttribute ("outputOffset", track->outputChannelOffset);
        trackXml->setAttribute ("monoOut", track->monoOutput ? 1 : 0);
        trackXml->setAttribute ("outputDeviceTarget", track->outputDeviceTarget);
        trackXml->setAttribute ("asioVadProOutputDeviceId", track->asioVadProOutputDeviceId);

        saveTrackStateToXml (*track, *trackXml);

        tracksXml->addChildElement (trackXml.release());
    }
}

//==============================================================================
void MainComponent::loadPresetStateFromXml (const juce::XmlElement& parent, int version)
{
    // 恢复推子区 / 发送区高度比例（旧预设没有这些属性时保留当前值）
    if (parent.hasAttribute ("pluginRackHeightRatio"))
        trackPluginRackHeightRatio = juce::jlimit (
            0.0f, 1.0f,
            static_cast<float> (parent.getDoubleAttribute ("pluginRackHeightRatio", 1.0)));

    if (parent.hasAttribute ("sendRackHeightRatio"))
        trackSendRackHeightRatio = juce::jlimit (
            0.0f, 1.0f,
            static_cast<float> (parent.getDoubleAttribute ("sendRackHeightRatio", 0.25)));

    // 把高度比例应用到所有已有通道条（新创建的轨道在 createTrack 里已应用）
    const auto applyRackHeights = [this] ()
    {
        for (auto& track : tracks)
        {
            if (track == nullptr || track->strip == nullptr)
                continue;

            track->strip->setPluginRackHeightRatio (trackPluginRackHeightRatio);
            track->sendRackHeightRatio = trackSendRackHeightRatio;
            track->strip->setSendRackHeightRatio (trackSendRackHeightRatio);
        }
    };

    if (version >= 4)
    {
        // v4：按预设重建轨道数量与布局
        auto* tracksXml = parent.getChildByName ("Tracks");

        if (tracksXml != nullptr)
        {
            // 先统计需要的轨道数
            int needed = 0;
            for (auto* t = tracksXml->getFirstChildElement(); t != nullptr; t = t->getNextElement())
                if (t->hasTagName ("Track"))
                    ++needed;

            needed = juce::jlimit (1, maxNumTracks, needed);

            // 增减轨道到目标数量
            while (static_cast<int> (tracks.size()) < needed)
            {
                auto idx = static_cast<int> (tracks.size());
                createTrack (idx, juce::String (TRANS ("轨道 ")) + juce::String (idx + 1), idx * 2, false);
            }

            while (static_cast<int> (tracks.size()) > needed)
                removeTrack (static_cast<int> (tracks.size()) - 1);

            // 逐轨加载
            int idx = 0;
            for (auto* t = tracksXml->getFirstChildElement(); t != nullptr;
                 t = t->getNextElement())
            {
                if (! t->hasTagName ("Track"))
                    continue;

                auto* track = getTrack (idx);
                if (track == nullptr)
                    break;

                track->name = t->getStringAttribute ("name", juce::String (TRANS ("轨道 ")) + juce::String (idx + 1));
                track->strip->setChannelName (track->name);
                track->inputChannelOffset = t->getIntAttribute ("inputOffset", idx * 2);
                track->monoInput = t->getBoolAttribute ("mono", false);
                track->useBluetoothInput = t->getBoolAttribute ("useBluetoothInput", false);
                track->bluetoothDeviceId = t->getStringAttribute ("bluetoothDeviceId", juce::String());
                track->asioVadProInputDeviceId = t->getStringAttribute ("asioVadProInputDeviceId");
                track->asioVadProOutputDeviceId = t->getStringAttribute ("asioVadProOutputDeviceId");
                track->outputChannelOffset = t->getIntAttribute ("outputOffset", idx * 2);
                // 单声道输出选项已移除，旧预设中的 monoOut 不再生效
                track->monoOutput = false;
                const int savedTarget = t->getIntAttribute ("outputDeviceTarget", 0);
                // 0 = 旧版本里的汇总输出标记、2 = 已移除的“从设备”输出：
                // 两者统一回退到主设备，且不再沿用旧的通道偏移
                if (savedTarget == 5)
                {
                    track->outputDeviceTarget = 5;
                    track->outputChannelOffset = 0;
                }
                else if (savedTarget == 4)
                {
                    track->outputDeviceTarget = 4;
                    track->outputChannelOffset = 0;
                }
                else
                {
                    track->outputDeviceTarget = 1;

                    if (savedTarget != 1)
                        track->outputChannelOffset = 0;
                }

                loadTrackStateFromXml (*track, *t, SlotBypassPolicy::shortcutDefault, true);
                ++idx;
            }
        }

        enableAllDeviceChannels();

        // 预设加载完成后，若有轨道标记了蓝牙输入，自动开启接收
        // （BluetoothAudioManager 只支持一台活跃蓝牙，多轨道共用同一台）
        // 没蓝牙的机器上跳过——那些 useBluetoothInput 标记留着没关系，
        // 等有蓝牙的机器上再加载同一个预设会正常生效
        if (bluetoothManager.isSupported())
        {
            juce::String activeBtId;
            for (const auto& t : tracks)
            {
                if (t && t->useBluetoothInput && t->bluetoothDeviceId.isNotEmpty())
                {
                    activeBtId = t->bluetoothDeviceId;
                    break;
                }
            }

            if (activeBtId.isNotEmpty())
            {
                bluetoothManager.refreshDevices();
                bluetoothManager.startListeningTo (activeBtId);
            }

            rebuildPluginChain();
            refreshTrackVisibility();
            refreshAllTrackRoutingUis();

            if (activeBtId.isNotEmpty())
                startBluetoothLoopbackIfNeeded();
        }
        else
        {
            rebuildPluginChain();
            refreshTrackVisibility();
            refreshAllTrackRoutingUis();
        }

        applyRackHeights();
        return;
    }

    // v3 及更早：单轨预设，仅加载到第 0 轨
    if (auto* track = getTrack (0))
    {
        if (auto* channelXml = parent.getChildByName ("ChannelStrip"))
        {
            track->strip->getOutputFader().getSlider().setValue (
                channelXml->getDoubleAttribute ("outputFader", 0.0), juce::sendNotificationSync);
        }

        for (int i = 0; i < maxNumPluginSlots; ++i)
            removePluginFromSlot (0, i, false);

        rebuildPluginChain();

        for (auto* child = parent.getFirstChildElement(); child != nullptr;
             child = child->getNextElement())
        {
            if (child->hasTagName ("Slot"))
            {
                auto index = child->getIntAttribute ("index", -1);

                if (juce::isPositiveAndBelow (index, maxNumPluginSlots))
                {
                    PluginSlotState state;
                    if (state.fromXml (*child))
                        applySlotState (0, index, state, SlotBypassPolicy::shortcutDefault);
                }
            }
        }

        applyChannelStripParameters (0);
    }

    applyRackHeights();
}

//==============================================================================
void MainComponent::savePresetRequested (const juce::File& presetFile)
{
    auto presetName = presetFile.getFileNameWithoutExtension();
    auto xml = std::make_unique<juce::XmlElement> ("Preset");
    xml->setAttribute ("version", 5);
    xml->setAttribute ("name", presetName);
    xml->setAttribute ("locked", settingsLocked ? 1 : 0);

    savePresetStateToXml (*xml);

    if (xml->writeTo (presetFile))
    {
        presetBar.setCurrentPresetName (presetName, presetFile);
        updatePresetTitle();
        statusLabel.setText (TRANS ("预设已保存：") + presetName,
                             juce::dontSendNotification);

        // 记住本次保存的预设，下次启动时自动加载
        AppSettings::getInstance().setAutoLoadPresetFile (presetFile);

        // 录音默认保存到预设文件夹下的「录音」子文件夹
        recordingFolder = presetFile.getParentDirectory().getChildFile (TRANS ("录音"));
        recordingFolder.createDirectory();

        if (recordingPage != nullptr)
            recordingPage->setFolder (recordingFolder);
    }
    else
    {
        statusLabel.setText (TRANS ("保存预设失败：") + presetName,
                             juce::dontSendNotification);
    }
}

//==============================================================================
void MainComponent::loadPresetRequested (const juce::File& presetFile)
{
    if (! presetFile.existsAsFile())
    {
        statusLabel.setText (TRANS ("未找到预设：") + presetFile.getFullPathName(),
                             juce::dontSendNotification);
        return;
    }

    if (settingsLocked)
    {
        statusLabel.setText (TRANS ("已锁定：无法加载预设"), juce::dontSendNotification);
        return;
    }

    auto xml = juce::XmlDocument::parse (presetFile);

    if (xml != nullptr)
    {
        allPluginsBypassed = false;
        heldSlotShortcuts.clear();

        const int version = xml->getIntAttribute ("version", 1);

        loadPresetStateFromXml (*xml, version);

        // 状态重建完成后恢复预设中的锁定状态
        setSettingsLocked (xml->getBoolAttribute ("locked", false));

        // 记住本次加载的预设，供下次启动自动恢复
        AppSettings::getInstance().setAutoLoadPresetFile (presetFile);

        auto presetName = presetFile.getFileNameWithoutExtension();
        presetBar.setCurrentPresetName (presetName, presetFile);
        updatePresetTitle();
        statusLabel.setText (TRANS ("预设已加载：") + presetName,
                             juce::dontSendNotification);

        // 录音默认保存到预设文件夹下的「录音」子文件夹
        recordingFolder = presetFile.getParentDirectory().getChildFile (TRANS ("录音"));
        recordingFolder.createDirectory();

        if (recordingPage != nullptr)
            recordingPage->setFolder (recordingFolder);
    }
    else
    {
        statusLabel.setText (TRANS ("解析预设失败：") + presetFile.getFullPathName(),
                             juce::dontSendNotification);
    }
}

//==============================================================================
void MainComponent::deletePresetRequested (const juce::File& presetFile)
{
    auto presetName = presetFile.getFileNameWithoutExtension();

    if (presetFile.deleteFile())
    {
        // 被删除的正是待自动恢复的预设时一并清除，避免下次启动尝试加载
        if (AppSettings::getInstance().getAutoLoadPresetFile() == presetFile)
            AppSettings::getInstance().setAutoLoadPresetFile (juce::File());

        presetBar.clearCurrentPreset();
        updatePresetTitle();
        statusLabel.setText (TRANS ("预设已删除：") + presetName,
                             juce::dontSendNotification);
    }
    else
    {
        statusLabel.setText (TRANS ("删除预设失败：") + presetName,
                             juce::dontSendNotification);
    }
}

//==============================================================================
void MainComponent::settingsRequested()           { toggleSettings(); }
void MainComponent::audioSettingsChanged()        {}

void MainComponent::preferencesChanged()
{
    const auto& settings = AppSettings::getInstance();
    const bool hideRouting = settings.getHideTrackRouting();
    const auto faderMaximum = static_cast<double> (settings.getFaderMaximumDb());

    MixerLookAndFeel::setThemeTint (settings.getThemeHue(),
                                    settings.getThemeSaturation(),
                                    settings.getThemeBrightness());

    for (auto& track : tracks)
    {
        if (track->strip != nullptr)
        {
            track->strip->setRoutingHidden (hideRouting);
            track->strip->setFaderMaximumDb (faderMaximum);
            track->strip->resized();
        }
    }

    // "旁路时挂起插件"开关变更：即时应用到所有当前槽位。
    applySuspendOnBypassToAllSlots();
}
void MainComponent::shortcutsChanged()            { applyShortcutDefaults(); }

} // namespace minimixer
