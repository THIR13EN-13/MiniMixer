#pragma once

#include "RevDNetwork.h"
#include "Fet1176Calibration.h"

#include <array>
#include <cstdint>

namespace minimixer {
namespace fet1176 {

struct DspParameters
{
    float input = 3.75f;          // 0..10；默认 normalized 0.375（30 档）
    float outputDb = 0.625f;      // 默认 normalized 0.625（18 档）
    float attackPosition = 1.0f / 3.0f; // 刻度 3
    float releasePosition = 0.5f; // 12 点方向
    unsigned ratioMask = 1u;     // bit0=4, bit1=8, bit2=12, bit3=20
    int quality = 0;             // 0=1x, 1=4x, 2=8x
    bool power = true;
};

class Fet1176Dsp
{
public:
    Fet1176Dsp();

    void prepare (double sampleRate, int channels);
    void reset() noexcept;
    void process (const float* const* inputs, float* const* outputs,
                  int channels, int samples, const DspParameters& parameters) noexcept;

    float gainReductionDb() const noexcept { return displayedGrDb; }
    float outputLevelDb() const noexcept { return outputMeterDb; }
    float fetRdsOhms() const noexcept { return static_cast<float> (smoothedRds); }
    float fetGainDb() const noexcept { return static_cast<float> (actualGainDb); }
    float detectorVoltage() const noexcept { return static_cast<float> (detectorStorage); }

private:
    struct OnePole
    {
        double z = 0.0;
        double process (double x, double coefficient) noexcept;
        void reset() noexcept { z = 0.0; }
    };

    struct ChannelState
    {
        OnePole inputDc;
        OnePole outputDc;
        double transformerFlux = 0.0;
        double previousInput = 0.0;
        double previousColorationInput = 0.0;
        double harmonicOutputPower = 0.0;
    };

    struct ControlCalibration
    {
        RatioNetworkPoint ratio;
        StaticFit staticFit;
        double attackSeconds;
        double releaseSeconds;
        bool compressionDisabled;
    };

    struct Biquad
    {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double z1 = 0.0, z2 = 0.0;
        void lowPass (double rate, double frequency, double q) noexcept;
        double process (double x) noexcept;
        void reset() noexcept { z1 = z2 = 0.0; }
    };

    double sampleRate = 48000.0;
    int channelCount = 2;
    int oversampling = 1;
    RevDNetwork network;
    std::array<ChannelState, 2> channels;
    std::array<Biquad, 4> inputFilterLeft;
    std::array<Biquad, 4> inputFilterRight;
    std::array<Biquad, 4> outputFilterLeft;
    std::array<Biquad, 4> outputFilterRight;

    double gateVoltage = 0.0;
    double detectorStorage = 0.0;
    double fastEnvelope = 0.0;
    double sustained = 0.0;
    double smoothedInput = 3.75;
    double smoothedOutput = 0.625;
    double smoothedRds = 27000.0;
    double smoothedGrDb = 0.0;
    double attackTailGrDb = 0.0;
    double actualGainDb = 0.0;
    double ratioMakeupGainDb = 0.0;
    unsigned currentRatioMask = 1u;
    double grAverage = 0.0;
    int grAverageCount = 0;
    float displayedGrDb = 0.0f;
    float outputMeterDb = -60.0f;

    void configureOversampling() noexcept;
    double inputStage (double x, double drive, ChannelState& channel) const noexcept;
    double fetGainCell (double x, double gain) const noexcept;
    double amplifierAndTransformer (double x, double inputPosition,
                                     ChannelState& channel) noexcept;
    void processControl (double sidechainPeak, double measuredDriveGain,
                         const DspParameters& p, double rate,
                         const ControlCalibration& calibration) noexcept;
};

} // namespace fet1176
} // namespace minimixer
