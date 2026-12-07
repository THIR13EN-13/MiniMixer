#include "ToneGeneratorNative.h"
#include "ToneGeneratorView.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace minimixer
{
namespace tg
{

const Steinberg::TUID toneGeneratorClassId = { 0x4D6E5474, 0x47656E31, 0x9A1B2C3D, 0x4E5F6071 };
namespace
{
    inline float clampValue (float value, float low, float high) noexcept
    {
        return value < low ? low : (value > high ? high : value);
    }

    inline float decibelsToGain (float decibels, float minusInfinityDb) noexcept
    {
        return decibels <= minusInfinityDb ? 0.0f : std::pow (10.0f, decibels * 0.05f);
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

    constexpr Steinberg::int32 paramCount = 10;

    const ParamSpec paramSpecs[paramCount] =
    {
        { 0, "Waveform",  "",    0.0,   4.0,     0.0,   4, true  },
        { 1, "Antialias", "",    0.0,   1.0,     1.0,   1, false },
        { 2, "Frequency", "Hz",  1.0,   22000.0, 440.0, 0, false },
        { 3, "Wobble",    "",    0.0,   1.0,     0.0,   1, false },
        { 4, "Log Sweep", "",    0.0,   1.0,     0.0,   1, false },
        { 5, "Length",    "s",   0.01,  60.0,    2.0,   0, false },
        { 6, "Phase",     "deg", 0.0,   180.0,   0.0,   0, false },
        { 7, "Target",    "Hz",  1.0,   22000.0, 880.0, 0, false },
        { 8, "Enabled",   "",    0.0,   1.0,     0.0,   1, false },
        { 9, "Level",     "dB", -144.0, 24.0,    0.0,   0, false },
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
ToneGeneratorPlugin::ToneGeneratorPlugin()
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

ToneGeneratorPlugin::~ToneGeneratorPlugin() = default;

//==============================================================================
Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::initialize (Steinberg::FUnknown* context)
{
    return Component::initialize (context);
}

Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::terminate()
{
    return Component::terminate();
}

//==============================================================================
Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::setBusArrangements (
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

Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::getBusArrangement (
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

Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::canProcessSampleSize (Steinberg::int32 symbolicSampleSize)
{
    return symbolicSampleSize == Steinberg::Vst::kSample32 ? Steinberg::kResultTrue
                                                           : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::setupProcessing (Steinberg::Vst::ProcessSetup& setup)
{
    currentSampleRate = setup.sampleRate > 1.0 ? setup.sampleRate : 44100.0;
    resetDsp();
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::setProcessing (Steinberg::TBool /*state*/)
{
    return Steinberg::kResultOk;
}

//==============================================================================
void ToneGeneratorPlugin::resetDsp() noexcept
{
    oscillatorPhase = 0.0;
    modulationPhase = 0.0;
    pinkB0 = pinkB1 = pinkB2 = pinkB3 = pinkB4 = pinkB5 = pinkB6 = 0.0f;
    smoothedGain = 0.0f;
    gainStep = 0.0f;
}

float ToneGeneratorPlugin::nextRandom() noexcept
{
    // xorshift32：返回 [0, 1)
    randomState ^= randomState << 13;
    randomState ^= randomState >> 17;
    randomState ^= randomState << 5;

    return static_cast<float> (randomState & 0x00FFFFFFu)
           / static_cast<float> (0x01000000u);
}

float ToneGeneratorPlugin::polyBlep (double phase, double phaseIncrement) noexcept
{
    if (phaseIncrement <= 0.0)
        return 0.0f;

    if (phase < phaseIncrement)
    {
        const auto t = phase / phaseIncrement;
        return static_cast<float> (t + t - t * t - 1.0);
    }

    if (phase > 1.0 - phaseIncrement)
    {
        const auto t = (phase - 1.0) / phaseIncrement;
        return static_cast<float> (t * t + t + t + 1.0);
    }

    return 0.0f;
}

float ToneGeneratorPlugin::renderSample (const Parameters& parameters) noexcept
{
    auto frequencyHz = parameters.frequency;

    if (parameters.wobble)
    {
        const auto shiftedPhase = modulationPhase + parameters.phaseShiftDegrees / 360.0;
        const auto position = 0.5 - 0.5 * std::cos (6.283185307179586 * shiftedPhase);

        if (parameters.logSweep && frequencyHz > 0.0f && parameters.targetFrequency > 0.0f)
            frequencyHz *= std::pow (parameters.targetFrequency / frequencyHz,
                                     static_cast<float> (position));
        else
            frequencyHz += (parameters.targetFrequency - frequencyHz) * static_cast<float> (position);
    }

    const auto clampedFrequency = clampValue (frequencyHz, 1.0f,
                                              static_cast<float> (currentSampleRate * 0.45));
    const auto phaseIncrement = static_cast<double> (clampedFrequency) / currentSampleRate;
    float sample = 0.0f;

    switch (parameters.waveform)
    {
        case 1: // 锯齿
            sample = static_cast<float> (2.0 * oscillatorPhase - 1.0);
            if (parameters.antialias)
                sample -= polyBlep (oscillatorPhase, phaseIncrement);
            break;

        case 2: // 方波
            sample = oscillatorPhase < 0.5 ? 1.0f : -1.0f;
            if (parameters.antialias)
            {
                sample += polyBlep (oscillatorPhase, phaseIncrement);
                sample -= polyBlep (std::fmod (oscillatorPhase + 0.5, 1.0), phaseIncrement);
            }
            break;

        case 3: // 白噪
            sample = nextRandom() * 2.0f - 1.0f;
            break;

        case 4: // 粉噪
        {
            const auto white = nextRandom() * 2.0f - 1.0f;
            pinkB0 = 0.99886f * pinkB0 + white * 0.0555179f;
            pinkB1 = 0.99332f * pinkB1 + white * 0.0750759f;
            pinkB2 = 0.96900f * pinkB2 + white * 0.1538520f;
            pinkB3 = 0.86650f * pinkB3 + white * 0.3104856f;
            pinkB4 = 0.55000f * pinkB4 + white * 0.5329522f;
            pinkB5 = -0.7616f * pinkB5 - white * 0.0168980f;
            sample = (pinkB0 + pinkB1 + pinkB2 + pinkB3 + pinkB4 + pinkB5 + pinkB6
                      + white * 0.5362f) * 0.11f;
            pinkB6 = white * 0.115926f;
            break;
        }

        default: // 正弦
            sample = static_cast<float> (std::sin (6.283185307179586 * oscillatorPhase));
            break;
    }

    oscillatorPhase += phaseIncrement;
    oscillatorPhase -= std::floor (oscillatorPhase);

    if (parameters.wobble)
    {
        modulationPhase += 1.0 / (static_cast<double> (
            clampValue (parameters.lengthSeconds, 0.01f, 60.0f)) * currentSampleRate);
        modulationPhase -= std::floor (modulationPhase);
    }
    else
    {
        modulationPhase = 0.0;
    }

    return sample;
}

//==============================================================================
Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::process (Steinberg::Vst::ProcessData& data)
{
    if (data.numSamples <= 0)
        return Steinberg::kResultOk;

    const auto parameters = getParameters();
    const auto targetGain = parameters.enabled ? decibelsToGain (parameters.levelDb, -144.0f) : 0.0f;

    const auto rampSamples = currentSampleRate * 0.02;
    gainStep = static_cast<float> ((targetGain - smoothedGain)
                                   / (rampSamples > 1.0 ? rampSamples : 1.0));

    const bool shouldRender = parameters.enabled || smoothedGain > 0.0f;

    if (data.numOutputs > 0 && data.outputs != nullptr)
    {
        auto& output = data.outputs[0];
        output.silenceFlags = 0;

        const auto channels = output.numChannels;

        for (Steinberg::int32 sampleIndex = 0; sampleIndex < data.numSamples; ++sampleIndex)
        {
            smoothedGain += gainStep;

            if (gainStep > 0.0f && smoothedGain > targetGain)
                smoothedGain = targetGain;
            else if (gainStep < 0.0f && smoothedGain < targetGain)
                smoothedGain = targetGain;

            const auto value = shouldRender ? renderSample (parameters) * smoothedGain
                                            : smoothedGain;

            for (Steinberg::int32 channel = 0; channel < channels; ++channel)
            {
                if (auto* destination = output.channelBuffers32[channel])
                    destination[sampleIndex] = value;
            }
        }
    }

    return Steinberg::kResultOk;
}

//==============================================================================
Parameters ToneGeneratorPlugin::getParameters() const
{
    Parameters parameters;
    parameters.waveform = waveform.load();
    parameters.antialias = antialias.load();
    parameters.frequency = frequency.load();
    parameters.wobble = wobble.load();
    parameters.logSweep = logSweep.load();
    parameters.lengthSeconds = lengthSeconds.load();
    parameters.phaseShiftDegrees = phaseShiftDegrees.load();
    parameters.targetFrequency = targetFrequency.load();
    parameters.enabled = enabled.load();
    parameters.levelDb = levelDb.load();
    return parameters;
}

void ToneGeneratorPlugin::setWaveform (int value)
{
    waveform.store (value < 0 ? 0 : (value > 4 ? 4 : value));
}

void ToneGeneratorPlugin::setAntialias (bool value)      { antialias.store (value); }
void ToneGeneratorPlugin::setWobble (bool value)         { wobble.store (value); }
void ToneGeneratorPlugin::setLogSweep (bool value)       { logSweep.store (value); }
void ToneGeneratorPlugin::setEnabled (bool value)        { enabled.store (value); }
void ToneGeneratorPlugin::setFrequency (float value)     { frequency.store (clampValue (value, 1.0f, 22000.0f)); }
void ToneGeneratorPlugin::setLengthSeconds (float value) { lengthSeconds.store (clampValue (value, 0.01f, 60.0f)); }
void ToneGeneratorPlugin::setPhaseShiftDegrees (float v) { phaseShiftDegrees.store (clampValue (v, 0.0f, 180.0f)); }
void ToneGeneratorPlugin::setTargetFrequency (float v)   { targetFrequency.store (clampValue (v, 1.0f, 22000.0f)); }
void ToneGeneratorPlugin::setLevelDb (float value)       { levelDb.store (clampValue (value, -144.0f, 24.0f)); }

//==============================================================================
Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::getState (Steinberg::IBStream* state)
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

Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::setState (Steinberg::IBStream* state)
{
    if (state == nullptr)
        return Steinberg::kInvalidArgument;

    bool applied = false;
    Steinberg::Vst::ParamID id = 0;
    double value = 0.0;

    while (readParamPair (state, id, value))
    {
        if (const auto* spec = findParamSpec (id))
        {
            applyParamPlain (id, denormalizeParam (*spec, value));
            applied = true;
        }
    }

    return applied ? Steinberg::kResultOk : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::setComponentState (Steinberg::IBStream* state)
{
    // 单组件插件：控制器状态与组件状态同源
    return setState (state);
}

Steinberg::int32 PLUGIN_API ToneGeneratorPlugin::getParameterCount ()
{
    return paramCount;
}

Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::getParameterInfo (Steinberg::int32 index,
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

Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::getParamStringByValue (Steinberg::Vst::ParamID id,
                                                                          Steinberg::Vst::ParamValue valueNormalized,
                                                                          Steinberg::Vst::String128 string)
{
    const auto* spec = findParamSpec (id);

    if (spec == nullptr || string == nullptr)
        return Steinberg::kResultFalse;

    const auto plain = denormalizeParam (*spec, valueNormalized);
    char text[64] {};

    if (id == 0)
    {
        static const char* waveNames[] { "Sine", "Saw", "Square", "White", "Pink" };
        const auto waveform = static_cast<int> (plain + 0.5);
        std::strncpy (text, waveNames[waveform < 0 ? 0 : (waveform > 4 ? 4 : waveform)],
                      sizeof (text) - 1);
    }
    else if (spec->stepCount == 1)
    {
        std::strncpy (text, plain >= 0.5 ? "On" : "Off", sizeof (text) - 1);
    }
    else if (spec->units[0] != 0)
    {
        std::snprintf (text, sizeof (text), "%.2f %s", plain, spec->units);
    }
    else
    {
        std::snprintf (text, sizeof (text), "%.2f", plain);
    }

    fillBusName (string, text);
    return Steinberg::kResultOk;
}

Steinberg::Vst::ParamValue PLUGIN_API ToneGeneratorPlugin::normalizedParamToPlain (Steinberg::Vst::ParamID id,
                                                                                   Steinberg::Vst::ParamValue value)
{
    const auto* spec = findParamSpec (id);
    return spec != nullptr ? denormalizeParam (*spec, value) : value;
}

Steinberg::Vst::ParamValue PLUGIN_API ToneGeneratorPlugin::plainParamToNormalized (Steinberg::Vst::ParamID id,
                                                                                   Steinberg::Vst::ParamValue value)
{
    const auto* spec = findParamSpec (id);
    return spec != nullptr ? normalizeParam (*spec, value) : value;
}

Steinberg::Vst::ParamValue PLUGIN_API ToneGeneratorPlugin::getParamNormalized (Steinberg::Vst::ParamID id)
{
    const auto* spec = findParamSpec (id);
    return spec != nullptr ? normalizeParam (*spec, getParamPlain (id)) : 0.0;
}

Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::setParamNormalized (Steinberg::Vst::ParamID id,
                                                                      Steinberg::Vst::ParamValue value)
{
    const auto* spec = findParamSpec (id);

    if (spec == nullptr)
        return Steinberg::kResultFalse;

    applyParamPlain (id, denormalizeParam (*spec, value));
    return Steinberg::kResultOk;
}

//==============================================================================
void ToneGeneratorPlugin::applyParamPlain (Steinberg::Vst::ParamID id, double plain) noexcept
{
    switch (id)
    {
        case 0: setWaveform (static_cast<int> (plain + 0.5)); break;
        case 1: setAntialias (plain >= 0.5); break;
        case 2: setFrequency (static_cast<float> (plain)); break;
        case 3: setWobble (plain >= 0.5); break;
        case 4: setLogSweep (plain >= 0.5); break;
        case 5: setLengthSeconds (static_cast<float> (plain)); break;
        case 6: setPhaseShiftDegrees (static_cast<float> (plain)); break;
        case 7: setTargetFrequency (static_cast<float> (plain)); break;
        case 8: setEnabled (plain >= 0.5); break;
        case 9: setLevelDb (static_cast<float> (plain)); break;
        default: break;
    }
}

double ToneGeneratorPlugin::getParamPlain (Steinberg::Vst::ParamID id) const noexcept
{
    const auto parameters = getParameters();

    switch (id)
    {
        case 0: return parameters.waveform;
        case 1: return parameters.antialias ? 1.0 : 0.0;
        case 2: return parameters.frequency;
        case 3: return parameters.wobble ? 1.0 : 0.0;
        case 4: return parameters.logSweep ? 1.0 : 0.0;
        case 5: return parameters.lengthSeconds;
        case 6: return parameters.phaseShiftDegrees;
        case 7: return parameters.targetFrequency;
        case 8: return parameters.enabled ? 1.0 : 0.0;
        case 9: return parameters.levelDb;
        default: break;
    }

    return 0.0;
}

//==============================================================================
Steinberg::tresult PLUGIN_API ToneGeneratorPlugin::setComponentHandler (Steinberg::Vst::IComponentHandler* handler)
{
    componentHandler = handler;
    return Steinberg::kResultTrue;
}

Steinberg::IPlugView* PLUGIN_API ToneGeneratorPlugin::createView (Steinberg::FIDString name)
{
    if (name == nullptr || std::strcmp (name, "editor") != 0)
        return nullptr;

    return new ToneGeneratorView (*this);
}

//==============================================================================
Steinberg::tresult PLUGIN_API ToneGeneratorFactory::queryInterface (const Steinberg::TUID iid, void** obj)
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

Steinberg::tresult PLUGIN_API ToneGeneratorFactory::getFactoryInfo (Steinberg::PFactoryInfo* info)
{
    if (info == nullptr)
        return Steinberg::kInvalidArgument;

    std::memset (info, 0, sizeof (*info));
    std::strncpy (info->vendor, "MiniMixer", Steinberg::PFactoryInfo::kNameSize - 1);
    std::strncpy (info->url, "", Steinberg::PFactoryInfo::kURLSize - 1);
    std::strncpy (info->email, "", Steinberg::PFactoryInfo::kEmailSize - 1);
    info->flags = Steinberg::PFactoryInfo::kUnicode;

    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API ToneGeneratorFactory::getClassInfo (Steinberg::int32 index,
                                                                  Steinberg::PClassInfo* info)
{
    if (index != 0 || info == nullptr)
        return Steinberg::kInvalidArgument;

    std::memset (info, 0, sizeof (*info));
    std::memcpy (info->cid, toneGeneratorClassId, sizeof (info->cid));
    info->cardinality = Steinberg::PClassInfo::kManyInstances;
    std::strncpy (info->category, kVstAudioEffectClass, Steinberg::PClassInfo::kCategorySize - 1);
    std::strncpy (info->name, "Tone Generator", Steinberg::PClassInfo::kNameSize - 1);

    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API ToneGeneratorFactory::createInstance (Steinberg::FIDString cid,
                                                                    Steinberg::FIDString iid,
                                                                    void** obj)
{
    if (cid == nullptr || iid == nullptr || obj == nullptr)
        return Steinberg::kInvalidArgument;

    if (std::memcmp (cid, toneGeneratorClassId, sizeof (Steinberg::TUID)) != 0)
        return Steinberg::kNoInterface;

    auto* plugin = new ToneGeneratorPlugin();
    const auto result = plugin->queryInterface (iid, obj);
    plugin->release();

    return result;
}

} // namespace tg
} // namespace minimixer

// 精简版 VST3 SDK 未提供 IPlugView 的接口 ID 定义，这里补上。
namespace Steinberg
{
DEF_CLASS_IID (IPlugView)
}

//==============================================================================
namespace
{
    minimixer::tg::ToneGeneratorFactory globalToneGeneratorFactory;
}

extern "C"
{
SMTG_EXPORT_SYMBOL Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory()
{
    return &globalToneGeneratorFactory;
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
