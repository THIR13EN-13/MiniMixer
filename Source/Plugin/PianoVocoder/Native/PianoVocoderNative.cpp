#include "PianoVocoderNative.h"
#include "PianoVocoderView.h"

#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugview.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace minimixer
{
namespace pv
{

// 插件的唯一 class ID（沿用 Piano 128 时期的 ID，保证已保存工程/自动化不丢失）
const Steinberg::TUID pianoVocoderClassId = INLINE_UID (0x50313238, 0x4B657973, 0x9C41E702, 0x7F2A5D91);

float PianoVocoderPlugin::pianoTable[PianoVocoderPlugin::kTableSize] {};
bool  PianoVocoderPlugin::pianoTableReady = false;

namespace
{
    constexpr double kPi = 3.14159265358979323846;

    // 输出软保护，仅用于防止 128 键求和后意外削波，不参与音色/控制逻辑
    inline float softClip (float x) noexcept
    {
        const float x2 = x * x;
        return x * (27.0f + x2) / (27.0f + 9.0f * x2);
    }

    inline double clampDouble (double value, double low, double high) noexcept
    {
        if (value < low)
            return low;
        if (value > high)
            return high;
        return value;
    }

    void fillName (Steinberg::Vst::String128 destination, const char* text) noexcept
    {
        int index = 0;

        for (; text[index] != 0 && index < 127; ++index)
            destination[index] = static_cast<Steinberg::Vst::TChar> (text[index]);

        destination[index] = 0;
    }

    // ---- 参数 0：Level，归一化 0..1 对应 -24..+12 dB，0 dB 在 2/3 处 ----
    constexpr double kLevelMinDb = -24.0;
    constexpr double kLevelMaxDb = 12.0;
    constexpr double kLevelDefaultDb = 0.0;

    double levelNormalize (double db) noexcept
    {
        return (db - kLevelMinDb) / (kLevelMaxDb - kLevelMinDb);
    }

    double levelDenormalize (double normalized) noexcept
    {
        return kLevelMinDb + clampDouble (normalized, 0.0, 1.0) * (kLevelMaxDb - kLevelMinDb);
    }

    // ---- 参数 1：Slice Width（切片宽度，半音），对数锥度 0.25..4，默认 1 ----
    constexpr double kWidthMin = 0.25;
    constexpr double kWidthMax = 4.0;
    constexpr double kWidthDefault = 1.0;
    constexpr double kBaseWidthSemitones = 1.0;
    constexpr double kBaseQ = 16.8179; // 1 半音宽时的恒定 Q ≈ 1/(2^(1/12)-1)

    double widthNormalize (double semitones) noexcept
    {
        return std::log (semitones / kWidthMin) / std::log (kWidthMax / kWidthMin);
    }

    double widthDenormalize (double normalized) noexcept
    {
        const double n = clampDouble (normalized, 0.0, 1.0);
        return kWidthMin * std::pow (kWidthMax / kWidthMin, n);
    }

    // ---- 参数 2：Response（RMS 音量窗口，ms），对数锥度 1..100，默认 10 ----
    constexpr double kResponseMinMs = 1.0;
    constexpr double kResponseMaxMs = 100.0;
    constexpr double kResponseDefaultMs = 10.0;

    double responseNormalize (double ms) noexcept
    {
        return std::log (ms / kResponseMinMs) / std::log (kResponseMaxMs / kResponseMinMs);
    }

    double responseDenormalize (double normalized) noexcept
    {
        const double n = clampDouble (normalized, 0.0, 1.0);
        return kResponseMinMs * std::pow (kResponseMaxMs / kResponseMinMs, n);
    }

    bool readPair (Steinberg::IBStream* stream, Steinberg::Vst::ParamID& id, double& value) noexcept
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

    bool writePair (Steinberg::IBStream* stream, Steinberg::Vst::ParamID id, double value) noexcept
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
void PianoVocoderPlugin::ensurePianoTable() noexcept
{
    if (pianoTableReady)
        return;

    // 琴键音源：纯正弦波，峰值固定 0.8 为 128 键叠加预留 headroom。
    // 它只是"琴键"本身的声音；每个键的音量完全来自对应的输入切片。
    for (int i = 0; i < kTableSize; ++i)
    {
        const double phase = 2.0 * kPi * i / kTableSize;
        pianoTable[i] = 0.8f * static_cast<float> (std::sin (phase));
    }

    pianoTableReady = true;
}

PianoVocoderPlugin::PianoVocoderPlugin()
{
    ensurePianoTable();

    Steinberg::Vst::String128 inputName {};
    Steinberg::Vst::String128 outputName {};
    fillName (inputName, "Input");
    fillName (outputName, "Output");

    audioInputs.push_back (new Steinberg::Vst::AudioBus (inputName, Steinberg::Vst::kMain,
                                                         Steinberg::Vst::BusInfo::kDefaultActive,
                                                         Steinberg::Vst::SpeakerArr::kStereo));
    audioOutputs.push_back (new Steinberg::Vst::AudioBus (outputName, Steinberg::Vst::kMain,
                                                          Steinberg::Vst::BusInfo::kDefaultActive,
                                                          Steinberg::Vst::SpeakerArr::kStereo));

    rebuildSlices();
    resetDsp();
}

PianoVocoderPlugin::~PianoVocoderPlugin() = default;

//==============================================================================
Steinberg::tresult PLUGIN_API PianoVocoderPlugin::initialize (Steinberg::FUnknown* context)
{
    return Component::initialize (context);
}

Steinberg::tresult PLUGIN_API PianoVocoderPlugin::terminate()
{
    return Component::terminate();
}

//==============================================================================
Steinberg::tresult PLUGIN_API PianoVocoderPlugin::setBusArrangements (
    Steinberg::Vst::SpeakerArrangement* inputs, Steinberg::int32 numIns,
    Steinberg::Vst::SpeakerArrangement* outputs, Steinberg::int32 numOuts)
{
    if (numIns != 1 || numOuts != 1)
        return Steinberg::kResultFalse;

    const auto inArr = inputs[0];
    const auto outArr = outputs[0];

    const bool inSupported = (inArr == Steinberg::Vst::SpeakerArr::kStereo
                              || inArr == Steinberg::Vst::SpeakerArr::kMono);
    const bool outSupported = (outArr == Steinberg::Vst::SpeakerArr::kStereo
                               || outArr == Steinberg::Vst::SpeakerArr::kMono);

    if (! inSupported || ! outSupported)
        return Steinberg::kResultFalse;

    activeInArr = inArr;
    activeOutArr = outArr;
    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API PianoVocoderPlugin::getBusArrangement (
    Steinberg::Vst::BusDirection dir, Steinberg::int32 index,
    Steinberg::Vst::SpeakerArrangement& arr)
{
    if (index != 0)
        return Steinberg::kInvalidArgument;

    if (dir == Steinberg::Vst::kInput)
        arr = activeInArr;
    else if (dir == Steinberg::Vst::kOutput)
        arr = activeOutArr;
    else
        arr = Steinberg::Vst::SpeakerArr::kEmpty;

    return Steinberg::kResultTrue;
}

Steinberg::tresult PLUGIN_API PianoVocoderPlugin::canProcessSampleSize (Steinberg::int32 symbolicSampleSize)
{
    return symbolicSampleSize == Steinberg::Vst::kSample32 ? Steinberg::kResultTrue
                                                           : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API PianoVocoderPlugin::setupProcessing (Steinberg::Vst::ProcessSetup& setup)
{
    sampleRate = setup.sampleRate > 1.0 ? setup.sampleRate : 44100.0;
    rebuildSlices();
    resetDsp();
    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API PianoVocoderPlugin::setProcessing (Steinberg::TBool /*state*/)
{
    return Steinberg::kResultOk;
}

//==============================================================================
void PianoVocoderPlugin::rebuildSlices() noexcept
{
    // 128 个键严格对应标准 MIDI 音高：f = 440 * 2^((m-69)/12)，m = 0..127。
    // 每个切片是一个恒定 Q 的 RBJ 带通；宽度参数以半音为单位，Q 与宽度成反比：
    // width=1 半音时 Q≈16.8，相邻切片刚好交叠铺满整个频率轴。
    for (int k = 0; k < kKeys; ++k)
    {
        keyFreq[k] = 440.0 * std::pow (2.0, (static_cast<double> (k) - 69.0) / 12.0);

        bpZ1[k] = bpZ2[k] = 0.0;
        keyPower[k] = 0.0;
        keyPhase[k] = 0.0;
    }

    updateSliceCoefficients();
}

void PianoVocoderPlugin::updateSliceCoefficients() noexcept
{
    const double width = clampDouble (widthSemitones.load(), kWidthMin, kWidthMax);
    const double q = kBaseQ * (kBaseWidthSemitones / width);

    for (int k = 0; k < kKeys; ++k)
    {
        double w0 = 2.0 * kPi * keyFreq[k] / sampleRate;
        if (w0 > kPi * 0.45)
            w0 = kPi * 0.45;

        const double alpha = std::sin (w0) / (2.0 * q);
        const double a0 = 1.0 + alpha;

        // RBJ bandpass（0 dB 峰值增益），b1 = 0
        cfB0[k] = alpha / a0;
        cfB2[k] = -alpha / a0;
        cfA1[k] = -2.0 * std::cos (w0) / a0;
        cfA2[k] = (1.0 - alpha) / a0;
    }

    activeWidthSemitones = width;
}

void PianoVocoderPlugin::resetDsp() noexcept
{
    for (int k = 0; k < kKeys; ++k)
    {
        bpZ1[k] = bpZ2[k] = 0.0;
        keyPower[k] = 0.0;
        keyPhase[k] = 0.0;
    }

    smoothLevelGain = static_cast<float> (std::pow (10.0, levelDb.load() * 0.05));
}

float PianoVocoderPlugin::getKeyMeter (int key) const noexcept
{
    if (key < 0 || key >= kKeys)
        return 0.0f;

    // keyPower 由音频线程写、UI 线程只读；对齐 double 的竞争在 x64 Windows 上无害，
    // 这里开根号返回 RMS 音量供面板亮键。
    return static_cast<float> (std::sqrt (keyPower[key]));
}

//==============================================================================
Steinberg::tresult PLUGIN_API PianoVocoderPlugin::process (Steinberg::Vst::ProcessData& data)
{
    if (data.numSamples <= 0 || data.numOutputs <= 0 || data.outputs == nullptr)
        return Steinberg::kResultOk;

    auto& output = data.outputs[0];
    const auto outChannels = output.numChannels;

    if (outChannels <= 0 || output.channelBuffers32 == nullptr)
        return Steinberg::kResultOk;

    // 切片宽度参数变化时只重算滤波器系数，不清滤波器/包络状态，避免咔哒声
    const double wantedWidth = clampDouble (widthSemitones.load(), kWidthMin, kWidthMax);
    if (wantedWidth != activeWidthSemitones)
        updateSliceCoefficients();

    //--- 输入指针（无输入时输出静音）
    float* inL = nullptr;
    float* inR = nullptr;
    Steinberg::int32 inChannels = 0;

    if (data.numInputs > 0 && data.inputs != nullptr && data.inputs[0].channelBuffers32 != nullptr)
    {
        inChannels = data.inputs[0].numChannels;
        if (inChannels > 0)
            inL = data.inputs[0].channelBuffers32[0];
        if (inChannels > 1)
            inR = data.inputs[0].channelBuffers32[1];
    }

    //--- 音量块级平滑，避免推子拉链声
    const float blockAlpha = 1.0f - std::exp (static_cast<float> (-data.numSamples)
                                              / static_cast<float> (sampleRate * 0.05));
    const float targetLevelGain = static_cast<float> (std::pow (10.0, levelDb.load() * 0.05));
    smoothLevelGain += (targetLevelGain - smoothLevelGain) * blockAlpha;

    // 切片音量检测：Response 参数决定均方平滑窗口（默认 10ms），之后开根号 = RMS 音量标量。
    // 必须把切片的音频振荡平滑成慢变标量再去缩放正弦键：
    // 若用原始波形逐样本相乘，会产生 f 的高八度 (2f) 泛音。
    const double responseSeconds = clampDouble (responseMs.load(), kResponseMinMs, kResponseMaxMs) * 0.001;
    const double powerCoef = std::exp (-1.0 / (sampleRate * responseSeconds));

    // 固定补偿增益：128 键音量求和后的基础响度
    constexpr float kMakeupGain = 2.0f;

    for (Steinberg::int32 s = 0; s < data.numSamples; ++s)
    {
        // 单声道下混
        float mono = 0.0f;
        if (inL != nullptr)
        {
            mono = inL[s];
            if (inR != nullptr)
                mono = (mono + inR[s]) * 0.5f;
        }

        const double x = static_cast<double> (mono);
        float synth = 0.0f;

        //====== 唯一核心：128 切片音量（RMS 标量）驱动 128 个无泛音正弦键 ======
        for (int k = 0; k < kKeys; ++k)
        {
            // 切片带通（转置直接形式 II，b1 = 0）
            const double y = cfB0[k] * x + bpZ1[k];
            bpZ1[k] = cfB2[k] * x - cfA1[k] * y + bpZ2[k];
            bpZ2[k] = -cfA2[k] * y;

            // 切片的 RMS 音量 = 该正弦键的连续音量增益（慢变标量，不产生泛音）
            keyPower[k] = keyPower[k] * powerCoef
                          + (1.0 - powerCoef) * y * y;
            const double keyVolume = std::sqrt (keyPower[k]);

            // 对应琴键的纯正弦音源
            double phase = keyPhase[k] + keyFreq[k] / sampleRate;
            if (phase >= 1.0)
                phase -= std::floor (phase);
            keyPhase[k] = phase;

            const float tablePos = static_cast<float> (phase * kTableSize);
            const int ti0 = static_cast<int> (tablePos);
            const float frac = tablePos - static_cast<float> (ti0);
            const float osc = pianoTable[ti0] * (1.0f - frac)
                              + pianoTable[(ti0 + 1) & (kTableSize - 1)] * frac;

            synth += static_cast<float> (keyVolume) * osc;
        }

        const float outSample = softClip (synth * kMakeupGain) * smoothLevelGain;

        for (Steinberg::int32 c = 0; c < outChannels; ++c)
            output.channelBuffers32[c][s] = outSample;
    }

    return Steinberg::kResultOk;
}

//==============================================================================
Steinberg::tresult PLUGIN_API PianoVocoderPlugin::getState (Steinberg::IBStream* state)
{
    if (state == nullptr)
        return Steinberg::kInvalidArgument;

    if (! writePair (state, kParamLevel, levelDb.load()))
        return Steinberg::kResultFalse;
    if (! writePair (state, kParamWidth, widthSemitones.load()))
        return Steinberg::kResultFalse;
    if (! writePair (state, kParamResponse, responseMs.load()))
        return Steinberg::kResultFalse;

    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API PianoVocoderPlugin::setState (Steinberg::IBStream* state)
{
    if (state == nullptr)
        return Steinberg::kInvalidArgument;

    Steinberg::Vst::ParamID id = 0;
    double value = 0.0;
    bool applied = false;

    while (readPair (state, id, value))
    {
        if (id == kParamLevel)
        {
            levelDb.store (static_cast<float> (clampDouble (value, kLevelMinDb, kLevelMaxDb)));
            applied = true;
        }
        else if (id == kParamWidth)
        {
            widthSemitones.store (static_cast<float> (clampDouble (value, kWidthMin, kWidthMax)));
            applied = true;
        }
        else if (id == kParamResponse)
        {
            responseMs.store (static_cast<float> (clampDouble (value, kResponseMinMs, kResponseMaxMs)));
            applied = true;
        }
    }

    return applied ? Steinberg::kResultOk : Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API PianoVocoderPlugin::setComponentState (Steinberg::IBStream* state)
{
    return setState (state);
}

//==============================================================================
Steinberg::tresult PLUGIN_API PianoVocoderPlugin::getParameterInfo (Steinberg::int32 index,
                                                                    Steinberg::Vst::ParameterInfo& info)
{
    std::memset (&info, 0, sizeof (info));
    info.unitId = 0;
    info.flags = Steinberg::Vst::ParameterInfo::kCanAutomate;

    if (index == 0)
    {
        info.id = kParamLevel;
        fillName (info.title, "Level");
        fillName (info.shortTitle, "Level");
        fillName (info.units, "dB");
        info.stepCount = 0;
        info.defaultNormalizedValue = levelNormalize (kLevelDefaultDb);
        return Steinberg::kResultOk;
    }

    if (index == 1)
    {
        info.id = kParamWidth;
        fillName (info.title, "Slice Width");
        fillName (info.shortTitle, "Width");
        fillName (info.units, "st");
        info.stepCount = 0;
        info.defaultNormalizedValue = widthNormalize (kWidthDefault);
        return Steinberg::kResultOk;
    }

    if (index == 2)
    {
        info.id = kParamResponse;
        fillName (info.title, "Response");
        fillName (info.shortTitle, "Resp");
        fillName (info.units, "ms");
        info.stepCount = 0;
        info.defaultNormalizedValue = responseNormalize (kResponseDefaultMs);
        return Steinberg::kResultOk;
    }

    return Steinberg::kResultFalse;
}

Steinberg::tresult PLUGIN_API PianoVocoderPlugin::getParamStringByValue (
    Steinberg::Vst::ParamID id,
    Steinberg::Vst::ParamValue valueNormalized,
    Steinberg::Vst::String128 string)
{
    if (string == nullptr)
        return Steinberg::kResultFalse;

    char text[64] {};

    if (id == kParamLevel)
        std::snprintf (text, sizeof (text), "%.1f dB", levelDenormalize (valueNormalized));
    else if (id == kParamWidth)
        std::snprintf (text, sizeof (text), "%.2f st", widthDenormalize (valueNormalized));
    else if (id == kParamResponse)
        std::snprintf (text, sizeof (text), "%.0f ms", responseDenormalize (valueNormalized));
    else
        return Steinberg::kResultFalse;

    fillName (string, text);
    return Steinberg::kResultOk;
}

Steinberg::Vst::ParamValue PLUGIN_API PianoVocoderPlugin::normalizedParamToPlain (
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    if (id == kParamLevel)
        return levelDenormalize (value);
    if (id == kParamWidth)
        return widthDenormalize (value);
    if (id == kParamResponse)
        return responseDenormalize (value);
    return 0.0;
}

Steinberg::Vst::ParamValue PLUGIN_API PianoVocoderPlugin::plainParamToNormalized (
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    if (id == kParamLevel)
        return levelNormalize (clampDouble (value, kLevelMinDb, kLevelMaxDb));
    if (id == kParamWidth)
        return widthNormalize (clampDouble (value, kWidthMin, kWidthMax));
    if (id == kParamResponse)
        return responseNormalize (clampDouble (value, kResponseMinMs, kResponseMaxMs));
    return 0.0;
}

Steinberg::Vst::ParamValue PLUGIN_API PianoVocoderPlugin::getParamNormalized (Steinberg::Vst::ParamID id)
{
    if (id == kParamLevel)
        return levelNormalize (levelDb.load());
    if (id == kParamWidth)
        return widthNormalize (widthSemitones.load());
    if (id == kParamResponse)
        return responseNormalize (responseMs.load());
    return 0.0;
}

Steinberg::tresult PLUGIN_API PianoVocoderPlugin::setParamNormalized (
    Steinberg::Vst::ParamID id, Steinberg::Vst::ParamValue value)
{
    const double n = clampDouble (value, 0.0, 1.0);

    if (id == kParamLevel)
        levelDb.store (static_cast<float> (levelDenormalize (n)));
    else if (id == kParamWidth)
        widthSemitones.store (static_cast<float> (widthDenormalize (n)));
    else if (id == kParamResponse)
        responseMs.store (static_cast<float> (responseDenormalize (n)));
    else
        return Steinberg::kResultFalse;

    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API PianoVocoderPlugin::setComponentHandler (Steinberg::Vst::IComponentHandler* handler)
{
    componentHandler = handler;
    return Steinberg::kResultOk;
}

void PianoVocoderPlugin::beginParamGesture (Steinberg::Vst::ParamID id)
{
    if (componentHandler != nullptr)
        componentHandler->beginEdit (id);
}

void PianoVocoderPlugin::setParamFromUI (Steinberg::Vst::ParamID id,
                                         Steinberg::Vst::ParamValue valueNormalized)
{
    const double n = clampDouble (valueNormalized, 0.0, 1.0);
    setParamNormalized (id, n);

    if (componentHandler != nullptr)
        componentHandler->performEdit (id, n);
}

void PianoVocoderPlugin::endParamGesture (Steinberg::Vst::ParamID id)
{
    if (componentHandler != nullptr)
        componentHandler->endEdit (id);
}

Steinberg::IPlugView* PLUGIN_API PianoVocoderPlugin::createView (Steinberg::FIDString name)
{
    if (name == nullptr || std::strcmp (name, "editor") != 0)
        return nullptr;

    return new PianoVocoderView (*this);
}

//==============================================================================
Steinberg::tresult PLUGIN_API PianoVocoderFactory::queryInterface (const Steinberg::TUID iid, void** obj)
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

Steinberg::tresult PLUGIN_API PianoVocoderFactory::getFactoryInfo (Steinberg::PFactoryInfo* info)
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

Steinberg::tresult PLUGIN_API PianoVocoderFactory::getClassInfo (Steinberg::int32 index,
                                                                 Steinberg::PClassInfo* info)
{
    if (index != 0 || info == nullptr)
        return Steinberg::kInvalidArgument;

    std::memset (info, 0, sizeof (*info));
    std::memcpy (info->cid, pianoVocoderClassId, sizeof (info->cid));
    info->cardinality = Steinberg::PClassInfo::kManyInstances;
    std::strncpy (info->category, kVstAudioEffectClass, Steinberg::PClassInfo::kCategorySize - 1);
    std::strncpy (info->name, "PianoVocoder", Steinberg::PClassInfo::kNameSize - 1);

    return Steinberg::kResultOk;
}

Steinberg::tresult PLUGIN_API PianoVocoderFactory::createInstance (Steinberg::FIDString cid,
                                                                   Steinberg::FIDString iid,
                                                                   void** obj)
{
    if (cid == nullptr || iid == nullptr || obj == nullptr)
        return Steinberg::kInvalidArgument;

    if (std::memcmp (cid, pianoVocoderClassId, sizeof (Steinberg::TUID)) != 0)
        return Steinberg::kNoInterface;

    auto* plugin = new PianoVocoderPlugin();
    const auto result = plugin->queryInterface (iid, obj);
    plugin->release();

    return result;
}

} // namespace pv
} // namespace minimixer

// 精简版 VST3 SDK 未提供 IPlugView 的接口 ID 定义，这里补上。
namespace Steinberg
{
DEF_CLASS_IID (IPlugView)
}

//==============================================================================
namespace
{
    minimixer::pv::PianoVocoderFactory globalPianoVocoderFactory;
}

extern "C"
{
SMTG_EXPORT_SYMBOL Steinberg::IPluginFactory* PLUGIN_API GetPluginFactory()
{
    return &globalPianoVocoderFactory;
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
