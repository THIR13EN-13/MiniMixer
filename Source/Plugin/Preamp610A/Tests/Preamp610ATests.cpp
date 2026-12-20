#include "Preamp610ADsp.h"
#include "Preamp610ANative.h"
#include "Preamp610AView.h"

#include "public.sdk/source/common/memorystream.h"

#include <windows.h>
#include <gdiplus.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#pragma comment(lib, "gdiplus.lib")

using namespace minimixer::preamp610a;

namespace {

int failures = 0;

void check(bool condition, const char* message)
{
    if (!condition)
    {
        std::fprintf(stderr, "FAIL: %s\n", message);
        ++failures;
    }
}

double rmsAfterWarmup(Preamp610ADsp& dsp, const DspParameters& p, double amplitude = 0.01,
                      int channels = 1)
{
    constexpr int block = 256;
    std::vector<float> input(block), output(block);
    const float* inputs[2] { input.data(), nullptr };
    float* outputs[2] { output.data(), nullptr };
    double phase = 0.0;
    double sum = 0.0;
    int counted = 0;
    for (int b = 0; b < 190; ++b)
    {
        for (int i = 0; i < block; ++i)
        {
            input[i] = static_cast<float>(amplitude * std::sin(phase));
            phase += 2.0 * 3.14159265358979323846 * 1000.0 / 48000.0;
        }
        dsp.process(inputs, outputs, channels, block, p);
        if (b >= 180)
        {
            for (float y : output) { sum += static_cast<double>(y) * y; ++counted; }
        }
    }
    return std::sqrt(sum / counted);
}

void dspTests()
{
    DspParameters p;
    Preamp610ADsp dsp;
    dsp.prepare(48000.0, 1);
    const auto defaultRms = rmsAfterWarmup(dsp, p);
    const double expectedDefault = 0.01 / std::sqrt(2.0) * std::pow(10.0, -8.4512615 / 20.0);
    check(std::fabs(20.0 * std::log10(defaultRms / expectedDefault)) < 0.15,
          "default 1 kHz gain follows measured Level/Output calibration");

    p.inputGain = 1.0;
    dsp.reset();
    const auto hiRms = rmsAfterWarmup(dsp, p);
    check(std::fabs(20.0 * std::log10(hiRms / defaultRms) - 8.459) < 0.15,
          "HI input adds the measured 8.46 dB relative to LO");

    auto exactBypass = [](DspParameters bypassParameters) {
        Preamp610ADsp bypassDsp;
        bypassDsp.prepare(48000.0, 1);
        constexpr int count = 137;
        std::vector<float> source(count), destination(count);
        for (int i = 0; i < count; ++i)
            source[i] = static_cast<float>(0.17 * std::sin(i * 0.371) + 0.03 * std::cos(i * 0.113));
        const float* sourcePtrs[1] { source.data() };
        float* destinationPtrs[1] { destination.data() };
        bypassDsp.process(sourcePtrs, destinationPtrs, 1, count, bypassParameters);
        for (int i = 0; i < count; ++i)
            if (destination[i] != source[i]) return false;
        return true;
    };
    p.inputGain = 0.5;
    check(exactBypass(p), "Input Off is a sample-exact clean bypass");
    p.inputGain = 0.0;
    p.power = 0.0;
    check(exactBypass(p), "Power Off preserves every input sample");

    p.power = 1.0;
    p.output = 0.0;
    p.polarity = 1.0;
    Preamp610ADsp dry;
    dry.prepare(48000.0, 1);
    constexpr int n = 64;
    std::vector<float> in(n), out(n);
    for (int i = 0; i < n; ++i) in[i] = 0.25f;
    const float* inPtrs[1] { in.data() };
    float* outPtrs[1] { out.data() };
    dry.process(inPtrs, outPtrs, 1, n, p);
    bool dryCorrect = true;
    for (int i = 0; i < n; ++i) dryCorrect &= std::fabs(out[i] + 0.25f) < 1.0e-7f;
    check(dryCorrect, "Output lower endpoint reproduces dry signal and polarity");

    p.output = 0.5;
    p.inputGain = 1.0;
    p.level = 1.0;
    p.polarity = 0.0;
    Preamp610ADsp extreme;
    extreme.prepare(48000.0, 2);
    std::vector<float> left(n), right(n), outL(n), outR(n);
    for (int i = 0; i < n; ++i) left[i] = right[i] = 0.9f;
    const float* stereoIn[2] { left.data(), right.data() };
    float* stereoOut[2] { outL.data(), outR.data() };
    extreme.process(stereoIn, stereoOut, 2, n, p);
    bool finite = true;
    for (int i = 0; i < n; ++i)
        finite &= std::isfinite(outL[i]) && std::isfinite(outR[i]) && std::fabs(outL[i]) <= 1.01f;
    check(finite, "extreme stereo input stays finite and bounded");
}

void stateTests()
{
    Preamp610APlugin plugin;
    check(plugin.initialize(nullptr) == Steinberg::kResultOk, "component initializes");
    check(plugin.getParameterCount() == 9, "nine automatable parameters");
    plugin.setParamNormalized(pidInputSelect, 1.0);
    plugin.setParamNormalized(pidInputPad, 1.0);
    plugin.setParamNormalized(pidInputGain, 1.0);
    plugin.setParamNormalized(pidLowEq, 0.0);
    plugin.setParamNormalized(pidHighEq, 1.0);
    plugin.setParamNormalized(pidLevel, 0.73);
    plugin.setParamNormalized(pidOutput, 0.625);
    plugin.setParamNormalized(pidPolarity, 1.0);

    Steinberg::MemoryStream stream;
    check(plugin.getState(&stream) == Steinberg::kResultOk, "getState succeeds");
    stream.seek(0, Steinberg::IBStream::kIBSeekSet, nullptr);
    plugin.setParamNormalized(pidInputSelect, 0.0);
    plugin.setParamNormalized(pidInputPad, 0.0);
    plugin.setParamNormalized(pidInputGain, 0.5);
    plugin.setParamNormalized(pidLowEq, 0.5);
    plugin.setParamNormalized(pidHighEq, 1.0 / 3.0);
    plugin.setParamNormalized(pidLevel, 0.2);
    plugin.setParamNormalized(pidOutput, 0.3);
    plugin.setParamNormalized(pidPolarity, 0.0);
    check(plugin.setState(&stream) == Steinberg::kResultOk, "setState restores a valid state");
    check(plugin.getParamNormalized(pidInputSelect) == 1.0, "state restores input select");
    check(plugin.getParamNormalized(pidInputPad) == 1.0, "state restores input pad");
    check(plugin.getParamNormalized(pidInputGain) == 1.0, "state restores stepped input gain");
    check(plugin.getParamNormalized(pidLowEq) == 0.0, "state restores LF EQ");
    check(plugin.getParamNormalized(pidHighEq) == 1.0, "state restores HF EQ");
    check(std::fabs(plugin.getParamNormalized(pidLevel) - 0.73) < 1.0e-12, "state restores Level");
    check(std::fabs(plugin.getParamNormalized(pidOutput) - 0.625) < 1.0e-12, "state restores Output");
    check(plugin.getParamNormalized(pidPolarity) == 1.0, "state restores polarity");

    Steinberg::MemoryStream legacyStream;
    constexpr std::uint32_t legacyMagic = 0x41303136u;
    constexpr std::uint32_t legacyVersion = 1u;
    Steinberg::int32 written = 0;
    legacyStream.write(const_cast<std::uint32_t*>(&legacyMagic), sizeof(legacyMagic), &written);
    legacyStream.write(const_cast<std::uint32_t*>(&legacyVersion), sizeof(legacyVersion), &written);
    const std::array<std::pair<Steinberg::Vst::ParamID, double>, 8> legacyValues {{
        { pidInputSelect, 0.0 }, { pidInputGain, 1.0 }, { pidPolarity, 0.0 },
        { pidLowEq, 0.5 }, { pidHighEq, 1.0 / 3.0 }, { pidLevel, 0.4 },
        { pidOutput, 0.55 }, { pidPower, 1.0 }
    }};
    for (const auto& entry : legacyValues)
    {
        legacyStream.write(const_cast<Steinberg::Vst::ParamID*>(&entry.first), sizeof(entry.first), &written);
        legacyStream.write(const_cast<double*>(&entry.second), sizeof(entry.second), &written);
    }
    legacyStream.seek(0, Steinberg::IBStream::kIBSeekSet, nullptr);
    plugin.setParamNormalized(pidInputPad, 1.0);
    check(plugin.setState(&legacyStream) == Steinberg::kResultOk, "legacy eight-parameter state loads");
    check(plugin.getParamNormalized(pidInputPad) == 0.0, "legacy state defaults Input Pad off");
    check(plugin.getParamNormalized(pidLevel) == 0.4, "legacy state restores Level");

    Steinberg::Vst::SpeakerArrangement mono = Steinberg::Vst::SpeakerArr::kMono;
    check(plugin.setBusArrangements(&mono, 1, &mono, 1) == Steinberg::kResultOk,
          "mono bus arrangement accepted");
    Steinberg::Vst::ProcessSetup setup {};
    setup.sampleRate = 44100.0;
    setup.maxSamplesPerBlock = 64;
    setup.symbolicSampleSize = Steinberg::Vst::kSample32;
    check(plugin.setupProcessing(setup) == Steinberg::kResultOk, "44.1 kHz setup accepted");

    constexpr int n = 64;
    std::vector<float> input(n, 0.01f), output(n, 0.0f);
    float* inChannels[1] { input.data() };
    float* outChannels[1] { output.data() };
    Steinberg::Vst::AudioBusBuffers inBus {}, outBus {};
    inBus.numChannels = outBus.numChannels = 1;
    inBus.channelBuffers32 = inChannels;
    outBus.channelBuffers32 = outChannels;
    Steinberg::Vst::ProcessData data {};
    data.numSamples = n;
    data.numInputs = data.numOutputs = 1;
    data.inputs = &inBus;
    data.outputs = &outBus;
    data.symbolicSampleSize = Steinberg::Vst::kSample32;
    check(plugin.process(data) == Steinberg::kResultOk, "mono VST3 process succeeds");
    bool finite = true;
    for (float y : output) finite &= std::isfinite(y);
    check(finite, "VST3 output is finite");

    Steinberg::Vst::SpeakerArrangement stereo = Steinberg::Vst::SpeakerArr::kStereo;
    check(plugin.setBusArrangements(&stereo, 1, &stereo, 1) == Steinberg::kResultOk,
          "stereo bus arrangement accepted");
    setup.sampleRate = 48000.0;
    check(plugin.setupProcessing(setup) == Steinberg::kResultOk, "48 kHz stereo setup accepted");
    std::vector<float> left(n, 0.02f), right(n, 0.01f), outLeft(n), outRight(n);
    float* stereoInChannels[2] { left.data(), right.data() };
    float* stereoOutChannels[2] { outLeft.data(), outRight.data() };
    inBus.numChannels = outBus.numChannels = 2;
    inBus.channelBuffers32 = stereoInChannels;
    outBus.channelBuffers32 = stereoOutChannels;
    check(plugin.process(data) == Steinberg::kResultOk, "stereo VST3 process succeeds");
    bool stereoFinite = true;
    for (int i = 0; i < n; ++i)
        stereoFinite &= std::isfinite(outLeft[i]) && std::isfinite(outRight[i]);
    check(stereoFinite, "both stereo channels produce finite audio");
    plugin.terminate();
}

void editorScreenshotTest()
{
    const wchar_t* outputPath = _wgetenv(L"PREAMP610A_UI_SHOT");
    if (outputPath == nullptr || outputPath[0] == 0) return;

    Preamp610APlugin plugin;
    plugin.initialize(nullptr);
    auto* view = new Preamp610AView(plugin);
    HWND host = CreateWindowExW(0, L"Static", L"Mini 610 A capture",
                                WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, 800, 470,
                                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(host != nullptr, "screenshot host window created");
    if (host == nullptr) { view->release(); plugin.terminate(); return; }
    check(view->attached(host, Steinberg::kPlatformTypeHWND) == Steinberg::kResultOk,
          "editor attached to screenshot host");
    UpdateWindow(host);
    RedrawWindow(host, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    HWND editor = FindWindowExW(host, nullptr, L"MiniMixer610AView", nullptr);
    check(editor != nullptr, "native editor window exists");
    if (editor != nullptr)
    {
        RECT rect {};
        GetClientRect(editor, &rect);
        HDC screen = GetDC(editor);
        HDC memory = CreateCompatibleDC(screen);
        HBITMAP bitmap = CreateCompatibleBitmap(screen, rect.right, rect.bottom);
        const auto old = SelectObject(memory, bitmap);
        view->paintForTesting(memory);
        int nonBackgroundPixels = 0;
        for (int y = 0; y < rect.bottom; y += 4)
            for (int x = 0; x < rect.right; x += 4)
            {
                const COLORREF pixel = GetPixel(memory, x, y);
                if (pixel != CLR_INVALID && (GetRValue(pixel) + GetGValue(pixel) + GetBValue(pixel) > 150))
                    ++nonBackgroundPixels;
            }
        check(nonBackgroundPixels > 100, "editor paint contains visible controls and text");
        Gdiplus::Bitmap image(bitmap, nullptr);
        CLSID png {};
        UINT count = 0, size = 0;
        Gdiplus::GetImageEncodersSize(&count, &size);
        std::vector<BYTE> buffer(size);
        auto* encoders = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buffer.data());
        Gdiplus::GetImageEncoders(count, size, encoders);
        for (UINT i = 0; i < count; ++i)
            if (std::wcscmp(encoders[i].MimeType, L"image/png") == 0) png = encoders[i].Clsid;
        check(image.Save(outputPath, &png, nullptr) == Gdiplus::Ok, "editor PNG screenshot saved");
        SelectObject(memory, old);
        DeleteObject(bitmap);
        DeleteDC(memory);
        ReleaseDC(editor, screen);
    }
    view->removed();
    view->release();
    DestroyWindow(host);
    plugin.terminate();
}

} // namespace

int main()
{
    dspTests();
    stateTests();
    editorScreenshotTest();
    if (failures != 0)
    {
        std::fprintf(stderr, "%d checks failed\n", failures);
        return 1;
    }
    std::printf("Preamp610A tests passed\n");
    return 0;
}
