#include "SpatialMixerNative.h"
#include "SpatialMixerView.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugview.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
#include <windows.h>
#include <xmmintrin.h>

namespace minimixer
{
namespace spatial
{

const Steinberg::TUID spatialMixerClassId = INLINE_UID (
    0x534D5831, 0x53706174, 0x69616C4D, 0x69786572); // "SMX1 SpatialMixer"

namespace
{
constexpr std::uint32_t stateMagic = 0x31584D53u; // SMX1
constexpr std::uint32_t stateVersion = 12;
/** 版本 11 及更早写出的总线数：当时还没有独立的次低音总线。 */
constexpr std::uint32_t previousBusCount = 5;
constexpr std::uint32_t minimumStateVersion = 1;
constexpr std::size_t maximumStateBytes = 512u * 1024u * 1024u;
constexpr float minimumGainDb = -60.0f;
constexpr float maximumGainDb = 12.0f;

float clampValue (float value, float low, float high) noexcept
{
    return value < low ? low : (value > high ? high : value);
}

float dbToGain (float db) noexcept
{
    return db <= minimumGainDb + 0.1f ? 0.0f : std::pow (10.0f, db * 0.05f);
}

void fillString (Steinberg::Vst::String128 destination, const char* text) noexcept
{
    int index = 0;
    for (; text[index] != 0 && index < 127; ++index)
        destination[index] = static_cast<Steinberg::Vst::TChar> (text[index]);
    destination[index] = 0;
}

std::wstring utf8ToWide (const std::string& text)
{
    if (text.empty())
        return {};
    const auto size = MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS,
                                           text.data(), static_cast<int> (text.size()), nullptr, 0);
    if (size <= 0)
        return {};
    std::wstring result (static_cast<std::size_t> (size), L'\0');
    MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                         static_cast<int> (text.size()), result.data(), size);
    return result;
}

std::string wideToUtf8 (const std::wstring& text)
{
    if (text.empty())
        return {};
    const auto size = WideCharToMultiByte (CP_UTF8, WC_ERR_INVALID_CHARS,
                                           text.data(), static_cast<int> (text.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (size <= 0)
        return {};
    std::string result (static_cast<std::size_t> (size), '\0');
    WideCharToMultiByte (CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
                         static_cast<int> (text.size()), result.data(), size, nullptr, nullptr);
    return result;
}

bool writeStream (Steinberg::IBStream* stream, const void* data, std::size_t size)
{
    if (stream == nullptr || (data == nullptr && size != 0))
        return false;
    const auto* source = static_cast<const char*> (data);
    while (size > 0)
    {
        const auto chunk = static_cast<Steinberg::int32> (std::min<std::size_t> (size, 1024u * 1024u));
        Steinberg::int32 written = 0;
        if (stream->write (const_cast<char*> (source), chunk, &written) != Steinberg::kResultOk
            || written != chunk)
            return false;
        source += written;
        size -= static_cast<std::size_t> (written);
    }
    return true;
}

bool readStream (Steinberg::IBStream* stream, std::vector<std::uint8_t>& bytes)
{
    if (stream == nullptr)
        return false;
    Steinberg::int64 end = 0;
    if (stream->seek (0, Steinberg::IBStream::kIBSeekEnd, &end) != Steinberg::kResultOk
        || end < 0 || static_cast<std::uint64_t> (end) > maximumStateBytes)
        return false;
    Steinberg::int64 position = 0;
    if (stream->seek (0, Steinberg::IBStream::kIBSeekSet, &position) != Steinberg::kResultOk)
        return false;
    bytes.resize (static_cast<std::size_t> (end));
    std::size_t offset = 0;
    while (offset < bytes.size())
    {
        const auto chunk = static_cast<Steinberg::int32> (
            std::min<std::size_t> (bytes.size() - offset, 1024u * 1024u));
        Steinberg::int32 read = 0;
        if (stream->read (bytes.data() + offset, chunk, &read) != Steinberg::kResultOk
            || read != chunk)
            return false;
        offset += static_cast<std::size_t> (read);
    }
    return true;
}

class StateWriter
{
public:
    template <typename T>
    void value (const T& item)
    {
        const auto offset = bytes.size();
        bytes.resize (offset + sizeof (T));
        std::memcpy (bytes.data() + offset, &item, sizeof (T));
    }

    void string (const std::wstring& text)
    {
        const auto utf8 = wideToUtf8 (text);
        value<std::uint32_t> (static_cast<std::uint32_t> (utf8.size()));
        bytes.insert (bytes.end(), utf8.begin(), utf8.end());
    }

    void block (const std::vector<std::uint8_t>& block)
    {
        value<std::uint32_t> (static_cast<std::uint32_t> (block.size()));
        bytes.insert (bytes.end(), block.begin(), block.end());
    }

    std::vector<std::uint8_t> bytes;
};

class StateReader
{
public:
    explicit StateReader (const std::vector<std::uint8_t>& source) : bytes (source) {}

    template <typename T>
    bool value (T& item)
    {
        if (offset > bytes.size() || bytes.size() - offset < sizeof (T))
            return false;
        std::memcpy (&item, bytes.data() + offset, sizeof (T));
        offset += sizeof (T);
        return true;
    }

    bool string (std::wstring& text)
    {
        std::uint32_t size = 0;
        if (! value (size) || offset > bytes.size() || bytes.size() - offset < size)
            return false;
        text = utf8ToWide (std::string (reinterpret_cast<const char*> (bytes.data() + offset), size));
        offset += size;
        return true;
    }

    bool block (std::vector<std::uint8_t>& block)
    {
        std::uint32_t size = 0;
        if (! value (size) || offset > bytes.size() || bytes.size() - offset < size)
            return false;
        block.assign (bytes.begin() + static_cast<std::ptrdiff_t> (offset),
                      bytes.begin() + static_cast<std::ptrdiff_t> (offset + size));
        offset += size;
        return true;
    }

private:
    const std::vector<std::uint8_t>& bytes;
    std::size_t offset = 0;
};
} // namespace

SpatialMixerPlugin::SpatialMixerPlugin()
{
    Steinberg::Vst::String128 inputName {};
    Steinberg::Vst::String128 outputName {};
    fillString (inputName, "Input");
    fillString (outputName, "Output");

    audioInputs.push_back (new Steinberg::Vst::AudioBus (inputName, Steinberg::Vst::kMain,
                                                         Steinberg::Vst::BusInfo::kDefaultActive,
                                                         Steinberg::Vst::SpeakerArr::kStereo));
    audioOutputs.push_back (new Steinberg::Vst::AudioBus (outputName, Steinberg::Vst::kMain,
                                                          Steinberg::Vst::BusInfo::kDefaultActive,
                                                          Steinberg::Vst::SpeakerArr::kStereo));

    // 上混矩阵参考 Dolby Pro Logic II：前置只放 L/R，中置放 (L+R)/2，
    // 环绕放差分 (L-R)/2，避免把同一信号复制到多个音箱造成梳状滤波、
    // 结像发散（这是之前声音“怪”的主要原因）。权重由全局旋钮控制。
    for (int index = 0; index < globalParameterCount; ++index)
        globalParameters[static_cast<std::size_t> (index)].store (globalParameterDefault (index));

    decoder.prepare (currentSampleRate);
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        allocateBuffersLocked();
        updateUpmixLocked();
        updateDecoderLocked();
        updateLatencyLocked();
    }
}

SpatialMixerPlugin::~SpatialMixerPlugin()
{
    std::lock_guard<std::mutex> lock (audioMutex);
    for (auto& bus : buses)
        for (auto& plugin : bus.plugins)
            plugin.reset();
    for (auto& plugin : inputStrip.plugins)
        plugin.reset();
    for (auto& plugin : outputStrip.plugins)
        plugin.reset();
}

Steinberg::tresult PLUGIN_API SpatialMixerPlugin::initialize (Steinberg::FUnknown* context)
{
    return Component::initialize (context);
}

Steinberg::tresult PLUGIN_API SpatialMixerPlugin::terminate()
{
    preChangeCallback = nullptr;
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        for (auto& bus : buses)
            for (auto& plugin : bus.plugins)
                plugin.reset();
        for (auto& plugin : inputStrip.plugins)
            plugin.reset();
        for (auto& plugin : outputStrip.plugins)
            plugin.reset();
    }
    return Component::terminate();
}

Steinberg::tresult PLUGIN_API SpatialMixerPlugin::setBusArrangements (
    Steinberg::Vst::SpeakerArrangement* inputs, Steinberg::int32 numIns,
    Steinberg::Vst::SpeakerArrangement* outputs, Steinberg::int32 numOuts)
{
    if (inputs == nullptr || outputs == nullptr || numIns != 1 || numOuts != 1)
        return Steinberg::kResultFalse;
    return inputs[0] == Steinberg::Vst::SpeakerArr::kStereo
               && outputs[0] == Steinberg::Vst::SpeakerArr::kStereo
           ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API SpatialMixerPlugin::getBusArrangement (
    Steinberg::Vst::BusDirection dir, Steinberg::int32 index,
    Steinberg::Vst::SpeakerArrangement& arr)
{
    if (index != 0)
        return Steinberg::kInvalidArgument;
    arr = (dir == Steinberg::Vst::kInput || dir == Steinberg::Vst::kOutput)
              ? Steinberg::Vst::SpeakerArr::kStereo : Steinberg::Vst::SpeakerArr::kEmpty;
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API SpatialMixerPlugin::canProcessSampleSize (
    Steinberg::int32 symbolicSampleSize)
{
    return symbolicSampleSize == Steinberg::Vst::kSample32 ? Steinberg::kResultTrue
                                                           : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API SpatialMixerPlugin::setupProcessing (
    Steinberg::Vst::ProcessSetup& setup)
{
    if (setup.symbolicSampleSize != Steinberg::Vst::kSample32)
        return Steinberg::kResultFalse;
    const auto sampleRate = setup.sampleRate > 1.0 ? setup.sampleRate : 44100.0;
    const auto blockSize = std::max (1, setup.maxSamplesPerBlock);
    rebuildPluginsForConfiguration (sampleRate, blockSize);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SpatialMixerPlugin::setProcessing (Steinberg::TBool state)
{
    processing.store (state != 0);
    return Steinberg::kResultOk;
}

void SpatialMixerPlugin::allocateBuffersLocked()
{
    const auto size = static_cast<std::size_t> (currentBlockSize);
    for (auto& copy : hostInputCopies)
        copy.assign (size, 0.0f);
    for (auto& scratch : chainScratch)
        scratch.assign (size, 0.0f);
    // 直达声延时线：容纳最大 32768 采样（约 0.68 s），足够覆盖子插件链延迟。
    for (auto& line : dryDelayLines)
        line.assign (32768, 0.0f);
    dryDelayPosition = 0;
    for (auto& bus : buses)
        for (int side = 0; side < 2; ++side)
        {
            bus.buffer[static_cast<std::size_t> (side)].assign (size, 0.0f);
            bus.aligned[static_cast<std::size_t> (side)].assign (size, 0.0f);
        }
    for (auto* strip : { &inputStrip, &outputStrip })
        for (int side = 0; side < 2; ++side)
        {
            strip->buffer[static_cast<std::size_t> (side)].assign (size, 0.0f);
            strip->aligned[static_cast<std::size_t> (side)].assign (size, 0.0f);
        }

    // 侧 / 后声道的去相关延时缓冲按最大 40 ms 分配，实际延时由全局旋钮决定。
    const auto maximumDelaySamples = std::max (
        1, static_cast<int> (std::lround (currentSampleRate * 0.04)));
    for (int index = 0; index < channelCount; ++index)
    {
        upmixDelay[static_cast<std::size_t> (index)].assign (
            static_cast<std::size_t> (maximumDelaySamples + 2), 0.0f);
        upmixDelayIndices[static_cast<std::size_t> (index)] = 0;
        upmixDelaySamples[static_cast<std::size_t> (index)] = 0;
    }
}

void SpatialMixerPlugin::updateLatencyLocked()
{
    int maximum = 0;
    for (int index = 0; index < busCount; ++index)
    {
        auto& bus = buses[static_cast<std::size_t> (index)];
        int latency = 0;
        for (int slot = 0; slot < maxSlots; ++slot)
        {
            const auto& plugin = bus.plugins[static_cast<std::size_t> (slot)];
            if (plugin == nullptr
                || bus.model.plugins[static_cast<std::size_t> (slot)].bypassed)
                continue;
            latency = std::max (latency, plugin->latencySamples());
        }
        busChainLatency[static_cast<std::size_t> (index)] = latency;
        maximum = std::max (maximum, latency);
    }
    chainLatency = maximum;
    for (int index = 0; index < busCount; ++index)
    {
        // 次低音总线在双耳解码之后才生成，需要额外留出解码器自身的延迟，
        // 才能和经过 HRIR 卷积的其余总线在同一采样点对齐。
        const auto& definition = busLayout()[static_cast<std::size_t> (index)];
        const auto extra = definition.speakerLeft < 0 ? decoder.latencySamples() : 0;
        buses[static_cast<std::size_t> (index)].align.resize (maximum + 1 + extra);
    }
    // 输入 / 输出轨不参与总线间的延时对齐。
    inputStrip.align.resize (1);
    outputStrip.align.resize (1);

    auto stripLatency = [] (const ChannelRuntime& strip)
    {
        int latency = 0;
        for (int slot = 0; slot < maxSlots; ++slot)
        {
            const auto& plugin = strip.plugins[static_cast<std::size_t> (slot)];
            if (plugin == nullptr
                || strip.model.plugins[static_cast<std::size_t> (slot)].bypassed)
                continue;
            latency = std::max (latency, plugin->latencySamples());
        }
        return latency;
    };
    const auto inputLatency = stripLatency (inputStrip);
    const auto outputLatency = stripLatency (outputStrip);
    totalLatency.store (inputLatency + maximum + decoder.latencySamples() + outputLatency);
}

void SpatialMixerPlugin::rebuildPluginsForConfiguration (double sampleRate, int maximumBlockSize)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        const bool buffersReady =
            static_cast<int> (buses[0].buffer[0].size()) >= maximumBlockSize;
        if (std::abs (currentSampleRate - sampleRate) < 0.001
            && currentBlockSize == maximumBlockSize && buffersReady)
            return;
    }

    if (preChangeCallback != nullptr)
        preChangeCallback();

    std::array<ChannelState, busCount> models;
    ChannelState inputModel;
    ChannelState outputModel;
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        for (int index = 0; index < busCount; ++index)
        {
            auto& bus = buses[static_cast<std::size_t> (index)];
            for (int slot = 0; slot < maxSlots; ++slot)
            {
                auto& instance = bus.plugins[static_cast<std::size_t> (slot)];
                if (instance != nullptr)
                    bus.model.plugins[static_cast<std::size_t> (slot)].state
                        = instance->getState();
            }
            models[static_cast<std::size_t> (index)] = bus.model;
        }
        for (auto* strip : { &inputStrip, &outputStrip })
            for (int slot = 0; slot < maxSlots; ++slot)
            {
                auto& instance = strip->plugins[static_cast<std::size_t> (slot)];
                if (instance != nullptr)
                    strip->model.plugins[static_cast<std::size_t> (slot)].state
                        = instance->getState();
            }
        inputModel = inputStrip.model;
        outputModel = outputStrip.model;
    }

    std::array<std::array<std::unique_ptr<nativevst3::PluginInstance>, maxSlots>, busCount>
        replacements;
    std::array<std::unique_ptr<nativevst3::PluginInstance>, maxSlots> inputReplacements;
    std::array<std::unique_ptr<nativevst3::PluginInstance>, maxSlots> outputReplacements;
    auto buildReplacements = [] (const ChannelState& model,
                                 std::array<std::unique_ptr<nativevst3::PluginInstance>,
                                            maxSlots>& destination,
                                 double sampleRate, int maximumBlockSize)
    {
        for (int slot = 0; slot < maxSlots; ++slot)
        {
            const auto& slotState = model.plugins[static_cast<std::size_t> (slot)];
            if (slotState.identifier.empty())
                continue;
            std::wstring error;
            auto instance = nativevst3::PluginInstance::create (slotState.identifier, sampleRate,
                                                                maximumBlockSize, error);
            if (instance == nullptr)
                continue;
            if (! slotState.state.empty())
                instance->setState (slotState.state);
            destination[static_cast<std::size_t> (slot)] = std::move (instance);
        }
    };
    for (int index = 0; index < busCount; ++index)
        buildReplacements (models[static_cast<std::size_t> (index)],
                           replacements[static_cast<std::size_t> (index)],
                           sampleRate, maximumBlockSize);
    buildReplacements (inputModel, inputReplacements, sampleRate, maximumBlockSize);
    buildReplacements (outputModel, outputReplacements, sampleRate, maximumBlockSize);

    std::lock_guard<std::mutex> lock (audioMutex);
    currentSampleRate = sampleRate;
    currentBlockSize = maximumBlockSize;
    decoder.prepare (sampleRate);
    for (int index = 0; index < busCount; ++index)
    {
        auto& bus = buses[static_cast<std::size_t> (index)];
        bus.model = models[static_cast<std::size_t> (index)];
        bus.plugins = std::move (replacements[static_cast<std::size_t> (index)]);
    }
    inputStrip.model = inputModel;
    inputStrip.plugins = std::move (inputReplacements);
    outputStrip.model = outputModel;
    outputStrip.plugins = std::move (outputReplacements);
    allocateBuffersLocked();
    updateUpmixLocked();
    updateDecoderLocked();
    updateLatencyLocked();
    notifyChanged();
}

void SpatialMixerPlugin::processStripChain (ChannelRuntime& strip, const float* inputLeft,
                                            const float* inputRight, int numSamples,
                                            int delaySamples, float* outputLeft, float* outputRight)
{
    for (int side = 0; side < 2; ++side)
    {
        auto& buffer = strip.buffer[static_cast<std::size_t> (side)];
        auto& alignedBuffer = strip.aligned[static_cast<std::size_t> (side)];
        if (static_cast<int> (buffer.size()) < numSamples
            || static_cast<int> (alignedBuffer.size()) < numSamples)
            return;
    }
    if (inputLeft != strip.buffer[0].data())
        std::copy (inputLeft, inputLeft + numSamples, strip.buffer[0].begin());
    if (inputRight != strip.buffer[1].data())
        std::copy (inputRight, inputRight + numSamples, strip.buffer[1].begin());

    for (int slot = 0; slot < maxSlots; ++slot)
    {
        auto& plugin = strip.plugins[static_cast<std::size_t> (slot)];
        if (plugin == nullptr
            || strip.model.plugins[static_cast<std::size_t> (slot)].bypassed)
            continue;
        const float* pluginInputs[2] = { strip.buffer[0].data(), strip.buffer[1].data() };
        float* pluginOutputs[2] = { chainScratch[0].data(), chainScratch[1].data() };
        if (! plugin->process (pluginInputs, pluginOutputs, numSamples))
            for (int side = 0; side < 2; ++side)
                std::copy (strip.buffer[static_cast<std::size_t> (side)].data(),
                           strip.buffer[static_cast<std::size_t> (side)].data() + numSamples,
                           chainScratch[static_cast<std::size_t> (side)].data());
        strip.buffer.swap (chainScratch);
    }

    const auto gain = strip.model.muted ? 0.0f : dbToGain (strip.model.gainDb);
    float peakLeft = 0.0f;
    float peakRight = 0.0f;
    strip.align.process (strip.buffer[0].data(), strip.buffer[1].data(),
                         strip.aligned[0].data(), strip.aligned[1].data(),
                         numSamples, gain, delaySamples, peakLeft, peakRight);

    const auto previousLeft = strip.levels[0].load() * 0.86f;
    const auto previousRight = strip.levels[1].load() * 0.86f;
    strip.levels[0].store (std::max (peakLeft, previousLeft));
    strip.levels[1].store (std::max (peakRight, previousRight));

    if (outputLeft != nullptr && outputRight != nullptr)
    {
        std::copy (strip.aligned[0].begin(), strip.aligned[0].begin() + numSamples, outputLeft);
        std::copy (strip.aligned[1].begin(), strip.aligned[1].begin() + numSamples, outputRight);
    }
}

void SpatialMixerPlugin::processChunk (const float* const* inputs, float* const* outputs,
                                       Steinberg::int32 numSamples)
{
    std::unique_lock<std::mutex> lock (audioMutex, std::try_to_lock);
    if (! lock.owns_lock())
    {
        std::fill (outputs[0], outputs[0] + numSamples, 0.0f);
        std::fill (outputs[1], outputs[1] + numSamples, 0.0f);
        return;
    }

    const auto required = static_cast<std::size_t> (numSamples);
    for (int side = 0; side < 2; ++side)
    {
        auto& copy = hostInputCopies[static_cast<std::size_t> (side)];
        const auto* source = inputs != nullptr ? inputs[side] : nullptr;
        if (copy.size() < required)
        {
            std::fill (outputs[0], outputs[0] + numSamples, 0.0f);
            std::fill (outputs[1], outputs[1] + numSamples, 0.0f);
            return;
        }
        if (source != nullptr)
            std::copy (source, source + numSamples, copy.begin());
        else
            std::fill (copy.begin(), copy.begin() + static_cast<std::ptrdiff_t> (required), 0.0f);
    }

    const auto* inputLeft = hostInputCopies[0].data();
    const auto* inputRight = hostInputCopies[1].data();

    // 输入 Stereo：在 M/S 域缩放 Side，0 = 单声道，1 = 原始立体声，2 = 最大展宽。
    // 宽度为 1 时整段 M/S 往返是恒等变换，直接跳过。
    const auto widthTarget = clampValue (inputWidth.load(), 0.0f, 2.0f);
    if (widthTarget != 1.0f || smoothedInputWidth != 1.0f)
    {
        const auto widthStep = (widthTarget - smoothedInputWidth) / static_cast<float> (numSamples);
        for (Steinberg::int32 sample = 0; sample < numSamples; ++sample)
        {
            const auto position = static_cast<std::size_t> (sample);
            const auto left = hostInputCopies[0][position];
            const auto right = hostInputCopies[1][position];
            const auto mid = 0.5f * (left + right);
            const auto side = 0.5f * (left - right)
                              * (smoothedInputWidth + widthStep * static_cast<float> (sample + 1));
            hostInputCopies[0][position] = mid + side;
            hostInputCopies[1][position] = mid - side;
        }
    }
    smoothedInputWidth = widthTarget;

    // 输入轨：上混之前处理整段立体声（插件链 + 推子增益）。
    processStripChain (inputStrip, hostInputCopies[0].data(), hostInputCopies[1].data(),
                       numSamples, 0, hostInputCopies[0].data(), hostInputCopies[1].data());

    std::array<const float*, kSpeakerCount> decoderLeft {};
    std::array<const float*, kSpeakerCount> decoderRight {};

    // 上混：每只虚拟音箱按权重取一条单声道信号（前 / 侧 / 后是左右差分），
    // 同一组的两只音箱写进同一条总线的左右声道，之后整条总线共用插件链。
    for (int busIndex = 0; busIndex < busCount; ++busIndex)
    {
        const auto& definition = busLayout()[static_cast<std::size_t> (busIndex)];
        // 次低音总线没有对应音箱：信号在解码之后单独生成，这里不做上混。
        if (definition.speakerLeft < 0)
            continue;
        auto& bus = buses[static_cast<std::size_t> (busIndex)];
        const int speakers[2] = { definition.speakerLeft, definition.speakerRight };
        const int busChannels = definition.stereo ? 2 : 1;
        for (int side = 0; side < busChannels; ++side)
        {
            const auto speaker = static_cast<std::size_t> (speakers[side]);
            const auto& gains = upmixGains[speaker];
            auto& buffer = bus.buffer[static_cast<std::size_t> (side)];
            // 静音总线整段跳过上混与去相关，直接写零。
            if (bus.model.muted)
            {
                std::fill (buffer.begin(), buffer.begin() + numSamples, 0.0f);
                continue;
            }
            auto& history = upmixDelay[speaker];
            auto& writeIndex = upmixDelayIndices[speaker];
            const auto historySize = static_cast<int> (history.size());
            const auto& taps = velvetTaps[speaker];
            // 静音总线不再做去相关：省掉每条总线每采样数百次稀疏卷积。
            const auto amount = bus.model.muted ? 0.0f : velvetMix[speaker];
            const auto diffuse = ! taps.empty() && amount > 0.0001f;
            for (Steinberg::int32 sample = 0; sample < numSamples; ++sample)
            {
                const auto position = static_cast<std::size_t> (sample);
                auto mono = inputLeft[position] * gains[0] + inputRight[position] * gains[1];
                // 侧 / 后声道去相关：稀疏随机脉冲卷积（替代原来的纯延时，
                // 纯延时与直达声叠加会产生 55/83 Hz 间隔的周期性梳状）。
                if (historySize > 0)
                {
                    history[static_cast<std::size_t> (writeIndex)] = mono;
                    if (diffuse)
                    {
                        float decorrelated = 0.0f;
                        for (const auto& tap : taps)
                        {
                            // 用条件减法代替取模：延迟一定小于缓冲区长度，
                            // 每抽头省下一次整数除法。
                            auto readIndex = writeIndex - tap.delay;
                            if (readIndex < 0)
                                readIndex += historySize;
                            decorrelated += history[static_cast<std::size_t> (readIndex)]
                                            * tap.gain;
                        }
                        // 相干 ↔ 扩散的连续混合，旋钮在中间位置也能听出差别。
                        mono = mono * (1.0f - amount) + decorrelated * amount;
                    }
                    ++writeIndex;
                    if (writeIndex >= historySize)
                        writeIndex = 0;
                }
                buffer[position] = mono;
            }
        }
        // 中置 / LFE 是单声道总线，右声道复制左声道。
        if (! definition.stereo)
            std::copy (bus.buffer[0].begin(), bus.buffer[0].begin() + numSamples,
                       bus.buffer[1].begin());

        // 总线插件链 + 推子，并按各总线插件延迟做对齐。
        const auto busDelay = chainLatency - busChainLatency[static_cast<std::size_t> (busIndex)];
        bool hasChain = false;
        for (int slot = 0; slot < maxSlots; ++slot)
        {
            if (bus.plugins[static_cast<std::size_t> (slot)] != nullptr
                && ! bus.model.plugins[static_cast<std::size_t> (slot)].bypassed)
                hasChain = true;
        }
        // 直通：没有插件、0 dB、无延时且未静音时增益与延时都是恒等的，
        // 直接引用上混缓冲，省掉整块环形缓冲的读写。
        const auto passthrough = ! hasChain && ! bus.model.muted && busDelay == 0
                                 && std::abs (bus.model.gainDb) < 0.001f;
        const float* busLeft = nullptr;
        const float* busRight = nullptr;
        if (passthrough)
        {
            // 只扫一遍峰值，供电平表使用。
            float peakLeft = 0.0f;
            float peakRight = 0.0f;
            for (Steinberg::int32 sample = 0; sample < numSamples; ++sample)
            {
                peakLeft = std::max (peakLeft, std::abs (bus.buffer[0][static_cast<std::size_t> (sample)]));
                peakRight = std::max (peakRight, std::abs (bus.buffer[1][static_cast<std::size_t> (sample)]));
            }
            const auto previousLeft = bus.levels[0].load() * 0.86f;
            const auto previousRight = bus.levels[1].load() * 0.86f;
            bus.levels[0].store (std::max (peakLeft, previousLeft));
            bus.levels[1].store (std::max (peakRight, previousRight));
            busLeft = bus.buffer[0].data();
            busRight = bus.buffer[1].data();
        }
        else
        {
            processStripChain (bus, bus.buffer[0].data(), bus.buffer[1].data(), numSamples,
                               busDelay, nullptr, nullptr);
            busLeft = bus.aligned[0].data();
            busRight = bus.aligned[1].data();
        }

        const auto speakerLeft = static_cast<std::size_t> (definition.speakerLeft);
        const auto speakerRight = static_cast<std::size_t> (definition.speakerRight);
        // 双耳渲染器按单声道点声源处理，左右两路传同一路（平均后仍是原信号）。
        decoderLeft[speakerLeft] = busLeft;
        decoderRight[speakerLeft] = busLeft;
        decoderLeft[speakerRight] = busRight;
        decoderRight[speakerRight] = busRight;
    }

    // 次低音直接从插件输入取源，不经过渲染与均衡链；生成结果写入次低音总线缓冲。
    const auto subBusIndex = subharmonicBusIndex();
    auto* subBus = subBusIndex >= 0 ? &buses[static_cast<std::size_t> (subBusIndex)] : nullptr;
    decoder.process (decoderLeft, decoderRight, outputs[0], outputs[1], numSamples,
                     hostInputCopies[0].data(), hostInputCopies[1].data(),
                     subBus != nullptr ? subBus->buffer[0].data() : nullptr,
                     subBus != nullptr ? subBus->buffer[1].data() : nullptr);

    // 次低音总线：与其余总线一样走插件链 + 推子，延迟补齐到与渲染输出对齐后再相加。
    if (subBus != nullptr)
    {
        processStripChain (*subBus, subBus->buffer[0].data(), subBus->buffer[1].data(),
                           numSamples,
                           decoder.latencySamples()
                               + chainLatency
                               - busChainLatency[static_cast<std::size_t> (subBusIndex)],
                           nullptr, nullptr);
        if (! subBus->model.muted)
        {
            const auto* sourceLeft = subBus->aligned[0].data();
            const auto* sourceRight = subBus->aligned[1].data();
            // 次低音立体声处理：左右互相串一点（0.7 / 0.3），
            // 保留一点宽度，但两边始终共享同一个低频主体，不会散开。
            for (Steinberg::int32 sample = 0; sample < numSamples; ++sample)
            {
                const auto left = sourceLeft[sample];
                const auto right = sourceRight[sample];
                outputs[0][sample] += 0.7f * left + 0.3f * right;
                outputs[1][sample] += 0.3f * left + 0.7f * right;
            }
        }
    }

    // 输出 Stereo：双耳渲染之后再整体缩放 Side；宽度为 1 时是恒等变换，跳过。
    const auto outputTarget = clampValue (outputWidth.load(), 0.0f, 2.0f);
    if (outputTarget != 1.0f || smoothedOutputWidth != 1.0f)
    {
        const auto outputStep = (outputTarget - smoothedOutputWidth) / static_cast<float> (numSamples);
        for (Steinberg::int32 sample = 0; sample < numSamples; ++sample)
        {
            const auto mid = 0.5f * (outputs[0][sample] + outputs[1][sample]);
            const auto side = 0.5f * (outputs[0][sample] - outputs[1][sample])
                              * (smoothedOutputWidth + outputStep * static_cast<float> (sample + 1));
            outputs[0][sample] = mid + side;
            outputs[1][sample] = mid - side;
        }
    }
    smoothedOutputWidth = outputTarget;

    // 直达声：延时对齐到双耳渲染的实际延迟后按比例交叉混回输出，
    // 否则干的输入与湿的渲染相差数毫秒，会产生密集的梳状抵消。
    const auto dryTarget = clampValue (globalParameters[globalDryMix].load(), 0.0f, 1.0f);
    if (dryTarget > 0.0001f)
    {
        const auto wetGain = 1.0f - dryTarget;
        const auto bufferSize = dryDelayLines[0].size();
        const auto requested = chainLatency + decoder.latencySamples();
        const auto delaySamples = static_cast<std::size_t> (std::clamp (
            requested, 0, static_cast<int> (bufferSize) - 1));
        for (int side = 0; side < 2; ++side)
        {
            auto& buffer = dryDelayLines[static_cast<std::size_t> (side)];
            for (Steinberg::int32 sample = 0; sample < numSamples; ++sample)
            {
                const auto writeIndex = (dryDelayPosition + static_cast<std::size_t> (sample))
                                        % bufferSize;
                buffer[writeIndex] = hostInputCopies[static_cast<std::size_t> (side)]
                                        [static_cast<std::size_t> (sample)];
                const auto readIndex = (writeIndex + bufferSize - delaySamples) % bufferSize;
                const auto position = static_cast<std::size_t> (sample);
                outputs[static_cast<std::size_t> (side)][position]
                    = outputs[static_cast<std::size_t> (side)][position] * wetGain
                      + buffer[readIndex] * dryTarget;
            }
        }
        dryDelayPosition = (dryDelayPosition + static_cast<std::size_t> (numSamples)) % bufferSize;
    }

    // 输出轨：双耳渲染之后处理最终立体声（插件链 + 推子增益）。
    processStripChain (outputStrip, outputs[0], outputs[1], numSamples, 0,
                       outputs[0], outputs[1]);
}

Steinberg::tresult PLUGIN_API SpatialMixerPlugin::process (Steinberg::Vst::ProcessData& data)
{
    if (data.numSamples <= 0)
        return Steinberg::kResultOk;
    if (data.numOutputs < 1 || data.outputs == nullptr || data.outputs[0].numChannels < 2
        || data.outputs[0].channelBuffers32 == nullptr)
        return Steinberg::kResultFalse;

    auto& outputBus = data.outputs[0];
    outputBus.silenceFlags = 0;

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    // 通道静音后，IIR 滤波器状态会衰减到非规格化数（denormal），
    // x86 处理这类数会变慢几十倍，导致音频线程超时、声音断续。
    // 处理期间打开 FTZ + DAZ，结束后恢复宿主原来的设置。
    const auto previousControl = _mm_getcsr();
    _mm_setcsr (previousControl | 0x8040);
#endif

    const float* inputPointers[2] = { nullptr, nullptr };
    if (data.numInputs > 0 && data.inputs != nullptr && data.inputs[0].numChannels >= 2
        && data.inputs[0].channelBuffers32 != nullptr)
    {
        inputPointers[0] = data.inputs[0].channelBuffers32[0];
        inputPointers[1] = data.inputs[0].channelBuffers32[1];
    }

    Steinberg::int32 offset = 0;
    while (offset < data.numSamples)
    {
        const auto count = std::min<Steinberg::int32> (currentBlockSize, data.numSamples - offset);
        const float* chunkInputs[2] = {
            inputPointers[0] != nullptr ? inputPointers[0] + offset : nullptr,
            inputPointers[1] != nullptr ? inputPointers[1] + offset : nullptr
        };
        float* chunkOutputs[2] = { outputBus.channelBuffers32[0] + offset,
                                   outputBus.channelBuffers32[1] + offset };
        processChunk (chunkInputs, chunkOutputs, count);
        offset += count;
    }

#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    _mm_setcsr (previousControl);
#endif
    return Steinberg::kResultOk;
}

SpatialMixerPlugin::ChannelRuntime* SpatialMixerPlugin::runtimeForStrip (int stripIndex) noexcept
{
    if (stripIndex == 0)
        return &inputStrip;
    if (stripIndex == stripCount - 1)
        return &outputStrip;
    if (isBusStrip (stripIndex))
        return &buses[static_cast<std::size_t> (stripIndex - 1)];
    return nullptr;
}

int SpatialMixerPlugin::busForSpeaker (int speakerIndex) noexcept
{
    const auto& layout = busLayout();
    for (int index = 0; index < busCount; ++index)
    {
        const auto& definition = layout[static_cast<std::size_t> (index)];
        if (definition.speakerLeft == speakerIndex || definition.speakerRight == speakerIndex)
            return index;
    }
    return -1;
}

const SpatialMixerPlugin::ChannelRuntime* SpatialMixerPlugin::runtimeForStrip (
    int stripIndex) const noexcept
{
    return const_cast<SpatialMixerPlugin*> (this)->runtimeForStrip (stripIndex);
}

SpatialMixerPlugin::ChannelState SpatialMixerPlugin::getStripState (
    int stripIndex, bool includePluginStates) const
{
    std::lock_guard<std::mutex> lock (audioMutex);
    const auto* runtime = runtimeForStrip (stripIndex);
    if (runtime == nullptr)
        return {};
    const auto& source = runtime->model;
    if (includePluginStates)
        return source;
    ChannelState result;
    result.gainDb = source.gainDb;
    result.pan = source.pan;
    result.stereoWidth = source.stereoWidth;
    result.itd = source.itd;
    result.shadow = source.shadow;
    result.farLowpass = source.farLowpass;
    result.muted = source.muted;
    for (int slot = 0; slot < maxSlots; ++slot)
    {
        result.plugins[static_cast<std::size_t> (slot)].identifier
            = source.plugins[static_cast<std::size_t> (slot)].identifier;
        result.plugins[static_cast<std::size_t> (slot)].name
            = source.plugins[static_cast<std::size_t> (slot)].name;
        result.plugins[static_cast<std::size_t> (slot)].bypassed
            = source.plugins[static_cast<std::size_t> (slot)].bypassed;
    }
    return result;
}

void SpatialMixerPlugin::setStripGainDb (int stripIndex, float db)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        auto* runtime = runtimeForStrip (stripIndex);
        if (runtime == nullptr)
            return;
        runtime->model.gainDb = clampValue (db, minimumGainDb, maximumGainDb);
    }
    notifyChanged();
}

void SpatialMixerPlugin::setChannelPan (int channelIndex, float pan)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        const auto busIndex = busForSpeaker (channelIndex);
        if (busIndex < 0)
            return;
        auto& model = buses[static_cast<std::size_t> (busIndex)].model;
        model.pan = clampValue (pan, -1.0f, 1.0f);
        decoder.setSpeakerParameters (channelIndex, model.itd, model.shadow, model.farLowpass,
                                      model.pan, model.stereoWidth);
    }
    notifyChanged();
}

void SpatialMixerPlugin::setChannelStereoWidth (int channelIndex, float width)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        const auto busIndex = busForSpeaker (channelIndex);
        if (busIndex < 0)
            return;
        auto& model = buses[static_cast<std::size_t> (busIndex)].model;
        model.stereoWidth = clampValue (width, 0.0f, 2.0f);
        decoder.setSpeakerParameters (channelIndex, model.itd, model.shadow, model.farLowpass,
                                      model.pan, model.stereoWidth);
    }
    notifyChanged();
}

void SpatialMixerPlugin::setChannelBinaural (int channelIndex, float itd, float shadow,
                                             float farLowpass)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        const auto busIndex = busForSpeaker (channelIndex);
        if (busIndex < 0)
            return;
        auto& model = buses[static_cast<std::size_t> (busIndex)].model;
        model.itd = clampValue (itd, 0.0f, 2.0f);
        model.shadow = clampValue (shadow, 0.0f, 2.0f);
        model.farLowpass = clampValue (farLowpass, 0.0f, 2.0f);
        decoder.setSpeakerParameters (channelIndex, model.itd, model.shadow, model.farLowpass,
                                      model.pan, model.stereoWidth);
    }
    notifyChanged();
}

void SpatialMixerPlugin::updateDecoderLocked()
{
    // 双耳渲染仍按 8 只虚拟音箱设置参数，参数取自它们所属的总线。
    for (int index = 0; index < channelCount; ++index)
    {
        const auto busIndex = busForSpeaker (index);
        if (busIndex < 0)
            continue;
        const auto& model = buses[static_cast<std::size_t> (busIndex)].model;
        decoder.setSpeakerParameters (index, model.itd, model.shadow, model.farLowpass,
                                      model.pan, model.stereoWidth);
    }
    decoder.setBassGain (bassGain.load());
    decoder.setCrossover (globalParameters[globalCrossover].load());
    decoder.setLfeCutoff (globalParameters[globalLfeCutoff].load());
    decoder.setOutputLevel (globalParameters[globalOutputLevel].load());
    decoder.setStereoBassGain (globalParameters[globalStereoBass].load());
    decoder.setSubMix (globalParameters[globalSubMix].load());
    decoder.setTone (globalParameters[globalShelfDb].load(), globalParameters[globalPeakDb].load());

    // 静音的总线直接关闭对应音箱的渲染，省掉整条卷积，而不是只把输出乘零。
    std::uint32_t inputMask = 0;
    for (int speaker = 0; speaker < channelCount; ++speaker)
    {
        const auto busIndex = busForSpeaker (speaker);
        if (busIndex < 0 || busIndex >= busCount)
            continue;
        if (! buses[static_cast<std::size_t> (busIndex)].model.muted)
            inputMask |= 1u << speaker;
    }
    // LFE 的低频被折算进前左 / 前右两只音箱，因此低频总线开启时这两只仍需卷积。
    auto convolveMask = inputMask;
    if ((inputMask & (1u << 3)) != 0)
        convolveMask |= (1u << 0) | (1u << 1);
    decoder.setRenderMask (inputMask, convolveMask);

    // SUB 总线静音时连次低音生成一起停掉。
    const auto subIndex = subharmonicBusIndex();
    decoder.setSubEnabled (subIndex < 0 || ! buses[static_cast<std::size_t> (subIndex)].model.muted);
}

void SpatialMixerPlugin::updateUpmixLocked()
{
    const auto front = globalParameters[globalFrontGain].load();
    const auto center = globalParameters[globalCenterGain].load();
    const auto lfe = globalParameters[globalLfeGain].load();
    const auto side = globalParameters[globalSideGain].load();
    const auto rear = globalParameters[globalRearGain].load();
    const auto sideDelay = std::clamp (globalParameters[globalSideDelay].load(), 0.0f, 1.0f);
    const auto rearDelay = std::clamp (globalParameters[globalRearDelay].load(), 0.0f, 1.0f);

    const auto& layout = speakerLayout();
    for (int index = 0; index < channelCount; ++index)
    {
        const auto& definition = layout[static_cast<std::size_t> (index)];
        const auto azimuth = definition.azimuthDegrees;
        std::array<float, 2> gains {};
        float amount = 0.0f;
        float spanMilliseconds = 0.0f;
        if (definition.lowFrequency)
            gains = { lfe, lfe };
        else if (std::abs (azimuth) < 10.0f)
            gains = { center, center };
        else if (std::abs (azimuth) <= 40.0f)
            gains = azimuth < 0.0f ? std::array<float, 2> { front, 0.0f }
                                   : std::array<float, 2> { 0.0f, front };
        else if (std::abs (azimuth) <= 120.0f)
        {
            gains = azimuth < 0.0f ? std::array<float, 2> { side, -side }
                                   : std::array<float, 2> { -side, side };
            amount = sideDelay;
            spanMilliseconds = 20.0f;
        }
        else
        {
            gains = azimuth < 0.0f ? std::array<float, 2> { rear, -rear }
                                   : std::array<float, 2> { -rear, rear };
            amount = rearDelay;
            spanMilliseconds = 30.0f;
        }

        upmixGains[static_cast<std::size_t> (index)] = gains;
        velvetMix[static_cast<std::size_t> (index)] = amount;

        // 侧 / 后声道去相关：稀疏随机脉冲（velvet noise）卷积。
        // 幅度谱平直、相位随机，与直达声混合不会形成周期性梳状（纯延时会有）。
        // 旋钮控制的是“扩散量”（相干 ↔ 扩散的混合比例），扩散时间跨度固定。
        auto& taps = velvetTaps[static_cast<std::size_t> (index)];
        taps.clear();
        upmixDelaySamples[static_cast<std::size_t> (index)] = 0;
        if (amount > 0.001f && spanMilliseconds > 0.0f)
        {
            const auto bufferSize = static_cast<int> (upmixDelay[static_cast<std::size_t> (index)].size());
            const auto span = std::clamp (
                static_cast<int> (std::lround (currentSampleRate * spanMilliseconds / 1000.0)),
                1, std::max (1, bufferSize - 2));
            const auto count = std::clamp (
                static_cast<int> (std::lround (currentSampleRate * spanMilliseconds / 1000.0 * 0.08)),
                4, 64);
            std::mt19937 generator (static_cast<std::uint32_t> (index * 7919 + 13007));
            std::uniform_int_distribution<int> delayDistribution (0, span);
            std::uniform_int_distribution<int> signDistribution (0, 1);
            const auto gain = 1.0f / std::sqrt (static_cast<float> (count));
            taps.reserve (static_cast<std::size_t> (count));
            for (int tap = 0; tap < count; ++tap)
                taps.push_back ({ delayDistribution (generator),
                                  signDistribution (generator) == 0 ? -gain : gain });
            upmixDelaySamples[static_cast<std::size_t> (index)] = span;
        }
    }
}

void SpatialMixerPlugin::setStripMuted (int stripIndex, bool muted)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        auto* runtime = runtimeForStrip (stripIndex);
        if (runtime == nullptr)
            return;
        runtime->model.muted = muted;
        updateDecoderLocked();
    }
    notifyChanged();
}

void SpatialMixerPlugin::setInputWidth (float width)
{
    inputWidth.store (clampValue (width, 0.0f, 2.0f));
    notifyChanged();
}

void SpatialMixerPlugin::setOutputWidth (float width)
{
    outputWidth.store (clampValue (width, 0.0f, 2.0f));
    notifyChanged();
}

void SpatialMixerPlugin::setBassGain (float gain)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        bassGain.store (clampValue (gain, 0.0f, 2.0f));
        decoder.setBassGain (bassGain.load());
    }
    notifyChanged();
}

float SpatialMixerPlugin::globalParameterDefault (int index) noexcept
{
    switch (index)
    {
        case globalCrossover:   return 80.0f;
        case globalLfeCutoff:   return 120.0f;
        case globalSideDelay:   return 0.3f;
        case globalRearDelay:   return 0.3f;
        case globalFrontGain:   return 0.7f;
        case globalCenterGain:  return 0.7f;
        case globalLfeGain:     return 0.5f;
        case globalSideGain:    return 0.5f;
        case globalRearGain:    return 0.5f;
        case globalOutputLevel: return 0.6f;
        case globalShelfDb:     return 0.0f;
        case globalPeakDb:      return 0.0f;
        case globalStereoBass:  return 0.5f;
        case globalDryMix:      return 0.0f;
        case globalSubMix:      return 0.4f;
        default:                return 0.0f;
    }
}

float SpatialMixerPlugin::getGlobalParameter (int index) const noexcept
{
    if (index < 0 || index >= globalParameterCount)
        return 0.0f;
    return globalParameters[static_cast<std::size_t> (index)].load();
}

void SpatialMixerPlugin::setGlobalParameter (int index, float value)
{
    if (index < 0 || index >= globalParameterCount)
        return;

    float clamped = value;
    switch (index)
    {
        case globalCrossover:
        case globalLfeCutoff:
            clamped = clampValue (value, 20.0f, 400.0f);
            break;
        case globalSideDelay:
        case globalRearDelay:
            clamped = clampValue (value, 0.0f, 1.0f);
            break;
        case globalOutputLevel:
            clamped = clampValue (value, 0.0f, 4.0f);
            break;
        case globalShelfDb:
        case globalPeakDb:
            clamped = clampValue (value, -12.0f, 12.0f);
            break;
        case globalSubMix:
            clamped = clampValue (value, 0.0f, 1.0f);
            break;
        default:
            clamped = clampValue (value, 0.0f, 2.0f);
            break;
    }

    {
        std::lock_guard<std::mutex> lock (audioMutex);
        auto& parameter = globalParameters[static_cast<std::size_t> (index)];
        parameter.store (clamped);
        if (index == globalCrossover)
            decoder.setCrossover (clamped);
        else if (index == globalLfeCutoff)
            decoder.setLfeCutoff (clamped);
        else if (index == globalOutputLevel)
            decoder.setOutputLevel (clamped);
        else if (index == globalStereoBass)
            decoder.setStereoBassGain (clamped);
        else if (index == globalSubMix)
            decoder.setSubMix (clamped);
        else if (index == globalShelfDb || index == globalPeakDb)
            decoder.setTone (globalParameters[globalShelfDb].load(),
                             globalParameters[globalPeakDb].load());
        else
        {
            updateUpmixLocked();
            if (index == globalSideDelay || index == globalRearDelay)
                updateLatencyLocked();
        }
    }
    notifyChanged();
}

std::wstring SpatialMixerPlugin::setStripSlotPlugin (int stripIndex, int slotIndex,
                                                    const std::wstring& identifier)
{
    if (runtimeForStrip (stripIndex) == nullptr || slotIndex < 0 || slotIndex >= maxSlots)
        return L"无效的轨道或槽位";
    if (preChangeCallback != nullptr)
        preChangeCallback();

    double sampleRate;
    int blockSize;
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        sampleRate = currentSampleRate;
        blockSize = currentBlockSize;
    }
    std::wstring error;
    auto instance = nativevst3::PluginInstance::create (identifier, sampleRate, blockSize, error);
    if (instance == nullptr)
        return error.empty() ? L"创建插件实例失败" : error;

    const auto name = instance->description().name;
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        auto* channel = runtimeForStrip (stripIndex);
        if (channel == nullptr)
            return L"无效的轨道";
        auto& slot = channel->model.plugins[static_cast<std::size_t> (slotIndex)];
        slot.identifier = identifier;
        slot.name = name;
        slot.bypassed = false;
        slot.state.clear();
        channel->plugins[static_cast<std::size_t> (slotIndex)] = std::move (instance);
        updateLatencyLocked();
    }
    notifyChanged();
    return {};
}

void SpatialMixerPlugin::setStripSlotBypassed (int stripIndex, int slotIndex, bool bypassed)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        auto* channel = runtimeForStrip (stripIndex);
        if (channel == nullptr || slotIndex < 0 || slotIndex >= maxSlots)
            return;
        auto& slot = channel->model.plugins[static_cast<std::size_t> (slotIndex)];
        if (slot.identifier.empty())
            return;
        slot.bypassed = bypassed;
        updateLatencyLocked();
    }
    notifyChanged();
}

void SpatialMixerPlugin::clearStripSlotPlugin (int stripIndex, int slotIndex)
{
    if (preChangeCallback != nullptr)
        preChangeCallback();
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        auto* channel = runtimeForStrip (stripIndex);
        if (channel == nullptr || slotIndex < 0 || slotIndex >= maxSlots)
            return;
        channel->plugins[static_cast<std::size_t> (slotIndex)].reset();
        channel->model.plugins[static_cast<std::size_t> (slotIndex)] = {};
        updateLatencyLocked();
    }
    notifyChanged();
}

Steinberg::IPlugView* SpatialMixerPlugin::createStripSlotEditor (int stripIndex, int slotIndex)
{
    std::lock_guard<std::mutex> lock (audioMutex);
    auto* channel = runtimeForStrip (stripIndex);
    if (channel == nullptr || slotIndex < 0 || slotIndex >= maxSlots)
        return nullptr;
    auto& plugin = channel->plugins[static_cast<std::size_t> (slotIndex)];
    return plugin != nullptr ? plugin->createEditor() : nullptr;
}

std::array<float, 2> SpatialMixerPlugin::getStripLevels (int stripIndex) const
{
    std::lock_guard<std::mutex> lock (audioMutex);
    const auto* channel = runtimeForStrip (stripIndex);
    if (channel == nullptr)
        return { 0.0f, 0.0f };
    return { channel->levels[0].load(), channel->levels[1].load() };
}

void SpatialMixerPlugin::setPreChangeCallback (std::function<void()> callback)
{
    preChangeCallback = std::move (callback);
}

Steinberg::tresult PLUGIN_API SpatialMixerPlugin::getState (Steinberg::IBStream* state)
{
    StateWriter writer;
    writer.value<std::uint32_t> (stateMagic);
    writer.value<std::uint32_t> (stateVersion);
    // 字段顺序必须与 setState 的读取顺序完全一致：先通道数与槽数，再全局参数。
    writer.value<std::uint32_t> (static_cast<std::uint32_t> (busCount));
    writer.value<std::uint32_t> (static_cast<std::uint32_t> (maxSlots));
    writer.value<float> (inputWidth.load());
    writer.value<float> (outputWidth.load());
    writer.value<float> (bassGain.load());
    for (int index = 0; index < globalParameterCount; ++index)
        writer.value<float> (globalParameters[static_cast<std::size_t> (index)].load());

    std::lock_guard<std::mutex> lock (audioMutex);
    for (auto& bus : buses)
    {
        writer.value<float> (bus.model.gainDb);
        writer.value<std::uint32_t> (bus.model.muted ? 1u : 0u);
        writer.value<float> (bus.model.pan);
        writer.value<float> (bus.model.stereoWidth);
        writer.value<float> (bus.model.itd);
        writer.value<float> (bus.model.shadow);
        writer.value<float> (bus.model.farLowpass);
        for (int slot = 0; slot < maxSlots; ++slot)
        {
            auto& model = bus.model.plugins[static_cast<std::size_t> (slot)];
            auto& instance = bus.plugins[static_cast<std::size_t> (slot)];
            if (instance != nullptr)
                model.state = instance->getState();
            writer.string (model.identifier);
            writer.string (model.name);
            writer.block (model.state);
            writer.value<std::uint32_t> (model.bypassed ? 1u : 0u);
        }
    }
    // 输入 / 输出轨在文件末尾追加，旧版本读取时保持默认值。
    const auto writeStrip = [&writer] (const ChannelRuntime& strip)
    {
        writer.value<float> (strip.model.gainDb);
        writer.value<std::uint32_t> (strip.model.muted ? 1u : 0u);
        for (int slot = 0; slot < maxSlots; ++slot)
        {
            const auto& model = strip.model.plugins[static_cast<std::size_t> (slot)];
            writer.string (model.identifier);
            writer.string (model.name);
            writer.block (model.state);
            writer.value<std::uint32_t> (model.bypassed ? 1u : 0u);
        }
    };
    for (auto* strip : { &inputStrip, &outputStrip })
    {
        for (int slot = 0; slot < maxSlots; ++slot)
        {
            auto& model = strip->model.plugins[static_cast<std::size_t> (slot)];
            auto& instance = strip->plugins[static_cast<std::size_t> (slot)];
            if (instance != nullptr)
                model.state = instance->getState();
        }
    }
    writeStrip (inputStrip);
    writeStrip (outputStrip);
    return writeStream (state, writer.bytes.data(), writer.bytes.size())
               ? Steinberg::kResultOk : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API SpatialMixerPlugin::setState (Steinberg::IBStream* state)
{
    std::vector<std::uint8_t> bytes;
    if (! readStream (state, bytes))
        return Steinberg::kResultFalse;
    StateReader reader (bytes);
    std::uint32_t magic = 0, version = 0, channelTotal = 0, slotTotal = 0;
    if (! reader.value (magic) || ! reader.value (version) || magic != stateMagic
        || version < minimumStateVersion || version > stateVersion)
        return Steinberg::kResultFalse;

    float inputWidthValue = 1.0f;
    float outputWidthValue = 1.0f;
    float bassValue = 1.0f;
    if (! reader.value (channelTotal) || ! reader.value (slotTotal))
        return Steinberg::kResultFalse;
    bool legacyLayout = false;
    std::uint32_t savedBusCount = 0;
    if ((channelTotal == static_cast<std::uint32_t> (busCount)
         || channelTotal == previousBusCount
         || channelTotal == static_cast<std::uint32_t> (channelCount))
        && slotTotal == static_cast<std::uint32_t> (maxSlots))
    {
        // 版本 9 及更早写出的是 8 条音箱轨，需要按旧布局读取后合并；
        // 版本 10~11 写出 5 条总线（没有次低音），版本 12 起 6 条。
        legacyLayout = channelTotal == static_cast<std::uint32_t> (channelCount);
        savedBusCount = channelTotal;
        if (version >= 2 && ! reader.value (inputWidthValue))
            return Steinberg::kResultFalse;
        if (version >= 3 && ! reader.value (outputWidthValue))
            return Steinberg::kResultFalse;
        if (version >= 5 && ! reader.value (bassValue))
            return Steinberg::kResultFalse;
    }
    else
    {
        // 兼容旧版 6 写出的状态：三个全局参数排在通道数 / 槽数之前。
        std::memcpy (&inputWidthValue, &channelTotal, sizeof (inputWidthValue));
        std::memcpy (&outputWidthValue, &slotTotal, sizeof (outputWidthValue));
        if (! reader.value (bassValue)
            || ! reader.value (channelTotal) || ! reader.value (slotTotal)
            || (channelTotal != static_cast<std::uint32_t> (channelCount)
                && channelTotal != previousBusCount
                && channelTotal != static_cast<std::uint32_t> (busCount))
            || slotTotal != static_cast<std::uint32_t> (maxSlots))
            return Steinberg::kResultFalse;
        legacyLayout = channelTotal == static_cast<std::uint32_t> (channelCount);
        savedBusCount = channelTotal;
    }
    inputWidthValue = clampValue (inputWidthValue, 0.0f, 2.0f);
    outputWidthValue = clampValue (outputWidthValue, 0.0f, 2.0f);
    bassValue = clampValue (bassValue, 0.0f, 2.0f);

    // 版本 7 起保存 12 个全局参数；旧版本保持默认值。
    std::array<float, globalParameterCount> globalValues {};
    for (int index = 0; index < globalParameterCount; ++index)
        globalValues[static_cast<std::size_t> (index)] = globalParameterDefault (index);
    if (version >= 7)
    {
        // 版本 7：12 个全局参数；版本 8 追加立体声低频量感；版本 9 追加直达声；
        // 版本 11 追加次谐波混合量，旧版本保持默认值。
        const auto count = version >= 11 ? globalParameterCount
                          : version >= 9  ? globalParameterCount - 1
                          : version >= 8  ? globalParameterCount - 2
                                          : globalParameterCount - 3;
        for (int index = 0; index < count; ++index)
        {
            if (! reader.value (globalValues[static_cast<std::size_t> (index)]))
                return Steinberg::kResultFalse;
        }
    }

    std::array<ChannelState, busCount> models;
    std::array<ChannelState, channelCount> legacyModels;
    auto* recordModels = legacyLayout ? legacyModels.data() : models.data();
    const auto recordCount = legacyLayout ? channelCount : static_cast<int> (savedBusCount);
    for (int recordIndex = 0; recordIndex < recordCount; ++recordIndex)
    {
        auto& model = recordModels[recordIndex];
        std::uint32_t muted = 0;
        if (! reader.value (model.gainDb) || ! reader.value (muted))
            return Steinberg::kResultFalse;
        model.gainDb = clampValue (model.gainDb, minimumGainDb, maximumGainDb);
        model.muted = muted != 0;
        if (version >= 3)
        {
            if (! reader.value (model.pan) || ! reader.value (model.stereoWidth))
                return Steinberg::kResultFalse;
            model.pan = clampValue (model.pan, -1.0f, 1.0f);
            model.stereoWidth = clampValue (model.stereoWidth, 0.0f, 2.0f);
        }
        if (version >= 4)
        {
            if (! reader.value (model.itd) || ! reader.value (model.shadow)
                || ! reader.value (model.farLowpass))
                return Steinberg::kResultFalse;
            model.itd = clampValue (model.itd, 0.0f, 2.0f);
            model.shadow = clampValue (model.shadow, 0.0f, 2.0f);
            model.farLowpass = clampValue (model.farLowpass, 0.0f, 2.0f);
        }
        for (int slot = 0; slot < maxSlots; ++slot)
        {
            auto& plugin = model.plugins[static_cast<std::size_t> (slot)];
            std::uint32_t bypassed = 0;
            if (! reader.string (plugin.identifier) || ! reader.string (plugin.name)
                || ! reader.block (plugin.state) || ! reader.value (bypassed))
                return Steinberg::kResultFalse;
            plugin.bypassed = bypassed != 0;
        }
    }

    if (legacyLayout)
    {
        // 8 条音箱轨合并成 5 条总线：成对轨道的插件链无法平移，插件设置直接丢弃，
        // 推子 / 静音 / 双耳强度按两只音箱合并过来。
        for (int index = 0; index < busCount; ++index)
        {
            const auto& definition = busLayout()[static_cast<std::size_t> (index)];
            // 次低音总线在旧版本里不存在，保持默认值。
            if (definition.speakerLeft < 0 || definition.speakerRight < 0)
                continue;
            const auto& left = legacyModels[static_cast<std::size_t> (definition.speakerLeft)];
            const auto& right = legacyModels[static_cast<std::size_t> (definition.speakerRight)];
            auto& model = models[static_cast<std::size_t> (index)];
            model.gainDb = 0.5f * (left.gainDb + right.gainDb);
            model.muted = left.muted && right.muted;
            model.itd = left.itd;
            model.shadow = left.shadow;
            model.farLowpass = left.farLowpass;
        }
    }

    // 版本 6 起在末尾追加输入 / 输出轨。
    ChannelState inputModel;
    ChannelState outputModel;
    if (version >= 6)
    {
        const auto readStrip = [&reader] (ChannelState& model)
        {
            std::uint32_t muted = 0;
            if (! reader.value (model.gainDb) || ! reader.value (muted))
                return false;
            model.gainDb = clampValue (model.gainDb, minimumGainDb, maximumGainDb);
            model.muted = muted != 0;
            for (int slot = 0; slot < maxSlots; ++slot)
            {
                auto& plugin = model.plugins[static_cast<std::size_t> (slot)];
                std::uint32_t bypassed = 0;
                if (! reader.string (plugin.identifier) || ! reader.string (plugin.name)
                    || ! reader.block (plugin.state) || ! reader.value (bypassed))
                    return false;
                plugin.bypassed = bypassed != 0;
            }
            return true;
        };
        if (! readStrip (inputModel) || ! readStrip (outputModel))
            return Steinberg::kResultFalse;
    }

    if (preChangeCallback != nullptr)
        preChangeCallback();

    double sampleRate;
    int blockSize;
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        sampleRate = currentSampleRate;
        blockSize = currentBlockSize;
    }

    std::array<std::array<std::unique_ptr<nativevst3::PluginInstance>, maxSlots>, busCount>
        replacements;
    std::array<std::unique_ptr<nativevst3::PluginInstance>, maxSlots> inputReplacements;
    std::array<std::unique_ptr<nativevst3::PluginInstance>, maxSlots> outputReplacements;
    auto buildReplacements = [] (const ChannelState& model,
                                 std::array<std::unique_ptr<nativevst3::PluginInstance>,
                                            maxSlots>& destination,
                                 double sampleRate, int blockSize)
    {
        for (int slot = 0; slot < maxSlots; ++slot)
        {
            const auto& slotState = model.plugins[static_cast<std::size_t> (slot)];
            if (slotState.identifier.empty())
                continue;
            std::wstring error;
            auto instance = nativevst3::PluginInstance::create (slotState.identifier,
                                                                sampleRate, blockSize, error);
            if (instance == nullptr)
                continue;
            if (! slotState.state.empty())
                instance->setState (slotState.state);
            destination[static_cast<std::size_t> (slot)] = std::move (instance);
        }
    };
    for (int busIndex = 0; busIndex < busCount; ++busIndex)
        buildReplacements (models[static_cast<std::size_t> (busIndex)],
                           replacements[static_cast<std::size_t> (busIndex)],
                           sampleRate, blockSize);
    buildReplacements (inputModel, inputReplacements, sampleRate, blockSize);
    buildReplacements (outputModel, outputReplacements, sampleRate, blockSize);

    {
        std::lock_guard<std::mutex> lock (audioMutex);
        for (int busIndex = 0; busIndex < busCount; ++busIndex)
        {
            auto& bus = buses[static_cast<std::size_t> (busIndex)];
            bus.model = models[static_cast<std::size_t> (busIndex)];
            bus.plugins = std::move (replacements[static_cast<std::size_t> (busIndex)]);
        }
        inputStrip.model = inputModel;
        inputStrip.plugins = std::move (inputReplacements);
        outputStrip.model = outputModel;
        outputStrip.plugins = std::move (outputReplacements);
        inputWidth.store (inputWidthValue);
        outputWidth.store (outputWidthValue);
        bassGain.store (bassValue);
        for (int index = 0; index < globalParameterCount; ++index)
            globalParameters[static_cast<std::size_t> (index)].store (
                globalValues[static_cast<std::size_t> (index)]);
        smoothedInputWidth = inputWidthValue;
        smoothedOutputWidth = outputWidthValue;
        updateUpmixLocked();
        updateDecoderLocked();
        updateLatencyLocked();
    }
    notifyChanged();
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SpatialMixerPlugin::setComponentState (Steinberg::IBStream* state)
{
    return setState (state);
}

Steinberg::tresult PLUGIN_API SpatialMixerPlugin::setComponentHandler (
    Steinberg::Vst::IComponentHandler* handler)
{
    componentHandler = handler;
    return Steinberg::kResultTrue;
}

Steinberg::IPlugView* PLUGIN_API SpatialMixerPlugin::createView (Steinberg::FIDString name)
{
    if (name == nullptr || std::strcmp (name, Steinberg::Vst::ViewType::kEditor) != 0)
        return nullptr;
    return new SpatialMixerView (*this);
}

Steinberg::tresult PLUGIN_API SpatialMixerFactory::queryInterface (const Steinberg::TUID iid,
                                                                   void** obj)
{
    if (obj == nullptr)
        return Steinberg::kInvalidArgument;
    const auto requested = Steinberg::FUID::fromTUID (iid);
    if (requested == Steinberg::FUnknown::iid || requested == Steinberg::IPluginFactory::iid)
    {
        *obj = static_cast<Steinberg::IPluginFactory*> (this);
        addRef();
        return Steinberg::kResultOk;
    }
    *obj = nullptr;
    return Steinberg::kNoInterface;
}

Steinberg::tresult PLUGIN_API SpatialMixerFactory::getFactoryInfo (Steinberg::PFactoryInfo* info)
{
    if (info == nullptr)
        return Steinberg::kInvalidArgument;
    std::memset (info, 0, sizeof (*info));
    std::strncpy (info->vendor, "MiniMixer", Steinberg::PFactoryInfo::kNameSize - 1);
    info->flags = Steinberg::PFactoryInfo::kUnicode;
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SpatialMixerFactory::getClassInfo (Steinberg::int32 index,
                                                                 Steinberg::PClassInfo* info)
{
    if (index != 0 || info == nullptr)
        return Steinberg::kInvalidArgument;
    std::memset (info, 0, sizeof (*info));
    std::memcpy (info->cid, spatialMixerClassId, sizeof (info->cid));
    info->cardinality = Steinberg::PClassInfo::kManyInstances;
    std::strncpy (info->category, kVstAudioEffectClass, Steinberg::PClassInfo::kCategorySize - 1);
    std::strncpy (info->name, "Spatial Mixer", Steinberg::PClassInfo::kNameSize - 1);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SpatialMixerFactory::createInstance (Steinberg::FIDString cid,
                                                                   Steinberg::FIDString iid,
                                                                   void** obj)
{
    if (cid == nullptr || iid == nullptr || obj == nullptr)
        return Steinberg::kInvalidArgument;
    if (std::memcmp (cid, spatialMixerClassId, sizeof (Steinberg::TUID)) != 0)
        return Steinberg::kNoInterface;
    auto* plugin = new SpatialMixerPlugin();
    const auto result = plugin->queryInterface (iid, obj);
    plugin->release();
    return result;
}

} // namespace spatial
} // namespace minimixer

namespace Steinberg
{
DEF_CLASS_IID (IPlugView)
DEF_CLASS_IID (IPlugFrame)
}

namespace
{
minimixer::spatial::SpatialMixerFactory globalSpatialMixerFactory;
}

extern "C"
{
SMTG_EXPORT_SYMBOL Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory()
{
    return &globalSpatialMixerFactory;
}

SMTG_EXPORT_SYMBOL bool InitDll() { return true; }
SMTG_EXPORT_SYMBOL bool ExitDll() { return true; }
}
