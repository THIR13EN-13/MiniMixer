#include "LimiterNative.h"
#include "LimiterView.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugview.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

namespace minimixer
{
namespace lm
{

const Steinberg::TUID limiterClassId = { 0x4D6E4C6D, 0x74657231, 0x8B2C3D4E, 0x5F607182 };

namespace
{
    inline float clampValue (float value, float low, float high) noexcept
    {
        return value < low ? low : (value > high ? high : value);
    }

    inline float decibelsToGain (float decibels, float minusInfinityDb = -144.0f) noexcept
    {
        return decibels <= minusInfinityDb ? 0.0f : std::pow (10.0f, decibels * 0.05f);
    }

    inline float gainToDecibels (float gain, float minusInfinityDb = -144.0f) noexcept
    {
        return gain <= 0.0f ? minusInfinityDb
                            : (std::log10 (gain) * 20.0f < minusInfinityDb
                                   ? minusInfinityDb
                                   : std::log10 (gain) * 20.0f);
    }

    void fillBusName (Steinberg::Vst::String128 destination, const char* text) noexcept
    {
        int index = 0;

        for (; text[index] != 0 && index < 127; ++index)
            destination[index] = static_cast<Steinberg::Vst::TChar> (text[index]);

        destination[index] = 0;
    }

    //----------------------------------------------------------------------
    /** VST3 参数描述：ID 同时用于状态序列化，数组顺序即参数索引。 */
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

    constexpr Steinberg::int32 paramCount = 8;

    // 顺序固定：0=Ceiling 1=Threshold 2=Ratio 3=Attack 4=Release 5=LookAhead
    // 6=Dark VU 7=Compressor。恢复状态时会先应用 Compressor 再应用 Ratio/Ceiling，
    // 因为这两者的允许范围随工作模式变化。
    const ParamSpec paramSpecs[paramCount] =
    {
        { 0, "Ceiling",   "dB", -60.0,  60.0,   0.0,   0, false },
        { 1, "Threshold", "dB", -60.0,   0.0,  -6.0,   0, false },
        { 2, "Ratio",     "",    1.0,  100.0, 100.0,   0, false },
        { 3, "Attack",    "ms",  0.01,  50.0,   1.0,   0, false },
        { 4, "Release",   "ms",  1.0, 1000.0, 100.0,   0, false },
        { 5, "LookAhead", "ms",  0.0,    5.0,   0.0,   0, false },
        { 6, "Dark VU",   "",    0.0,    1.0,   1.0,   1, false },
        { 7, "Compressor","",    0.0,    1.0,   0.0,   1, false },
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

        if (range <= 0.0)
            return 0.0;

        return clampNormalized ((plain - spec.minimum) / range);
    }

    double denormalizeParam (const ParamSpec& spec, double normalized) noexcept
    {
        return spec.minimum + clampNormalized (normalized) * (spec.maximum - spec.minimum);
    }

    /** 读取一对 (ParamID, 归一化值)：VST3 标准状态流格式。 */
    bool readParamPair (Steinberg::IBStream* stream,
                        Steinberg::Vst::ParamID& id, double& value) noexcept
    {
        Steinberg::int32 bytesRead = 0;

        if (stream->read (&id, sizeof (id), &bytesRead) != Steinberg::kResultOk
            || bytesRead != static_cast<Steinberg::int32> (sizeof (id)))
            return false;

        if (stream->read (&value, sizeof (value), &bytesRead) != Steinberg::kResultOk
            || bytesRead != static_cast<Steinberg::int32> (sizeof (value)))
            return false;

        return true;
    }

    bool writeParamPair (Steinberg::IBStream* stream,
                         Steinberg::Vst::ParamID id, double value) noexcept
    {
        Steinberg::int32 written = 0;

        if (stream->write (&id, sizeof (id), &written) != Steinberg::kResultOk
            || written != static_cast<Steinberg::int32> (sizeof (id)))
            return false;

        if (stream->write (&value, sizeof (value), &written) != Steinberg::kResultOk
            || written != static_cast<Steinberg::int32> (sizeof (value)))
            return false;

        return true;
    }
}

//==============================================================================
LimiterPlugin::LimiterPlugin()
{
    Steinberg::Vst::String128 inputName {};
    Steinberg::Vst::String128 outputName {};

    fillBusName (inputName, "Input");
    fillBusName (outputName, "Output");

    audioInputs.push_back (new Steinberg::Vst::AudioBus (inputName, Steinberg::Vst::kMain,
                                                         Steinberg::Vst::BusInfo::kDefaultActive,
                                                         Steinberg::Vst::SpeakerArr::kStereo));
    audioOutputs.push_back (new Steinberg::Vst::AudioBus (outputName, Steinberg::Vst::kMain,
                                                          Steinberg::Vst::BusInfo::kDefaultActive,
                                                          Steinberg::Vst::SpeakerArr::kStereo));

    resetDsp();
}

LimiterPlugin::~LimiterPlugin() = default;

//==============================================================================
Steinberg::tresult PLUGIN_API LimiterPlugin::initialize (Steinberg::FUnknown* context)
{
    return Component::initialize (context);
}

Steinberg::tresult PLUGIN_API LimiterPlugin::terminate()
{
    return Component::terminate();
}

//==============================================================================
Steinberg::tresult PLUGIN_API LimiterPlugin::setBusArrangements (
    Steinberg::Vst::SpeakerArrangement* inputs, Steinberg::int32 numIns,
    Steinberg::Vst::SpeakerArrangement* outputs, Steinberg::int32 numOuts)
{
    if (numIns != 1 || numOuts != 1)
        return Steinberg::kResultFalse;

    if (inputs[0] != Steinberg::Vst::SpeakerArr::kStereo
        || outputs[0] != Steinberg::Vst::SpeakerArr::kStereo)
        return Steinberg::kResultFalse;

    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API LimiterPlugin::getBusArrangement (
    Steinberg::Vst::BusDirection dir, Steinberg::int32 index,
    Steinberg::Vst::SpeakerArrangement& arr)
{
    if (index != 0)
        return Steinberg::kInvalidArgument;

    arr = (dir == Steinberg::Vst::kInput || dir == Steinberg::Vst::kOutput)
              ? Steinberg::Vst::SpeakerArr::kStereo
              : Steinberg::Vst::SpeakerArr::kEmpty;

    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API LimiterPlugin::canProcessSampleSize (Steinberg::int32 symbolicSampleSize)
{
    return symbolicSampleSize == Steinberg::Vst::kSample32 ? Steinberg::kResultTrue
                                                           : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API LimiterPlugin::setupProcessing (Steinberg::Vst::ProcessSetup& setup)
{
    currentSampleRate = setup.sampleRate > 1.0 ? setup.sampleRate : 44100.0;

    const auto bufferLength = static_cast<int> (currentSampleRate * 0.005) + 1;

    for (auto& channel : delayBuffer)
    {
        channel.assign (static_cast<size_t> (bufferLength > 1 ? bufferLength : 2), 0.0f);
    }

    resetDsp();
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API LimiterPlugin::setProcessing (Steinberg::TBool /*state*/)
{
    return Steinberg::kResultOk;
}

void LimiterPlugin::resetDsp() noexcept
{
    compressorGain = 1.0f;
    safetyGain = 1.0f;
    delayWritePosition = 0;

    for (auto& channel : delayBuffer)
        std::fill (channel.begin(), channel.end(), 0.0f);

    gainReductionDb.store (0.0f);
    outputLevelDb.store (-60.0f);
}

//==============================================================================
Steinberg::tresult PLUGIN_API LimiterPlugin::process (Steinberg::Vst::ProcessData& data)
{
    if (data.numSamples <= 0)
        return Steinberg::kResultOk;

    if (data.numOutputs <= 0 || data.outputs == nullptr)
        return Steinberg::kResultOk;

    auto* output = &data.outputs[0];

    if (output->channelBuffers32 == nullptr)
        return Steinberg::kResultOk;

    float* inputChannels[2] { nullptr, nullptr };
    float* outputChannels[2] { nullptr, nullptr };

    if (data.numInputs > 0 && data.inputs != nullptr
        && data.inputs[0].channelBuffers32 != nullptr)
    {
        inputChannels[0] = data.inputs[0].channelBuffers32[0];

        if (data.inputs[0].numChannels > 1)
            inputChannels[1] = data.inputs[0].channelBuffers32[1];
    }

    outputChannels[0] = output->channelBuffers32[0];

    if (output->numChannels > 1)
        outputChannels[1] = output->channelBuffers32[1];

    if (outputChannels[0] == nullptr && outputChannels[1] == nullptr)
        return Steinberg::kResultOk;

    const auto parameters = getParameters();
    const auto compressorMode = compressorEnabled.load();
    const auto ceiling = decibelsToGain (parameters.ceilingDb);
    const auto outputGain = compressorMode ? decibelsToGain (parameters.ceilingDb) : 1.0f;

    if (delayBuffer[0].empty())
    {
        const auto bufferLength = static_cast<size_t> (currentSampleRate * 0.005) + 1;

        for (auto& channel : delayBuffer)
            channel.assign (bufferLength, 0.0f);
    }

    const auto delayLength = static_cast<int> (delayBuffer[0].size());

    const auto requestedDelay = static_cast<int> (std::lround (
        static_cast<double> (parameters.lookAheadMs) * currentSampleRate * 0.001));

    const auto delaySamples = requestedDelay < 0 ? 0
                                                 : (requestedDelay > delayLength - 1 ? delayLength - 1
                                                                                    : requestedDelay);

    latencySamples.store (static_cast<Steinberg::uint32> (delaySamples));

    attackCoefficient = std::exp (-1.0f / static_cast<float> (
        currentSampleRate * clampValue (parameters.attackMs, 0.01f, 50.0f) * 0.001f));
    releaseCoefficient = std::exp (-1.0f / static_cast<float> (
        currentSampleRate * clampValue (parameters.releaseMs, 1.0f, 1000.0f) * 0.001f));

    const auto ratioValue = parameters.ratio >= 99.95f ? 99.95f : parameters.ratio;
    float maximumReduction = 0.0f;
    float maximumOutputPeak = 0.0f;

    for (Steinberg::int32 sample = 0; sample < data.numSamples; ++sample)
    {
        float inputSamples[2] { 0.0f, 0.0f };
        float delayedSamples[2] { 0.0f, 0.0f };
        float peak = 0.0f;

        for (int channel = 0; channel < 2; ++channel)
        {
            const auto value = inputChannels[channel] != nullptr ? inputChannels[channel][sample] : 0.0f;
            inputSamples[channel] = value;
            const auto magnitude = std::abs (value);

            if (magnitude > peak)
                peak = magnitude;
        }

        float targetGain = 1.0f;

        if (peak > 0.0f)
        {
            const auto inputDb = gainToDecibels (peak);

            if (inputDb > parameters.thresholdDb)
            {
                const auto outputDb = ratioValue >= 99.95f
                                          ? parameters.thresholdDb
                                          : parameters.thresholdDb
                                                + (inputDb - parameters.thresholdDb) / ratioValue;
                targetGain = decibelsToGain (outputDb - inputDb);
            }
        }

        const auto coefficient = targetGain < compressorGain ? attackCoefficient : releaseCoefficient;
        compressorGain = targetGain + (compressorGain - targetGain) * coefficient;
        compressorGain = clampValue (compressorGain, 0.0f, 1.0f);

        const auto readPosition = (delayWritePosition - delaySamples + delayLength) % delayLength;
        float delayedPeak = 0.0f;

        for (int channel = 0; channel < 2; ++channel)
        {
            const auto delayed = delaySamples > 0 ? delayBuffer[static_cast<size_t> (channel)]
                                                        [static_cast<size_t> (readPosition)]
                                                  : inputSamples[channel];
            delayedSamples[channel] = delayed * compressorGain;

            delayBuffer[static_cast<size_t> (channel)][static_cast<size_t> (delayWritePosition)]
                = inputSamples[channel];

            const auto magnitude = std::abs (delayedSamples[channel]);

            if (magnitude > delayedPeak)
                delayedPeak = magnitude;
        }

        const auto targetSafetyGain = (! compressorMode && delayedPeak > ceiling && delayedPeak > 0.0f)
                                          ? ceiling / delayedPeak
                                          : 1.0f;

        if (targetSafetyGain < safetyGain)
            safetyGain = targetSafetyGain;
        else
            safetyGain = targetSafetyGain + (safetyGain - targetSafetyGain) * releaseCoefficient;

        safetyGain = clampValue (safetyGain, 0.0f, 1.0f);

        for (int channel = 0; channel < 2; ++channel)
        {
            if (outputChannels[channel] == nullptr)
                continue;

            const auto value = delayedSamples[channel] * safetyGain * outputGain;
            outputChannels[channel][sample] = value;

            const auto magnitude = std::abs (value);

            if (magnitude > maximumOutputPeak)
                maximumOutputPeak = magnitude;
        }

        delayWritePosition = (delayWritePosition + 1) % delayLength;

        const auto reduction = -gainToDecibels (compressorGain * safetyGain);

        if (reduction > maximumReduction)
            maximumReduction = reduction;
    }

    gainReductionDb.store (maximumReduction);
    outputLevelDb.store (gainToDecibels (maximumOutputPeak, -60.0f));

    return Steinberg::kResultOk;
}

//==============================================================================
Parameters LimiterPlugin::getParameters() const
{
    Parameters parameters;
    parameters.ceilingDb = ceilingDb.load();
    parameters.thresholdDb = thresholdDb.load();
    parameters.ratio = ratio.load();
    parameters.attackMs = attackMs.load();
    parameters.releaseMs = releaseMs.load();
    parameters.lookAheadMs = lookAheadMs.load();
    return parameters;
}

void LimiterPlugin::setCeilingDb (float value)
{
    ceilingDb.store (clampValue (value, -60.0f, compressorEnabled.load() ? 60.0f : 12.0f));
}

void LimiterPlugin::setThresholdDb (float value)
{
    thresholdDb.store (clampValue (value, -60.0f, 0.0f));
}

void LimiterPlugin::setRatio (float value)
{
    const auto compressorMode = compressorEnabled.load();
    const auto newRatio = clampValue (value, 1.0f, compressorMode ? 20.0f : 100.0f);
    ratio.store (newRatio);

    if (compressorMode)
        compressorRatio.store (newRatio);
    else
        limiterRatio.store (newRatio);
}

void LimiterPlugin::setAttackMs (float value)    { attackMs.store (clampValue (value, 0.01f, 50.0f)); }
void LimiterPlugin::setReleaseMs (float value)   { releaseMs.store (clampValue (value, 1.0f, 1000.0f)); }
void LimiterPlugin::setLookAheadMs (float value) { lookAheadMs.store (clampValue (value, 0.0f, 5.0f)); }

void LimiterPlugin::setDarkVuMeter (bool dark)
{
    darkVuMeter.store (dark);
}

void LimiterPlugin::setCompressorEnabled (bool enabled)
{
    if (compressorEnabled.exchange (enabled) == enabled)
        return;

    if (enabled)
    {
        limiterRatio.store (ratio.load());
        ratio.store (compressorRatio.load());
    }
    else
    {
        compressorRatio.store (ratio.load());
        ratio.store (limiterRatio.load());
        setCeilingDb (ceilingDb.load());
    }
}

//==============================================================================
Steinberg::tresult PLUGIN_API LimiterPlugin::getState (Steinberg::IBStream* state)
{
    if (state == nullptr)
        return Steinberg::kInvalidArgument;

    // VST3 标准状态：连续写出 (ParamID, 归一化值) 对
    for (const auto& spec : paramSpecs)
    {
        if (! writeParamPair (state, spec.id, normalizeParam (spec, getParamPlain (spec.id))))
            return Steinberg::kResultFalse;
    }

    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API LimiterPlugin::setState (Steinberg::IBStream* state)
{
    if (state == nullptr)
        return Steinberg::kInvalidArgument;

    struct Pair { Steinberg::Vst::ParamID id; double value; };

    std::vector<Pair> pairs;
    Steinberg::Vst::ParamID id = 0;
    double value = 0.0;

    while (readParamPair (state, id, value))
        pairs.push_back ({ id, value });

    double compressorValue = -1.0;

    for (const auto& pair : pairs)
        if (pair.id == 7)
            compressorValue = pair.value;

    // 工作模式必须先于 Ratio / Ceiling 生效，这两者的允许范围随模式变化
    if (compressorValue >= 0.0)
        applyParamPlain (7, compressorValue);

    bool applied = compressorValue >= 0.0;

    for (const auto& pair : pairs)
    {
        const auto* spec = findParamSpec (pair.id);

        if (spec == nullptr || pair.id == 7)
            continue;

        applyParamPlain (pair.id, denormalizeParam (*spec, pair.value));
        applied = true;
    }

    return applied ? Steinberg::kResultOk : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API LimiterPlugin::setComponentState (Steinberg::IBStream* state)
{
    // 单组件插件：控制器状态与组件状态同源
    return setState (state);
}

Steinberg::int32 PLUGIN_API LimiterPlugin::getParameterCount ()
{
    return paramCount;
}

Steinberg::tresult PLUGIN_API LimiterPlugin::getParameterInfo (Steinberg::int32 index,
                                                               Steinberg::Vst::ParameterInfo& info)
{
    if (index < 0 || index >= paramCount)
        return Steinberg::kResultFalse;

    const auto& spec = paramSpecs[index];
    std::memset (&info, 0, sizeof (info));
    info.id = spec.id;
    fillBusName (info.title, spec.title);
    fillBusName (info.shortTitle, spec.title);
    fillBusName (info.units, spec.units);
    info.stepCount = spec.stepCount;
    info.defaultNormalizedValue = normalizeParam (spec, spec.defaultValue);
    info.unitId = 0; // kRootUnitId
    info.flags = Steinberg::Vst::ParameterInfo::kCanAutomate;

    if (spec.isList)
        info.flags |= Steinberg::Vst::ParameterInfo::kIsList;

    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API LimiterPlugin::getParamStringByValue (Steinberg::Vst::ParamID id,
                                                                    Steinberg::Vst::ParamValue valueNormalized,
                                                                    Steinberg::Vst::String128 string)
{
    const auto* spec = findParamSpec (id);

    if (spec == nullptr || string == nullptr)
        return Steinberg::kResultFalse;

    const auto plain = denormalizeParam (*spec, valueNormalized);
    char text[64] {};

    if (spec->stepCount == 1)
        std::strncpy (text, plain >= 0.5 ? "On" : "Off", sizeof (text) - 1);
    else if (spec->units[0] != 0)
        std::snprintf (text, sizeof (text), "%.2f %s", plain, spec->units);
    else
        std::snprintf (text, sizeof (text), "%.2f", plain);

    fillBusName (string, text);
    return Steinberg::kResultOk;
}

Steinberg::Vst::ParamValue PLUGIN_API LimiterPlugin::normalizedParamToPlain (Steinberg::Vst::ParamID id,
                                                                             Steinberg::Vst::ParamValue value)
{
    const auto* spec = findParamSpec (id);
    return spec != nullptr ? denormalizeParam (*spec, value) : value;
}

Steinberg::Vst::ParamValue PLUGIN_API LimiterPlugin::plainParamToNormalized (Steinberg::Vst::ParamID id,
                                                                             Steinberg::Vst::ParamValue value)
{
    const auto* spec = findParamSpec (id);
    return spec != nullptr ? normalizeParam (*spec, value) : value;
}

Steinberg::Vst::ParamValue PLUGIN_API LimiterPlugin::getParamNormalized (Steinberg::Vst::ParamID id)
{
    const auto* spec = findParamSpec (id);
    return spec != nullptr ? normalizeParam (*spec, getParamPlain (id)) : 0.0;
}

Steinberg::tresult PLUGIN_API LimiterPlugin::setParamNormalized (Steinberg::Vst::ParamID id,
                                                                Steinberg::Vst::ParamValue value)
{
    const auto* spec = findParamSpec (id);

    if (spec == nullptr)
        return Steinberg::kResultFalse;

    applyParamPlain (id, denormalizeParam (*spec, value));
    return Steinberg::kResultOk;
}

//==============================================================================
void LimiterPlugin::applyParamPlain (Steinberg::Vst::ParamID id, double plain) noexcept
{
    switch (id)
    {
        case 0: setCeilingDb (static_cast<float> (plain)); break;
        case 1: setThresholdDb (static_cast<float> (plain)); break;
        case 2: setRatio (static_cast<float> (plain)); break;
        case 3: setAttackMs (static_cast<float> (plain)); break;
        case 4: setReleaseMs (static_cast<float> (plain)); break;
        case 5: setLookAheadMs (static_cast<float> (plain)); break;
        case 6: setDarkVuMeter (plain >= 0.5); break;
        case 7: setCompressorEnabled (plain >= 0.5); break;
        default: break;
    }
}

double LimiterPlugin::getParamPlain (Steinberg::Vst::ParamID id) const noexcept
{
    const auto parameters = getParameters();

    switch (id)
    {
        case 0: return parameters.ceilingDb;
        case 1: return parameters.thresholdDb;
        case 2: return parameters.ratio;
        case 3: return parameters.attackMs;
        case 4: return parameters.releaseMs;
        case 5: return parameters.lookAheadMs;
        case 6: return darkVuMeter.load() ? 1.0 : 0.0;
        case 7: return compressorEnabled.load() ? 1.0 : 0.0;
        default: break;
    }

    return 0.0;
}

//==============================================================================
Steinberg::tresult PLUGIN_API LimiterPlugin::setComponentHandler (Steinberg::Vst::IComponentHandler* handler)
{
    componentHandler = handler;
    return Steinberg::kResultTrue;
}

Steinberg::IPlugView* PLUGIN_API LimiterPlugin::createView (Steinberg::FIDString name)
{
    if (name == nullptr || std::strcmp (name, "editor") != 0)
        return nullptr;

    return new LimiterView (*this);
}

//==============================================================================
Steinberg::tresult PLUGIN_API LimiterFactory::queryInterface (const Steinberg::TUID iid, void** obj)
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

Steinberg::tresult PLUGIN_API LimiterFactory::getFactoryInfo (Steinberg::PFactoryInfo* info)
{
    if (info == nullptr)
        return Steinberg::kInvalidArgument;

    std::memset (info, 0, sizeof (*info));
    std::strncpy (info->vendor, "MiniMixer", Steinberg::PFactoryInfo::kNameSize - 1);
    info->flags = Steinberg::PFactoryInfo::kUnicode;

    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API LimiterFactory::getClassInfo (Steinberg::int32 index,
                                                            Steinberg::PClassInfo* info)
{
    if (index != 0 || info == nullptr)
        return Steinberg::kInvalidArgument;

    std::memset (info, 0, sizeof (*info));
    std::memcpy (info->cid, limiterClassId, sizeof (info->cid));
    info->cardinality = Steinberg::PClassInfo::kManyInstances;
    std::strncpy (info->category, kVstAudioEffectClass, Steinberg::PClassInfo::kCategorySize - 1);
    std::strncpy (info->name, "Limiter&Compressor", Steinberg::PClassInfo::kNameSize - 1);

    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API LimiterFactory::createInstance (Steinberg::FIDString cid,
                                                              Steinberg::FIDString iid,
                                                              void** obj)
{
    if (cid == nullptr || iid == nullptr || obj == nullptr)
        return Steinberg::kInvalidArgument;

    if (std::memcmp (cid, limiterClassId, sizeof (Steinberg::TUID)) != 0)
        return Steinberg::kNoInterface;

    auto* plugin = new LimiterPlugin();
    const auto result = plugin->queryInterface (iid, obj);
    plugin->release();

    return result;
}

} // namespace lm
} // namespace minimixer

namespace Steinberg
{
DEF_CLASS_IID (IPlugView)
}

//==============================================================================
namespace
{
    minimixer::lm::LimiterFactory globalLimiterFactory;
}

extern "C"
{
SMTG_EXPORT_SYMBOL Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory()
{
    return &globalLimiterFactory;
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
