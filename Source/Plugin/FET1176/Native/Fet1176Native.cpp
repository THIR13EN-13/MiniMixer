#include "Fet1176Native.h"
#include "Fet1176View.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace minimixer {
namespace fet1176 {
namespace {
using Steinberg::Vst::ParamID;
using Steinberg::Vst::ParamValue;

constexpr std::uint32_t stateMagic = 0x44313146u; // 'F11D' little endian marker
constexpr std::uint32_t stateVersion = 3u;

struct ParamSpec
{
    ParamID id;
    const char* title;
    const char* units;
    double minimum;
    double maximum;
    double defaultValue;
    int steps;
    bool readOnly;
};

constexpr ParamSpec specs[parameterCount] {
    // 前 storedParameterCount 项决定状态流顺序，不能随意插入或重排。
    // 新实例：Input 30、Output 18、Attack 3 刻度、Release 12 点方向。
    { pidInput,       "Input",   "",   0.0,   1.0,  0.375, 0, false },
    { pidOutput,      "Output",  "",    0.0,   1.0,  0.625, 0, false },
    { pidAttack,      "Attack",  "",    0.0,   1.0, 1.0 / 3.0, 0, false },
    { pidRelease,     "Release", "",    0.0,   1.0, 0.5, 0, false },
    { pidRatio4,      "Ratio 4", "",    0.0,   1.0, 1.0, 1, false },
    { pidRatio8,      "Ratio 8", "",    0.0,   1.0, 0.0, 1, false },
    { pidRatio12,     "Ratio 12","",    0.0,   1.0, 0.0, 1, false },
    { pidRatio20,     "Ratio 20","",    0.0,   1.0, 0.0, 1, false },
    { pidRatioAll,    "Ratio ALL","",   0.0,   1.0, 0.0, 1, false },
    { pidPower,       "Power",   "",    0.0,   1.0, 1.0, 1, false },
    { pidQuality,     "Quality", "",    0.0,   2.0, 0.0, 2, false },
    { pidLink,        "Link I/O","",    0.0,   1.0, 0.0, 1, false },
    { pidGrMeter,     "GR",      "dB",  0.0,  46.0, 0.0, 0, true  },
    { pidOutputMeter, "Out",     "dB", -60.0, 12.0, -60.0, 0, true  },
    { pidInputMeter,  "In",      "dB", -60.0, 12.0, -60.0, 0, true  }
};

double finiteClamp (double x, double low, double high) noexcept
{
    if (! (x >= low)) return low;
    if (! (x <= high)) return high;
    return x;
}

double normalized (const ParamSpec& s, double plain) noexcept
{
    return finiteClamp ((plain - s.minimum) / (s.maximum - s.minimum), 0.0, 1.0);
}

double plain (const ParamSpec& s, double value) noexcept
{
    auto result = s.minimum + finiteClamp (value, 0.0, 1.0) * (s.maximum - s.minimum);
    if (s.steps > 0 && ! s.readOnly)
        result = std::round (result);
    return result;
}

// Input/Output 的 plain 值就是归一化位置；面板标签由 getParamString 单独
// 映射到 ∞/48/36/30/24/18/12/6/0。这样不会把 48 错放到 ∞ 的端点。
double toPanelPlain (ParamID, double normalizedValue) noexcept
{
    return normalizedValue;
}

double fromPanelPlain (ParamID, double plainValue) noexcept
{
    return plainValue;
}

const wchar_t* panelKnobLabel (double value, wchar_t buffer[32]) noexcept
{
    static constexpr double positions[8] { 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875, 1.0 };
    static constexpr int numbers[8] { 48, 36, 30, 24, 18, 12, 6, 0 };
    if (value <= 1.0e-7) return L"\x221E";
    auto nearest = 0;
    for (int i = 1; i < 8; ++i)
        if (std::fabs (value - positions[i]) < std::fabs (value - positions[nearest]))
            nearest = i;
    std::swprintf (buffer, 32, L"%d", numbers[nearest]);
    return buffer;
}

const ParamSpec* findSpec (ParamID id) noexcept
{
    for (const auto& s : specs)
        if (s.id == id) return &s;
    return nullptr;
}

bool readExact (Steinberg::IBStream* stream, void* data, Steinberg::int32 size,
                bool& endOfStream) noexcept
{
    Steinberg::int32 bytes = 0;
    const auto result = stream->read (data, size, &bytes);
    if (result == Steinberg::kResultOk && bytes == 0)
    {
        endOfStream = true;
        return false;
    }
    endOfStream = false;
    return result == Steinberg::kResultOk && bytes == size;
}

bool writeExact (Steinberg::IBStream* stream, const void* data, Steinberg::int32 size) noexcept
{
    Steinberg::int32 written = 0;
    return stream->write (const_cast<void*> (data), size, &written) == Steinberg::kResultOk
           && written == size;
}

void fillName (Steinberg::Vst::String128 destination, const char* text) noexcept
{
    int i = 0;
    for (; i < 127 && text[i] != 0; ++i)
        destination[i] = static_cast<Steinberg::Vst::TChar> (text[i]);
    destination[i] = 0;
}
}

const Steinberg::TUID fet1176ProcessorClassId = INLINE_UID (
    0x7A808F86, 0x6DBF4C28, 0xADE3E2A4, 0xB0999E5F);

Fet1176Plugin::Fet1176Plugin()
{
    using namespace Steinberg::Vst;
    String128 inputName {}, outputName {};
    fillName (inputName, "Input");
    fillName (outputName, "Output");
    audioInputs.push_back (new AudioBus (inputName, kMain, BusInfo::kDefaultActive, SpeakerArr::kStereo));
    audioOutputs.push_back (new AudioBus (outputName, kMain, BusInfo::kDefaultActive, SpeakerArr::kStereo));
    dsp.prepare (sampleRate, 2);
}

Fet1176Plugin::~Fet1176Plugin() = default;

Steinberg::tresult PLUGIN_API Fet1176Plugin::initialize (Steinberg::FUnknown* context)
{
    return Component::initialize (context);
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::terminate()
{
    return Component::terminate();
}

DspParameters Fet1176Plugin::parameters() const noexcept
{
    DspParameters p;
    p.input = input.load (std::memory_order_relaxed);
    p.outputDb = outputDb.load (std::memory_order_relaxed);
    p.attackPosition = attack.load (std::memory_order_relaxed);
    p.releasePosition = releasePosition.load (std::memory_order_relaxed);
    const auto ratio = ratioMask.load (std::memory_order_relaxed);
    p.ratioMask = ratio == 16u ? 15u : ratio;
    p.quality = 0; // 用户要求固定 1x；旧 Quality 状态不再影响音频。
    p.power = power.load (std::memory_order_relaxed);
    return p;
}

double Fet1176Plugin::plainValue (ParamID id) const noexcept
{
    switch (id)
    {
        case pidInput: return input.load() / 10.0;
        case pidOutput: return outputDb.load();
        case pidAttack: return attack.load();
        case pidRelease: return releasePosition.load();
        case pidRatio4: return (ratioMask.load() & 1u) ? 1.0 : 0.0;
        case pidRatio8: return (ratioMask.load() & 2u) ? 1.0 : 0.0;
        case pidRatio12: return (ratioMask.load() & 4u) ? 1.0 : 0.0;
        case pidRatio20: return (ratioMask.load() & 8u) ? 1.0 : 0.0;
        case pidRatioAll: return ratioMask.load() == 16u ? 1.0 : 0.0;
        case pidPower: return power.load() ? 1.0 : 0.0;
        case pidQuality: return 0.0; // 隐藏的兼容 ID，固定显示 1x。
        case pidLink: return linkInputOutput.load() ? 1.0 : 0.0;
        case pidGrMeter: return grMeter.load();
        case pidInputMeter: return inputMeter.load();
        case pidOutputMeter: return outputMeter.load();
        default: return 0.0;
    }
}

void Fet1176Plugin::applyPlain (ParamID id, double value) noexcept
{
    switch (id)
    {
        case pidInput:
        {
            auto next = finiteClamp (value, 0, 1);
            if (linkInputOutput.load (std::memory_order_relaxed))
            {
                const auto oldInput = input.load() / 10.0;
                const auto oldOutput = outputDb.load();
                const auto sum = oldInput + oldOutput;
                next = finiteClamp (next, (std::max) (0.0, sum - 1.0),
                                    (std::min) (1.0, sum));
                outputDb.store (static_cast<float> (sum - next));
            }
            input.store (static_cast<float> (next * 10.0));
            break;
        }
        case pidOutput:
        {
            auto next = finiteClamp (value, 0, 1);
            if (linkInputOutput.load (std::memory_order_relaxed))
            {
                const auto oldInput = input.load() / 10.0;
                const auto oldOutput = outputDb.load();
                const auto sum = oldInput + oldOutput;
                next = finiteClamp (next, (std::max) (0.0, sum - 1.0),
                                    (std::min) (1.0, sum));
                input.store (static_cast<float> ((sum - next) * 10.0));
            }
            outputDb.store (static_cast<float> (next));
            break;
        }
        case pidAttack: attack.store (static_cast<float> (finiteClamp (value, 0, 1))); break;
        case pidRelease: releasePosition.store (static_cast<float> (finiteClamp (value, 0, 1))); break;
        case pidRatio4: case pidRatio8: case pidRatio12: case pidRatio20: case pidRatioAll:
        {
            const auto selection = id == pidRatio4 ? 1u : id == pidRatio8 ? 2u
                                    : id == pidRatio12 ? 4u : id == pidRatio20 ? 8u : 16u;
            // 五选一：关闭当前已选键不会制造空档；开启任一键会清除其他键。
            if (value >= 0.5 || ratioMask.load() == selection)
                ratioMask.store (selection);
            break;
        }
        case pidPower: power.store (value >= 0.5); break;
        case pidQuality: quality.store (0); break; // 兼容旧 ID，不启用过采样。
        case pidLink: linkInputOutput.store (value >= 0.5); break;
        default: break;
    }
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::getParameterInfo (Steinberg::int32 index,
                                                               Steinberg::Vst::ParameterInfo& info)
{
    if (index < 0 || index >= parameterCount) return Steinberg::kInvalidArgument;
    const auto& s = specs[index];
    info = {};
    info.id = s.id;
    fillName (info.title, s.title);
    fillName (info.shortTitle, s.title);
    fillName (info.units, s.units);
    info.stepCount = s.steps;
    info.defaultNormalizedValue = normalized (s, s.defaultValue);
    info.unitId = 0;
    info.flags = s.readOnly
                     ? Steinberg::Vst::ParameterInfo::kIsReadOnly
                     : Steinberg::Vst::ParameterInfo::kCanAutomate
                           | (s.steps == 1 ? Steinberg::Vst::ParameterInfo::kIsList : 0);
    if (s.id == pidQuality)
        info.flags = Steinberg::Vst::ParameterInfo::kIsHidden;
    return Steinberg::kResultOk;
}

ParamValue PLUGIN_API Fet1176Plugin::normalizedParamToPlain (ParamID id, ParamValue value)
{
    const auto* s = findSpec (id);
    return s ? toPanelPlain (id, plain (*s, value)) : 0.0;
}

ParamValue PLUGIN_API Fet1176Plugin::plainParamToNormalized (ParamID id, ParamValue value)
{
    const auto* s = findSpec (id);
    return s ? normalized (*s, fromPanelPlain (id, value)) : 0.0;
}

ParamValue PLUGIN_API Fet1176Plugin::getParamNormalized (ParamID id)
{
    const auto* s = findSpec (id);
    return s ? normalized (*s, plainValue (id)) : 0.0;
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::setParamNormalized (ParamID id, ParamValue value)
{
    const auto* s = findSpec (id);
    if (s == nullptr || s->readOnly) return Steinberg::kInvalidArgument;
    applyPlain (id, plain (*s, value));
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::getParamStringByValue (ParamID id, ParamValue value,
                                                                    Steinberg::Vst::String128 text)
{
    const auto* s = findSpec (id);
    if (! s) return Steinberg::kInvalidArgument;
    const auto v = toPanelPlain (id, plain (*s, value));
    char ascii[64] {};
    if (id == pidQuality)
        std::snprintf (ascii, sizeof (ascii), "1X");
    else if (id == pidPower)
        std::snprintf (ascii, sizeof (ascii), v >= 0.5 ? "ON" : "OFF");
    else if (id == pidRatio4 || id == pidRatio8 || id == pidRatio12 || id == pidRatio20
             || id == pidRatioAll)
        std::snprintf (ascii, sizeof (ascii), v >= 0.5 ? "IN" : "OUT");
    else if (id == pidInput || id == pidOutput)
    {
        wchar_t label[32] {};
        const auto* wide = panelKnobLabel (value, label);
        int length = 0;
        for (; wide[length] != 0 && length < 31; ++length)
            ascii[length] = wide[length] == L'\x221E' ? 'i' : static_cast<char> (wide[length]);
        ascii[length] = 0;
        if (wide[0] == L'\x221E') std::snprintf (ascii, sizeof (ascii), "inf");
    }
    else if (id == pidAttack)
        std::snprintf (ascii, sizeof (ascii), "%.2f ms",
                       RevDNetwork::attackSeconds (v) * 1000.0);
    else if (id == pidRelease)
        std::snprintf (ascii, sizeof (ascii), "%.0f ms",
                       RevDNetwork::releaseSeconds (v) * 1000.0);
    else
        std::snprintf (ascii, sizeof (ascii), "%.1f %s", v, s->units);
    fillName (text, ascii);
    return Steinberg::kResultOk;
}

void Fet1176Plugin::beginParameterGesture (ParamID id)
{
    if (componentHandler) componentHandler->beginEdit (id);
}

void Fet1176Plugin::setParameterFromEditor (ParamID id, double value)
{
    if (setParamNormalized (id, value) == Steinberg::kResultOk && componentHandler)
        componentHandler->performEdit (id, getParamNormalized (id));
}

void Fet1176Plugin::beginLinkedGesture (ParamID movedId)
{
    beginParameterGesture (movedId);
    if (linkInputOutput.load (std::memory_order_relaxed)
        && (movedId == pidInput || movedId == pidOutput) && componentHandler)
        componentHandler->beginEdit (movedId == pidInput ? pidOutput : pidInput);
}

void Fet1176Plugin::endLinkedGesture (ParamID movedId)
{
    if (linkInputOutput.load (std::memory_order_relaxed)
        && (movedId == pidInput || movedId == pidOutput) && componentHandler)
        componentHandler->endEdit (movedId == pidInput ? pidOutput : pidInput);
    endParameterGesture (movedId);
}

void Fet1176Plugin::setLinkedPanelFromEditor (ParamID movedId, double normalizedValue,
                                              bool notify)
{
    if (! linkInputOutput.load (std::memory_order_relaxed)
        || (movedId != pidInput && movedId != pidOutput))
    {
        if (notify) setParameterFromEditor (movedId, normalizedValue);
        else setParamNormalized (movedId, normalizedValue);
        return;
    }

    const auto otherId = movedId == pidInput ? pidOutput : pidInput;
    setParamNormalized (movedId, normalizedValue);
    if (notify && componentHandler)
    {
        componentHandler->performEdit (movedId, getParamNormalized (movedId));
        componentHandler->performEdit (otherId, getParamNormalized (otherId));
    }
}

void Fet1176Plugin::selectRatioFromEditor (ParamID id)
{
    static constexpr ParamID ids[5] {
        pidRatio4, pidRatio8, pidRatio12, pidRatio20, pidRatioAll
    };
    constexpr unsigned bits[5] { 1u, 2u, 4u, 8u, 16u };
    const auto previous = ratioMask.load();
    auto selected = -1;
    for (int i = 0; i < 5; ++i)
        if (ids[i] == id) selected = i;
    if (selected < 0 || previous == bits[selected]) return;

    if (componentHandler)
        for (int i = 0; i < 5; ++i)
            if (bits[i] == previous || i == selected)
                componentHandler->beginEdit (ids[i]);

    setParamNormalized (id, 1.0);
    for (int i = 0; i < 5; ++i)
    {
        if (bits[i] == previous || i == selected)
        {
            if (componentHandler)
                componentHandler->performEdit (ids[i], getParamNormalized (ids[i]));
        }
    }
    if (componentHandler)
        for (int i = 0; i < 5; ++i)
            if (bits[i] == previous || i == selected)
                componentHandler->endEdit (ids[i]);
}

void Fet1176Plugin::endParameterGesture (ParamID id)
{
    if (componentHandler) componentHandler->endEdit (id);
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::setComponentHandler (Steinberg::Vst::IComponentHandler* handler)
{
    componentHandler = handler;
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::setBusArrangements (Steinberg::Vst::SpeakerArrangement* in,
                                                                Steinberg::int32 numIn,
                                                                Steinberg::Vst::SpeakerArrangement* out,
                                                                Steinberg::int32 numOut)
{
    if (numIn != 1 || numOut != 1 || in == nullptr || out == nullptr)
        return Steinberg::kResultFalse;
    if (in[0] != Steinberg::Vst::SpeakerArr::kStereo
        || out[0] != Steinberg::Vst::SpeakerArr::kStereo)
        return Steinberg::kResultFalse;
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::getBusArrangement (Steinberg::Vst::BusDirection dir,
                                                                Steinberg::int32 index,
                                                                Steinberg::Vst::SpeakerArrangement& arrangement)
{
    if (index != 0) return Steinberg::kInvalidArgument;
    arrangement = (dir == Steinberg::Vst::kInput || dir == Steinberg::Vst::kOutput)
                      ? Steinberg::Vst::SpeakerArr::kStereo : Steinberg::Vst::SpeakerArr::kEmpty;
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::canProcessSampleSize (Steinberg::int32 size)
{
    return size == Steinberg::Vst::kSample32 ? Steinberg::kResultTrue : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::setupProcessing (Steinberg::Vst::ProcessSetup& setup)
{
    sampleRate = setup.sampleRate > 1000.0 ? setup.sampleRate : 48000.0;
    dsp.prepare (sampleRate, 2);
    monoDownmix.resize (static_cast<std::size_t> (setup.maxSamplesPerBlock));
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::process (Steinberg::Vst::ProcessData& data)
{
    if (data.numSamples <= 0) return Steinberg::kResultOk;
    if (data.symbolicSampleSize != Steinberg::Vst::kSample32)
        return Steinberg::kInvalidArgument;
    if (data.numInputs < 1 || data.numOutputs < 1
        || data.inputs == nullptr || data.outputs == nullptr)
        return Steinberg::kInvalidArgument;

    const auto* inputBus = &data.inputs[0];
    auto* outputBus = &data.outputs[0];
    const auto channels = (std::max) (inputBus->numChannels, outputBus->numChannels);
    if (channels < 1 || channels > 2
        || (inputBus->numChannels != 1 && inputBus->numChannels != 2)
        || (outputBus->numChannels != 1 && outputBus->numChannels != 2)
        || inputBus->channelBuffers32 == nullptr || outputBus->channelBuffers32 == nullptr
        || inputBus->channelBuffers32[0] == nullptr || outputBus->channelBuffers32[0] == nullptr
        || (inputBus->numChannels == 2 && inputBus->channelBuffers32[1] == nullptr)
        || (outputBus->numChannels == 2 && outputBus->channelBuffers32[1] == nullptr))
        return Steinberg::kInvalidArgument;

    if (inputBus->numChannels == 2 && outputBus->numChannels == 1
        && static_cast<std::size_t> (data.numSamples) > monoDownmix.size())
        return Steinberg::kInvalidArgument;

    const auto downmix = inputBus->numChannels == 2 && outputBus->numChannels == 1;
    if (downmix)
        for (int i = 0; i < data.numSamples; ++i)
            monoDownmix[static_cast<std::size_t> (i)] =
                0.5f * (inputBus->channelBuffers32[0][i] + inputBus->channelBuffers32[1][i]);

    const float* inputs[2] { inputBus->channelBuffers32[0], inputBus->channelBuffers32[0] };
    float* outputs[2] { outputBus->channelBuffers32[0], outputBus->channelBuffers32[0] };
    if (inputBus->numChannels == 2)
    {
        inputs[1] = downmix ? monoDownmix.data() : inputBus->channelBuffers32[1];
        if (downmix) inputs[0] = monoDownmix.data();
    }
    if (outputBus->numChannels == 2) outputs[1] = outputBus->channelBuffers32[1];

    struct ParameterCursor
    {
        Steinberg::Vst::IParamValueQueue* queue = nullptr;
        Steinberg::Vst::ParamID id = 0;
        int pointCount = 0;
        int nextPoint = 0;
        int nextOffset = 0;
        double nextValue = 0.0;
    };
    ParameterCursor cursors[storedParameterCount];
    int cursorCount = 0;
    if (data.inputParameterChanges != nullptr)
    {
        const auto queueCount = data.inputParameterChanges->getParameterCount();
        for (int q = 0; q < queueCount && cursorCount < storedParameterCount; ++q)
        {
            auto* queue = data.inputParameterChanges->getParameterData (q);
            if (queue == nullptr) continue;
            const auto id = queue->getParameterId();
            const auto* spec = findSpec (id);
            if (spec == nullptr || spec->readOnly) continue;
            auto& cursor = cursors[cursorCount++];
            cursor.queue = queue;
            cursor.id = id;
            cursor.pointCount = queue->getPointCount();
            if (cursor.pointCount > 0)
                queue->getPoint (0, cursor.nextOffset, cursor.nextValue);
            else
                cursor.nextOffset = data.numSamples;
        }
    }

    auto inputPeak = 0.0f;
    for (int c = 0; c < channels; ++c)
        if (inputs[c] != nullptr)
            for (int i = 0; i < data.numSamples; ++i)
                inputPeak = (std::max) (inputPeak, std::abs (inputs[c][i]));

    auto samplesLeft = data.numSamples;
    auto sampleIndex = 0;
    while (samplesLeft > 0)
    {
        // 同一采样位置先更新 Link，再应用 I/O，避免队列顺序造成一个块的延迟。
        for (int linkPass = 0; linkPass < 2; ++linkPass)
        for (int c = 0; c < cursorCount; ++c)
        {
            auto& cursor = cursors[c];
            if ((cursor.id == pidLink) != (linkPass == 0)) continue;
            while (cursor.nextOffset <= sampleIndex && cursor.nextPoint < cursor.pointCount)
            {
                setParamNormalized (cursor.id, cursor.nextValue);
                ++cursor.nextPoint;
                if (cursor.nextPoint < cursor.pointCount)
                    cursor.queue->getPoint (cursor.nextPoint, cursor.nextOffset, cursor.nextValue);
                else
                    cursor.nextOffset = data.numSamples;
            }
        }

        auto chunk = samplesLeft;
        for (int c = 0; c < cursorCount; ++c)
            if (cursors[c].nextOffset > sampleIndex)
                chunk = (std::min) (chunk, cursors[c].nextOffset - sampleIndex);
        if (chunk <= 0) chunk = 1;

        const float* chunkInputs[2] { inputs[0] + sampleIndex, inputs[1] + sampleIndex };
        float* chunkOutputs[2] { outputs[0] + sampleIndex, outputs[1] + sampleIndex };
        dsp.process (chunkInputs, chunkOutputs, channels, chunk, parameters());
        sampleIndex += chunk;
        samplesLeft -= chunk;
    }

    inputMeter.store (static_cast<float> (finiteClamp (
                          20.0 * std::log10 ((std::max) (1.0e-7f, inputPeak)),
                          -60.0, 12.0)), std::memory_order_relaxed);
    grMeter.store (dsp.gainReductionDb(), std::memory_order_relaxed);
    outputMeter.store (dsp.outputLevelDb(), std::memory_order_relaxed);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::getState (Steinberg::IBStream* state)
{
    if (! state) return Steinberg::kInvalidArgument;
    if (! writeExact (state, &stateMagic, sizeof (stateMagic))
        || ! writeExact (state, &stateVersion, sizeof (stateVersion)))
        return Steinberg::kResultFalse;

    for (int i = 0; i < storedParameterCount; ++i)
    {
        const auto id = specs[i].id;
        const double value = getParamNormalized (id);
        if (! writeExact (state, &id, sizeof (id))
            || ! writeExact (state, &value, sizeof (value)))
            return Steinberg::kResultFalse;
    }
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::setState (Steinberg::IBStream* state)
{
    if (! state) return Steinberg::kInvalidArgument;
    std::uint32_t magic = 0, version = 0;
    bool eof = false;
    if (! readExact (state, &magic, sizeof (magic), eof) || magic != stateMagic)
        return Steinberg::kResultFalse;
    if (! readExact (state, &version, sizeof (version), eof)
        || (version != 2u && version != stateVersion))
        return Steinberg::kResultFalse;

    const auto savedCount = version == 2u ? storedParameterCount - 1 : storedParameterCount;
    double pending[storedParameterCount] {};
    pending[storedParameterCount - 1] = 0.0; // v2 没有 Link，默认关闭。
    for (int i = 0; i < savedCount; ++i)
    {
        ParamID id = 0;
        double value = 0.0;
        if (! readExact (state, &id, sizeof (id), eof)
            || id != specs[i].id
            || ! readExact (state, &value, sizeof (value), eof)
            || ! std::isfinite (value))
            return Steinberg::kResultFalse;
        pending[i] = finiteClamp (value, 0.0, 1.0);
    }

    // v2 不允许未知参数、重复项或额外尾随负载。
    ParamID trailing = 0;
    const auto trailingRead = readExact (state, &trailing, sizeof (trailing), eof);
    if (trailingRead || ! eof)
        return Steinberg::kResultFalse;

    auto ratioCount = 0;
    for (int i = 4; i <= 8; ++i)
        if (pending[i] >= 0.5) ++ratioCount;
    if (ratioCount != 1)
        return Steinberg::kResultFalse;

    // 先按文件原样恢复 I/O，再恢复 Link，避免联动反算改变旧工程数值。
    linkInputOutput.store (false, std::memory_order_relaxed);
    for (int i = 0; i < storedParameterCount; ++i)
        setParamNormalized (specs[i].id, pending[i]);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Fet1176Plugin::setComponentState (Steinberg::IBStream* state)
{
    return setState (state);
}

Steinberg::IPlugView* PLUGIN_API Fet1176Plugin::createView (Steinberg::FIDString name)
{
    if (name && std::strcmp (name, Steinberg::Vst::ViewType::kEditor) == 0)
        return new Fet1176View (*this);
    return nullptr;
}

Steinberg::tresult PLUGIN_API Fet1176Factory::queryInterface (
    const Steinberg::TUID iid, void** object)
{
    if (object == nullptr) return Steinberg::kInvalidArgument;
    const auto requested = Steinberg::FUID::fromTUID (iid);
    if (requested == Steinberg::FUnknown::iid || requested == Steinberg::IPluginFactory::iid)
    {
        *object = static_cast<Steinberg::IPluginFactory*> (this);
        addRef();
        return Steinberg::kResultOk;
    }
    *object = nullptr;
    return Steinberg::kNoInterface;
}

Steinberg::tresult PLUGIN_API Fet1176Factory::getFactoryInfo (Steinberg::PFactoryInfo* info)
{
    if (info == nullptr) return Steinberg::kInvalidArgument;
    std::memset (info, 0, sizeof (*info));
    std::strncpy (info->vendor, "MiniMixer", Steinberg::PFactoryInfo::kNameSize - 1);
    info->flags = Steinberg::PFactoryInfo::kUnicode;
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Fet1176Factory::getClassInfo (
    Steinberg::int32 index, Steinberg::PClassInfo* info)
{
    if (index != 0 || info == nullptr) return Steinberg::kInvalidArgument;
    std::memset (info, 0, sizeof (*info));
    std::memcpy (info->cid, fet1176ProcessorClassId, sizeof (info->cid));
    info->cardinality = Steinberg::PClassInfo::kManyInstances;
    std::strncpy (info->category, kVstAudioEffectClass,
                  Steinberg::PClassInfo::kCategorySize - 1);
    std::strncpy (info->name, "Mini 76 FET", Steinberg::PClassInfo::kNameSize - 1);
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API Fet1176Factory::createInstance (
    Steinberg::FIDString cid, Steinberg::FIDString iid, void** object)
{
    if (cid == nullptr || iid == nullptr || object == nullptr)
        return Steinberg::kInvalidArgument;
    if (std::memcmp (cid, fet1176ProcessorClassId, sizeof (Steinberg::TUID)) != 0)
        return Steinberg::kNoInterface;
    auto* plugin = new Fet1176Plugin();
    if (plugin == nullptr) return Steinberg::kOutOfMemory;
    const auto result = plugin->queryInterface (iid, object);
    plugin->release();
    return result;
}

} // namespace fet1176
} // namespace minimixer

namespace Steinberg
{
DEF_CLASS_IID (IPlugView)
DEF_CLASS_IID (IPlugFrame)
}

namespace
{
minimixer::fet1176::Fet1176Factory globalFet1176Factory;
}

extern "C"
{
SMTG_EXPORT_SYMBOL Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory()
{
    globalFet1176Factory.addRef();
    return &globalFet1176Factory;
}

SMTG_EXPORT_SYMBOL bool InitDll() { return true; }
SMTG_EXPORT_SYMBOL bool ExitDll() { return true; }
}
