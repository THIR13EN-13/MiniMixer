#include "VoiceDenoiseNative.h"
#include "VoiceDenoiseView.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugview.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

#if defined(_MSC_VER)
#include <xmmintrin.h>
#include <pmmintrin.h>
#endif

namespace minimixer
{
namespace vd
{

const Steinberg::TUID voiceDenoiseClassId =
    { 0x4D, 0x6E, 0x56, 0x44, 0x65, 0x6E, 0x6F, 0x31,
      0x1A, 0x2B, 0x3C, 0x4D, 0x5E, 0x6F, 0x71, 0x02 };

namespace
{
    class ScopedDenormalState
    {
    public:
        ScopedDenormalState() noexcept
        {
#if defined(_MSC_VER)
            previousState = _mm_getcsr();
            _mm_setcsr (previousState | 0x8040);
#endif
        }

        ~ScopedDenormalState()
        {
#if defined(_MSC_VER)
            _mm_setcsr (previousState);
#endif
        }

    private:
        unsigned int previousState = 0;
    };

    inline float clampValue (float value, float low, float high) noexcept
    {
        return value < low ? low : (value > high ? high : value);
    }

    void fillText (Steinberg::Vst::String128 destination, const char* text) noexcept
    {
        int index = 0;

        for (; text[index] != 0 && index < 127; ++index)
            destination[index] = static_cast<Steinberg::Vst::TChar> (text[index]);

        destination[index] = 0;
    }

    struct ParamSpec
    {
        Steinberg::Vst::ParamID id;
        const char* title;
        const char* units;
        double minimum;
        double maximum;
        double defaultValue;
        Steinberg::int32 stepCount;
        bool isList;
    };

    constexpr Steinberg::int32 paramCount = 9;
    constexpr std::uint32_t legacyParamCount = 6;

    const ParamSpec paramSpecs[paramCount] =
    {
        { 0, "Amount",         "%",  0.0, 100.0, 80.0, 0, false },
        { 1, "Max Reduction",  "dB", 0.0, 36.0,  24.0, 0, false },
        { 2, "Adaptive",       "",   0.0, 1.0,   0.0,  1, false },
        { 3, "Voice Mode",     "",   0.0, 1.0,   0.0,  1, true  },
        { 4, "Speech Protect", "%",  0.0, 100.0, 55.0, 0, false },
        { 5, "Low Cut",        "Hz", 20.0, 400.0, 40.0, 0, false },
        { 6, "Bypass",         "",   0.0, 1.0,   0.0,  1, false },
        { 7, "Band Mode",      "",   0.0, 1.0,   0.0,  2, true  },
        { 8, "Low Performance","",   0.0, 1.0,   1.0,  1, false },
    };

    const ParamSpec* findParamSpec (Steinberg::Vst::ParamID id) noexcept
    {
        for (const auto& spec : paramSpecs)
            if (spec.id == id)
                return &spec;

        return nullptr;
    }

    double clampNormalized (double value) noexcept
    {
        return value < 0.0 ? 0.0 : (value > 1.0 ? 1.0 : value);
    }

    double normalizeParam (const ParamSpec& spec, double plain) noexcept
    {
        const auto range = spec.maximum - spec.minimum;
        return range > 0.0 ? clampNormalized ((plain - spec.minimum) / range) : 0.0;
    }

    double denormalizeParam (const ParamSpec& spec, double normalized) noexcept
    {
        return spec.minimum + clampNormalized (normalized) * (spec.maximum - spec.minimum);
    }

    int bandModeIndexFromPlain (double plain) noexcept
    {
        if (! std::isfinite (plain) || plain < 0.5)
            return 0;

        return 1;
    }

    bool writeBytes (Steinberg::IBStream* stream, const void* data, Steinberg::int32 size)
    {
        Steinberg::int32 written = 0;
        return stream->write (const_cast<void*> (data), size, &written) == Steinberg::kResultOk
               && written == size;
    }

    bool readBytes (Steinberg::IBStream* stream, void* data, Steinberg::int32 size)
    {
        Steinberg::int32 bytesRead = 0;
        return stream->read (data, size, &bytesRead) == Steinberg::kResultOk
               && bytesRead == size;
    }

    template <typename T>
    bool writeValue (Steinberg::IBStream* stream, const T& value)
    {
        return writeBytes (stream, &value, static_cast<Steinberg::int32> (sizeof (T)));
    }

    template <typename T>
    bool readValue (Steinberg::IBStream* stream, T& value)
    {
        return readBytes (stream, &value, static_cast<Steinberg::int32> (sizeof (T)));
    }

    bool writeNoiseProfile (Steinberg::IBStream* stream, const NoiseProfileState& profile)
    {
        const std::uint32_t valid = profile.valid ? 1u : 0u;
        return writeValue (stream, profile.sampleRate)
               && writeValue (stream, profile.bandCount)
               && writeValue (stream, profile.bandConfigVersion)
               && writeValue (stream, valid)
               && writeBytes (stream, profile.meanEnergy.data(),
                              static_cast<Steinberg::int32> (sizeof (profile.meanEnergy)))
               && writeBytes (stream, profile.energyVariance.data(),
                              static_cast<Steinberg::int32> (sizeof (profile.energyVariance)));
    }

    void validateNoiseProfileValues (NoiseProfileState& profile) noexcept
    {
        if (! std::isfinite (profile.sampleRate) || profile.sampleRate <= 0.0)
            profile.valid = false;

        for (std::size_t band = 0; band < maxNoiseBandCount; ++band)
        {
            if (! std::isfinite (profile.meanEnergy[band])
                || ! std::isfinite (profile.energyVariance[band])
                || profile.meanEnergy[band] < 0.0f
                || profile.energyVariance[band] < 0.0f)
            {
                profile.valid = false;
                break;
            }
        }
    }

    bool readNoiseProfile (Steinberg::IBStream* stream, NoiseProfileState& profile,
                           std::size_t expectedBandCount)
    {
        std::uint32_t valid = 0;

        if (! readValue (stream, profile.sampleRate)
            || ! readValue (stream, profile.bandCount)
            || ! readValue (stream, profile.bandConfigVersion)
            || ! readValue (stream, valid)
            || ! readBytes (stream, profile.meanEnergy.data(),
                            static_cast<Steinberg::int32> (sizeof (profile.meanEnergy)))
            || ! readBytes (stream, profile.energyVariance.data(),
                            static_cast<Steinberg::int32> (sizeof (profile.energyVariance))))
            return false;

        if (profile.bandCount > maxNoiseBandCount
            || ! isSupportedBandCount (profile.bandCount)
            || profile.bandCount != expectedBandCount)
            return false;

        profile.valid = valid != 0;
        validateNoiseProfileValues (profile);
        return true;
    }

    // 读取任意频带数的噪声轮廓（旧版 v2/v3 兼容），不做频带数校验
    bool readAnyNoiseProfile (Steinberg::IBStream* stream, NoiseProfileState& profile)
    {
        std::uint32_t valid = 0;

        if (! readValue (stream, profile.sampleRate)
            || ! readValue (stream, profile.bandCount)
            || ! readValue (stream, profile.bandConfigVersion)
            || ! readValue (stream, valid)
            || ! readBytes (stream, profile.meanEnergy.data(),
                            static_cast<Steinberg::int32> (sizeof (profile.meanEnergy)))
            || ! readBytes (stream, profile.energyVariance.data(),
                            static_cast<Steinberg::int32> (sizeof (profile.energyVariance))))
            return false;

        profile.valid = valid != 0;
        validateNoiseProfileValues (profile);
        return true;
    }

    bool readLegacyNoiseProfile (Steinberg::IBStream* stream, NoiseProfileState& profile)
    {
        std::uint32_t valid = 0;
        profile = NoiseProfileState {};
        profile.bandCount = static_cast<std::uint32_t> (legacyNoiseBandCount);

        if (! readValue (stream, profile.sampleRate)
            || ! readValue (stream, profile.bandConfigVersion)
            || ! readValue (stream, valid)
            || ! readBytes (stream, profile.meanEnergy.data(),
                            static_cast<Steinberg::int32> (legacyNoiseBandCount * sizeof (float)))
            || ! readBytes (stream, profile.energyVariance.data(),
                            static_cast<Steinberg::int32> (legacyNoiseBandCount * sizeof (float))))
            return false;

        profile.valid = valid != 0;
        validateNoiseProfileValues (profile);
        return true;
    }

    bool writePersonalizationProfile (
        Steinberg::IBStream* stream, const PersonalizationProfile& profile)
    {
        const std::uint32_t noiseValid = profile.noiseValid ? 1u : 0u;
        const std::uint32_t voiceValid = profile.voiceValid ? 1u : 0u;
        return writeValue (stream, profile.sampleRate)
               && writeValue (stream, profile.bandCount)
               && writeValue (stream, profile.version)
               && writeValue (stream, noiseValid)
               && writeValue (stream, voiceValid)
               && writeValue (stream, profile.noiseFrames)
               && writeValue (stream, profile.voiceFrames)
               && writeValue (stream, profile.noiseVoiceMean)
               && writeValue (stream, profile.voiceVoiceMean)
               && writeBytes (stream, profile.noiseLogShape.data(),
                              static_cast<Steinberg::int32> (sizeof (profile.noiseLogShape)))
               && writeBytes (stream, profile.noiseMaskMean.data(),
                              static_cast<Steinberg::int32> (sizeof (profile.noiseMaskMean)))
               && writeBytes (stream, profile.voiceLogShape.data(),
                              static_cast<Steinberg::int32> (sizeof (profile.voiceLogShape)))
               && writeBytes (stream, profile.voiceMaskMean.data(),
                              static_cast<Steinberg::int32> (sizeof (profile.voiceMaskMean)));
    }

    bool readPersonalizationProfile (
        Steinberg::IBStream* stream, PersonalizationProfile& profile)
    {
        std::uint32_t noiseValid = 0;
        std::uint32_t voiceValid = 0;

        if (! readValue (stream, profile.sampleRate)
            || ! readValue (stream, profile.bandCount)
            || ! readValue (stream, profile.version)
            || ! readValue (stream, noiseValid)
            || ! readValue (stream, voiceValid)
            || ! readValue (stream, profile.noiseFrames)
            || ! readValue (stream, profile.voiceFrames)
            || ! readValue (stream, profile.noiseVoiceMean)
            || ! readValue (stream, profile.voiceVoiceMean)
            || ! readBytes (stream, profile.noiseLogShape.data(),
                            static_cast<Steinberg::int32> (sizeof (profile.noiseLogShape)))
            || ! readBytes (stream, profile.noiseMaskMean.data(),
                            static_cast<Steinberg::int32> (sizeof (profile.noiseMaskMean)))
            || ! readBytes (stream, profile.voiceLogShape.data(),
                            static_cast<Steinberg::int32> (sizeof (profile.voiceLogShape)))
            || ! readBytes (stream, profile.voiceMaskMean.data(),
                            static_cast<Steinberg::int32> (sizeof (profile.voiceMaskMean))))
            return false;

        if (profile.bandCount > maxNoiseBandCount)
            return false;

        profile.noiseValid = noiseValid != 0;
        profile.voiceValid = voiceValid != 0;
        return true;
    }
}

VoiceDenoisePlugin::VoiceDenoisePlugin()
{
    Steinberg::Vst::String128 inputName {};
    Steinberg::Vst::String128 outputName {};
    fillText (inputName, "Input");
    fillText (outputName, "Output");

    audioInputs.push_back (new Steinberg::Vst::AudioBus (
        inputName, Steinberg::Vst::kMain, Steinberg::Vst::BusInfo::kDefaultActive,
        Steinberg::Vst::SpeakerArr::kStereo));
    audioOutputs.push_back (new Steinberg::Vst::AudioBus (
        outputName, Steinberg::Vst::kMain, Steinberg::Vst::BusInfo::kDefaultActive,
        Steinberg::Vst::SpeakerArr::kStereo));

    for (auto& band : bandReductionDb)
        band.store (0.0f);
}

VoiceDenoisePlugin::~VoiceDenoisePlugin() = default;

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::initialize (Steinberg::FUnknown* context)
{
    return Component::initialize (context);
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::terminate()
{
    componentHandler = nullptr;
    return Component::terminate();
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::setBusArrangements (
    Steinberg::Vst::SpeakerArrangement* inputs, Steinberg::int32 numIns,
    Steinberg::Vst::SpeakerArrangement* outputs, Steinberg::int32 numOuts)
{
    if (inputs == nullptr || outputs == nullptr || numIns != 1 || numOuts != 1)
        return Steinberg::kResultFalse;

    if (inputs[0] != outputs[0])
        return Steinberg::kResultFalse;

    if (inputs[0] != Steinberg::Vst::SpeakerArr::kMono
        && inputs[0] != Steinberg::Vst::SpeakerArr::kStereo)
        return Steinberg::kResultFalse;

    currentArrangement = inputs[0];
    static_cast<Steinberg::Vst::AudioBus*> (audioInputs[0].get())->setArrangement (currentArrangement);
    static_cast<Steinberg::Vst::AudioBus*> (audioOutputs[0].get())->setArrangement (currentArrangement);
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::getBusArrangement (
    Steinberg::Vst::BusDirection dir, Steinberg::int32 index,
    Steinberg::Vst::SpeakerArrangement& arr)
{
    if (index != 0 || (dir != Steinberg::Vst::kInput && dir != Steinberg::Vst::kOutput))
        return Steinberg::kResultFalse;

    arr = currentArrangement;
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::canProcessSampleSize (
    Steinberg::int32 symbolicSampleSize)
{
    return symbolicSampleSize == Steinberg::Vst::kSample32 ? Steinberg::kResultOk
                                                           : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::setupProcessing (
    Steinberg::Vst::ProcessSetup& setup)
{
    engine.prepare (setup.sampleRate, setup.maxSamplesPerBlock);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::setProcessing (Steinberg::TBool state)
{
    if (state)
        engine.reset();

    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::process (Steinberg::Vst::ProcessData& data)
{
    if (data.numSamples <= 0 || data.numOutputs <= 0 || data.outputs == nullptr)
        return Steinberg::kResultOk;

    auto& output = data.outputs[0];

    if (output.channelBuffers32 == nullptr || output.numChannels <= 0)
        return Steinberg::kResultOk;

    float* inputLeft = nullptr;
    float* inputRight = nullptr;

    if (data.numInputs > 0 && data.inputs != nullptr && data.inputs[0].channelBuffers32 != nullptr)
    {
        inputLeft = data.inputs[0].channelBuffers32[0];

        if (data.inputs[0].numChannels > 1)
            inputRight = data.inputs[0].channelBuffers32[1];
    }

    float* outputLeft = output.channelBuffers32[0];
    float* outputRight = output.numChannels > 1 ? output.channelBuffers32[1] : nullptr;

    if (outputLeft == nullptr)
        return Steinberg::kResultOk;

    const bool stereo = currentArrangement == Steinberg::Vst::SpeakerArr::kStereo
                        && outputRight != nullptr;
    const auto parameters = getParameters();
    ScopedDenormalState denormalState;
    const auto command = static_cast<LearningCommand> (learnCommand.exchange (0));
    engine.beginBlock (parameters, command);

    float inputPeak = 0.0f;
    float outputPeak = 0.0f;

    if (parameters.bypass)
    {
        for (Steinberg::int32 sample = 0; sample < data.numSamples; ++sample)
        {
            const float left = inputLeft != nullptr ? inputLeft[sample] : 0.0f;
            const float right = inputRight != nullptr ? inputRight[sample] : 0.0f;
            outputLeft[sample] = left;

            if (stereo)
                outputRight[sample] = right;

            inputPeak = std::fmax (inputPeak, std::fmax (std::abs (left), std::abs (right)));
        }

        publishMeters (inputPeak, inputPeak, true);
        return Steinberg::kResultOk;
    }

    for (Steinberg::int32 sample = 0; sample < data.numSamples; ++sample)
    {
        const float left = inputLeft != nullptr ? inputLeft[sample] : 0.0f;
        const float right = inputRight != nullptr ? inputRight[sample] : 0.0f;
        const float mono = stereo ? 0.5f * (left + right) : left;
        const float processed = engine.processSample (mono, parameters);

        outputLeft[sample] = processed;

        if (stereo)
            outputRight[sample] = processed;

        inputPeak = std::fmax (inputPeak, std::abs (mono));
        outputPeak = std::fmax (outputPeak, std::abs (processed));
    }

    publishMeters (inputPeak, outputPeak, false);
    return Steinberg::kResultOk;
}

void VoiceDenoisePlugin::publishMeters (float inputPeak, float outputPeak, bool bypassed) noexcept
{
    inputLevelDb.store (20.0f * std::log10 (inputPeak + 1.0e-6f));
    outputLevelDb.store (20.0f * std::log10 (outputPeak + 1.0e-6f));
    voiceActivity.store (bypassed ? 0.0f : engine.getVoiceProbability());
    noiseSimilarity.store (bypassed ? 0.0f : engine.getNoiseSimilarity());
    voiceSimilarity.store (bypassed ? 0.0f : engine.getVoiceSimilarity());
    noiseProfileReady.store (engine.isNoiseProfileValid());
    modelAvailable.store (engine.isModelAvailable());
    learningKind.store (engine.getLearningKind());
    learningMessage.store (engine.getLearningMessage());
    learningAcceptedFrames.store (engine.getLearningAcceptedFrames());
    learningPendingFrames.store (engine.getLearningPendingFrames());
    learningTargetFrames.store (engine.getLearningTargetFrames());
    noiseLearned.store (engine.isNoisePersonalizationValid());
    voiceLearned.store (engine.isVoicePersonalizationValid());

    const auto& gains = engine.getCurrentGains();
    const auto activeBandCount = engine.getBandCount();
    const bool clearReduction = bypassed || amountPercent.load() <= 0.0f || inputPeak <= 0.0f;
    currentBandCount.store (static_cast<int> (activeBandCount));

    for (std::size_t band = 0; band < maxNoiseBandCount; ++band)
    {
        const float reduction = ! clearReduction && band < activeBandCount
                                ? -20.0f * std::log10 (gains[band] + 1.0e-6f) : 0.0f;
        bandReductionDb[band].store (reduction);
    }
}

float VoiceDenoisePlugin::getBandReductionDb (std::size_t band) const noexcept
{
    return band < maxNoiseBandCount ? bandReductionDb[band].load() : 0.0f;
}

Parameters VoiceDenoisePlugin::getParameters() const noexcept
{
    Parameters parameters;
    parameters.amountPercent = amountPercent.load();
    parameters.maxReductionDb = maxReductionDb.load();
    parameters.adaptive = adaptive.load();
    parameters.musicMode = false;
    parameters.speechProtectPercent = speechProtectPercent.load();
    parameters.bypass = bypass.load();
    parameters.lowCutHz = lowCutHz.load();
    parameters.lowPerformance = lowPerformance.load();
    return parameters;
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::getState (Steinberg::IBStream* state)
{
    if (state == nullptr)
        return Steinberg::kInvalidArgument;

    const std::uint32_t serializedParamCount = static_cast<std::uint32_t> (paramCount);

    if (! writeValue (state, stateMagic) || ! writeValue (state, stateVersion)
        || ! writeValue (state, serializedParamCount))
        return Steinberg::kResultFalse;

    for (const auto& spec : paramSpecs)
    {
        const double normalized = normalizeParam (spec, getParamPlain (spec.id));

        if (! writeValue (state, spec.id) || ! writeValue (state, normalized))
            return Steinberg::kResultFalse;
    }

    const auto profiles = engine.getNoiseProfiles();

    for (const auto& profile : profiles)
        if (! writeNoiseProfile (state, profile))
            return Steinberg::kResultFalse;

    const auto personalizationProfiles = engine.getPersonalizationProfiles();

    for (const auto& profile : personalizationProfiles)
        if (! writePersonalizationProfile (state, profile))
            return Steinberg::kResultFalse;

    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::setState (Steinberg::IBStream* state)
{
    if (state == nullptr)
        return Steinberg::kInvalidArgument;

    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint32_t serializedParamCount = 0;

    if (! readValue (state, magic) || ! readValue (state, version)
        || ! readValue (state, serializedParamCount) || magic != stateMagic
        || (version != legacyStateVersion && version != noiseOnlyStateVersion
            && version != threeBandStateVersion && version != stateVersion))
        return Steinberg::kResultFalse;

    const bool legacy = version == legacyStateVersion;
    const auto expectedParamCount = legacy ? legacyParamCount
                                           : static_cast<std::uint32_t> (paramCount);

    if (serializedParamCount != expectedParamCount)
        return Steinberg::kResultFalse;

    struct Pair
    {
        Steinberg::Vst::ParamID id;
        double value;
    };

    std::array<Pair, paramCount> pairs {};
    std::array<bool, paramCount> seenParameters {};

    for (std::uint32_t index = 0; index < serializedParamCount; ++index)
    {
        auto& pair = pairs[index];

        if (! readValue (state, pair.id) || ! readValue (state, pair.value)
            || ! std::isfinite (pair.value))
            return Steinberg::kResultFalse;

        bool known = false;

        for (std::uint32_t specIndex = 0; specIndex < serializedParamCount; ++specIndex)
        {
            if (paramSpecs[specIndex].id == pair.id)
            {
                if (seenParameters[specIndex])
                    return Steinberg::kResultFalse;

                seenParameters[specIndex] = true;
                known = true;
                break;
            }
        }

        if (! known)
            return Steinberg::kResultFalse;
    }

    MonoDenoiseEngine::NoiseProfileSet profiles {};

    for (std::size_t mode = 0; mode < bandModeCount; ++mode)
    {
        profiles[mode].bandCount = static_cast<std::uint32_t> (
            bandCountForModeIndex (static_cast<int> (mode)));
    }

    if (legacy)
    {
        if (! readLegacyNoiseProfile (state, profiles[0]))
            return Steinberg::kResultFalse;
    }
    else if (version == threeBandStateVersion || version == noiseOnlyStateVersion)
    {
        // 旧版 v2/v3 按 16/32/64 三组存储，读取后丢弃 16 频带组
        NoiseProfileState discarded {};

        if (! readAnyNoiseProfile (state, discarded)
            || ! readAnyNoiseProfile (state, profiles[0])
            || ! readAnyNoiseProfile (state, profiles[1]))
            return Steinberg::kResultFalse;
    }
    else
    {
        for (std::size_t mode = 0; mode < bandModeCount; ++mode)
        {
            const auto expectedBandCount = bandCountForModeIndex (static_cast<int> (mode));

            if (! readNoiseProfile (state, profiles[mode], expectedBandCount))
                return Steinberg::kResultFalse;
        }
    }

    MonoDenoiseEngine::PersonalizationProfileSet personalizationProfiles {};

    for (std::size_t mode = 0; mode < bandModeCount; ++mode)
        personalizationProfiles[mode].bandCount = static_cast<std::uint32_t> (
            bandCountForModeIndex (static_cast<int> (mode)));

    if (version == threeBandStateVersion)
    {
        // 旧版 v3 个人校准同样按 16/32/64 三组存储，丢弃 16 频带组
        PersonalizationProfile discarded {};

        if (! readPersonalizationProfile (state, discarded))
            return Steinberg::kResultFalse;

        for (auto& profile : personalizationProfiles)
            if (! readPersonalizationProfile (state, profile))
                return Steinberg::kResultFalse;
    }
    else if (version == stateVersion)
        for (auto& profile : personalizationProfiles)
            if (! readPersonalizationProfile (state, profile))
                return Steinberg::kResultFalse;

    for (std::uint32_t index = 0; index < serializedParamCount; ++index)
    {
        const auto& pair = pairs[index];
        const auto* spec = findParamSpec (pair.id);

        if (pair.id == 7 && spec != nullptr
            && version < stateVersion)
        {
            // 旧版 Band Mode 为 0=16 / 1=32 / 2=64，映射为新的 0=32 / 1=64
            const double oldPlain = denormalizeParam (*spec, pair.value) * 2.0;
            bandModeIndex.store (oldPlain < 1.5 ? 0 : 1);
            continue;
        }

        applyParamPlain (pair.id, denormalizeParam (*spec, pair.value));
    }

    if (legacy)
        bandModeIndex.store (0);

    learnCommand.store (static_cast<int> (LearningCommand::none));
    engine.setNoiseProfiles (profiles);
    engine.setPersonalizationProfiles (personalizationProfiles);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::setComponentState (Steinberg::IBStream* state)
{
    return setState (state);
}

Steinberg::int32 PLUGIN_API VoiceDenoisePlugin::getParameterCount()
{
    return paramCount;
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::getParameterInfo (
    Steinberg::int32 index, Steinberg::Vst::ParameterInfo& info)
{
    if (index < 0 || index >= paramCount)
        return Steinberg::kResultFalse;

    const auto& spec = paramSpecs[index];
    std::memset (&info, 0, sizeof (info));
    info.id = spec.id;
    fillText (info.title, spec.title);
    fillText (info.shortTitle, spec.title);
    fillText (info.units, spec.units);
    info.stepCount = spec.stepCount;
    info.defaultNormalizedValue = normalizeParam (spec, spec.defaultValue);
    info.unitId = 0;
    info.flags = spec.id == 3
                 ? (Steinberg::Vst::ParameterInfo::kIsHidden
                    | Steinberg::Vst::ParameterInfo::kIsReadOnly)
                 : (spec.id == 7 ? 0 : Steinberg::Vst::ParameterInfo::kCanAutomate);

    if (spec.isList)
        info.flags |= Steinberg::Vst::ParameterInfo::kIsList;

    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::getParamStringByValue (
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue valueNormalized,
    Steinberg::Vst::String128 string)
{
    const auto* spec = findParamSpec (id);

    if (spec == nullptr || string == nullptr)
        return Steinberg::kResultFalse;

    const double plain = denormalizeParam (*spec, valueNormalized);
    char text[64] {};

    if (id == 3)
        std::snprintf (text, sizeof (text), "%s", plain >= 0.5 ? "Music" : "Dialogue");
    else if (id == 7)
    {
        std::snprintf (text, sizeof (text), "Dual Engine");
    }
    else if (spec->stepCount == 1)
        std::snprintf (text, sizeof (text), "%s", plain >= 0.5 ? "On" : "Off");
    else if (spec->units[0] != 0)
        std::snprintf (text, sizeof (text), "%.1f %s", plain, spec->units);
    else
        std::snprintf (text, sizeof (text), "%.2f", plain);

    fillText (string, text);
    return Steinberg::kResultOk;
}

Steinberg::Vst::ParamValue PLUGIN_API VoiceDenoisePlugin::normalizedParamToPlain (
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    const auto* spec = findParamSpec (id);

    if (spec == nullptr)
        return value;

    return id == 7 ? bandModeIndexFromPlain (denormalizeParam (*spec, value))
                   : denormalizeParam (*spec, value);
}

Steinberg::Vst::ParamValue PLUGIN_API VoiceDenoisePlugin::plainParamToNormalized (
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    const auto* spec = findParamSpec (id);

    if (spec == nullptr)
        return 0.0;

    return normalizeParam (*spec, id == 7 ? bandModeIndexFromPlain (value) : value);
}

Steinberg::Vst::ParamValue PLUGIN_API VoiceDenoisePlugin::getParamNormalized (
    Steinberg::Vst::ParamID id)
{
    const auto* spec = findParamSpec (id);
    return spec != nullptr ? normalizeParam (*spec, getParamPlain (id)) : 0.0;
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::setParamNormalized (
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    const auto* spec = findParamSpec (id);

    if (spec == nullptr || ! std::isfinite (value))
        return Steinberg::kResultFalse;

    applyParamPlain (id, denormalizeParam (*spec, value));
    return Steinberg::kResultOk;
}

void VoiceDenoisePlugin::applyParamPlain (Steinberg::Vst::ParamID id, double plain) noexcept
{
    switch (id)
    {
        case 0: amountPercent.store (clampValue (static_cast<float> (plain), 0.0f, 100.0f)); break;
        case 1: maxReductionDb.store (clampValue (static_cast<float> (plain), 0.0f, 36.0f)); break;
        case 2: adaptive.store (plain >= 0.5); break;
        case 3: break; // 旧预设中的 Music 参数仅保留读取兼容，不再启用。
        case 4: speechProtectPercent.store (clampValue (static_cast<float> (plain), 0.0f, 100.0f)); break;
        case 5: lowCutHz.store (clampValue (static_cast<float> (plain), 20.0f, 400.0f)); break;
        case 6: bypass.store (plain >= 0.5); break;
        case 7: bandModeIndex.store (bandModeIndexFromPlain (plain)); break;
        case 8: lowPerformance.store (plain >= 0.5); break;
        default: break;
    }
}

double VoiceDenoisePlugin::getParamPlain (Steinberg::Vst::ParamID id) const noexcept
{
    switch (id)
    {
        case 0: return amountPercent.load();
        case 1: return maxReductionDb.load();
        case 2: return adaptive.load() ? 1.0 : 0.0;
        case 3: return 0.0;
        case 4: return speechProtectPercent.load();
        case 5: return lowCutHz.load();
        case 6: return bypass.load() ? 1.0 : 0.0;
        case 7: return bandModeIndex.load();
        case 8: return lowPerformance.load() ? 1.0 : 0.0;
        default: return 0.0;
    }
}

Steinberg::tresult PLUGIN_API VoiceDenoisePlugin::setComponentHandler (
    Steinberg::Vst::IComponentHandler* handler)
{
    componentHandler = handler;
    return Steinberg::kResultTrue;
}

void VoiceDenoisePlugin::beginParameterEdit (Steinberg::Vst::ParamID id)
{
    if (componentHandler != nullptr)
        componentHandler->beginEdit (id);
}

void VoiceDenoisePlugin::performParameterEdit (
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    setParamNormalized (id, value);

    if (componentHandler != nullptr)
        componentHandler->performEdit (id, getParamNormalized (id));
}

void VoiceDenoisePlugin::endParameterEdit (Steinberg::Vst::ParamID id)
{
    if (componentHandler != nullptr)
        componentHandler->endEdit (id);
}

Steinberg::IPlugView* PLUGIN_API VoiceDenoisePlugin::createView (Steinberg::FIDString name)
{
    if (name == nullptr || std::strcmp (name, "editor") != 0)
        return nullptr;

    return new VoiceDenoiseView (*this);
}

Steinberg::tresult PLUGIN_API VoiceDenoiseFactory::queryInterface (
    const Steinberg::TUID iid, void** obj)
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

Steinberg::tresult PLUGIN_API VoiceDenoiseFactory::getFactoryInfo (
    Steinberg::PFactoryInfo* info)
{
    if (info == nullptr)
        return Steinberg::kInvalidArgument;

    std::memset (info, 0, sizeof (*info));
    std::strncpy (info->vendor, "MiniMixer", Steinberg::PFactoryInfo::kNameSize - 1);
    info->flags = Steinberg::PFactoryInfo::kUnicode;
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API VoiceDenoiseFactory::getClassInfo (
    Steinberg::int32 index, Steinberg::PClassInfo* info)
{
    if (index != 0 || info == nullptr)
        return Steinberg::kInvalidArgument;

    std::memset (info, 0, sizeof (*info));
    std::memcpy (info->cid, voiceDenoiseClassId, sizeof (info->cid));
    info->cardinality = Steinberg::PClassInfo::kManyInstances;
    std::strncpy (info->category, kVstAudioEffectClass, Steinberg::PClassInfo::kCategorySize - 1);
    std::strncpy (info->name, "Voice Denoise", Steinberg::PClassInfo::kNameSize - 1);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API VoiceDenoiseFactory::createInstance (
    Steinberg::FIDString cid, Steinberg::FIDString iid, void** obj)
{
    if (cid == nullptr || iid == nullptr || obj == nullptr)
        return Steinberg::kInvalidArgument;

    if (std::memcmp (cid, voiceDenoiseClassId, sizeof (Steinberg::TUID)) != 0)
        return Steinberg::kNoInterface;

    auto* plugin = new VoiceDenoisePlugin();
    const auto result = plugin->queryInterface (iid, obj);
    plugin->release();
    return result;
}

} // namespace vd
} // namespace minimixer

namespace Steinberg
{
DEF_CLASS_IID (IPlugView)
}

namespace
{
    minimixer::vd::VoiceDenoiseFactory globalVoiceDenoiseFactory;
}

extern "C"
{
SMTG_EXPORT_SYMBOL Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory()
{
    return &globalVoiceDenoiseFactory;
}

SMTG_EXPORT_SYMBOL bool InitDll()
{
    return true;
}

SMTG_EXPORT_SYMBOL bool ExitDll()
{
    return true;
}
}
