// Local black-box VST3 reference probe. It uses only the public VST3 host API.
// No vendor binary code, algorithm, artwork, or bypass mechanism is included.

#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"

#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>

DEF_CLASS_IID (Steinberg::IPlugView)

namespace
{
using namespace Steinberg;
using namespace Steinberg::Vst;

std::string utf8 (const TChar* text)
{
    if (text == nullptr || text[0] == 0) return {};
    std::wstring wide;
    for (int i = 0; i < 128 && text[i] != 0; ++i)
        wide.push_back (static_cast<wchar_t> (text[i]));
    if (wide.empty()) return {};
    const auto size = WideCharToMultiByte (CP_UTF8, 0, wide.data(),
                                           static_cast<int> (wide.size()),
                                           nullptr, 0, nullptr, nullptr);
    std::string result (static_cast<std::size_t> (size), '\0');
    WideCharToMultiByte (CP_UTF8, 0, wide.data(), static_cast<int> (wide.size()),
                         result.data(), size, nullptr, nullptr);
    return result;
}

class Handler final : public IComponentHandler
{
public:
    tresult PLUGIN_API beginEdit (ParamID) override { return kResultOk; }
    tresult PLUGIN_API performEdit (ParamID, ParamValue) override { return kResultOk; }
    tresult PLUGIN_API endEdit (ParamID) override { return kResultOk; }
    tresult PLUGIN_API restartComponent (int32) override { return kResultOk; }
    tresult PLUGIN_API queryInterface (const TUID iid, void** object) override
    {
        if (object == nullptr) return kInvalidArgument;
        const auto requested = FUID::fromTUID (iid);
        if (requested == FUnknown::iid || requested == IComponentHandler::iid)
        { *object = this; addRef(); return kResultOk; }
        *object = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refs; }
    uint32 PLUGIN_API release() override { return --refs; }
private:
    uint32 refs = 1;
};

class ParamQueue final : public IParamValueQueue
{
public:
    ParamQueue (ParamID id, ParamValue value) : id (id), value (value) {}
    ParamID PLUGIN_API getParameterId() override { return id; }
    int32 PLUGIN_API getPointCount() override { return 1; }
    tresult PLUGIN_API getPoint (int32 index, int32& offset, ParamValue& result) override
    {
        if (index != 0) return kInvalidArgument;
        offset = 0; result = value; return kResultOk;
    }
    tresult PLUGIN_API addPoint (int32, ParamValue, int32&) override { return kResultFalse; }
    tresult PLUGIN_API queryInterface (const TUID iid, void** object) override
    {
        if (object == nullptr) return kInvalidArgument;
        const auto requested = FUID::fromTUID (iid);
        if (requested == FUnknown::iid || requested == IParamValueQueue::iid)
        { *object = this; addRef(); return kResultOk; }
        *object = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refs; }
    uint32 PLUGIN_API release() override { return --refs; }
private:
    ParamID id = 0;
    ParamValue value = 0.0;
    uint32 refs = 1;
};

class ParamChanges final : public IParameterChanges
{
public:
    explicit ParamChanges (std::vector<ParamQueue*>& queues) : queues (queues) {}
    int32 PLUGIN_API getParameterCount() override { return static_cast<int32> (queues.size()); }
    IParamValueQueue* PLUGIN_API getParameterData (int32 index) override
    {
        return index >= 0 && index < static_cast<int32> (queues.size())
                   ? queues[static_cast<std::size_t> (index)] : nullptr;
    }
    IParamValueQueue* PLUGIN_API addParameterData (const ParamID&, int32&) override
    { return nullptr; }
    tresult PLUGIN_API queryInterface (const TUID iid, void** object) override
    {
        if (object == nullptr) return kInvalidArgument;
        const auto requested = FUID::fromTUID (iid);
        if (requested == FUnknown::iid || requested == IParameterChanges::iid)
        { *object = this; addRef(); return kResultOk; }
        *object = nullptr; return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refs; }
    uint32 PLUGIN_API release() override { return --refs; }
private:
    std::vector<ParamQueue*>& queues;
    uint32 refs = 1;
};

std::string lower (std::string value)
{
    for (char& c : value)
        if (c >= 'A' && c <= 'Z') c = static_cast<char> (c - 'A' + 'a');
    return value;
}

bool allStrings = false;
bool timingOnly = false;
bool calibrationMode = false;
bool stepMode = false;
bool spectralMode = false;
bool spectralFixed = false;
bool spectralAllRatios = false;

ParamID inputId = 48, outputId = 49, attackId = 50, releaseId = 51;
ParamID ratioId = 52, powerId = 54, bypassId = 1652125811u;
ParamID ratioButtonIds[5] {};
ParamID qualityId = 0;

IPluginFactory* measurementFactory = nullptr;
TUID measurementCid {};
HostApplication* measurementHost = nullptr;
int freshProcessorCount = 0;

bool openFreshProcessor (IComponent*& component, IAudioProcessor*& processor)
{
    component = nullptr;
    processor = nullptr;
    if (measurementFactory == nullptr || measurementHost == nullptr) return false;
    if (measurementFactory->createInstance (measurementCid, IComponent::iid,
                                            reinterpret_cast<void**> (&component)) != kResultOk
        || component == nullptr)
        return false;
    if (component->initialize (measurementHost) != kResultOk
        || component->queryInterface (IAudioProcessor::iid,
                                      reinterpret_cast<void**> (&processor)) != kResultOk
        || processor == nullptr)
    {
        if (component != nullptr) component->release();
        component = nullptr;
        return false;
    }

    ProcessSetup setup {};
    setup.processMode = kRealtime;
    setup.symbolicSampleSize = kSample32;
    setup.maxSamplesPerBlock = 256;
    setup.sampleRate = 48000.0;
    SpeakerArrangement stereo = SpeakerArr::kStereo;
    if (processor->setBusArrangements (&stereo, 1, &stereo, 1) != kResultOk
        || processor->setupProcessing (setup) != kResultOk
        || component->activateBus (kAudio, kInput, 0, true) != kResultOk
        || component->activateBus (kAudio, kOutput, 0, true) != kResultOk
        || component->setActive (true) != kResultOk
        || processor->setProcessing (true) != kResultOk)
    {
        processor->release();
        processor = nullptr;
        component->terminate();
        component->release();
        component = nullptr;
        return false;
    }
    ++freshProcessorCount;
    return true;
}

void closeFreshProcessor (IComponent* component, IAudioProcessor* processor)
{
    if (processor != nullptr)
    {
        processor->setProcessing (false);
        processor->release();
    }
    if (component != nullptr)
    {
        component->setActive (false);
        component->terminate();
        component->release();
    }
}

void mapParameter (const ParameterInfo& info, const std::string& title)
{
    if (title == "Input") inputId = info.id;
    else if (title == "Output") outputId = info.id;
    else if (title == "Attack") attackId = info.id;
    else if (title == "Release") releaseId = info.id;
    else if (title == "Ratio") ratioId = info.id;
    else if (title == "Power") powerId = info.id;
    else if (title == "Master Bypass") bypassId = info.id;
    else if (title == "Quality") qualityId = info.id;
    else if (title == "Ratio 4") ratioButtonIds[0] = info.id;
    else if (title == "Ratio 8") ratioButtonIds[1] = info.id;
    else if (title == "Ratio 12") ratioButtonIds[2] = info.id;
    else if (title == "Ratio 20") ratioButtonIds[3] = info.id;
    else if (title == "Ratio ALL") ratioButtonIds[4] = info.id;
}

void printParameter (IEditController* controller, const ParameterInfo& info)
{
    const auto title = utf8 (info.title);
    mapParameter (info, title);
    if ((info.id >= 1835232512u && info.id < 1835232512u + 1024u)
        || (info.id >= 1835233536u))
        return;
    std::printf ("id=%u title=\"%s\" short=\"%s\" units=\"%s\" steps=%d default=%.12g flags=%u current=%.12g\n",
                 static_cast<unsigned> (info.id), title.c_str(),
                 utf8 (info.shortTitle).c_str(), utf8 (info.units).c_str(),
                 info.stepCount, info.defaultNormalizedValue,
                 static_cast<unsigned> (info.flags), controller->getParamNormalized (info.id));

    const auto needle = lower (title + " " + utf8 (info.shortTitle));
    const bool mainControl = needle.find ("input") != std::string::npos
                          || needle.find ("output") != std::string::npos
                          || needle.find ("attack") != std::string::npos
                          || needle.find ("release") != std::string::npos
                          || needle.find ("ratio") != std::string::npos
                          || needle.find ("meter") != std::string::npos
                          || needle.find ("power") != std::string::npos
                          || needle.find ("bypass") != std::string::npos;
    if (! mainControl || ! allStrings) return;

    std::vector<double> values { 0.0, 0.001, 0.01, 0.02, 0.03125, 0.04, 0.0625,
                                 0.08, 0.125, 0.16, 0.25, 0.32, 0.5, 0.64,
                                 0.75, 0.84, 0.875, 0.92, 0.9375, 0.96,
                                 0.96875, 0.98, 0.999, 1.0 };
    if (info.stepCount > 0 && info.stepCount <= 16)
    {
        values.clear();
        for (int i = 0; i <= info.stepCount; ++i)
            values.push_back (static_cast<double> (i) / info.stepCount);
    }
    const auto original = controller->getParamNormalized (info.id);
    for (const auto value : values)
    {
        controller->setParamNormalized (info.id, value);
        String128 text {};
        const auto result = controller->getParamStringByValue (info.id, value, text);
        const auto plain = controller->normalizedParamToPlain (info.id, value);
        std::printf ("  n=%.8g plain=%.10g result=%d text=\"%s\"\n",
                     value, plain, static_cast<int> (result), utf8 (text).c_str());
    }
    controller->setParamNormalized (info.id, original);
}

struct Measurement
{
    double rms = 0.0;
    double peak = 0.0;
    double fundamental = 0.0;
    double fundamentalSine = 0.0;
    double fundamentalCosine = 0.0;
    double gr = 0.0;
    double harmonics[7] {};
    double harmonicSine[7] {};
    double harmonicCosine[7] {};
};

void appendControl (std::vector<ParamQueue*>& queues, ParamID id, double value)
{
    if (id != 0) queues.push_back (new ParamQueue (id, value));
}

std::vector<ParamQueue*> controlQueues (double inputNormalized, double outputNormalized,
                                        double attack, double release, double ratio)
{
    std::vector<ParamQueue*> queues;
    appendControl (queues, inputId, inputNormalized);
    appendControl (queues, outputId, outputNormalized);
    appendControl (queues, attackId, attack);
    appendControl (queues, releaseId, release);
    const auto ratioIndex = static_cast<int> ((std::max) (0.0, (std::min) (1.0, ratio)) * 4.0 + 0.5);
    if (ratioButtonIds[0] != 0)
    {
        for (int i = 0; i < 5; ++i)
            appendControl (queues, ratioButtonIds[i], i == ratioIndex ? 1.0 : 0.0);
    }
    else
    {
        appendControl (queues, ratioId, ratio);
    }
    appendControl (queues, qualityId, 0.0);
    appendControl (queues, powerId, 1.0);
    appendControl (queues, bypassId, 0.0);
    return queues;
}

bool measureCase (IAudioProcessor* processor, IComponent* component,
                  double inputNormalized, double outputNormalized,
                  double attack, double release, double ratio,
                  double inputAmplitude, Measurement& result,
                  double* controllerValues = nullptr,
                  double frequency = 1000.0, bool analyzeHarmonics = false)
{
    (void) processor;
    (void) component;
    // 停用/启用并不保证厂商插件清空状态。每个独立测量重新创建组件，
    // 避免上一组高电平的 GR、DC 或谐波尾音污染当前用例。
    IAudioProcessor* activeProcessor = nullptr;
    IComponent* activeComponent = nullptr;
    if (! openFreshProcessor (activeComponent, activeProcessor)) return false;

    constexpr int n = 256;
    constexpr int resetBlocks = 12; // 清空缓冲区和参数平滑，不承担释放复位。
    constexpr int warmBlocks = 375; // 约2秒，与 DSP 核心稳态测试的长预热口径一致。
    constexpr int measureBlocks = 93; // 23808 samples，恰好496个1kHz周期。
    std::vector<float> inputLeft (n), inputRight (n), outputLeft (n), outputRight (n);
    float* inputChannels[2] { inputLeft.data(), inputRight.data() };
    float* outputChannels[2] { outputLeft.data(), outputRight.data() };
    AudioBusBuffers inputBus {};
    inputBus.numChannels = 2;
    inputBus.channelBuffers32 = inputChannels;
    AudioBusBuffers outputBus {};
    outputBus.numChannels = 2;
    outputBus.channelBuffers32 = outputChannels;
    ProcessData data {};
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numSamples = n;
    data.numInputs = data.numOutputs = 1;
    data.inputs = &inputBus;
    data.outputs = &outputBus;

    auto queues = controlQueues (inputNormalized, outputNormalized, attack, release, ratio);
    ParamChanges changes (queues);
    data.inputParameterChanges = &changes;

    double phase = 0.0;
    std::uint64_t sampleIndex = 0;
    double sum = 0.0, sineSum = 0.0, cosineSum = 0.0;
    double windowSum = 0.0;
    double harmonicSine[7] {}, harmonicCosine[7] {};
    double peak = 0.0;
    tresult processResult = kResultOk;
    for (int block = 0; block < resetBlocks + warmBlocks + measureBlocks; ++block)
    {
        const bool silent = block < resetBlocks;
        for (int i = 0; i < n; ++i)
        {
            const auto sample = silent ? 0.0f : static_cast<float> (inputAmplitude * std::sin (phase));
            phase += 2.0 * 3.14159265358979323846 * frequency / 48000.0;
            if (phase > 6.283185307179586) phase -= 6.283185307179586;
            inputLeft[static_cast<std::size_t> (i)] = inputRight[static_cast<std::size_t> (i)] = sample;
        }
        processResult = activeProcessor->process (data);
        data.inputParameterChanges = nullptr;
        if (processResult != kResultOk) break;
        if (block >= resetBlocks + warmBlocks)
        {
            for (int i = 0; i < n; ++i)
            {
                const auto sample = outputLeft[static_cast<std::size_t> (i)];
                const auto angle = 2.0 * 3.14159265358979323846 * frequency
                                    * static_cast<double> (sampleIndex) / 48000.0;
                const auto analysisIndex = sampleIndex;
                ++sampleIndex;
                const auto window = analyzeHarmonics
                    ? 0.5 - 0.5 * std::cos (2.0 * 3.14159265358979323846
                                             * static_cast<double> (analysisIndex)
                                             / (measureBlocks * n - 1))
                    : 1.0;
                const auto weighted = sample * window;
                windowSum += window;
                sum += static_cast<double> (sample) * sample;
                sineSum += weighted * std::sin (angle);
                cosineSum += weighted * std::cos (angle);
                if (analyzeHarmonics)
                {
                    for (int h = 2; h <= 6; ++h)
                    {
                        const auto harmonicAngle = angle * h;
                        harmonicSine[h] += weighted * std::sin (harmonicAngle);
                        harmonicCosine[h] += weighted * std::cos (harmonicAngle);
                    }
                }
                peak = (std::max) (peak, static_cast<double> (std::fabs (sample)));
            }
        }
    }
    constexpr double measuredSamples = measureBlocks * n;
    const auto projectionScale = analyzeHarmonics ? 4.0 : 2.0;
    result.rms = std::sqrt (sum / measuredSamples);
    result.fundamental = projectionScale * std::sqrt (sineSum * sineSum + cosineSum * cosineSum)
                         / measuredSamples;
    const auto complexScale = analyzeHarmonics ? 2.0 / (std::max) (1.0, windowSum)
                                               : projectionScale / measuredSamples;
    result.fundamentalSine = sineSum * complexScale;
    result.fundamentalCosine = cosineSum * complexScale;
    result.peak = peak;
    for (int h = 2; h <= 6; ++h)
    {
        result.harmonics[h] = projectionScale * std::sqrt (harmonicSine[h] * harmonicSine[h]
                                                          + harmonicCosine[h] * harmonicCosine[h])
                              / measuredSamples;
        result.harmonicSine[h] = harmonicSine[h] * complexScale;
        result.harmonicCosine[h] = harmonicCosine[h] * complexScale;
    }
    for (auto* queue : queues) queue->release();
    closeFreshProcessor (activeComponent, activeProcessor);
    return processResult == kResultOk;
}

bool smokeAudio (IComponent* component, IEditController* controller)
{
    IAudioProcessor* processor = nullptr;
    if (component->queryInterface (IAudioProcessor::iid,
                                   reinterpret_cast<void**> (&processor)) != kResultOk)
    {
        std::printf ("no IAudioProcessor\n");
        return false;
    }
    ProcessSetup setup {};
    setup.processMode = kRealtime;
    setup.symbolicSampleSize = kSample32;
    setup.maxSamplesPerBlock = 256;
    setup.sampleRate = 48000.0;
    SpeakerArrangement stereo = SpeakerArr::kStereo;
    std::printf ("arrangements=%d setup=%d\n",
                 static_cast<int> (processor->setBusArrangements (&stereo, 1, &stereo, 1)),
                 static_cast<int> (processor->setupProcessing (setup)));
    component->activateBus (kAudio, kInput, 0, true);
    component->activateBus (kAudio, kOutput, 0, true);
    std::printf ("setActive=%d setProcessing=%d latency=%u\n",
                 static_cast<int> (component->setActive (true)),
                 static_cast<int> (processor->setProcessing (true)),
                 processor->getLatencySamples());

    const double positions[] { 0.0, 0.0625, 0.125, 0.1875, 0.25, 0.3125, 0.375,
                                0.4375, 0.5, 0.5625, 0.625, 0.6875, 0.75, 0.8125,
                                0.875, 0.9375, 1.0 };
    if (spectralMode)
    {
        std::printf ("SPECTRAL_HEADER ratio,target_gr,input,output,amplitude,gr_db,fundamental,h2,h3,h4,h5,h6\n");
        const auto ratioIndices = spectralAllRatios
            ? std::vector<int> { 0, 1, 2, 3, 4 }
            : std::vector<int> { 0, 2, 4 };
        for (const int ratioIndex : ratioIndices)
        {
            for (const auto targetGr : { 1.0, 6.0 })
            {
                auto bestInput = 0.375;
                if (spectralFixed)
                {
                    static constexpr double inputs[3][2] {
                        { 0.1875463, 0.24430556 },
                        { 0.22240741, 0.31555556 },
                        { 0.215, 0.2899537 }
                    };
                    bestInput = inputs[ratioIndex / 2][targetGr == 1.0 ? 0 : 1];
                }
                auto bestDistance = 1000.0;
                Measurement best {};
                for (int refinement = 0; refinement < (spectralFixed ? 0 : 4); ++refinement)
                {
                    const auto radius = refinement == 0 ? 0.475
                                         : 0.10 / std::pow (3.0, refinement - 1);
                    const auto center = refinement == 0 ? 0.5 : bestInput;
                    const auto divisions = refinement == 0 ? 40 : 12;
                    for (int step = 0; step <= divisions; ++step)
                    {
                        const auto input = (std::max) (0.05, (std::min) (0.975,
                            center + radius * (2.0 * step / divisions - 1.0)));
                        Measurement low, high;
                        if (! measureCase (processor, component, input, 0.75, 1.0, 1.0,
                                           ratioIndex / 4.0, 0.001, low)) return false;
                        if (! measureCase (processor, component, input, 0.75, 1.0, 1.0,
                                           ratioIndex / 4.0, 0.25, high, nullptr, 1000.0, true)) return false;
                        const auto expected = low.fundamental * 250.0;
                        const auto gr = 20.0 * std::log10 ((std::max) (1.0e-12, expected)
                                                            / (std::max) (1.0e-12, high.fundamental));
                        const auto distance = std::fabs (gr - targetGr);
                        if (distance < bestDistance)
                        {
                            bestDistance = distance;
                            bestInput = input;
                            best = high;
                            best.gr = gr;
                        }
                    }
                }
                auto output = 0.75;
                for (int iteration = 0; iteration < 4; ++iteration)
                {
                    if (! measureCase (processor, component, bestInput, output, 1.0, 1.0,
                                       ratioIndex / 4.0, 0.25, best, nullptr, 1000.0, true)) return false;
                    const auto gainErrorDb = -12.0 - 20.0 * std::log10 ((std::max) (1.0e-12, best.fundamental));
                    output = (std::max) (0.0, (std::min) (1.0, output + gainErrorDb / 40.0));
                }
                Measurement finalLow;
                if (! measureCase (processor, component, bestInput, output, 1.0, 1.0,
                                   ratioIndex / 4.0, 0.001, finalLow, nullptr, 1000.0, true)) return false;
                const auto expected = finalLow.fundamental * 250.0;
                best.gr = 20.0 * std::log10 ((std::max) (1.0e-12, expected)
                                             / (std::max) (1.0e-12, best.fundamental));
                std::printf ("%d,%.3f,%.8g,%.8g,%.8g,%.6f,%.10g,%.10g,%.10g,%.10g,%.10g,%.10g\n",
                             ratioIndex, targetGr, bestInput, output, 0.25, best.gr,
                             best.fundamental, best.harmonics[2], best.harmonics[3],
                             best.harmonics[4], best.harmonics[5], best.harmonics[6]);
                std::printf ("COMPLEX %d,%.3f,%.10g,%.10g", ratioIndex, targetGr,
                             best.fundamentalSine, best.fundamentalCosine);
                for (int h = 2; h <= 6; ++h)
                    std::printf (",%.10g,%.10g", best.harmonicSine[h], best.harmonicCosine[h]);
                std::printf ("\n");
            }
        }
        std::printf ("FREQ_HEADER ratio,input,output,target_gr,frequency,amplitude,fundamental\n");
        for (const auto frequency : { 20.0, 30.0, 50.0, 100.0, 200.0, 500.0,
                                      1000.0, 2000.0, 5000.0, 10000.0, 15000.0, 20000.0 })
        {
            Measurement m;
            if (! measureCase (processor, component, 0.0, 0.75, 1.0, 1.0, 0.0,
                               0.03125, m, nullptr, frequency, true)) return false;
            std::printf ("0,0,.75,0,%.8g,.03125,%.10g\n", frequency, m.fundamental);
        }
        std::printf ("ISOLATED_MEASUREMENT_INSTANCES count=%d\n", freshProcessorCount);
        processor->release();
        return true;
    }
    if (stepMode)
    {
        constexpr int n = 256;
        constexpr int preBlocks = 94;
        constexpr int attackBlocks = 188;
        constexpr int releaseBlocks = 469;
        for (const int ratioIndex : { 0, 2 })
        {
            for (const auto timing : { 0.0, 0.25, 0.5, 0.75, 1.0 })
            {
                for (int mode = 0; mode < 2; ++mode)
                {
                    const auto attack = mode == 0 ? timing : 1.0;
                    const auto release = mode == 1 ? timing : 1.0;
                    std::vector<float> inL (n), inR (n), outL (n), outR (n);
                    float* inChannels[2] { inL.data(), inR.data() };
                    float* outChannels[2] { outL.data(), outR.data() };
                    AudioBusBuffers inBus {}; inBus.numChannels = 2; inBus.channelBuffers32 = inChannels;
                    AudioBusBuffers outBus {}; outBus.numChannels = 2; outBus.channelBuffers32 = outChannels;
                    ProcessData data {};
                    data.processMode = kRealtime; data.symbolicSampleSize = kSample32;
                    data.numSamples = n; data.numInputs = data.numOutputs = 1;
                    data.inputs = &inBus; data.outputs = &outBus;
                    auto queues = controlQueues (0.75, 0.75, attack, release, ratioIndex / 4.0);
                    ParamChanges changes (queues); data.inputParameterChanges = &changes;
                    IAudioProcessor* caseProcessor = nullptr;
                    IComponent* caseComponent = nullptr;
                    if (! openFreshProcessor (caseComponent, caseProcessor)) return false;
                    std::printf ("\nSTEP_CASE ratio=%d timing=%s position=%.8g input=.75 output=.75 "
                                 "attack=%.8g release=%.8g latency=%u\n",
                                 ratioIndex, mode == 0 ? "attack" : "release", timing,
                                 attack, release, caseProcessor->getLatencySamples());
                    std::printf ("STEP_BLOCK ratio,mode,position,block,rms,peak\n");
                    double phase = 0.0;
                    const auto totalBlocks = preBlocks + attackBlocks + releaseBlocks;
                    for (int block = 0; block < totalBlocks; ++block)
                    {
                        // 约0.5 s低电平准备、1 s强音、2.5 s低电平恢复。
                        const auto amplitude = block >= preBlocks && block < preBlocks + attackBlocks
                                               ? 0.5 : 0.03125;
                        for (int i = 0; i < n; ++i)
                        {
                            const auto x = static_cast<float> (amplitude * std::sin (phase));
                            const auto y = static_cast<float> (amplitude * std::cos (phase));
                            phase += 2.0 * 3.14159265358979323846 * 1000.0 / 48000.0;
                            if (phase > 6.283185307179586) phase -= 6.283185307179586;
                            inL[static_cast<std::size_t> (i)] = x;
                            inR[static_cast<std::size_t> (i)] = y;
                        }
                        const auto result = caseProcessor->process (data);
                        data.inputParameterChanges = nullptr;
                        if (result != kResultOk) return false;
                        double square = 0.0;
                        auto peak = 0.0;
                        for (int i = 0; i < n; ++i)
                        {
                            const auto y = static_cast<double> (outL[static_cast<std::size_t> (i)]);
                            square += y * y;
                            peak = (std::max) (peak, std::fabs (y));
                        }
                        std::printf ("%d,%d,%.4g,%d,%.10g,%.10g\n",
                                     ratioIndex, mode, timing, block,
                                     std::sqrt (square / n), peak);
                        const bool saveAttackRaw = mode == 0 && block >= preBlocks - 2
                                                 && block < preBlocks + attackBlocks;
                        const bool saveReleaseRaw = mode == 1
                                                  && block >= preBlocks + attackBlocks - 2;
                        if (saveAttackRaw || saveReleaseRaw)
                        {
                            std::printf ("STEP_RAW ratio,mode,position,sample,input,output\n");
                            for (int i = 0; i < n; ++i)
                                std::printf ("%d,%d,%.4g,%d,%.9g,%.9g,%.9g,%.9g\n",
                                             ratioIndex, mode, timing, block * n + i,
                                             inL[static_cast<std::size_t> (i)],
                                             outL[static_cast<std::size_t> (i)],
                                             inR[static_cast<std::size_t> (i)],
                                             outR[static_cast<std::size_t> (i)]);
                        }
                    }
                    closeFreshProcessor (caseComponent, caseProcessor);
                    for (auto* queue : queues) queue->release();
                }
            }
        }
        std::printf ("ISOLATED_MEASUREMENT_INSTANCES count=%d\n", freshProcessorCount);
        processor->setProcessing (false);
        component->setActive (false);
        processor->release();
        return true;
    }
    if (calibrationMode)
    {
        std::printf ("\nCSV section=calibration_static output_n=.75 attack=1 release=1\n");
        std::printf ("input_n,output_n,ratio,amplitude,rms,peak,fundamental,gain_db\n");
        for (int r = 0; r < 5; ++r)
        {
            for (const auto input : { 0.0, 0.125, 0.25, 0.375, 0.5, 0.625,
                                       0.75, 0.875, 1.0 })
            {
                for (const auto amplitude : { 0.001, 0.0625, 0.25, 0.5 })
                {
                    Measurement m;
                    if (! measureCase (processor, component, input, 0.75, 1.0, 1.0,
                                       r / 4.0, amplitude, m))
                        return false;
                    std::printf ("%.8g,%.8g,%.8g,%.8g,%.10g,%.10g,%.10g,%.6f\n",
                                 input, 0.75, r / 4.0, amplitude, m.rms, m.peak,
                                 m.fundamental,
                                 20.0 * std::log10 ((std::max) (1.0e-12, m.fundamental)
                                                    / amplitude));
                }
            }
        }
        for (const auto output : { 0.0, 0.25, 0.5, 0.75, 1.0 })
        {
            for (const auto input : { 0.25, 0.5, 0.75 })
            {
                Measurement m;
                if (! measureCase (processor, component, input, output, 1.0, 1.0,
                                   0.0, 0.03125, m))
                    return false;
                std::printf ("OUTPUT_CASE input=%.8g output=%.8g ratio=4 amplitude=.03125 "
                             "fundamental=%.10g gain_db=%.6f\n",
                             input, output, m.fundamental,
                             20.0 * std::log10 ((std::max) (1.0e-12, m.fundamental) / 0.03125));
            }
        }
        std::printf ("ISOLATED_MEASUREMENT_INSTANCES count=%d\n", freshProcessorCount);
        processor->setProcessing (false);
        component->setActive (false);
        processor->release();
        return true;
    }
    if (! timingOnly)
    {
    std::printf ("\nCSV section=output_sweep input_n=0 ratio=4 amplitude=.03125\n");
    std::printf ("input_n,output_n,attack,release,ratio,amplitude,rms,peak,fundamental,gain_db\n");
    for (const auto output : positions)
    {
        Measurement m;
        if (! measureCase (processor, component, 0.0, output, 0.0, 1.0, 0.0, 0.03125, m))
            return false;
        const auto db = 20.0 * std::log10 ((std::max) (1.0e-12, m.fundamental) / 0.03125);
        std::printf ("%.8g,%.8g,%.8g,%.8g,%.8g,%.8g,%.10g,%.10g,%.10g,%.6f\n",
                     0.0, output, 0.0, 1.0, 0.0, 0.03125, m.rms, m.peak, m.fundamental, db);
    }

    std::printf ("\nCSV section=input_gain_sweep output_n=.75 ratio=4 amplitude=.001\n");
    for (const auto input : positions)
    {
        Measurement m;
        if (! measureCase (processor, component, input, 0.75, 1.0, 1.0, 0.0, 0.001, m))
            return false;
        const auto db = 20.0 * std::log10 ((std::max) (1.0e-12, m.fundamental) / 0.001);
        std::printf ("%.8g,%.8g,%.8g,%.8g,%.8g,%.8g,%.10g,%.10g,%.10g,%.6f\n",
                     input, 0.75, 1.0, 1.0, 0.0, 0.001, m.rms, m.peak, m.fundamental, db);
    }

    std::printf ("\nCSV section=static_gr_sweep output_n=.75 attack=1 release=1\n");
    for (int r = 0; r < 5; ++r)
    {
        for (const auto input : { 0.0, 0.125, 0.25, 0.5, 0.75, 1.0 })
        {
            double lowFundamental = 0.0;
            for (const auto amplitude : { 0.001, 0.25, 0.5 })
            {
                Measurement m;
                const auto ratio = r / 4.0;
                if (! measureCase (processor, component, input, 0.75, 1.0, 1.0,
                                   ratio, amplitude, m))
                    return false;
                if (amplitude == 0.001) lowFundamental = m.fundamental / amplitude;
                const auto gain = m.fundamental / (std::max) (1.0e-12, amplitude);
                const auto linearReference = lowFundamental * amplitude;
                const auto gr = 20.0 * std::log10 ((std::max) (1.0e-12, linearReference)
                                                   / (std::max) (1.0e-12, m.fundamental));
                std::printf ("%.8g,%.8g,%.8g,%.8g,%.8g,%.8g,%.10g,%.10g,%.10g,%.6f,%.6f\n",
                             input, 0.75, 1.0, 1.0, ratio, amplitude, m.rms, m.peak,
                             m.fundamental, 20.0 * std::log10 ((std::max) (1.0e-12, gain)), gr);
            }
        }
    }
    }

    std::printf ("\nCSV section=release_step input_n=.75 ratio=4 amplitude=.5\n");
    for (const auto release : { 0.0, 0.25, 0.5, 0.75, 1.0 })
    {
        constexpr int n = 256;
        std::vector<float> inL (n), inR (n), outL (n), outR (n);
        float* inChannels[2] { inL.data(), inR.data() };
        float* outChannels[2] { outL.data(), outR.data() };
        AudioBusBuffers inBus {}; inBus.numChannels = 2; inBus.channelBuffers32 = inChannels;
        AudioBusBuffers outBus {}; outBus.numChannels = 2; outBus.channelBuffers32 = outChannels;
        ProcessData data {};
        data.processMode = kRealtime; data.symbolicSampleSize = kSample32;
        data.numSamples = n; data.numInputs = data.numOutputs = 1;
        data.inputs = &inBus; data.outputs = &outBus;
        const ParamID ids[] { 48, 49, 50, 51, 52, 53, 54, 1652125811u };
        const double values[] { 0.75, 0.75, 1.0, release, 0.0, 1.0, 1.0, 0.0 };
        std::vector<ParamQueue*> queues;
        for (int i = 0; i < 8; ++i) queues.push_back (new ParamQueue (ids[i], values[i]));
        ParamChanges changes (queues); data.inputParameterChanges = &changes;
        IAudioProcessor* caseProcessor = nullptr;
        IComponent* caseComponent = nullptr;
        if (! openFreshProcessor (caseComponent, caseProcessor)) return false;
        double phase = 0.0;
        for (int block = 0; block < 469; ++block)
        {
            const auto amplitude = block < 375 ? 0.5 : 0.03125;
            for (int i = 0; i < n; ++i)
            {
                const auto x = static_cast<float> (amplitude * std::sin (phase));
                phase += 2.0 * 3.14159265358979323846 * 1000.0 / 48000.0;
                if (phase > 6.283185307179586) phase -= 6.283185307179586;
                inL[static_cast<std::size_t> (i)] = inR[static_cast<std::size_t> (i)] = x;
            }
            caseProcessor->process (data); data.inputParameterChanges = nullptr;
            if (block >= 370 && block < 405 && block % 2 == 0)
            {
                auto sum = 0.0;
                for (auto x : outL) sum += static_cast<double> (x) * x;
                std::printf ("release=%.4f block=%d rms=%.8g\n", release, block,
                             std::sqrt (sum / n));
            }
        }
        closeFreshProcessor (caseComponent, caseProcessor);
        for (auto* queue : queues) queue->release();
    }

    std::printf ("ISOLATED_MEASUREMENT_INSTANCES count=%d\n", freshProcessorCount);
    processor->setProcessing (false);
    component->setActive (false);
    processor->release();
    return true;
}

int enumerate (const std::wstring& path)
{
    const auto directory = path.substr (0, path.find_last_of (L"\\/"));
    SetCurrentDirectoryW (directory.c_str());
    HMODULE module = LoadLibraryW (path.c_str());
    if (module == nullptr)
    {
        std::fprintf (stderr, "LoadLibraryW failed %lu\n", GetLastError());
        return 2;
    }
    using GetFactory = IPluginFactory* (*)();
    const auto getFactory = reinterpret_cast<GetFactory> (
        GetProcAddress (module, "GetPluginFactory"));
    if (getFactory == nullptr)
    {
        std::fprintf (stderr, "GetPluginFactory missing\n");
        return 3;
    }
    auto* factory = getFactory();
    if (factory == nullptr)
    {
        std::fprintf (stderr, "null factory\n");
        return 4;
    }

    HostApplication host;
    if (auto* factory3 = dynamic_cast<IPluginFactory3*> (factory))
        factory3->setHostContext (&host);

    PFactoryInfo factoryInfo {};
    factory->getFactoryInfo (&factoryInfo);
    std::printf ("factory vendor=\"%s\" url=\"%s\" classes=%d\n",
                 factoryInfo.vendor, factoryInfo.url, factory->countClasses());

    auto selected = -1;
    TUID selectedCid {};
    auto* factory3 = dynamic_cast<IPluginFactory3*> (factory);
    for (int i = 0; i < factory->countClasses(); ++i)
    {
        PClassInfoW classInfo {};
        if (factory3 != nullptr)
        {
            if (factory3->getClassInfoUnicode (i, &classInfo) != kResultOk) continue;
        }
        else
        {
            PClassInfo basicInfo {};
            if (factory->getClassInfo (i, &basicInfo) != kResultOk) continue;
            std::memcpy (classInfo.cid, basicInfo.cid, sizeof (TUID));
            std::strncpy (classInfo.category, basicInfo.category, sizeof (classInfo.category) - 1);
            for (int c = 0; c < 64 && basicInfo.name[c] != 0; ++c)
                classInfo.name[c] = static_cast<TChar> (basicInfo.name[c]);
        }
        std::printf ("class[%d] name=\"%s\" category=\"%s\" vendor=\"%s\" version=\"%s\" cid=",
                     i, utf8 (classInfo.name).c_str(), classInfo.category,
                     utf8 (classInfo.vendor).c_str(), utf8 (classInfo.version).c_str());
        for (auto c : classInfo.cid) std::printf ("%02X", static_cast<unsigned char> (c));
        std::printf ("\n");
        if (std::strcmp (classInfo.category, kVstAudioEffectClass) == 0 && selected < 0)
        {
            selected = i;
            std::memcpy (selectedCid, classInfo.cid, sizeof (TUID));
        }
    }
    if (selected < 0) return 5;
    measurementFactory = factory;
    measurementHost = &host;
    std::memcpy (measurementCid, selectedCid, sizeof (TUID));

    IComponent* component = nullptr;
    auto result = factory->createInstance (selectedCid, IComponent::iid,
                                           reinterpret_cast<void**> (&component));
    std::printf ("create component result=%d\n", static_cast<int> (result));
    if (result != kResultOk || component == nullptr) return 7;
    result = component->initialize (&host);
    std::printf ("component initialize=%d\n", static_cast<int> (result));

    IEditController* controller = nullptr;
    TUID controllerCid {};
    if (component->getControllerClassId (controllerCid) == kResultOk)
    {
        std::printf ("controller cid=");
        for (auto c : controllerCid) std::printf ("%02X", static_cast<unsigned char> (c));
        std::printf ("\n");
        const auto controllerResult = factory->createInstance (
            controllerCid, IEditController::iid, reinterpret_cast<void**> (&controller));
        std::printf ("create separate controller=%d\n", static_cast<int> (controllerResult));
    }
    if (controller == nullptr)
        component->queryInterface (IEditController::iid,
                                   reinterpret_cast<void**> (&controller));
    if (controller == nullptr)
    {
        std::fprintf (stderr, "no edit controller\n");
        return 8;
    }
    result = controller->initialize (&host);
    std::printf ("controller initialize=%d params=%d\n", static_cast<int> (result),
                 controller->getParameterCount());
    Handler handler;
    controller->setComponentHandler (&handler);

    IConnectionPoint* componentConnection = nullptr;
    IConnectionPoint* controllerConnection = nullptr;
    if (component->queryInterface (IConnectionPoint::iid,
                                   reinterpret_cast<void**> (&componentConnection)) == kResultOk
        && controller->queryInterface (IConnectionPoint::iid,
                                       reinterpret_cast<void**> (&controllerConnection)) == kResultOk)
    {
        std::printf ("connection component=%d controller=%d\n",
                     static_cast<int> (componentConnection->connect (controllerConnection)),
                     static_cast<int> (controllerConnection->connect (componentConnection)));
    }
    else
    {
        std::printf ("connection points unavailable\n");
    }

    MemoryStream state;
    const auto getStateResult = component->getState (&state);
    std::printf ("component getState=%d size=%lld\n", static_cast<int> (getStateResult),
                 static_cast<long long> (state.getSize()));
    if (getStateResult == kResultOk)
    {
        state.seek (0, IBStream::kIBSeekSet, nullptr);
        const auto setStateResult = controller->setComponentState (&state);
        std::printf ("controller setComponentState=%d params=%d\n",
                     static_cast<int> (setStateResult), controller->getParameterCount());
    }

    for (int i = 0; i < controller->getParameterCount(); ++i)
    {
        ParameterInfo info {};
        if (controller->getParameterInfo (i, info) == kResultOk)
            printParameter (controller, info);
    }

    smokeAudio (component, controller);
    std::printf ("ISOLATED_MEASUREMENT_INSTANCES count=%d\n", freshProcessorCount);

    controller->terminate();
    controller->release();
    component->terminate();
    component->release();
    FreeLibrary (module);
    return 0;
}
}

int wmain (int argc, wchar_t** argv)
{
    SetConsoleOutputCP (CP_UTF8);
    if (argc < 2)
    {
        std::fprintf (stderr, "usage: FET1176ReferenceProbe <path-to.vst3> [--all-strings]\n");
        return 1;
    }
    for (int i = 2; i < argc; ++i)
    {
        if (std::wcscmp (argv[i], L"--all-strings") == 0) allStrings = true;
        if (std::wcscmp (argv[i], L"--timing-only") == 0) timingOnly = true;
        if (std::wcscmp (argv[i], L"--calibration") == 0) calibrationMode = true;
        if (std::wcscmp (argv[i], L"--steps") == 0) stepMode = true;
        if (std::wcscmp (argv[i], L"--spectral") == 0) spectralMode = true;
        if (std::wcscmp (argv[i], L"--spectral-fixed") == 0)
        { spectralMode = true; spectralFixed = true; }
        if (std::wcscmp (argv[i], L"--spectral-all-ratios") == 0)
        { spectralMode = true; spectralAllRatios = true; }
    }
    return enumerate (argv[1]);
}
