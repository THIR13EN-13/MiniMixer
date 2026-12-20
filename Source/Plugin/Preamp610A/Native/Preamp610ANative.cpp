#include "Preamp610ANative.h"
#include "Preamp610AView.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace minimixer {
namespace preamp610a {
namespace {

constexpr std::uint32_t stateMagic = 0x41303136u; // '610A' little endian marker
constexpr std::uint32_t stateVersion = 1u;

struct ParamSpec
{
    Steinberg::Vst::ParamID id;
    const char* title;
    double defaultValue;
    int steps;
};

constexpr ParamSpec specs[parameterCount] {
    { pidInputSelect, "Input Select", 0.0, 1 },
    { pidInputGain,   "Input Gain",   0.0, 2 },
    { pidPolarity,    "Polarity",     0.0, 1 },
    { pidLowEq,       "Low EQ Gain",  0.5, 2 },
    { pidHighEq,      "Hi EQ Gain",   1.0 / 3.0, 3 },
    { pidLevel,       "Level",        0.380584716797, 0 },
    { pidOutput,      "Output",       0.5, 0 },
    { pidPower,       "Power",        1.0, 1 },
    { pidInputPad,    "Input Pad",    0.0, 1 }
};

double clamp01(double value) noexcept
{
    return std::isfinite(value) ? (value < 0.0 ? 0.0 : (value > 1.0 ? 1.0 : value)) : 0.0;
}

const ParamSpec* findSpec(Steinberg::Vst::ParamID id) noexcept
{
    for (const auto& spec : specs) if (spec.id == id) return &spec;
    return nullptr;
}

void fillName(Steinberg::Vst::String128 destination, const char* text) noexcept
{
    int i = 0;
    for (; i < 127 && text[i] != 0; ++i)
        destination[i] = static_cast<Steinberg::Vst::TChar>(text[i]);
    destination[i] = 0;
}

bool writeExact(Steinberg::IBStream* stream, const void* data, Steinberg::int32 size) noexcept
{
    Steinberg::int32 written = 0;
    return stream->write(const_cast<void*>(data), size, &written) == Steinberg::kResultOk
        && written == size;
}

bool readExact(Steinberg::IBStream* stream, void* data, Steinberg::int32 size, bool& eof) noexcept
{
    Steinberg::int32 read = 0;
    const auto result = stream->read(data, size, &read);
    if (result == Steinberg::kResultOk && read == 0) { eof = true; return false; }
    eof = false;
    return result == Steinberg::kResultOk && read == size;
}

const Steinberg::TUID processorClassId = INLINE_UID(
    0x610A4D69, 0x6E694368, 0x8F24D7A1, 0x3C5E9B10);

} // namespace

const Steinberg::TUID preamp610aClassId = INLINE_UID(
    0x610A4D69, 0x6E694368, 0x8F24D7A1, 0x3C5E9B10);

Preamp610APlugin::Preamp610APlugin()
{
    using namespace Steinberg::Vst;
    String128 inputName {}, outputName {};
    fillName(inputName, "Input");
    fillName(outputName, "Output");
    audioInputs.push_back(new AudioBus(inputName, kMain, BusInfo::kDefaultActive, SpeakerArr::kStereo));
    audioOutputs.push_back(new AudioBus(outputName, kMain, BusInfo::kDefaultActive, SpeakerArr::kStereo));
    dsp.prepare(sampleRate, 2);
}

Preamp610APlugin::~Preamp610APlugin() = default;

Steinberg::tresult PLUGIN_API Preamp610APlugin::initialize(Steinberg::FUnknown* context)
{
    return Component::initialize(context);
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::terminate()
{
    return Component::terminate();
}

DspParameters Preamp610APlugin::parameters() const noexcept
{
    DspParameters p;
    p.inputSelect = inputSelect.load(std::memory_order_relaxed);
    p.inputPad = inputPad.load(std::memory_order_relaxed);
    p.inputGain = inputGain.load(std::memory_order_relaxed);
    p.polarity = polarity.load(std::memory_order_relaxed);
    p.lowEq = lowEq.load(std::memory_order_relaxed);
    p.hiEq = highEq.load(std::memory_order_relaxed);
    p.level = level.load(std::memory_order_relaxed);
    p.output = output.load(std::memory_order_relaxed);
    p.power = power.load(std::memory_order_relaxed);
    return p;
}

void Preamp610APlugin::applyNormalized(Steinberg::Vst::ParamID id, double value) noexcept
{
    value = clamp01(value);
    if (const auto* spec = findSpec(id); spec != nullptr && spec->steps > 0)
        value = std::round(value * spec->steps) / spec->steps;
    switch (id)
    {
        case pidInputSelect: inputSelect.store(value, std::memory_order_relaxed); break;
        case pidInputPad: inputPad.store(value, std::memory_order_relaxed); break;
        case pidInputGain: inputGain.store(value, std::memory_order_relaxed); break;
        case pidPolarity: polarity.store(value, std::memory_order_relaxed); break;
        case pidLowEq: lowEq.store(value, std::memory_order_relaxed); break;
        case pidHighEq: highEq.store(value, std::memory_order_relaxed); break;
        case pidLevel: level.store(value, std::memory_order_relaxed); break;
        case pidOutput: output.store(value, std::memory_order_relaxed); break;
        case pidPower: power.store(value, std::memory_order_relaxed); break;
        default: break;
    }
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::getParameterInfo(
    Steinberg::int32 index, Steinberg::Vst::ParameterInfo& info)
{
    if (index < 0 || index >= parameterCount) return Steinberg::kInvalidArgument;
    const auto& spec = specs[index];
    info = {};
    info.id = spec.id;
    fillName(info.title, spec.title);
    fillName(info.shortTitle, spec.title);
    info.stepCount = spec.steps;
    info.defaultNormalizedValue = spec.defaultValue;
    info.flags = Steinberg::Vst::ParameterInfo::kCanAutomate;
    if (spec.steps == 1) info.flags |= Steinberg::Vst::ParameterInfo::kIsList;
    return Steinberg::kResultOk;
}

Steinberg::Vst::ParamValue PLUGIN_API Preamp610APlugin::normalizedParamToPlain(
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    const auto* spec = findSpec(id);
    return spec ? clamp01(value) : 0.0;
}

Steinberg::Vst::ParamValue PLUGIN_API Preamp610APlugin::plainParamToNormalized(
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    return findSpec(id) ? clamp01(value) : 0.0;
}

Steinberg::Vst::ParamValue PLUGIN_API Preamp610APlugin::getParamNormalized(Steinberg::Vst::ParamID id)
{
    switch (id)
    {
        case pidInputSelect: return inputSelect.load();
        case pidInputPad: return inputPad.load();
        case pidInputGain: return inputGain.load();
        case pidPolarity: return polarity.load();
        case pidLowEq: return lowEq.load();
        case pidHighEq: return highEq.load();
        case pidLevel: return level.load();
        case pidOutput: return output.load();
        case pidPower: return power.load();
        default: return 0.0;
    }
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::setParamNormalized(
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    if (findSpec(id) == nullptr) return Steinberg::kInvalidArgument;
    applyNormalized(id, value);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::getParamStringByValue(
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value, Steinberg::Vst::String128 text)
{
    value = clamp01(value);
    char ascii[64] {};
    switch (id)
    {
        case pidInputSelect: std::snprintf(ascii, sizeof(ascii), value < 0.5 ? "Line" : "Mic"); break;
        case pidInputPad: std::snprintf(ascii, sizeof(ascii), value < 0.5 ? "Off" : "-20 dB"); break;
        case pidInputGain:
            std::snprintf(ascii, sizeof(ascii), value < 0.25 ? "Lo" : (value < 0.75 ? "Off" : "Hi")); break;
        case pidPolarity: std::snprintf(ascii, sizeof(ascii), value < 0.5 ? "0" : "180"); break;
        case pidLowEq:
        {
            static constexpr const char* labels[3] { "-6 dB", "0 dB", "+6 dB" };
            std::snprintf(ascii, sizeof(ascii), "%s", labels[static_cast<int>(std::lround(value * 2.0))]); break;
        }
        case pidHighEq:
        {
            static constexpr const char* labels[4] { "-6 dB", "0 dB", "+3 dB", "+6 dB" };
            std::snprintf(ascii, sizeof(ascii), "%s", labels[static_cast<int>(std::lround(value * 3.0))]); break;
        }
        case pidLevel: std::snprintf(ascii, sizeof(ascii), "%.1f", value * 100.0); break;
        case pidOutput: std::snprintf(ascii, sizeof(ascii), "%.1f", value * 100.0); break;
        case pidPower: std::snprintf(ascii, sizeof(ascii), value < 0.5 ? "Off" : "On"); break;
        default: return Steinberg::kInvalidArgument;
    }
    fillName(text, ascii);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::setComponentHandler(
    Steinberg::Vst::IComponentHandler* handler)
{
    componentHandler = handler;
    return Steinberg::kResultOk;
}

void Preamp610APlugin::beginParameterGesture(Steinberg::Vst::ParamID id)
{
    if (componentHandler) componentHandler->beginEdit(id);
}

void Preamp610APlugin::endParameterGesture(Steinberg::Vst::ParamID id)
{
    if (componentHandler) componentHandler->endEdit(id);
}

void Preamp610APlugin::setParameterFromEditor(Steinberg::Vst::ParamID id, double value)
{
    if (setParamNormalized(id, value) == Steinberg::kResultOk && componentHandler)
        componentHandler->performEdit(id, getParamNormalized(id));
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::setBusArrangements(
    Steinberg::Vst::SpeakerArrangement* inputs, Steinberg::int32 numInputs,
    Steinberg::Vst::SpeakerArrangement* outputs, Steinberg::int32 numOutputs)
{
    if (numInputs != 1 || numOutputs != 1 || inputs == nullptr || outputs == nullptr)
        return Steinberg::kResultFalse;
    if (inputs[0] != outputs[0]
        || (inputs[0] != Steinberg::Vst::SpeakerArr::kMono
            && inputs[0] != Steinberg::Vst::SpeakerArr::kStereo))
        return Steinberg::kResultFalse;
    arrangement = inputs[0];
    if (auto* inputBus = dynamic_cast<Steinberg::Vst::AudioBus*>(audioInputs[0].get()))
        inputBus->setArrangement(arrangement);
    if (auto* outputBus = dynamic_cast<Steinberg::Vst::AudioBus*>(audioOutputs[0].get()))
        outputBus->setArrangement(arrangement);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::getBusArrangement(
    Steinberg::Vst::BusDirection direction, Steinberg::int32 index,
    Steinberg::Vst::SpeakerArrangement& result)
{
    if (index != 0) return Steinberg::kInvalidArgument;
    result = direction == Steinberg::Vst::kInput || direction == Steinberg::Vst::kOutput
           ? arrangement : Steinberg::Vst::SpeakerArr::kEmpty;
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::canProcessSampleSize(Steinberg::int32 size)
{
    return size == Steinberg::Vst::kSample32 ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::setupProcessing(Steinberg::Vst::ProcessSetup& setup)
{
    sampleRate = setup.sampleRate > 1000.0 ? setup.sampleRate : 48000.0;
    const int channels = arrangement == Steinberg::Vst::SpeakerArr::kMono ? 1 : 2;
    dsp.prepare(sampleRate, channels);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::process(Steinberg::Vst::ProcessData& data)
{
    if (data.numSamples <= 0) return Steinberg::kResultOk;
    if (data.symbolicSampleSize != Steinberg::Vst::kSample32
        || data.numInputs < 1 || data.numOutputs < 1
        || data.inputs == nullptr || data.outputs == nullptr)
        return Steinberg::kInvalidArgument;
    const auto& inputBus = data.inputs[0];
    auto& outputBus = data.outputs[0];
    const int channels = inputBus.numChannels;
    if (channels < 1 || channels > 2 || outputBus.numChannels != channels
        || inputBus.channelBuffers32 == nullptr || outputBus.channelBuffers32 == nullptr)
        return Steinberg::kInvalidArgument;

    if (data.inputParameterChanges != nullptr)
    {
        const int queueCount = data.inputParameterChanges->getParameterCount();
        for (int q = 0; q < queueCount; ++q)
        {
            auto* queue = data.inputParameterChanges->getParameterData(q);
            if (queue == nullptr || queue->getPointCount() <= 0) continue;
            const auto id = queue->getParameterId();
            if (findSpec(id) == nullptr) continue;
            Steinberg::int32 offset = 0;
            Steinberg::Vst::ParamValue value = 0.0;
            if (queue->getPoint(0, offset, value) == Steinberg::kResultOk && offset <= 0)
                setParamNormalized(id, value);
        }
    }

    const float* inputs[2] { inputBus.channelBuffers32[0], inputBus.channelBuffers32[1] };
    float* outputs[2] { outputBus.channelBuffers32[0], outputBus.channelBuffers32[1] };
    dsp.process(inputs, outputs, channels, data.numSamples, parameters());
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::getState(Steinberg::IBStream* state)
{
    if (state == nullptr) return Steinberg::kInvalidArgument;
    if (!writeExact(state, &stateMagic, sizeof(stateMagic))
        || !writeExact(state, &stateVersion, sizeof(stateVersion)))
        return Steinberg::kResultFalse;
    for (const auto& spec : specs)
    {
        const auto id = spec.id;
        const double value = getParamNormalized(id);
        if (!writeExact(state, &id, sizeof(id)) || !writeExact(state, &value, sizeof(value)))
            return Steinberg::kResultFalse;
    }
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::setState(Steinberg::IBStream* state)
{
    if (state == nullptr) return Steinberg::kInvalidArgument;
    std::uint32_t magic = 0, version = 0;
    bool eof = false;
    if (!readExact(state, &magic, sizeof(magic), eof) || magic != stateMagic
        || !readExact(state, &version, sizeof(version), eof) || version != stateVersion)
        return Steinberg::kResultFalse;
    for (const auto& spec : specs)
    {
        Steinberg::Vst::ParamID id = 0;
        double value = 0.0;
        if (!readExact(state, &id, sizeof(id), eof))
        {
            if (&spec == &specs[parameterCount - 1] && eof)
            {
                setParamNormalized(pidInputPad, 0.0);
                break; // Version 1 states written before Input Pad have eight entries.
            }
            return Steinberg::kResultFalse;
        }
        if (id != spec.id || !readExact(state, &value, sizeof(value), eof) || !std::isfinite(value))
            return Steinberg::kResultFalse;
        setParamNormalized(id, value);
    }
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Preamp610APlugin::setComponentState(Steinberg::IBStream* state)
{
    return setState(state);
}

Steinberg::IPlugView* PLUGIN_API Preamp610APlugin::createView(Steinberg::FIDString name)
{
    if (name != nullptr && std::strcmp(name, Steinberg::Vst::ViewType::kEditor) == 0)
        return new Preamp610AView(*this);
    return nullptr;
}

Steinberg::tresult PLUGIN_API Preamp610AFactory::queryInterface(
    const Steinberg::TUID iid, void** object)
{
    if (object == nullptr) return Steinberg::kInvalidArgument;
    const auto requested = Steinberg::FUID::fromTUID(iid);
    if (requested == Steinberg::FUnknown::iid || requested == Steinberg::IPluginFactory::iid)
    {
        *object = static_cast<Steinberg::IPluginFactory*>(this);
        addRef();
        return Steinberg::kResultOk;
    }
    *object = nullptr;
    return Steinberg::kNoInterface;
}

Steinberg::tresult PLUGIN_API Preamp610AFactory::getFactoryInfo(Steinberg::PFactoryInfo* info)
{
    if (info == nullptr) return Steinberg::kInvalidArgument;
    std::memset(info, 0, sizeof(*info));
    std::strncpy(info->vendor, "MiniMixer", Steinberg::PFactoryInfo::kNameSize - 1);
    info->flags = Steinberg::PFactoryInfo::kUnicode;
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Preamp610AFactory::getClassInfo(
    Steinberg::int32 index, Steinberg::PClassInfo* info)
{
    if (index != 0 || info == nullptr) return Steinberg::kInvalidArgument;
    std::memset(info, 0, sizeof(*info));
    std::memcpy(info->cid, preamp610aClassId, sizeof(info->cid));
    info->cardinality = Steinberg::PClassInfo::kManyInstances;
    std::strncpy(info->category, kVstAudioEffectClass, Steinberg::PClassInfo::kCategorySize - 1);
    std::strncpy(info->name, "Mini 610 A", Steinberg::PClassInfo::kNameSize - 1);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Preamp610AFactory::createInstance(
    Steinberg::FIDString cid, Steinberg::FIDString iid, void** object)
{
    if (cid == nullptr || iid == nullptr || object == nullptr) return Steinberg::kInvalidArgument;
    if (std::memcmp(cid, preamp610aClassId, sizeof(Steinberg::TUID)) != 0)
        return Steinberg::kNoInterface;
    auto* plugin = new Preamp610APlugin();
    const auto result = plugin->queryInterface(iid, object);
    plugin->release();
    return result;
}

} // namespace preamp610a
} // namespace minimixer

namespace Steinberg {
DEF_CLASS_IID(IPlugView)
DEF_CLASS_IID(IPlugFrame)
}

namespace {
minimixer::preamp610a::Preamp610AFactory globalFactory;
}

extern "C" {
SMTG_EXPORT_SYMBOL Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory()
{
    globalFactory.addRef();
    return &globalFactory;
}
SMTG_EXPORT_SYMBOL bool InitDll() { return true; }
SMTG_EXPORT_SYMBOL bool ExitDll() { return true; }
}
