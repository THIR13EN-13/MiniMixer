#pragma once

#include <array>

namespace minimixer {
namespace preamp610a {

struct DspParameters
{
    double inputSelect = 0.0; // 0=Line, 1=Mic
    double inputPad = 0.0;    // 0=off, 1=-20 dB
    double inputGain = 0.0;   // 0=Lo, 0.5=Off, 1=Hi
    double polarity = 0.0;
    double lowEq = 0.5;
    double hiEq = 1.0 / 3.0;
    double level = 0.380584716797;
    double output = 0.5;
    double power = 1.0;
};

struct BiquadCoefficients
{
    double b0 = 1.0, b1 = 0.0, b2 = 0.0;
    double a1 = 0.0, a2 = 0.0;
};

class Preamp610ADsp
{
public:
    Preamp610ADsp();

    void prepare(double sampleRate, int channels);
    void reset() noexcept;
    void process(const float* const* inputs, float* const* outputs, int channels,
                 int samples, const DspParameters& parameters) noexcept;

private:
    struct OnePole
    {
        double z = 0.0;
        double previousInput = 0.0;
        double processLowPass(double x, double coefficient) noexcept;
        void reset() noexcept { *this = OnePole {}; }
    };

    struct BiquadState
    {
        double z1 = 0.0;
        double z2 = 0.0;
    };

    struct Channel
    {
        OnePole couplingHigh1, couplingHigh2, transformerLow, lowDrive, subLowDrive;
        OnePole micKneeLow, micKneeSubLow;
        double lowLevelEnvelope = 0.0;
        double lowSpectralEnvelope = 0.0;
        double subLowLevelEnvelope = 0.0;
        double micKneeLowEnvelope = 0.0;
        double micKneeSubEnvelope = 0.0;
        BiquadState eqLowMinus, eqLowPlus, eqHighMinus, eqHighThree, eqHighPlus;
        BiquadState eqHighThreePeak, eqHighPlusPeak;
        BiquadState highShape, nearNyquistShape;
        double previousInput1 = 0.0;
        double previousInput2 = 0.0;
        double flux = 0.0;
        double driveEnvelope = 0.0;
        double bias = 0.0;
    };

    double rate = 48000.0;
    int channelCount = 2;
    std::array<Channel, 2> channels;
    double smoothedLevelGainDb = -8.45;
    double smoothedOutputDb = 0.0;
    double smoothedLowDb = 0.0;
    double smoothedHighDb = 0.0;
    double smoothedMic = 0.0;
    double smoothedPad = 0.0;

    double levelGainDb(double position, bool hi) const noexcept;
    double outputGainDb(double position) const noexcept;
    static double processBiquad(double x, BiquadState& state,
                                const BiquadCoefficients& coefficients) noexcept;
    void configureFilters(Channel& channel) noexcept;
    double processChannel(double x, Channel& channel, const DspParameters& p,
                          double levelGainDb, double outputGain, double lowDb,
                          double highDb, double micGain) noexcept;
};

} // namespace preamp610a
} // namespace minimixer
