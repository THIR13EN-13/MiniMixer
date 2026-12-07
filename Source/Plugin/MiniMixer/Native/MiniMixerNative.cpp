#include "MiniMixerNative.h"
#include "MiniMixerView.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugview.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <windows.h>

namespace minimixer
{
namespace mm
{

const Steinberg::TUID miniMixerClassId = INLINE_UID (
    0x4D4D5831, 0x4E617469, 0x76654D69, 0x78657231);

namespace
{
constexpr std::uint32_t stateMagic = 0x33584D4Du; // MMX3
constexpr std::uint32_t stateVersion = 2;
constexpr std::size_t maximumStateBytes = 512u * 1024u * 1024u;

float clampValue (float value, float low, float high) noexcept
{
    return value < low ? low : (value > high ? high : value);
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
        const auto chunk = static_cast<Steinberg::int32> (
            std::min<std::size_t> (size, 1024u * 1024u));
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

MiniMixerPlugin::MiniMixerPlugin()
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
    tracks.push_back (makeTrack (0));
    allocateBuffersLocked();
    rebuildRoutingLocked();
}

MiniMixerPlugin::~MiniMixerPlugin()
{
    std::lock_guard<std::mutex> lock (audioMutex);
    tracks.clear();
}

Steinberg::tresult PLUGIN_API MiniMixerPlugin::initialize (Steinberg::FUnknown* context)
{
    return Component::initialize (context);
}

Steinberg::tresult PLUGIN_API MiniMixerPlugin::terminate()
{
    preChangeCallback = nullptr;
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        tracks.clear();
    }
    return Component::terminate();
}

Steinberg::tresult PLUGIN_API MiniMixerPlugin::setBusArrangements (
    Steinberg::Vst::SpeakerArrangement* inputs, Steinberg::int32 numIns,
    Steinberg::Vst::SpeakerArrangement* outputs, Steinberg::int32 numOuts)
{
    if (inputs == nullptr || outputs == nullptr || numIns != 1 || numOuts != 1)
        return Steinberg::kResultFalse;
    return inputs[0] == Steinberg::Vst::SpeakerArr::kStereo
               && outputs[0] == Steinberg::Vst::SpeakerArr::kStereo
           ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API MiniMixerPlugin::getBusArrangement (
    Steinberg::Vst::BusDirection dir, Steinberg::int32 index,
    Steinberg::Vst::SpeakerArrangement& arr)
{
    if (index != 0)
        return Steinberg::kInvalidArgument;
    arr = (dir == Steinberg::Vst::kInput || dir == Steinberg::Vst::kOutput)
              ? Steinberg::Vst::SpeakerArr::kStereo : Steinberg::Vst::SpeakerArr::kEmpty;
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API MiniMixerPlugin::canProcessSampleSize (Steinberg::int32 symbolicSampleSize)
{
    return symbolicSampleSize == Steinberg::Vst::kSample32 ? Steinberg::kResultTrue
                                                           : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API MiniMixerPlugin::setupProcessing (Steinberg::Vst::ProcessSetup& setup)
{
    if (setup.symbolicSampleSize != Steinberg::Vst::kSample32)
        return Steinberg::kResultFalse;

    const auto sampleRate = setup.sampleRate > 1.0 ? setup.sampleRate : 44100.0;
    const auto blockSize = std::max (1, setup.maxSamplesPerBlock);
    rebuildPluginsForConfiguration (sampleRate, blockSize);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API MiniMixerPlugin::setProcessing (Steinberg::TBool state)
{
    processing.store (state != 0);
    return Steinberg::kResultOk;
}

MiniMixerPlugin::TrackRuntime MiniMixerPlugin::makeTrack (int index) const
{
    TrackRuntime track;
    track.model.name = L"轨道 " + std::to_wstring (index + 1);
    return track;
}

void MiniMixerPlugin::allocateBuffersLocked()
{
    for (auto& copy : hostInputCopies)
        copy.assign (static_cast<std::size_t> (currentBlockSize), 0.0f);
    for (auto& track : tracks)
        for (int channel = 0; channel < 2; ++channel)
        {
            track.buffer[channel].assign (static_cast<std::size_t> (currentBlockSize), 0.0f);
            track.scratch[channel].assign (static_cast<std::size_t> (currentBlockSize), 0.0f);
        }
}

void MiniMixerPlugin::rebuildRoutingLocked()
{
    processingOrder.clear();
    std::vector<int> marks (tracks.size(), 0);

    std::function<void (int)> visit = [&] (int index)
    {
        if (index < 0 || index >= static_cast<int> (tracks.size()) || marks[index] == 2)
            return;
        if (marks[index] == 1)
            return;
        marks[index] = 1;
        const auto source = tracks[static_cast<std::size_t> (index)].model.inputTrack;
        if (source >= 0 && source != index)
            visit (source);
        marks[index] = 2;
        processingOrder.push_back (index);
    };

    for (int index = 0; index < static_cast<int> (tracks.size()); ++index)
        visit (index);
}

void MiniMixerPlugin::rebuildPluginsForConfiguration (double sampleRate, int maximumBlockSize)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        const bool buffersReady = ! tracks.empty()
            && static_cast<int> (tracks.front().buffer[0].size()) >= maximumBlockSize;
        if (std::abs (currentSampleRate - sampleRate) < 0.001
            && currentBlockSize == maximumBlockSize && buffersReady)
            return;
    }

    if (preChangeCallback != nullptr)
        preChangeCallback();

    std::vector<TrackState> models;
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        models.reserve (tracks.size());
        for (auto& track : tracks)
        {
            for (int slot = 0; slot < maxSlots; ++slot)
                if (track.plugins[static_cast<std::size_t> (slot)] != nullptr)
                    track.model.plugins[static_cast<std::size_t> (slot)].state
                        = track.plugins[static_cast<std::size_t> (slot)]->getState();
            models.push_back (track.model);
        }
    }

    std::vector<TrackRuntime> replacements;
    replacements.reserve (models.size());
    for (const auto& model : models)
    {
        TrackRuntime track;
        track.model = model;
        for (int slot = 0; slot < maxSlots; ++slot)
        {
            auto& slotState = track.model.plugins[static_cast<std::size_t> (slot)];
            if (slotState.identifier.empty())
                continue;
            std::wstring error;
            auto instance = nativevst3::PluginInstance::create (slotState.identifier, sampleRate,
                                                                maximumBlockSize, error);
            if (instance != nullptr)
            {
                if (! slotState.state.empty())
                    instance->setState (slotState.state);
                track.plugins[static_cast<std::size_t> (slot)] = std::move (instance);
            }
        }
        replacements.push_back (std::move (track));
    }

    std::lock_guard<std::mutex> lock (audioMutex);
    currentSampleRate = sampleRate;
    currentBlockSize = maximumBlockSize;
    tracks = std::move (replacements);
    allocateBuffersLocked();
    rebuildRoutingLocked();
    notifyChanged();
}

void MiniMixerPlugin::processChunk (const float* const* inputs, float* const* outputs,
                                    Steinberg::int32 numSamples)
{
    std::unique_lock<std::mutex> lock (audioMutex, std::try_to_lock);
    if (! lock.owns_lock())
    {
        std::fill (outputs[0], outputs[0] + numSamples, 0.0f);
        std::fill (outputs[1], outputs[1] + numSamples, 0.0f);
        return;
    }

    const float* safeInputs[2] = { inputs != nullptr ? inputs[0] : nullptr,
                                   inputs != nullptr ? inputs[1] : nullptr };
    for (int channel = 0; channel < 2; ++channel)
    {
        if (safeInputs[channel] == nullptr
            || (safeInputs[channel] != outputs[0] && safeInputs[channel] != outputs[1]))
            continue;
        auto& copy = hostInputCopies[static_cast<std::size_t> (channel)];
        if (copy.size() < static_cast<std::size_t> (numSamples))
        {
            std::fill (outputs[0], outputs[0] + numSamples, 0.0f);
            std::fill (outputs[1], outputs[1] + numSamples, 0.0f);
            return;
        }
        std::copy (safeInputs[channel], safeInputs[channel] + numSamples, copy.begin());
        safeInputs[channel] = copy.data();
    }

    std::fill (outputs[0], outputs[0] + numSamples, 0.0f);
    std::fill (outputs[1], outputs[1] + numSamples, 0.0f);

    for (const auto trackIndex : processingOrder)
    {
        if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size()))
            continue;
        auto& track = tracks[static_cast<std::size_t> (trackIndex)];
        const auto sourceIndex = track.model.inputTrack;
        const float* sourceLeft = safeInputs[0];
        const float* sourceRight = safeInputs[1];
        if (sourceIndex >= 0 && sourceIndex < static_cast<int> (tracks.size()))
        {
            sourceLeft = tracks[static_cast<std::size_t> (sourceIndex)].buffer[0].data();
            sourceRight = tracks[static_cast<std::size_t> (sourceIndex)].buffer[1].data();
        }

        for (int channel = 0; channel < 2; ++channel)
        {
            const auto* source = channel == 0 ? sourceLeft : sourceRight;
            if (source != nullptr)
                std::copy (source, source + numSamples, track.buffer[channel].data());
            else
                std::fill (track.buffer[channel].begin(),
                           track.buffer[channel].begin() + numSamples, 0.0f);
        }

        for (int slot = 0; slot < maxSlots; ++slot)
        {
            auto& plugin = track.plugins[static_cast<std::size_t> (slot)];
            if (plugin == nullptr || track.model.plugins[static_cast<std::size_t> (slot)].bypassed)
                continue;
            const float* pluginInputs[2] = { track.buffer[0].data(), track.buffer[1].data() };
            float* pluginOutputs[2] = { track.scratch[0].data(), track.scratch[1].data() };
            if (! plugin->process (pluginInputs, pluginOutputs, numSamples))
                for (int channel = 0; channel < 2; ++channel)
                    std::copy (track.buffer[channel].data(), track.buffer[channel].data() + numSamples,
                               track.scratch[channel].data());
            track.buffer.swap (track.scratch);
        }

        const auto gain = track.model.gainDb <= -59.9f ? 0.0f
            : std::pow (10.0f, track.model.gainDb * 0.05f);
        const auto pan = clampValue (track.model.pan, -1.0f, 1.0f);
        const auto leftPan = pan <= 0.0f ? 1.0f : 1.0f - pan;
        const auto rightPan = pan >= 0.0f ? 1.0f : 1.0f + pan;
        const float gains[2] = { track.model.muted ? 0.0f : gain * leftPan,
                                 track.model.muted ? 0.0f : gain * rightPan };

        for (int channel = 0; channel < 2; ++channel)
        {
            float peak = 0.0f;
            for (Steinberg::int32 sample = 0; sample < numSamples; ++sample)
            {
                const auto value = track.buffer[channel][static_cast<std::size_t> (sample)] * gains[channel];
                track.buffer[channel][static_cast<std::size_t> (sample)] = value;
                outputs[channel][sample] += value;
                peak = std::max (peak, std::abs (value));
            }
            const auto previous = track.levels[channel].load() * 0.88f;
            track.levels[channel].store (std::max (peak, previous));
        }
    }
}

Steinberg::tresult PLUGIN_API MiniMixerPlugin::process (Steinberg::Vst::ProcessData& data)
{
    if (data.numSamples <= 0)
        return Steinberg::kResultOk;
    if (data.numOutputs < 1 || data.outputs == nullptr || data.outputs[0].numChannels < 2
        || data.outputs[0].channelBuffers32 == nullptr)
        return Steinberg::kResultFalse;

    auto& outputBus = data.outputs[0];
    outputBus.silenceFlags = 0;
    const float* const* hostInputs = nullptr;
    const float* inputPointers[2] = { nullptr, nullptr };
    if (data.numInputs > 0 && data.inputs != nullptr && data.inputs[0].numChannels >= 2
        && data.inputs[0].channelBuffers32 != nullptr)
    {
        inputPointers[0] = data.inputs[0].channelBuffers32[0];
        inputPointers[1] = data.inputs[0].channelBuffers32[1];
        hostInputs = inputPointers;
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
        processChunk (hostInputs != nullptr ? chunkInputs : nullptr, chunkOutputs, count);
        offset += count;
    }
    return Steinberg::kResultOk;
}

int MiniMixerPlugin::getNumTracks() const
{
    std::lock_guard<std::mutex> lock (audioMutex);
    return static_cast<int> (tracks.size());
}

MiniMixerPlugin::TrackState MiniMixerPlugin::getTrackState (int trackIndex,
                                                            bool includePluginStates) const
{
    std::lock_guard<std::mutex> lock (audioMutex);
    if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size()))
        return {};
    const auto& source = tracks[static_cast<std::size_t> (trackIndex)].model;
    if (includePluginStates)
        return source;
    TrackState result;
    result.name = source.name;
    result.inputTrack = source.inputTrack;
    result.gainDb = source.gainDb;
    result.pan = source.pan;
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

void MiniMixerPlugin::setTrackName (int trackIndex, const std::wstring& name)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size()))
            return;
        tracks[static_cast<std::size_t> (trackIndex)].model.name = name;
    }
    notifyChanged();
}

void MiniMixerPlugin::setTrackInput (int trackIndex, int inputTrack)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size()))
            return;
        if (inputTrack >= static_cast<int> (tracks.size()) || inputTrack == trackIndex)
            inputTrack = -1;

        int source = inputTrack;
        int guard = 0;
        while (source >= 0 && guard++ <= maxTracks)
        {
            if (source == trackIndex)
                return;
            if (source >= static_cast<int> (tracks.size()))
                break;
            source = tracks[static_cast<std::size_t> (source)].model.inputTrack;
        }

        tracks[static_cast<std::size_t> (trackIndex)].model.inputTrack = inputTrack;
        rebuildRoutingLocked();
    }
    notifyChanged();
}

void MiniMixerPlugin::setTrackGainDb (int trackIndex, float db)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size()))
            return;
        tracks[static_cast<std::size_t> (trackIndex)].model.gainDb = clampValue (db, -60.0f, 12.0f);
    }
    notifyChanged();
}

void MiniMixerPlugin::setTrackPan (int trackIndex, float pan)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size()))
            return;
        tracks[static_cast<std::size_t> (trackIndex)].model.pan = clampValue (pan, -1.0f, 1.0f);
    }
    notifyChanged();
}

void MiniMixerPlugin::setTrackMuted (int trackIndex, bool muted)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size()))
            return;
        tracks[static_cast<std::size_t> (trackIndex)].model.muted = muted;
    }
    notifyChanged();
}

int MiniMixerPlugin::addTrack()
{
    int result = -1;
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        if (tracks.size() >= static_cast<std::size_t> (maxTracks))
            return -1;
        result = static_cast<int> (tracks.size());
        tracks.push_back (makeTrack (result));
        tracks.back().buffer[0].assign (static_cast<std::size_t> (currentBlockSize), 0.0f);
        tracks.back().buffer[1].assign (static_cast<std::size_t> (currentBlockSize), 0.0f);
        tracks.back().scratch[0].assign (static_cast<std::size_t> (currentBlockSize), 0.0f);
        tracks.back().scratch[1].assign (static_cast<std::size_t> (currentBlockSize), 0.0f);
        rebuildRoutingLocked();
    }
    notifyChanged();
    return result;
}

void MiniMixerPlugin::removeTrack (int trackIndex)
{
    if (preChangeCallback != nullptr)
        preChangeCallback();
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size()) || tracks.size() <= 1)
            return;
        tracks.erase (tracks.begin() + trackIndex);
        for (auto& track : tracks)
        {
            if (track.model.inputTrack == trackIndex)
                track.model.inputTrack = -1;
            else if (track.model.inputTrack > trackIndex)
                --track.model.inputTrack;
        }
        rebuildRoutingLocked();
    }
    notifyChanged();
}

bool MiniMixerPlugin::wouldCreateFeedback (int trackIndex, int inputTrack) const
{
    std::lock_guard<std::mutex> lock (audioMutex);
    int source = inputTrack;
    int guard = 0;
    while (source >= 0 && guard++ <= maxTracks)
    {
        if (source == trackIndex)
            return true;
        if (source >= static_cast<int> (tracks.size()))
            return false;
        source = tracks[static_cast<std::size_t> (source)].model.inputTrack;
    }
    return false;
}

std::wstring MiniMixerPlugin::setSlotPlugin (int trackIndex, int slotIndex,
                                            const std::wstring& identifier)
{
    if (trackIndex < 0 || trackIndex >= getNumTracks() || slotIndex < 0 || slotIndex >= maxSlots)
        return L"无效的槽位";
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
        if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size()))
            return L"无效的轨道";
        auto& track = tracks[static_cast<std::size_t> (trackIndex)];
        auto& slot = track.model.plugins[static_cast<std::size_t> (slotIndex)];
        slot.identifier = identifier;
        slot.name = name;
        slot.bypassed = false;
        slot.state.clear();
        track.plugins[static_cast<std::size_t> (slotIndex)] = std::move (instance);
    }
    notifyChanged();
    return {};
}

void MiniMixerPlugin::setSlotBypassed (int trackIndex, int slotIndex, bool bypassed)
{
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size())
            || slotIndex < 0 || slotIndex >= maxSlots)
            return;
        auto& slot = tracks[static_cast<std::size_t> (trackIndex)]
                         .model.plugins[static_cast<std::size_t> (slotIndex)];
        if (slot.identifier.empty())
            return;
        slot.bypassed = bypassed;
    }
    notifyChanged();
}

void MiniMixerPlugin::clearSlotPlugin (int trackIndex, int slotIndex)
{
    if (preChangeCallback != nullptr)
        preChangeCallback();
    {
        std::lock_guard<std::mutex> lock (audioMutex);
        if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size())
            || slotIndex < 0 || slotIndex >= maxSlots)
            return;
        auto& track = tracks[static_cast<std::size_t> (trackIndex)];
        track.plugins[static_cast<std::size_t> (slotIndex)].reset();
        track.model.plugins[static_cast<std::size_t> (slotIndex)] = {};
    }
    notifyChanged();
}

Steinberg::IPlugView* MiniMixerPlugin::createSlotEditor (int trackIndex, int slotIndex)
{
    std::lock_guard<std::mutex> lock (audioMutex);
    if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size())
        || slotIndex < 0 || slotIndex >= maxSlots)
        return nullptr;
    auto& plugin = tracks[static_cast<std::size_t> (trackIndex)]
                       .plugins[static_cast<std::size_t> (slotIndex)];
    return plugin != nullptr ? plugin->createEditor() : nullptr;
}

std::array<float, 2> MiniMixerPlugin::getTrackLevels (int trackIndex) const
{
    std::lock_guard<std::mutex> lock (audioMutex);
    if (trackIndex < 0 || trackIndex >= static_cast<int> (tracks.size()))
        return { 0.0f, 0.0f };
    const auto& track = tracks[static_cast<std::size_t> (trackIndex)];
    return { track.levels[0].load(), track.levels[1].load() };
}

void MiniMixerPlugin::setPreChangeCallback (std::function<void()> callback)
{
    preChangeCallback = std::move (callback);
}

Steinberg::tresult PLUGIN_API MiniMixerPlugin::getState (Steinberg::IBStream* state)
{
    StateWriter writer;
    writer.value<std::uint32_t> (stateMagic);
    writer.value<std::uint32_t> (stateVersion);

    std::lock_guard<std::mutex> lock (audioMutex);
    writer.value<std::uint32_t> (static_cast<std::uint32_t> (tracks.size()));
    for (auto& track : tracks)
    {
        writer.string (track.model.name);
        writer.value<std::int32_t> (track.model.inputTrack);
        writer.value<float> (track.model.gainDb);
        writer.value<float> (track.model.pan);
        writer.value<std::uint32_t> (track.model.muted ? 1u : 0u);
        writer.value<std::uint32_t> (maxSlots);
        for (int slot = 0; slot < maxSlots; ++slot)
        {
            auto& model = track.model.plugins[static_cast<std::size_t> (slot)];
            auto& instance = track.plugins[static_cast<std::size_t> (slot)];
            if (instance != nullptr)
                model.state = instance->getState();
            writer.string (model.identifier);
            writer.string (model.name);
            writer.block (model.state);
            writer.value<std::uint32_t> (model.bypassed ? 1u : 0u);
        }
    }
    return writeStream (state, writer.bytes.data(), writer.bytes.size())
               ? Steinberg::kResultOk : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API MiniMixerPlugin::setState (Steinberg::IBStream* state)
{
    std::vector<std::uint8_t> bytes;
    if (! readStream (state, bytes))
        return Steinberg::kResultFalse;
    StateReader reader (bytes);
    std::uint32_t magic = 0, version = 0, trackCount = 0;
    if (! reader.value (magic) || ! reader.value (version) || ! reader.value (trackCount)
        || magic != stateMagic || (version != 1 && version != stateVersion) || trackCount > maxTracks)
        return Steinberg::kResultFalse;

    std::vector<TrackState> models;
    models.reserve (trackCount);
    for (std::uint32_t trackIndex = 0; trackIndex < trackCount; ++trackIndex)
    {
        TrackState model;
        std::int32_t input = -1;
        std::uint32_t muted = 0, slotCount = 0;
        if (! reader.string (model.name) || ! reader.value (input)
            || ! reader.value (model.gainDb) || ! reader.value (model.pan)
            || ! reader.value (muted) || ! reader.value (slotCount) || slotCount > maxSlots)
            return Steinberg::kResultFalse;
        model.inputTrack = input;
        model.muted = muted != 0;
        model.gainDb = clampValue (model.gainDb, -60.0f, 12.0f);
        model.pan = clampValue (model.pan, -1.0f, 1.0f);
        for (std::uint32_t slot = 0; slot < slotCount; ++slot)
        {
            InnerPluginState plugin;
            std::uint32_t bypassed = 0;
            if (! reader.string (plugin.identifier) || ! reader.string (plugin.name)
                || ! reader.block (plugin.state)
                || (version >= 2 && ! reader.value (bypassed)))
                return Steinberg::kResultFalse;
            plugin.bypassed = bypassed != 0;
            model.plugins[static_cast<std::size_t> (slot)] = std::move (plugin);
        }
        if (model.name.empty())
            model.name = L"轨道 " + std::to_wstring (trackIndex + 1);
        if (model.inputTrack >= static_cast<int> (trackCount)
            || model.inputTrack == static_cast<int> (trackIndex))
            model.inputTrack = -1;
        models.push_back (std::move (model));
    }
    if (models.empty())
    {
        TrackState fallback;
        fallback.name = L"轨道 1";
        models.push_back (std::move (fallback));
    }

    for (int index = 0; index < static_cast<int> (models.size()); ++index)
    {
        int source = models[static_cast<std::size_t> (index)].inputTrack;
        int guard = 0;
        while (source >= 0 && guard++ <= maxTracks)
        {
            if (source == index)
            {
                models[static_cast<std::size_t> (index)].inputTrack = -1;
                break;
            }
            if (source >= static_cast<int> (models.size()))
                break;
            source = models[static_cast<std::size_t> (source)].inputTrack;
        }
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
    std::vector<TrackRuntime> replacements;
    replacements.reserve (models.size());
    for (const auto& model : models)
    {
        TrackRuntime track;
        track.model = model;
        for (int slot = 0; slot < maxSlots; ++slot)
        {
            const auto& slotState = track.model.plugins[static_cast<std::size_t> (slot)];
            if (slotState.identifier.empty())
                continue;
            std::wstring error;
            auto instance = nativevst3::PluginInstance::create (slotState.identifier,
                                                                sampleRate, blockSize, error);
            if (instance != nullptr)
            {
                if (! slotState.state.empty())
                    instance->setState (slotState.state);
                track.plugins[static_cast<std::size_t> (slot)] = std::move (instance);
            }
        }
        replacements.push_back (std::move (track));
    }

    {
        std::lock_guard<std::mutex> lock (audioMutex);
        tracks = std::move (replacements);
        allocateBuffersLocked();
        rebuildRoutingLocked();
    }
    notifyChanged();
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API MiniMixerPlugin::setComponentState (Steinberg::IBStream* state)
{
    return setState (state);
}

Steinberg::tresult PLUGIN_API MiniMixerPlugin::setComponentHandler (
    Steinberg::Vst::IComponentHandler* handler)
{
    componentHandler = handler;
    return Steinberg::kResultTrue;
}

Steinberg::IPlugView* PLUGIN_API MiniMixerPlugin::createView (Steinberg::FIDString name)
{
    if (name == nullptr || std::strcmp (name, Steinberg::Vst::ViewType::kEditor) != 0)
        return nullptr;
    return new MiniMixerView (*this);
}

Steinberg::tresult PLUGIN_API MiniMixerFactory::queryInterface (const Steinberg::TUID iid, void** obj)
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

Steinberg::tresult PLUGIN_API MiniMixerFactory::getFactoryInfo (Steinberg::PFactoryInfo* info)
{
    if (info == nullptr)
        return Steinberg::kInvalidArgument;
    std::memset (info, 0, sizeof (*info));
    std::strncpy (info->vendor, "MiniMixer", Steinberg::PFactoryInfo::kNameSize - 1);
    info->flags = Steinberg::PFactoryInfo::kUnicode;
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API MiniMixerFactory::getClassInfo (Steinberg::int32 index,
                                                              Steinberg::PClassInfo* info)
{
    if (index != 0 || info == nullptr)
        return Steinberg::kInvalidArgument;
    std::memset (info, 0, sizeof (*info));
    std::memcpy (info->cid, miniMixerClassId, sizeof (info->cid));
    info->cardinality = Steinberg::PClassInfo::kManyInstances;
    std::strncpy (info->category, kVstAudioEffectClass, Steinberg::PClassInfo::kCategorySize - 1);
    std::strncpy (info->name, "MiniMixer", Steinberg::PClassInfo::kNameSize - 1);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API MiniMixerFactory::createInstance (Steinberg::FIDString cid,
                                                                Steinberg::FIDString iid,
                                                                void** obj)
{
    if (cid == nullptr || iid == nullptr || obj == nullptr)
        return Steinberg::kInvalidArgument;
    if (std::memcmp (cid, miniMixerClassId, sizeof (Steinberg::TUID)) != 0)
        return Steinberg::kNoInterface;
    auto* plugin = new MiniMixerPlugin();
    const auto result = plugin->queryInterface (iid, obj);
    plugin->release();
    return result;
}

} // namespace mm
} // namespace minimixer

namespace Steinberg
{
DEF_CLASS_IID (IPlugView)
DEF_CLASS_IID (IPlugFrame)
}

namespace
{
minimixer::mm::MiniMixerFactory globalMiniMixerFactory;
}

extern "C"
{
SMTG_EXPORT_SYMBOL Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory()
{
    return &globalMiniMixerFactory;
}

SMTG_EXPORT_SYMBOL bool InitDll() { return true; }
SMTG_EXPORT_SYMBOL bool ExitDll() { return true; }
}
