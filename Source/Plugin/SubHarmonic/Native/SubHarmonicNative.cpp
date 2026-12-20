#include "SubHarmonicNative.h"
#include "SubHarmonicView.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>

namespace minimixer
{
namespace subharmonic
{

const Steinberg::TUID subHarmonicClassId = INLINE_UID (
    0x53554248, 0x61726D31, 0x9C2E4A71, 0x53554201); // "SUBH arm1"

namespace
{
constexpr std::uint32_t stateMagic = 0x31425553u; // SUB1
constexpr std::uint32_t stateVersion = 2;

/** 将 ASCII 名称写入 VST3 的 UTF-16 String128。 */
void fillString (Steinberg::Vst::String128 destination, const char* text) noexcept
{
    int index = 0;
    for (; text[index] != 0 && index < 127; ++index)
        destination[index] = static_cast<Steinberg::Vst::TChar> (text[index]);
    destination[index] = 0;
}

/** 普通数值转 VST3 归一化值。 */
float normalizePlain (int index, float plain) noexcept
{
    return parameterToNormalized (index, plain);
}

/** VST3 归一化值转普通数值。 */
float denormalizePlain (int index, double normalized) noexcept
{
    return parameterFromNormalized (index, normalized);
}

/** 从状态流读取一个基础类型。 */
template <typename T>
bool readValue (Steinberg::IBStream* stream, T& value) noexcept
{
    Steinberg::int32 bytesRead = 0;
    return stream != nullptr
           && stream->read (&value, sizeof (T), &bytesRead) == Steinberg::kResultOk
           && bytesRead == static_cast<Steinberg::int32> (sizeof (T));
}

/** 向状态流写入一个基础类型。 */
template <typename T>
bool writeValue (Steinberg::IBStream* stream, const T& value) noexcept
{
    Steinberg::int32 written = 0;
    return stream != nullptr
           && stream->write (const_cast<T*> (&value), sizeof (T), &written)
                  == Steinberg::kResultOk
           && written == static_cast<Steinberg::int32> (sizeof (T));
}
} // namespace

SubHarmonicPlugin::SubHarmonicPlugin()
{
    Steinberg::Vst::String128 inputName {};
    Steinberg::Vst::String128 outputName {};
    fillString (inputName, "Input");
    fillString (outputName, "Output");

    audioInputs.push_back (new Steinberg::Vst::AudioBus (
        inputName, Steinberg::Vst::kMain, Steinberg::Vst::BusInfo::kDefaultActive,
        Steinberg::Vst::SpeakerArr::kStereo));
    audioOutputs.push_back (new Steinberg::Vst::AudioBus (
        outputName, Steinberg::Vst::kMain, Steinberg::Vst::BusInfo::kDefaultActive,
        Steinberg::Vst::SpeakerArr::kStereo));

    for (int index = 0; index < paramCount; ++index)
        parameters[static_cast<std::size_t> (index)].store (
            parameterSpec (index).defaultValue);
    dsp.prepare (currentSampleRate);
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::initialize (Steinberg::FUnknown* context)
{
    return Component::initialize (context);
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::terminate()
{
    componentHandler = nullptr;
    return Component::terminate();
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::setBusArrangements (
    Steinberg::Vst::SpeakerArrangement* inputs, Steinberg::int32 numIns,
    Steinberg::Vst::SpeakerArrangement* outputs, Steinberg::int32 numOuts)
{
    if (inputs == nullptr || outputs == nullptr || numIns != 1 || numOuts != 1)
        return Steinberg::kResultFalse;
    return inputs[0] == Steinberg::Vst::SpeakerArr::kStereo
                   && outputs[0] == Steinberg::Vst::SpeakerArr::kStereo
               ? Steinberg::kResultTrue
               : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::getBusArrangement (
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

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::canProcessSampleSize (
    Steinberg::int32 symbolicSampleSize)
{
    return symbolicSampleSize == Steinberg::Vst::kSample32
               ? Steinberg::kResultTrue
               : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::setupProcessing (
    Steinberg::Vst::ProcessSetup& setup)
{
    if (setup.symbolicSampleSize != Steinberg::Vst::kSample32)
        return Steinberg::kResultFalse;
    currentSampleRate = setup.sampleRate > 1.0 ? setup.sampleRate : 48000.0;
    dsp.prepare (currentSampleRate);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::setProcessing (Steinberg::TBool /*state*/)
{
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::process (Steinberg::Vst::ProcessData& data)
{
    // 宿主自动化通常通过输入参数队列送达；块首应用每个 ID 的最后一个点。
    if (data.inputParameterChanges != nullptr)
    {
        const auto changeCount = data.inputParameterChanges->getParameterCount();
        for (Steinberg::int32 change = 0; change < changeCount; ++change)
        {
            auto* queue = data.inputParameterChanges->getParameterData (change);
            if (queue == nullptr)
                continue;
            const auto id = queue->getParameterId();
            const auto pointCount = queue->getPointCount();
            if (id < static_cast<Steinberg::Vst::ParamID> (paramCount) && pointCount > 0)
            {
                Steinberg::int32 sampleOffset = 0;
                Steinberg::Vst::ParamValue value = 0.0;
                if (queue->getPoint (pointCount - 1, sampleOffset, value)
                    == Steinberg::kResultOk)
                    setParamNormalized (id, value);
            }
        }
    }

    if (data.numSamples <= 0 || data.numInputs < 1 || data.numOutputs < 1)
        return Steinberg::kResultOk;
    if (data.inputs == nullptr || data.outputs == nullptr)
        return Steinberg::kInvalidArgument;

    auto* inputBus = data.inputs[0].channelBuffers32;
    auto* outputBus = data.outputs[0].channelBuffers32;
    if (outputBus == nullptr || outputBus[0] == nullptr || outputBus[1] == nullptr)
        return Steinberg::kInvalidArgument;

    const auto* inputLeft = inputBus != nullptr ? inputBus[0] : nullptr;
    const auto* inputRight = inputBus != nullptr ? inputBus[1] : nullptr;
    std::array<float, paramCount> plainParameters {};
    for (int index = 0; index < paramCount; ++index)
        plainParameters[static_cast<std::size_t> (index)] =
            parameters[static_cast<std::size_t> (index)].load();

    // 所有参数在块首一致读取，滤波器更新与平滑均在 DSP 内完成。
    dsp.process (inputLeft, inputRight, outputBus[0], outputBus[1], data.numSamples,
                 plainParameters.data());
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::getState (Steinberg::IBStream* state)
{
    if (state == nullptr)
        return Steinberg::kInvalidArgument;
    if (! writeValue (state, stateMagic) || ! writeValue (state, stateVersion))
        return Steinberg::kResultFalse;

    const std::uint32_t count = static_cast<std::uint32_t> (paramCount);
    if (! writeValue (state, count))
        return Steinberg::kResultFalse;

    for (int index = 0; index < paramCount; ++index)
    {
        const auto id = static_cast<std::uint32_t> (index);
        const auto normalized = static_cast<double> (
            normalizePlain (index, getParameterPlain (index)));
        if (! writeValue (state, id) || ! writeValue (state, normalized))
            return Steinberg::kResultFalse;
    }
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::setState (Steinberg::IBStream* state)
{
    if (state == nullptr)
        return Steinberg::kInvalidArgument;

    std::uint32_t magic = 0;
    std::uint32_t version = 0;
    std::uint32_t count = 0;
    if (! readValue (state, magic) || magic != stateMagic
        || ! readValue (state, version) || (version != 1 && version != stateVersion)
        || ! readValue (state, count) || count > 64)
        return Steinberg::kResultFalse;

    bool applied = false;
    for (std::uint32_t item = 0; item < count; ++item)
    {
        std::uint32_t id = 0;
        double normalized = 0.0;
        if (! readValue (state, id) || ! readValue (state, normalized))
            return Steinberg::kResultFalse;
        if (id < static_cast<std::uint32_t> (paramCount))
        {
            setParameterPlain (static_cast<int> (id),
                                denormalizePlain (static_cast<int> (id), normalized));
            applied = true;
        }
    }
    return applied ? Steinberg::kResultOk : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::setComponentState (
    Steinberg::IBStream* state)
{
    return setState (state);
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::getParameterInfo (
    Steinberg::int32 index, Steinberg::Vst::ParameterInfo& info)
{
    if (index < 0 || index >= paramCount)
        return Steinberg::kResultFalse;

    const auto& spec = parameterSpec (index);
    std::memset (&info, 0, sizeof (info));
    info.id = static_cast<Steinberg::Vst::ParamID> (index);
    fillString (info.title, spec.title);
    fillString (info.shortTitle, spec.title);
    fillString (info.units, spec.units);
    info.stepCount = spec.stepCount;
    info.defaultNormalizedValue = normalizePlain (index, spec.defaultValue);
    info.unitId = 0;
    info.flags = Steinberg::Vst::ParameterInfo::kCanAutomate;
    if (spec.stepCount > 0)
        info.flags |= Steinberg::Vst::ParameterInfo::kIsList;
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::getParamStringByValue (
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue valueNormalized,
    Steinberg::Vst::String128 string)
{
    if (string == nullptr || id >= static_cast<Steinberg::Vst::ParamID> (paramCount))
        return Steinberg::kResultFalse;

    const auto index = static_cast<int> (id);
    const auto& spec = parameterSpec (index);
    const auto plain = denormalizePlain (index, valueNormalized);
    char text[64] {};
    if (spec.stepCount > 0)
    {
        if (index == paramSubOnly)
            std::snprintf (text, sizeof (text), "%s", plain >= 0.5f ? "SUB" : "Mix");
        else
            std::snprintf (text, sizeof (text), "%s", plain >= 0.5f ? "On" : "Off");
    }
    else if (spec.percent)
    {
        std::snprintf (text, sizeof (text), "%.*f%%", spec.decimals, plain * 100.0f);
    }
    else
    {
        std::snprintf (text, sizeof (text), "%.*f %s", spec.decimals, plain, spec.units);
    }

    fillString (string, text);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::getParamValueByString (
    Steinberg::Vst::ParamID id, Steinberg::Vst::TChar* text,
    Steinberg::Vst::ParamValue& valueNormalized)
{
    if (text == nullptr || id >= static_cast<Steinberg::Vst::ParamID> (paramCount))
        return Steinberg::kResultFalse;

    char narrow[64] {};
    int length = 0;
    for (; length < 63 && text[length] != 0; ++length)
        narrow[length] = text[length] < 128 ? static_cast<char> (text[length]) : '?';
    const auto index = static_cast<int> (id);
    const auto& spec = parameterSpec (index);

    // 允许 "Q 0.707"、"60 Hz" 等带单位或前缀的显示文本。
    const char* cursor = narrow;
    while (*cursor != 0 && *cursor != '-' && *cursor != '+'
           && *cursor != '.' && (*cursor < '0' || *cursor > '9'))
        ++cursor;

    char* parseEnd = nullptr;
    double plain = std::strtod (cursor, &parseEnd);
    if (parseEnd == cursor)
    {
        plain = (std::strstr (narrow, "SUB") != nullptr
                 || std::strstr (narrow, "On") != nullptr
                 || std::strstr (narrow, "on") != nullptr) ? 1.0 : 0.0;
    }
    else if (spec.percent && std::strchr (narrow, '%') != nullptr)
    {
        plain *= 0.01;
    }
    valueNormalized = normalizePlain (index, static_cast<float> (plain));
    return Steinberg::kResultOk;
}

Steinberg::Vst::ParamValue PLUGIN_API SubHarmonicPlugin::normalizedParamToPlain (
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    return id < static_cast<Steinberg::Vst::ParamID> (paramCount)
               ? denormalizePlain (static_cast<int> (id), value)
               : value;
}

Steinberg::Vst::ParamValue PLUGIN_API SubHarmonicPlugin::plainParamToNormalized (
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    return id < static_cast<Steinberg::Vst::ParamID> (paramCount)
               ? normalizePlain (static_cast<int> (id), static_cast<float> (value))
               : value;
}

Steinberg::Vst::ParamValue PLUGIN_API SubHarmonicPlugin::getParamNormalized (
    Steinberg::Vst::ParamID id)
{
    return id < static_cast<Steinberg::Vst::ParamID> (paramCount)
               ? normalizePlain (static_cast<int> (id), getParameterPlain (static_cast<int> (id)))
               : 0.0;
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::setParamNormalized (
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    if (id >= static_cast<Steinberg::Vst::ParamID> (paramCount))
        return Steinberg::kResultFalse;
    setParameterPlain (static_cast<int> (id),
                       denormalizePlain (static_cast<int> (id), value));
    return Steinberg::kResultOk;
}

float SubHarmonicPlugin::getParameterPlain (int index) const noexcept
{
    if (index < 0 || index >= paramCount)
        return 0.0f;
    return parameters[static_cast<std::size_t> (index)].load();
}

void SubHarmonicPlugin::setParameterPlain (int index, float value) noexcept
{
    if (index < 0 || index >= paramCount)
        return;
    const auto& spec = parameterSpec (index);
    if (spec.stepCount > 0)
        value = value >= (spec.minimum + spec.maximum) * 0.5f ? spec.maximum : spec.minimum;
    else
        value = clampFloat (value, spec.minimum, spec.maximum);
    parameters[static_cast<std::size_t> (index)].store (value);
}

void SubHarmonicPlugin::beginParameterGesture (int index)
{
    if (componentHandler != nullptr && index >= 0 && index < paramCount)
        componentHandler->beginEdit (static_cast<Steinberg::Vst::ParamID> (index));
}

void SubHarmonicPlugin::setParameterFromEditor (int index, float value)
{
    if (index < 0 || index >= paramCount)
        return;
    setParameterPlain (index, value);
    if (componentHandler != nullptr)
        componentHandler->performEdit (
            static_cast<Steinberg::Vst::ParamID> (index),
            normalizePlain (index, getParameterPlain (index)));
}

void SubHarmonicPlugin::endParameterGesture (int index)
{
    if (componentHandler != nullptr && index >= 0 && index < paramCount)
        componentHandler->endEdit (static_cast<Steinberg::Vst::ParamID> (index));
}

Steinberg::tresult PLUGIN_API SubHarmonicPlugin::setComponentHandler (
    Steinberg::Vst::IComponentHandler* handler)
{
    componentHandler = handler;
    return Steinberg::kResultTrue;
}

Steinberg::IPlugView* PLUGIN_API SubHarmonicPlugin::createView (Steinberg::FIDString name)
{
    if (name == nullptr || std::strcmp (name, Steinberg::Vst::ViewType::kEditor) != 0)
        return nullptr;
    return new SubHarmonicView (*this);
}

Steinberg::tresult PLUGIN_API SubHarmonicFactory::queryInterface (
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

Steinberg::tresult PLUGIN_API SubHarmonicFactory::getFactoryInfo (
    Steinberg::PFactoryInfo* info)
{
    if (info == nullptr)
        return Steinberg::kInvalidArgument;
    std::memset (info, 0, sizeof (*info));
    std::strncpy (info->vendor, "MiniMixer", Steinberg::PFactoryInfo::kNameSize - 1);
    info->flags = Steinberg::PFactoryInfo::kUnicode;
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SubHarmonicFactory::getClassInfo (
    Steinberg::int32 index, Steinberg::PClassInfo* info)
{
    if (index != 0 || info == nullptr)
        return Steinberg::kInvalidArgument;
    std::memset (info, 0, sizeof (*info));
    std::memcpy (info->cid, subHarmonicClassId, sizeof (info->cid));
    info->cardinality = Steinberg::PClassInfo::kManyInstances;
    std::strncpy (info->category, kVstAudioEffectClass,
                  Steinberg::PClassInfo::kCategorySize - 1);
    std::strncpy (info->name, "SUB Harmonic", Steinberg::PClassInfo::kNameSize - 1);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API SubHarmonicFactory::createInstance (
    Steinberg::FIDString cid, Steinberg::FIDString iid, void** obj)
{
    if (cid == nullptr || iid == nullptr || obj == nullptr)
        return Steinberg::kInvalidArgument;
    if (std::memcmp (cid, subHarmonicClassId, sizeof (Steinberg::TUID)) != 0)
        return Steinberg::kNoInterface;

    auto* plugin = new SubHarmonicPlugin();
    const auto result = plugin->queryInterface (iid, obj);
    plugin->release();
    return result;
}

} // namespace subharmonic
} // namespace minimixer

namespace Steinberg
{
DEF_CLASS_IID (IPlugView)
DEF_CLASS_IID (IPlugFrame)
}

namespace
{
minimixer::subharmonic::SubHarmonicFactory globalSubHarmonicFactory;
}

extern "C"
{
SMTG_EXPORT_SYMBOL Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory()
{
    return &globalSubHarmonicFactory;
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
