// Black-box VST3 measurement tool for the locally installed, licensed UAD 610-A.
// Uses only the public VST3 host API. Contains no vendor code, artwork or bypass logic.

#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "pluginterfaces/base/ipluginbase.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstmessage.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"

#include <windows.h>

DEF_CLASS_IID (Steinberg::IPlugView)

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

namespace
{
using namespace Steinberg;
using namespace Steinberg::Vst;

double sampleRate = 48000.0;
constexpr int blockSize = 256;
constexpr int maxHarmonic = 10;
constexpr double pi = 3.1415926535897932384626433832795;

std::string utf8 (const TChar* text)
{
    if (text == nullptr || text[0] == 0) return {};
    std::wstring wide;
    for (int i = 0; i < 256 && text[i] != 0; ++i)
        wide.push_back (static_cast<wchar_t> (text[i]));
    if (wide.empty()) return {};
    const int size = WideCharToMultiByte (CP_UTF8, 0, wide.data(),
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
        offset = 0;
        result = value;
        return kResultOk;
    }
    tresult PLUGIN_API addPoint (int32, ParamValue, int32&) override { return kResultFalse; }
    tresult PLUGIN_API queryInterface (const TUID iid, void** object) override
    {
        if (object == nullptr) return kInvalidArgument;
        const auto requested = FUID::fromTUID (iid);
        if (requested == FUnknown::iid || requested == IParamValueQueue::iid)
        { *object = this; addRef(); return kResultOk; }
        *object = nullptr;
        return kNoInterface;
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
    IParamValueQueue* PLUGIN_API addParameterData (const ParamID&, int32&) override { return nullptr; }
    tresult PLUGIN_API queryInterface (const TUID iid, void** object) override
    {
        if (object == nullptr) return kInvalidArgument;
        const auto requested = FUID::fromTUID (iid);
        if (requested == FUnknown::iid || requested == IParameterChanges::iid)
        { *object = this; addRef(); return kResultOk; }
        *object = nullptr;
        return kNoInterface;
    }
    uint32 PLUGIN_API addRef() override { return ++refs; }
    uint32 PLUGIN_API release() override { return --refs; }
private:
    std::vector<ParamQueue*>& queues;
    uint32 refs = 1;
};

struct ParameterIds
{
    ParamID inputSelect = 48;
    ParamID inputPad = 49;
    ParamID inputGain = 50;
    ParamID polarity = 51;
    ParamID lowEq = 52;
    ParamID hiEq = 53;
    ParamID level = 54;
    ParamID output = 55;
    ParamID power = 56;
    ParamID masterBypass = 1652125811u;
};

IPluginFactory* factory = nullptr;
HostApplication* host = nullptr;
TUID classCid {};
ParameterIds ids;
uint32 reportedLatency = 0;
int createdProcessors = 0;

struct Settings
{
    double inputSelect = 0.0; // 0=Line, 1=Mic
    double inputGain = 0.0;   // 0=Lo, .5=Off, 1=Hi
    double polarity = 0.0;
    double lowEq = 0.5;       // -6, 0, +6
    double hiEq = 1.0 / 3.0;  // -6, 0, +3, +6
    double level = 0.380584716797;
    double output = 0.5;
    double pad = 0.0;
    double power = 1.0;
    double bypass = 0.0;
};

void addControl (std::vector<ParamQueue*>& queues, ParamID id, double value)
{
    queues.push_back (new ParamQueue (id, value));
}

std::vector<ParamQueue*> makeControls (const Settings& s)
{
    std::vector<ParamQueue*> queues;
    addControl (queues, ids.inputSelect, s.inputSelect);
    addControl (queues, ids.inputPad, s.pad);
    addControl (queues, ids.inputGain, s.inputGain);
    addControl (queues, ids.polarity, s.polarity);
    addControl (queues, ids.lowEq, s.lowEq);
    addControl (queues, ids.hiEq, s.hiEq);
    addControl (queues, ids.level, s.level);
    addControl (queues, ids.output, s.output);
    addControl (queues, ids.power, s.power);
    addControl (queues, ids.masterBypass, s.bypass);
    return queues;
}

bool openProcessor (IComponent*& component, IAudioProcessor*& processor)
{
    component = nullptr;
    processor = nullptr;
    if (factory == nullptr || host == nullptr) return false;
    if (factory->createInstance (classCid, IComponent::iid,
                                 reinterpret_cast<void**> (&component)) != kResultOk
        || component == nullptr)
        return false;
    if (component->initialize (host) != kResultOk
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
    setup.maxSamplesPerBlock = blockSize;
    setup.sampleRate = sampleRate;
    SpeakerArrangement mono = SpeakerArr::kMono;
    processor->setBusArrangements (&mono, 1, &mono, 1);
    if (processor->setupProcessing (setup) != kResultOk
        || component->activateBus (kAudio, kInput, 0, true) != kResultOk
        || component->activateBus (kAudio, kOutput, 0, true) != kResultOk
        || component->setActive (true) != kResultOk
        || processor->setProcessing (true) != kResultOk)
    {
        if (processor != nullptr) processor->release();
        processor = nullptr;
        component->terminate();
        component->release();
        component = nullptr;
        return false;
    }
    reportedLatency = processor->getLatencySamples();
    ++createdProcessors;
    return true;
}

void closeProcessor (IComponent* component, IAudioProcessor* processor)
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

struct Measurement
{
    bool valid = false;
    int processResult = 0;
    double rms = 0.0;
    double peak = 0.0;
    double mean = 0.0;
    double inputFundamental = 0.0;
    double fundamental = 0.0;
    double inputPhase = 0.0;
    double outputPhase = 0.0;
    double harmonics[maxHarmonic + 1] {};
    double harmonicPhase[maxHarmonic + 1] {};
    double thd = 0.0;
    int analyzedSamples = 0;
};

double wrapDegrees (double degrees)
{
    while (degrees > 180.0) degrees -= 360.0;
    while (degrees < -180.0) degrees += 360.0;
    return degrees;
}

bool measureCase (const Settings& settings, double amplitude, double frequency,
                  Measurement& result, int warmBlocks = 94, int measureBlocks = 94,
                  bool captureRaw = false, const std::filesystem::path& rawPath = {})
{
    result = {};
    IComponent* component = nullptr;
    IAudioProcessor* processor = nullptr;
    if (! openProcessor (component, processor)) return false;

    std::vector<float> input (blockSize), output (blockSize);
    float* inputChannels[1] { input.data() };
    float* outputChannels[1] { output.data() };
    AudioBusBuffers inputBus {};
    inputBus.numChannels = 1;
    inputBus.channelBuffers32 = inputChannels;
    AudioBusBuffers outputBus {};
    outputBus.numChannels = 1;
    outputBus.channelBuffers32 = outputChannels;
    ProcessData data {};
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numSamples = blockSize;
    data.numInputs = data.numOutputs = 1;
    data.inputs = &inputBus;
    data.outputs = &outputBus;
    ProcessContext context {};
    context.state = ProcessContext::kPlaying | ProcessContext::kContTimeValid;
    context.sampleRate = sampleRate;
    context.continousTimeSamples = 0;
    data.processContext = &context;

    auto queues = makeControls (settings);
    ParamChanges changes (queues);
    data.inputParameterChanges = &changes;

    const int totalBlocks = 8 + warmBlocks + measureBlocks;
    const int measurementStartBlock = 8 + warmBlocks;
    const int measurementSamples = measureBlocks * blockSize;
    std::vector<double> window (static_cast<std::size_t> (measurementSamples));
    double windowSum = 0.0;
    for (int i = 0; i < measurementSamples; ++i)
    {
        window[static_cast<std::size_t> (i)] =
            0.5 - 0.5 * std::cos (2.0 * pi * i / (measurementSamples - 1));
        windowSum += window[static_cast<std::size_t> (i)];
    }

    double phase = 0.0;
    double sumSquares = 0.0, sumSamples = 0.0, peak = 0.0;
    double inSine = 0.0, inCosine = 0.0;
    double outSine = 0.0, outCosine = 0.0;
    double harmonicSine[maxHarmonic + 1] {};
    double harmonicCosine[maxHarmonic + 1] {};
    std::ofstream raw;
    if (captureRaw && ! rawPath.empty())
    {
        raw.open (rawPath);
        if (raw) raw << "sample,input,output\n";
    }

    bool finite = true;
    for (int block = 0; block < totalBlocks; ++block)
    {
        const bool silent = block < 8;
        for (int i = 0; i < blockSize; ++i)
        {
            const double x = silent ? 0.0 : amplitude * std::sin (phase);
            phase += 2.0 * pi * frequency / sampleRate;
            if (phase >= 2.0 * pi) phase -= 2.0 * pi;
            input[static_cast<std::size_t> (i)] = static_cast<float> (x);
        }

        const tresult processResult = processor->process (data);
        result.processResult = static_cast<int> (processResult);
        data.inputParameterChanges = nullptr;
        context.continousTimeSamples += blockSize;
        if (processResult != kResultOk && processResult != kResultFalse)
        {
            closeProcessor (component, processor);
            for (auto* queue : queues) queue->release();
            return false;
        }

        if (block >= measurementStartBlock)
        {
            for (int i = 0; i < blockSize; ++i)
            {
                const int index = (block - measurementStartBlock) * blockSize + i;
                const double x = input[static_cast<std::size_t> (i)];
                const double y = output[static_cast<std::size_t> (i)];
                if (! std::isfinite (y)) finite = false;
                const double w = window[static_cast<std::size_t> (index)];
                const double angle = 2.0 * pi * frequency * index / sampleRate;
                const double sinAngle = std::sin (angle);
                const double cosAngle = std::cos (angle);
                inSine += w * x * sinAngle;
                inCosine += w * x * cosAngle;
                outSine += w * y * sinAngle;
                outCosine += w * y * cosAngle;
                for (int h = 2; h <= maxHarmonic; ++h)
                {
                    if (frequency * h >= sampleRate * 0.45) continue;
                    const double harmonicAngle = angle * h;
                    harmonicSine[h] += w * y * std::sin (harmonicAngle);
                    harmonicCosine[h] += w * y * std::cos (harmonicAngle);
                }
                sumSquares += y * y;
                sumSamples += y;
                peak = (std::max) (peak, std::fabs (y));
                if (raw) raw << index << ',' << std::setprecision (10) << x << ',' << y << '\n';
            }
        }
    }

    const double scale = 2.0 / (std::max) (1.0, windowSum);
    result.inputFundamental = scale * std::hypot (inSine, inCosine);
    result.fundamental = scale * std::hypot (outSine, outCosine);
    result.inputPhase = std::atan2 (inCosine, inSine);
    result.outputPhase = std::atan2 (outCosine, outSine);
    for (int h = 2; h <= maxHarmonic; ++h)
    {
        result.harmonics[h] = scale * std::hypot (harmonicSine[h], harmonicCosine[h]);
        result.harmonicPhase[h] = std::atan2 (harmonicCosine[h], harmonicSine[h]);
    }
    double thdSquares = 0.0;
    for (int h = 2; h <= maxHarmonic; ++h)
        thdSquares += result.harmonics[h] * result.harmonics[h];
    result.thd = std::sqrt (thdSquares) / (std::max) (1.0e-30, result.fundamental);
    result.rms = std::sqrt (sumSquares / measurementSamples);
    result.mean = sumSamples / measurementSamples;
    result.peak = peak;
    result.analyzedSamples = measurementSamples;
    result.valid = finite && result.inputFundamental > 1.0e-12;

    closeProcessor (component, processor);
    for (auto* queue : queues) queue->release();
    return result.valid;
}

struct CaseDef
{
    std::string group;
    Settings settings;
    double amplitude = 0.03125;
    double frequency = 1000.0;
};

bool runMicStep (const std::filesystem::path& outputPath)
{
    IComponent* component = nullptr;
    IAudioProcessor* processor = nullptr;
    if (! openProcessor (component, processor)) return false;
    std::vector<float> input (blockSize), output (blockSize);
    float* inputChannels[1] { input.data() };
    float* outputChannels[1] { output.data() };
    AudioBusBuffers inputBus {};
    inputBus.numChannels = 1;
    inputBus.channelBuffers32 = inputChannels;
    AudioBusBuffers outputBus {};
    outputBus.numChannels = 1;
    outputBus.channelBuffers32 = outputChannels;
    ProcessData data {};
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numSamples = blockSize;
    data.numInputs = data.numOutputs = 1;
    data.inputs = &inputBus;
    data.outputs = &outputBus;
    ProcessContext context {};
    context.state = ProcessContext::kPlaying | ProcessContext::kContTimeValid;
    context.sampleRate = sampleRate;
    data.processContext = &context;
    Settings settings;
    settings.inputSelect = 1.0;
    settings.level = 0.25;
    settings.output = 0.125;
    auto queues = makeControls (settings);
    ParamChanges changes (queues);
    data.inputParameterChanges = &changes;
    std::ofstream raw (outputPath);
    raw << "sample,segment,input,output\n";
    constexpr int blocksPerSegment = 470;
    constexpr int segments = 8;
    double phase = 0.0;
    std::uint64_t sampleIndex = 0;
    for (int block = 0; block < blocksPerSegment * segments; ++block)
    {
        const int segment = block / blocksPerSegment;
        const double amplitudes[segments] { 0.0, 0.02, 0.02, 0.08, 0.02, 0.32, 0.02, 0.08 };
        for (int i = 0; i < blockSize; ++i)
        {
            input[i] = static_cast<float> (amplitudes[segment] * std::sin (phase));
            phase += 2.0 * pi * 1000.0 / sampleRate;
            if (phase >= 2.0 * pi) phase -= 2.0 * pi;
        }
        if (processor->process (data) != kResultOk) return false;
        data.inputParameterChanges = nullptr;
        context.continousTimeSamples += blockSize;
        for (int i = 0; i < blockSize; ++i)
            raw << sampleIndex++ << ',' << segment << ',' << input[i] << ',' << output[i] << '\n';
    }
    closeProcessor (component, processor);
    for (auto* queue : queues) queue->release();
    return true;
}

std::string decimal (double value)
{
    std::ostringstream stream;
    stream << std::setprecision (10) << value;
    return stream.str();
}

void writeMeasurementHeader (std::ofstream& out)
{
    out << "group,input_select,input_pad,input_gain,polarity,low_eq,hi_eq,level,output,"
           "amplitude,frequency,sample_rate,block_size,latency,process_result,valid,"
           "rms,peak,mean,input_fundamental,fundamental,gain_db,phase_deg,phase_comp_deg";
    for (int h = 2; h <= maxHarmonic; ++h) out << ",h" << h;
    for (int h = 2; h <= maxHarmonic; ++h) out << ",h" << h << "_phase";
    out << ",thd\n";
}

void writeMeasurement (std::ofstream& out, const CaseDef& def, const Measurement& m)
{
    const auto& s = def.settings;
    const double gainDb = 20.0 * std::log10 ((std::max) (1.0e-30, m.fundamental)
                                            / (std::max) (1.0e-30, m.inputFundamental));
    const double phase = wrapDegrees ((m.outputPhase - m.inputPhase) * 180.0 / pi);
    const double phaseCompensated = wrapDegrees (
        phase + 360.0 * def.frequency * reportedLatency / sampleRate);
    out << def.group
        << ',' << decimal (s.inputSelect)
        << ',' << decimal (s.pad)
        << ',' << decimal (s.inputGain)
        << ',' << decimal (s.polarity)
        << ',' << decimal (s.lowEq)
        << ',' << decimal (s.hiEq)
        << ',' << decimal (s.level)
        << ',' << decimal (s.output)
        << ',' << decimal (def.amplitude)
        << ',' << decimal (def.frequency)
        << ',' << static_cast<int> (sampleRate)
        << ',' << blockSize
        << ',' << reportedLatency
        << ',' << m.processResult
        << ',' << (m.valid ? 1 : 0)
        << ',' << m.rms << ',' << m.peak << ',' << m.mean
        << ',' << m.inputFundamental << ',' << m.fundamental
        << ',' << gainDb << ',' << phase << ',' << phaseCompensated;
    for (int h = 2; h <= maxHarmonic; ++h) out << ',' << m.harmonics[h];
    for (int h = 2; h <= maxHarmonic; ++h)
    {
        const double phase = wrapDegrees ((m.harmonicPhase[h] - h * m.inputPhase) * 180.0 / pi
            + 360.0 * h * def.frequency * reportedLatency / sampleRate);
        out << ',' << phase;
    }
    out << ',' << m.thd << '\n';
}

std::vector<double> levelPositions()
{
    return { 0.12, 0.25, 0.380584716797, 0.5, 0.625, 0.75, 0.875, 1.0 };
}

std::vector<CaseDef> coreCases()
{
    std::vector<CaseDef> cases;
    for (const double inputGain : { 0.0, 1.0 })
    {
        for (const double level : levelPositions())
        {
            for (const double amplitude : { 0.001, 0.01, 0.03125, 0.1, 0.25 })
            {
                CaseDef c;
                c.group = "core";
                c.settings.inputGain = inputGain;
                c.settings.level = level;
                c.settings.output = 0.5;
                c.amplitude = amplitude;
                cases.push_back (c);
            }
        }
    }
    return cases;
}

std::vector<CaseDef> frequencyCases()
{
    std::vector<CaseDef> cases;
    for (const double inputGain : { 0.0, 1.0 })
    {
        for (const double level : { 0.25, 0.380584716797, 0.625 })
        {
            for (const double frequency : { 20.0, 30.0, 50.0, 80.0, 100.0, 150.0,
                                            200.0, 300.0, 500.0, 1000.0, 2000.0,
                                            3000.0, 5000.0, 7000.0, 10000.0,
                                            12000.0, 14000.0, 16000.0, 18000.0,
                                            19000.0, 20000.0, 21000.0, 22000.0,
                                            23000.0 })
            {
                CaseDef c;
                c.group = "frequency";
                c.settings.inputGain = inputGain;
                c.settings.level = level;
                c.settings.output = 0.5;
                c.amplitude = 0.01;
                c.frequency = frequency;
                cases.push_back (c);
            }
        }
    }
    return cases;
}

std::vector<CaseDef> eqCases()
{
    std::vector<CaseDef> cases;
    const std::vector<std::pair<double, double>> eqSettings {
        { 0.0, 1.0 / 3.0 }, { 1.0, 1.0 / 3.0 },
        { 0.5, 0.0 }, { 0.5, 2.0 / 3.0 }, { 0.5, 1.0 }
    };
    for (const auto& eq : eqSettings)
    {
        for (const double level : { 0.380584716797, 0.75 })
        {
            for (const double amplitude : { 0.01, 0.1 })
            {
                CaseDef c;
                c.group = "eq";
                c.settings.inputGain = 0.0;
                c.settings.lowEq = eq.first;
                c.settings.hiEq = eq.second;
                c.settings.level = level;
                c.settings.output = 0.5;
                c.amplitude = amplitude;
                cases.push_back (c);
            }
        }
    }
    for (const double low : { 0.0, 1.0 })
    {
        for (const double high : { 0.0, 2.0 / 3.0, 1.0 })
        {
            CaseDef c;
            c.group = "eq_combo";
            c.settings.inputGain = 1.0;
            c.settings.lowEq = low;
            c.settings.hiEq = high;
            c.settings.level = 0.625;
            c.amplitude = 0.03125;
            c.frequency = 1000.0;
            cases.push_back (c);
        }
    }
    return cases;
}

std::vector<CaseDef> denseCases()
{
    std::vector<CaseDef> cases;
    for (const double inputGain : { 0.0, 1.0 })
    {
        for (int step = 0; step <= 40; ++step)
        {
            const double level = 0.10 + 0.90 * step / 40.0;
            for (const double amplitude : { 0.001, 0.03125, 0.1 })
            {
                CaseDef c;
                c.group = "dense";
                c.settings.inputGain = inputGain;
                c.settings.level = level;
                c.settings.output = 0.5;
                c.amplitude = amplitude;
                cases.push_back (c);
            }
        }
    }
    for (const double output : { 0.0, 0.00001, 0.0001, 0.001, 0.005, 0.01,
                                 0.02, 0.04, 0.0625, 0.125, 0.5 })
    {
        for (const double level : { 0.380584716797, 0.75 })
        {
            CaseDef c;
            c.group = "output_dense";
            c.settings.inputGain = 0.0;
            c.settings.level = level;
            c.settings.output = output;
            c.amplitude = level < 0.5 ? 0.01 : 0.001;
            cases.push_back (c);
        }
    }
    for (const double inputGain : { 0.0, 0.5, 1.0 })
    {
        for (const double level : { 0.12, 0.380584716797, 0.625, 0.875 })
        {
            CaseDef c;
            c.group = "input_off";
            c.settings.inputGain = inputGain;
            c.settings.level = level;
            c.amplitude = 0.01;
            cases.push_back (c);
        }
    }
    for (const double power : { 0.0, 1.0 })
    {
        CaseDef c;
        c.group = "power";
        c.settings.power = power;
        c.amplitude = 0.01;
        cases.push_back (c);
    }
    for (const double bypass : { 0.0, 1.0 })
    {
        CaseDef c;
        c.group = "bypass";
        c.settings.bypass = bypass;
        c.amplitude = 0.01;
        cases.push_back (c);
    }
    return cases;
}

std::vector<CaseDef> extraCases()
{
    std::vector<CaseDef> cases;
    for (const auto& eq : std::vector<std::pair<double, double>> {
             { 0.5, 1.0 / 3.0 }, { 0.0, 1.0 / 3.0 }, { 1.0, 1.0 / 3.0 },
             { 0.5, 0.0 }, { 0.5, 2.0 / 3.0 }, { 0.5, 1.0 },
             { 0.0, 0.0 }, { 1.0, 1.0 } })
    {
        for (const double frequency : { 20.0, 30.0, 50.0, 80.0, 100.0, 150.0,
                                        200.0, 300.0, 500.0, 1000.0, 2000.0,
                                        3000.0, 5000.0, 7000.0, 10000.0,
                                        12000.0, 14000.0, 16000.0, 18000.0,
                                        19000.0, 20000.0, 21000.0, 22000.0 })
        {
            CaseDef c;
            c.group = "eq_frequency";
            c.settings.inputGain = 0.0;
            c.settings.level = 0.380584716797;
            c.settings.lowEq = eq.first;
            c.settings.hiEq = eq.second;
            c.amplitude = 0.01;
            c.frequency = frequency;
            cases.push_back (c);
        }
    }
    for (const double inputGain : { 0.0, 1.0 })
    {
        for (const double level : { 0.625, 0.75, 0.875 })
        {
            for (const double amplitude : { 0.03125, 0.1, 0.25 })
            {
                for (const double output : { 0.125, 0.25, 0.375, 0.5 })
                {
                    CaseDef c;
                    c.group = "high_drive_output";
                    c.settings.inputGain = inputGain;
                    c.settings.level = level;
                    c.settings.output = output;
                    c.amplitude = amplitude;
                    cases.push_back (c);
                }
            }
        }
    }
    for (const double output : { 0.25, 0.5, 0.75 })
    {
        for (const double inputGain : { 0.5, 0.0 })
        {
            CaseDef c;
            c.group = "off_output";
            c.settings.inputGain = inputGain;
            c.settings.level = 0.75;
            c.settings.output = output;
            c.settings.lowEq = 1.0;
            c.settings.hiEq = 1.0;
            c.amplitude = 0.01;
            cases.push_back (c);
        }
    }
    return cases;
}

std::vector<CaseDef> saturationCases()
{
    std::vector<CaseDef> cases;
    for (const double inputGain : { 0.0, 1.0 })
    {
        for (const double level : { 0.625, 0.75, 0.875, 1.0 })
        {
            for (const double amplitude : { 0.01, 0.03125, 0.1, 0.25, 0.5 })
            {
                for (const double frequency : { 50.0, 100.0, 1000.0 })
                {
                    CaseDef c;
                    c.group = "saturation";
                    c.settings.inputGain = inputGain;
                    c.settings.level = level;
                    c.settings.output = 0.125;
                    c.amplitude = amplitude;
                    c.frequency = frequency;
                    cases.push_back(c);
                }
            }
        }
    }
    return cases;
}

std::vector<CaseDef> micSaturationCases()
{
    std::vector<CaseDef> cases;
    for (const double inputSelect : { 0.0, 1.0 })
    {
        for (const double pad : { 0.0, 1.0 })
        {
            for (const double inputGain : { 0.0, 1.0 })
            {
                for (const double amplitude : { 0.001, 0.003, 0.01, 0.02, 0.04, 0.08, 0.16, 0.32 })
                {
                    for (const double frequency : { 50.0, 100.0, 1000.0 })
                    {
                        CaseDef c;
                        c.group = "mic_saturation";
                        c.settings.inputSelect = inputSelect;
                        c.settings.pad = pad;
                        c.settings.inputGain = inputGain;
                        c.settings.level = 0.25;
                        c.settings.output = 0.125;
                        c.amplitude = amplitude;
                        c.frequency = frequency;
                        cases.push_back(c);
                    }
                }
            }
        }
    }
    return cases;
}

std::vector<CaseDef> micLevelCases()
{
    std::vector<CaseDef> cases;
    for (const double level : { 0.25, 0.46, 0.625, 0.68, 0.75, 0.81, 0.875 })
    {
        for (const double amplitude : { 0.003, 0.005, 0.008, 0.01, 0.013, 0.016, 0.02, 0.03, 0.04 })
        {
            for (const double frequency : { 50.0, 1000.0 })
            {
                CaseDef c;
                c.group = "mic_level";
                c.settings.inputSelect = 1.0;
                c.settings.inputGain = 0.0;
                c.settings.level = level;
                c.settings.output = 0.18;
                c.amplitude = amplitude;
                c.frequency = frequency;
                cases.push_back(c);
            }
        }
    }
    return cases;
}

std::vector<CaseDef> nearNyquistCases()
{
    std::vector<CaseDef> cases;
    for (int repetition = 0; repetition < 3; ++repetition)
    {
        for (const double frequency : { 18000.0, 19000.0, 19500.0, 19800.0, 20000.0, 20200.0 })
        {
            CaseDef c;
            c.group = "near_nyquist";
            c.settings.inputGain = 0.0;
            c.settings.level = 0.380584716797;
            c.settings.output = 0.5;
            c.amplitude = 0.01;
            c.frequency = frequency;
            cases.push_back(c);
        }
    }
    return cases;
}

std::vector<CaseDef> validationCases()
{
    std::vector<CaseDef> cases;
    for (const double inputSelect : { 0.0, 1.0 })
    {
        for (const double inputGain : { 0.0, 1.0 })
        {
            for (const double level : { 0.46, 0.68, 0.81 })
            {
                for (const double amplitude : { 0.005, 0.075, 0.32 })
                {
                    for (const double frequency : { 37.0, 233.0, 997.0, 2711.0, 6317.0, 12919.0 })
                    {
                        CaseDef c;
                        c.group = "validation";
                        c.settings.inputSelect = inputSelect;
                        c.settings.inputGain = inputGain;
                        c.settings.level = level;
                        c.settings.output = 0.18;
                        c.amplitude = amplitude * (inputSelect > 0.5 ? 0.177827941 : 1.0);
                        c.frequency = frequency;
                        cases.push_back(c);
                    }
                }
            }
        }
    }
    return cases;
}

std::vector<CaseDef> micAndOutputCases()
{
    std::vector<CaseDef> cases;
    for (const double inputGain : { 0.0, 1.0 })
    {
        for (const double level : { 0.25, 0.380584716797, 0.625 })
        {
            CaseDef c;
            c.group = "mic";
            c.settings.inputSelect = 1.0;
            c.settings.inputGain = inputGain;
            c.settings.level = level;
            c.amplitude = 0.001;
            cases.push_back (c);
        }
    }
    for (const double level : { 0.46, 0.68, 0.81 })
    {
        CaseDef c;
        c.group = "level_interpolation";
        c.settings.inputGain = 0.0;
        c.settings.level = level;
        c.settings.output = 0.5;
        c.amplitude = 0.005;
        c.frequency = 997.0;
        cases.push_back(c);
    }
    for (const double output : { 0.0, 0.125, 0.15, 0.16, 0.17, 0.18, 0.19,
                                 0.20, 0.21, 0.22, 0.25, 0.3125, 0.375,
                                 0.4375, 0.5, 0.5625, 0.625, 0.6875, 0.75,
                                 0.8125, 0.875, 0.9375, 1.0 })
    {
        CaseDef c;
        c.group = "output";
        c.settings.inputGain = 0.0;
        c.settings.level = 0.380584716797;
        c.settings.output = output;
        c.amplitude = 0.01;
        cases.push_back (c);
    }
    for (const double polarity : { 0.0, 1.0 })
    {
        CaseDef c;
        c.group = "polarity";
        c.settings.inputGain = 0.0;
        c.settings.polarity = polarity;
        c.amplitude = 0.01;
        c.frequency = 1000.0;
        cases.push_back (c);
    }
    return cases;
}

bool isMappedParameter (ParamID id)
{
    return id == ids.inputSelect || id == ids.inputPad || id == ids.inputGain
        || id == ids.polarity || id == ids.lowEq || id == ids.hiEq
        || id == ids.level || id == ids.output || id == ids.power
        || id == ids.masterBypass;
}

void mapParameterTitle (ParamID id, const std::string& title)
{
    if (title == "Input Select") ids.inputSelect = id;
    else if (title == "Input Pad") ids.inputPad = id;
    else if (title == "Input Gain") ids.inputGain = id;
    else if (title == "Polarity") ids.polarity = id;
    else if (title == "Low EQ Gain" || title == "LF Gain") ids.lowEq = id;
    else if (title == "Hi EQ Gain" || title == "HF Gain") ids.hiEq = id;
    else if (title == "Level") ids.level = id;
    else if (title == "Output") ids.output = id;
    else if (title == "Power") ids.power = id;
    else if (title == "Master Bypass") ids.masterBypass = id;
}

IEditController* openController (IComponent* component)
{
    IEditController* controller = nullptr;
    bool separateController = false;
    TUID controllerCid {};
    if (component->getControllerClassId (controllerCid) == kResultOk)
    {
        if (factory->createInstance (controllerCid, IEditController::iid,
                                     reinterpret_cast<void**> (&controller)) == kResultOk)
            separateController = true;
    }
    if (controller == nullptr)
        component->queryInterface (IEditController::iid,
                                   reinterpret_cast<void**> (&controller));
    if (controller == nullptr
        || (separateController && controller->initialize (host) != kResultOk))
    {
        if (controller != nullptr) controller->release();
        return nullptr;
    }
    return controller;
}

bool discoverParameters()
{
    IComponent* component = nullptr;
    IAudioProcessor* processor = nullptr;
    if (! openProcessor (component, processor)) return false;
    IEditController* controller = openController (component);
    if (controller == nullptr)
    {
        closeProcessor (component, processor);
        return false;
    }
    for (int i = 0; i < controller->getParameterCount(); ++i)
    {
        ParameterInfo info {};
        if (controller->getParameterInfo (i, info) == kResultOk)
            mapParameterTitle (info.id, utf8 (info.title));
    }
    TUID controllerCid {};
    const bool separate = component->getControllerClassId (controllerCid) == kResultOk;
    if (separate) controller->terminate();
    controller->release();
    closeProcessor (component, processor);
    std::printf ("parameter IDs select=%u gain=%u low=%u high=%u level=%u output=%u\n",
                 static_cast<unsigned> (ids.inputSelect),
                 static_cast<unsigned> (ids.inputGain),
                 static_cast<unsigned> (ids.lowEq), static_cast<unsigned> (ids.hiEq),
                 static_cast<unsigned> (ids.level), static_cast<unsigned> (ids.output));
    return true;
}

bool writeParameterReport (const std::filesystem::path& path)
{
    IComponent* component = nullptr;
    IAudioProcessor* processor = nullptr;
    if (! openProcessor (component, processor)) return false;
    IEditController* controller = openController (component);
    if (controller == nullptr)
    {
        closeProcessor (component, processor);
        return false;
    }
    Handler handler;
    controller->setComponentHandler (&handler);

    std::ofstream out (path);
    out << "id,title,short_title,units,step_count,default_normalized,current_normalized,"
           "flags,test_normalized,plain,display\n";
    const int count = controller->getParameterCount();
    for (int i = 0; i < count; ++i)
    {
        ParameterInfo info {};
        if (controller->getParameterInfo (i, info) != kResultOk) continue;
        const std::string title = utf8 (info.title);
        mapParameterTitle (info.id, title);
        if (! isMappedParameter (info.id)) continue;
        const auto original = controller->getParamNormalized (info.id);
        std::vector<double> values;
        if (info.stepCount > 0 && info.stepCount <= 8)
        {
            for (int step = 0; step <= info.stepCount; ++step)
                values.push_back (static_cast<double> (step) / info.stepCount);
        }
        else
        {
            values = { 0.0, 0.25, 0.380584716797, 0.5, 0.75, 1.0 };
        }
        for (double value : values)
        {
            controller->setParamNormalized (info.id, value);
            String128 display {};
            controller->getParamStringByValue (info.id, value, display);
            out << info.id << ',' << std::quoted (title)
                << ',' << std::quoted (utf8 (info.shortTitle))
                << ',' << std::quoted (utf8 (info.units))
                << ',' << info.stepCount
                << ',' << info.defaultNormalizedValue
                << ',' << original
                << ',' << info.flags
                << ',' << value
                << ',' << controller->normalizedParamToPlain (info.id, value)
                << ',' << std::quoted (utf8 (display)) << '\n';
        }
        controller->setParamNormalized (info.id, original);
    }
    TUID controllerCid {};
    if (component->getControllerClassId (controllerCid) == kResultOk) controller->terminate();
    controller->release();
    closeProcessor (component, processor);
    return true;
}

bool runImpulse (const std::filesystem::path& path)
{
    IComponent* component = nullptr;
    IAudioProcessor* processor = nullptr;
    if (! openProcessor (component, processor)) return false;

    std::vector<float> input (blockSize), output (blockSize);
    float* inChannels[1] { input.data() };
    float* outChannels[1] { output.data() };
    AudioBusBuffers inBus {};
    inBus.numChannels = 1;
    inBus.channelBuffers32 = inChannels;
    AudioBusBuffers outBus {};
    outBus.numChannels = 1;
    outBus.channelBuffers32 = outChannels;
    ProcessData data {};
    data.processMode = kRealtime;
    data.symbolicSampleSize = kSample32;
    data.numSamples = blockSize;
    data.numInputs = data.numOutputs = 1;
    data.inputs = &inBus;
    data.outputs = &outBus;
    auto queues = makeControls (Settings {});
    ParamChanges changes (queues);
    data.inputParameterChanges = &changes;

    std::ofstream out (path);
    out << "sample,input,output\n";
    constexpr int impulseSample = 2048;
    constexpr int totalSamples = 6144;
    for (int sample = 0; sample < totalSamples; sample += blockSize)
    {
        std::fill (input.begin(), input.end(), 0.0f);
        if (impulseSample >= sample && impulseSample < sample + blockSize)
            input[static_cast<std::size_t> (impulseSample - sample)] = 0.01f;
        processor->process (data);
        data.inputParameterChanges = nullptr;
        for (int i = 0; i < blockSize; ++i)
            out << sample + i << ',' << input[static_cast<std::size_t> (i)]
                << ',' << output[static_cast<std::size_t> (i)] << '\n';
    }
    closeProcessor (component, processor);
    for (auto* queue : queues) queue->release();
    return true;
}

int enumerateFactory (const std::wstring& path)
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
    const auto getFactory = reinterpret_cast<GetFactory> (GetProcAddress (module, "GetPluginFactory"));
    if (getFactory == nullptr) return 3;
    factory = getFactory();
    if (factory == nullptr) return 4;

    static HostApplication hostApplication;
    host = &hostApplication;
    if (auto* factory3 = dynamic_cast<IPluginFactory3*> (factory))
        factory3->setHostContext (host);

    PFactoryInfo factoryInfo {};
    factory->getFactoryInfo (&factoryInfo);
    std::printf ("vendor=\"%s\" classes=%d\n", factoryInfo.vendor, factory->countClasses());
    bool selected = false;
    for (int i = 0; i < factory->countClasses(); ++i)
    {
        PClassInfoW info {};
        if (auto* factory3 = dynamic_cast<IPluginFactory3*> (factory))
        {
            if (factory3->getClassInfoUnicode (i, &info) != kResultOk) continue;
        }
        else
        {
            PClassInfo basic {};
            if (factory->getClassInfo (i, &basic) != kResultOk) continue;
            std::memcpy (info.cid, basic.cid, sizeof (TUID));
            info.cardinality = basic.cardinality;
            std::memcpy (info.category, basic.category, sizeof (info.category));
            for (int c = 0; c < 64 && basic.name[c] != 0; ++c) info.name[c] = basic.name[c];
        }
        std::printf ("class[%d]=\"%s\" category=\"%s\" version=\"%s\"\n",
                     i, utf8 (info.name).c_str(), info.category, utf8 (info.version).c_str());
        if (! selected && std::strcmp (info.category, kVstAudioEffectClass) == 0)
        {
            std::memcpy (classCid, info.cid, sizeof (TUID));
            selected = true;
        }
    }
    return selected ? 0 : 5;
}

void printUsage()
{
    std::fprintf (stderr,
        "usage: Preamp610AReferenceProbe <path-to.vst3> --out <directory> "
        "[--parameters] [--impulse] [--smoke] [--core] [--frequency] [--eq] "
        "[--mic-output] [--all]\n");
}

} // namespace

int wmain (int argc, wchar_t** argv)
{
    SetConsoleOutputCP (CP_UTF8);
    if (argc < 2)
    {
        printUsage();
        return 1;
    }
    std::wstring pluginPath = argv[1];
    std::filesystem::path outputDirectory = "measurements/preamp610a";
    bool parameters = false, impulse = false, smoke = false;
    bool core = false, frequency = false, eq = false, micOutput = false, dense = false;
    bool extra = false, saturation = false, validation = false, nearNyquist = false;
    bool micSaturation = false;
    bool micLevel = false;
    bool lowFrequencyOnly = false;
    bool padOnly = false;
    bool rawWaves = false;
    bool micStep = false;
    std::string outputFileName;
    for (int i = 2; i < argc; ++i)
    {
        if (std::wcscmp (argv[i], L"--out") == 0 && i + 1 < argc)
            outputDirectory = argv[++i];
        else if (std::wcscmp (argv[i], L"--parameters") == 0) parameters = true;
        else if (std::wcscmp (argv[i], L"--impulse") == 0) impulse = true;
        else if (std::wcscmp (argv[i], L"--smoke") == 0) smoke = true;
        else if (std::wcscmp (argv[i], L"--core") == 0) core = true;
        else if (std::wcscmp (argv[i], L"--frequency") == 0) frequency = true;
        else if (std::wcscmp (argv[i], L"--eq") == 0) eq = true;
        else if (std::wcscmp (argv[i], L"--mic-output") == 0) micOutput = true;
        else if (std::wcscmp (argv[i], L"--dense") == 0) dense = true;
        else if (std::wcscmp (argv[i], L"--extra") == 0) extra = true;
        else if (std::wcscmp (argv[i], L"--saturation") == 0) saturation = true;
        else if (std::wcscmp (argv[i], L"--validation") == 0) validation = true;
        else if (std::wcscmp (argv[i], L"--mic-saturation") == 0) micSaturation = true;
        else if (std::wcscmp (argv[i], L"--mic-level") == 0) micLevel = true;
        else if (std::wcscmp (argv[i], L"--pad-only") == 0) padOnly = true;
        else if (std::wcscmp (argv[i], L"--near-nyquist") == 0) nearNyquist = true;
        else if (std::wcscmp (argv[i], L"--low-frequency-only") == 0) lowFrequencyOnly = true;
        else if (std::wcscmp (argv[i], L"--raw") == 0) rawWaves = true;
        else if (std::wcscmp (argv[i], L"--mic-step") == 0) micStep = true;
        else if (std::wcscmp (argv[i], L"--rate") == 0 && i + 1 < argc)
            sampleRate = std::wcstod (argv[++i], nullptr);
        else if (std::wcscmp (argv[i], L"--file") == 0 && i + 1 < argc)
        {
            const std::wstring wide = argv[++i];
            outputFileName.assign(wide.begin(), wide.end());
        }
        else if (std::wcscmp (argv[i], L"--all") == 0)
            parameters = impulse = core = frequency = eq = micOutput = dense = extra = true;
    }

    std::error_code pathError;
    pluginPath = std::filesystem::absolute (pluginPath, pathError).wstring();
    outputDirectory = std::filesystem::absolute (outputDirectory, pathError);
    const int factoryResult = enumerateFactory (pluginPath);
    if (factoryResult != 0) return factoryResult;
    discoverParameters();
    std::error_code error;
    std::filesystem::create_directories (outputDirectory, error);

    if (parameters)
    {
        if (! writeParameterReport (outputDirectory / "parameters.csv"))
            std::fprintf (stderr, "parameter report failed\n");
    }
    if (impulse)
    {
        if (! runImpulse (outputDirectory / "impulse.csv"))
            std::fprintf (stderr, "impulse failed\n");
    }
    if (micStep)
    {
        const auto name = outputFileName.empty() ? "mic_step.csv" : outputFileName;
        if (! runMicStep (outputDirectory / name))
            std::fprintf (stderr, "mic step failed\n");
        std::printf ("done mic step latency=%u\n", reportedLatency);
        return 0;
    }

    std::vector<CaseDef> cases;
    if (smoke)
    {
        CaseDef c;
        c.group = "smoke";
        cases.push_back (c);
    }
    if (core)
    {
        auto group = coreCases();
        cases.insert (cases.end(), group.begin(), group.end());
    }
    if (frequency)
    {
        auto group = frequencyCases();
        cases.insert (cases.end(), group.begin(), group.end());
    }
    if (eq)
    {
        auto group = eqCases();
        cases.insert (cases.end(), group.begin(), group.end());
    }
    if (micOutput)
    {
        auto group = micAndOutputCases();
        cases.insert (cases.end(), group.begin(), group.end());
    }
    if (dense)
    {
        auto group = denseCases();
        cases.insert (cases.end(), group.begin(), group.end());
    }
    if (extra)
    {
        auto group = extraCases();
        cases.insert (cases.end(), group.begin(), group.end());
    }
    if (saturation)
    {
        auto group = saturationCases();
        if (lowFrequencyOnly)
        {
            std::vector<CaseDef> filtered;
            for (const auto& c : group)
                if (c.frequency < 1000.0) filtered.push_back(c);
            group = filtered;
        }
        cases.insert (cases.end(), group.begin(), group.end());
    }
    if (validation)
    {
        auto group = validationCases();
        cases.insert (cases.end(), group.begin(), group.end());
    }
    if (micSaturation)
    {
        auto group = micSaturationCases();
        if (padOnly)
        {
            std::vector<CaseDef> filtered;
            for (const auto& c : group)
                if (c.frequency == 1000.0 && c.amplitude == 0.001) filtered.push_back(c);
            group = filtered;
        }
        cases.insert (cases.end(), group.begin(), group.end());
    }
    if (micLevel)
    {
        auto group = micLevelCases();
        cases.insert (cases.end(), group.begin(), group.end());
    }
    if (nearNyquist)
    {
        auto group = nearNyquistCases();
        cases.insert (cases.end(), group.begin(), group.end());
    }

    if (! cases.empty())
    {
        std::string filename = "dense_measurements.csv";
        if (cases.size() == 1 && cases.front().group == "smoke") filename = "measurements.csv";
        if (extra && ! core && ! frequency && ! eq && ! micOutput && ! dense && ! saturation)
            filename = "extra_measurements.csv";
        if (saturation && ! core && ! frequency && ! eq && ! micOutput && ! dense && ! extra)
            filename = "saturation_measurements.csv";
        if (! outputFileName.empty()) filename = outputFileName;
        std::ofstream out (outputDirectory / filename);
        out << std::setprecision (12);
        writeMeasurementHeader (out);
        for (std::size_t i = 0; i < cases.size(); ++i)
        {
            Measurement m;
            int warmBlocks = cases[i].group == "smoke" ? 12 : 94;
            if (const char* warmEnvironment = std::getenv ("PREAMP610A_WARM_BLOCKS"))
                warmBlocks = std::max (0, std::atoi (warmEnvironment));
            const bool ok = measureCase (cases[i].settings, cases[i].amplitude,
                                         cases[i].frequency, m,
                                         warmBlocks,
                                         cases[i].group == "smoke" ? 47 : 94,
                                         rawWaves || cases[i].group == "smoke" || cases[i].group == "saturation",
                                         rawWaves || cases[i].group == "saturation"
                                             ? outputDirectory / ((outputFileName.empty() ? "saturation_raw_" : outputFileName + "_raw_") + std::to_string(i) + ".csv")
                                             : outputDirectory / "smoke_raw.csv");
            if (! ok)
                std::fprintf (stderr, "case %zu failed (process=%d)\n", i, m.processResult);
            writeMeasurement (out, cases[i], m);
            out.flush();
            if (i % 10 == 0 || i + 1 == cases.size())
                std::printf ("progress %zu/%zu latency=%u valid=%d fundamental=%.8g peak=%.8g\n",
                             i + 1, cases.size(), reportedLatency, m.valid ? 1 : 0,
                             m.fundamental, m.peak);
        }
    }
    std::printf ("done created_processors=%d latency=%u\n", createdProcessors, reportedLatency);
    return 0;
}
