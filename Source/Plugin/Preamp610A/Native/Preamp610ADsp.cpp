#include "Preamp610ADsp.h"
#include "Preamp610ACalibration.h"

#include <algorithm>
#include <cmath>

namespace minimixer {
namespace preamp610a {
namespace {

constexpr double pi = 3.1415926535897932384626433832795;

double clamp(double x, double low, double high) noexcept
{
    return x < low ? low : (x > high ? high : x);
}

double finiteOrZero(double x) noexcept
{
    return std::isfinite(x) ? x : 0.0;
}

double dbToGain(double db) noexcept
{
    return std::pow(10.0, db / 20.0);
}

template <typename Table>
double interpolateLevel(const Table& table, std::size_t count, double position) noexcept
{
    position = clamp(position, table[0].position, table[count - 1].position);
    std::size_t index = 0;
    while (index + 1 < count && table[index + 1].position < position) ++index;
    if (index + 1 >= count) return table[count - 1].gainDb;
    const auto& a = table[index];
    const auto& b = table[index + 1];
    const auto t = (position - a.position) / (b.position - a.position);
    return a.gainDb + (b.gainDb - a.gainDb) * t;
}

template <typename Table>
double interpolateColor(const Table& table, std::size_t count, double position,
                       bool third) noexcept
{
    position = clamp(position, table[0].position, table[count - 1].position);
    std::size_t index = 0;
    while (index + 1 < count && table[index + 1].position < position) ++index;
    if (index + 1 >= count) return third ? table[count - 1].b3 : table[count - 1].b2;
    const auto& a = table[index];
    const auto& b = table[index + 1];
    const auto t = (position - a.position) / (b.position - a.position);
    const auto first = third ? a.b3 : a.b2;
    const auto second = third ? b.b3 : b.b2;
    return first + (second - first) * t;
}

double smoothCoefficient(double rate, double seconds) noexcept
{
    return std::exp(-1.0 / (std::max) (1.0, rate * seconds));
}

BiquadCoefficients peakCoefficients(double rate, double frequency, double q,
                                    double gainDb) noexcept
{
    const auto w = 2.0 * pi * frequency / rate;
    const auto cosine = std::cos(w);
    const auto sine = std::sin(w);
    const auto alpha = sine / (2.0 * q);
    const auto a = std::pow(10.0, gainDb / 40.0);
    const auto a0 = 1.0 + alpha / a;
    return { (1.0 + alpha * a) / a0, -2.0 * cosine / a0,
             (1.0 - alpha * a) / a0, -2.0 * cosine / a0,
             (1.0 - alpha / a) / a0 };
}

BiquadCoefficients shelfCoefficients(double rate, double frequency, double q,
                                     double gainDb, bool low) noexcept
{
    const auto a = std::pow(10.0, gainDb / 40.0);
    const auto w = 2.0 * pi * frequency / rate;
    const auto cosine = std::cos(w);
    const auto sine = std::sin(w);
    const auto beta = 2.0 * std::sqrt(a) * sine / q;
    const auto aPlus = a + 1.0;
    const auto aMinus = a - 1.0;
    double b0, b1, b2, a0, a1, a2;
    if (low)
    {
        b0 = a * (aPlus - aMinus * cosine + beta);
        b1 = 2.0 * a * (aMinus - aPlus * cosine);
        b2 = a * (aPlus - aMinus * cosine - beta);
        a0 = aPlus + aMinus * cosine + beta;
        a1 = -2.0 * (aMinus + aPlus * cosine);
        a2 = aPlus + aMinus * cosine - beta;
    }
    else
    {
        b0 = a * (aPlus + aMinus * cosine + beta);
        b1 = -2.0 * a * (aMinus + aPlus * cosine);
        b2 = a * (aPlus + aMinus * cosine - beta);
        a0 = aPlus - aMinus * cosine + beta;
        a1 = 2.0 * (aMinus - aPlus * cosine);
        a2 = aPlus - aMinus * cosine - beta;
    }
    return { b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0 };
}

} // namespace

double Preamp610ADsp::processBiquad(double x, BiquadState& state,
                                    const BiquadCoefficients& c) noexcept
{
    const auto y = c.b0 * x + state.z1;
    state.z1 = c.b1 * x - c.a1 * y + state.z2;
    state.z2 = c.b2 * x - c.a2 * y;
    return y;
}

double Preamp610ADsp::OnePole::processLowPass(double x, double coefficient) noexcept
{
    // Bilinear one-pole low-pass: coefficient is the analog pole mapped to z.
    const double output = 0.5 * (1.0 - coefficient) * (x + previousInput)
                        + coefficient * z;
    previousInput = x;
    z = output;
    return output;
}

Preamp610ADsp::Preamp610ADsp() = default;

void Preamp610ADsp::prepare(double sampleRateValue, int channelsValue)
{
    rate = sampleRateValue > 1000.0 ? sampleRateValue : 48000.0;
    channelCount = channelsValue < 1 ? 1 : (channelsValue > 2 ? 2 : channelsValue);
    reset();
}

void Preamp610ADsp::reset() noexcept
{
    for (auto& channel : channels) channel = Channel {};
    smoothedLevelGainDb = -8.45;
    smoothedOutputDb = 0.0;
    smoothedLowDb = 0.0;
    smoothedHighDb = 0.0;
    smoothedMic = 0.0;
    smoothedPad = 0.0;
}

double Preamp610ADsp::levelGainDb(double position, bool hi) const noexcept
{
    return hi ? interpolateLevel(levelHi, sizeof(levelHi) / sizeof(levelHi[0]), position)
              : interpolateLevel(levelLo, sizeof(levelLo) / sizeof(levelLo[0]), position);
}

double Preamp610ADsp::outputGainDb(double position) const noexcept
{
    if (position <= outputGain[0].position) return outputGain[0].gainDb;
    constexpr auto count = sizeof(outputGain) / sizeof(outputGain[0]);
    return interpolateLevel(outputGain, count, position);
}

double Preamp610ADsp::processChannel(double x, Channel& c, const DspParameters& p,
                                     double linearGain, double outputGain,
                                     double lowDb, double highDb, double micGain) noexcept
{
    if (p.polarity >= 0.5) x = -x;

    // Two measured low-frequency coupling poles: approximately 13.5 and 11 Hz.
    const auto hp1 = smoothCoefficient(rate, 1.0 / (2.0 * pi * 13.5));
    const auto hp2 = smoothCoefficient(rate, 1.0 / (2.0 * pi * 11.0));
    const auto highPass = [](double input, OnePole& state, double coefficient,
                             double& previous) {
        const auto output = input - previous + coefficient * state.z;
        state.z = output;
        previous = input;
        return output;
    };
    x = highPass(x, c.couplingHigh1, hp1, c.previousInput1);
    x = highPass(x, c.couplingHigh2, hp2, c.previousInput2);

    // Independent microphone input transformer. The Line path deliberately
    // bypasses this stage; its saturation is calibrated after the EQ and Level.
    auto micLowWeight = 0.0;
    if (micGain > 1.0001)
    {
        const auto micLowK = std::tan(pi * 85.0 / rate);
        const auto micLowAlpha = (1.0 - micLowK) / (1.0 + micLowK);
        const auto micSubK = std::tan(pi * 45.0 / rate);
        const auto micSubAlpha = (1.0 - micSubK) / (1.0 + micSubK);
        const auto kneeLow = c.micKneeLow.processLowPass(x, micLowAlpha);
        const auto kneeSub = c.micKneeSubLow.processLowPass(x, micSubAlpha);
        const auto kneeEnvCoefficient = smoothCoefficient(rate, 0.035);
        c.micKneeLowEnvelope = std::fabs(kneeLow) + kneeEnvCoefficient
            * (c.micKneeLowEnvelope - std::fabs(kneeLow));
        c.micKneeSubEnvelope = std::fabs(kneeSub) + kneeEnvCoefficient
            * (c.micKneeSubEnvelope - std::fabs(kneeSub));
        const auto kneeRatio = c.micKneeSubEnvelope / (c.micKneeLowEnvelope + 1.0e-9);
        micLowWeight = clamp((kneeRatio - 0.68) / 0.07, 0.0, 1.0);

        const auto mix = clamp((micGain - 1.0001) / 0.18, 0.0, 1.0);
        const auto micDrive = x;
        auto saturated = micDrive;
        if (micDrive > 0.013)
            saturated = 0.013 + 0.004 * std::tanh((micDrive - 0.013) / 0.004);
        else if (micDrive < -0.008)
            saturated = -0.008 - 0.032068 * std::tanh((-micDrive - 0.008) / 0.032068);
        const auto colored = saturated - 0.174601 * saturated * saturated
                           - 1.10 * saturated * saturated * saturated;
        x = x + mix * (colored - x);
    }
    x *= micGain;

    // Each switch position is an independently measured responses. The center
    // detent is unity; neighboring positions are selected at the detent.
    const int lowIndex = static_cast<int>(std::lround(clamp(p.lowEq, 0.0, 1.0) * 2.0));
    const int highIndex = static_cast<int>(std::lround(clamp(p.hiEq, 0.0, 1.0) * 3.0));
    const auto lowMinus = peakCoefficients(rate, 49.2194, 0.245918, -5.700746 * lowDb / -6.0);
    const auto lowPlus = shelfCoefficients(rate, 188.730, 0.971373, 6.263583 * lowDb / 6.0, true);
    const auto highMinus = shelfCoefficients(rate, 6507.528, 0.970536, -7.026900 * highDb / -6.0, false);
    const auto highThree = shelfCoefficients(rate, 4191.041, 1.042164, 3.711080 * highDb / 3.0, false);
    const auto highThreePeak = peakCoefficients(rate, 10438.133, 0.453211, 0.840433 * highDb / 3.0);
    const auto highPlus = shelfCoefficients(rate, 2365.950, 1.017329, 4.748858 * highDb / 6.0, false);
    const auto highPlusPeak = peakCoefficients(rate, 7414.031, 0.386007, 1.932212 * highDb / 6.0);
    if (lowIndex == 0) x = processBiquad(x, c.eqLowMinus, lowMinus);
    else if (lowIndex == 2) x = processBiquad(x, c.eqLowPlus, lowPlus);
    if (highIndex == 0) x = processBiquad(x, c.eqHighMinus, highMinus);
    else if (highIndex == 2)
    {
        x = processBiquad(x, c.eqHighThree, highThree);
        x = processBiquad(x, c.eqHighThreePeak, highThreePeak);
    }
    else if (highIndex == 3)
    {
        x = processBiquad(x, c.eqHighPlus, highPlus);
        x = processBiquad(x, c.eqHighPlusPeak, highPlusPeak);
    }

    // Level calibration includes the measured 1 kHz gain at Output=0.5.
    auto z = x * linearGain;
    const bool hi = p.inputGain >= 0.75;
    const auto b2 = interpolateColor(hi ? colorHi : colorLo,
                                     hi ? sizeof(colorHi) / sizeof(colorHi[0])
                                        : sizeof(colorLo) / sizeof(colorLo[0]),
                                     p.level, false);
    const auto b3 = interpolateColor(hi ? colorHi : colorLo,
                                     hi ? sizeof(colorHi) / sizeof(colorHi[0])
                                        : sizeof(colorLo) / sizeof(colorLo[0]),
                                     p.level, true);

    const auto lowDriveK = std::tan(pi * 85.0 / rate);
    const auto lowDriveAlpha = (1.0 - lowDriveK) / (1.0 + lowDriveK);
    const auto low = c.lowDrive.processLowPass(x / (micGain > 1.0 ? micGain : 1.0),
                                               lowDriveAlpha) * linearGain;
    const auto subK = std::tan(pi * 45.0 / rate);
    const auto subAlpha = (1.0 - subK) / (1.0 + subK);
    const auto subLow = c.subLowDrive.processLowPass(x / (micGain > 1.0 ? micGain : 1.0),
                                                     subAlpha) * linearGain;
    const auto lowAbsolute = std::fabs(low);
    const auto subAbsolute = std::fabs(subLow);
    const auto lowEnvCoefficient = smoothCoefficient(rate, 0.035);
    c.lowSpectralEnvelope = lowAbsolute + lowEnvCoefficient * (c.lowSpectralEnvelope - lowAbsolute);
    c.subLowLevelEnvelope = subAbsolute + lowEnvCoefficient * (c.subLowLevelEnvelope - subAbsolute);
    const auto spectralRatio = c.subLowLevelEnvelope / (c.lowSpectralEnvelope + 1.0e-9);
    const auto frequencyWeight = clamp((spectralRatio - 0.68) / 0.07, 0.0, 1.0);
    const auto lowDriveGate = clamp((lowAbsolute - 0.46) / 0.30, 0.0, 1.0);
    z += 0.20 * frequencyWeight * lowDriveGate * lowDriveGate * low;

    // Bounded asymmetric transformer stage. Clipping before the local Taylor
    // correction prevents polynomial reversal at large Level settings.
    if (z > 0.611384)
        z = 0.611384 + 0.092292 * std::tanh((z - 0.611384) / 0.092292);
    else if (z < -0.462561)
        z = -0.462561 - 0.740875 * std::tanh((-z - 0.462561) / 0.740875);
    auto y = z - b2 * z * z - b3 * z * z * z;

    // Microphone output stage. The bounded asymmetric knee uses separate
    // low-frequency and mid/high-frequency widths measured by the pre-EQ
    // spectral envelope; Line processing remains unchanged.
    const auto micStageMix = clamp((micGain - 1.0001) / 0.18, 0.0, 1.0);
    if (micStageMix > 0.0)
    {
        auto micClipped = y;
        const auto positiveThreshold = 0.089178 + micLowWeight * 0.000822;
        const auto positiveWidth = 0.032072 + micLowWeight * 0.042928;
        const auto negativeThreshold = -0.077117 + micLowWeight * 0.002117;
        const auto negativeWidth = 0.134695 - micLowWeight * 0.044695;
        if (y > positiveThreshold)
            micClipped = positiveThreshold + positiveWidth * std::tanh((y - positiveThreshold) / positiveWidth);
        else if (y < negativeThreshold)
            micClipped = negativeThreshold - negativeWidth * std::tanh((-y + negativeThreshold) / negativeWidth);
        y += micStageMix * (micClipped - y);
    }

    const auto levelAbsolute = std::fabs(low);
    const auto attack = smoothCoefficient(rate, 0.012);
    const auto release = smoothCoefficient(rate, 0.070);
    const auto levelCoefficient = levelAbsolute > c.lowLevelEnvelope ? attack : release;
    c.lowLevelEnvelope = levelAbsolute + levelCoefficient * (c.lowLevelEnvelope - levelAbsolute);
    const auto lowGate = clamp((c.lowLevelEnvelope - 0.50) / 0.35, 0.0, 1.0);
    if (lowGate > 0.0)
    {
        const auto excess = (std::max) (0.0, levelAbsolute - 0.50);
        const auto extra = lowGate * lowGate * 0.18 * std::tanh(excess / 0.18);
        y -= std::copysign(extra, low);
    }
    const auto midDistance = (levelAbsolute - 0.95) / 0.55;
    const auto midKnee = std::exp(-midDistance * midDistance)
                       * clamp((levelAbsolute - 0.55) / 0.20, 0.0, 1.0);
    y -= std::copysign(0.065 * frequencyWeight * midKnee, low);
    // Conservative transformer high-frequency rolloff plus a small flux-dependent
    // low-frequency asymmetry. The memory term is deliberately tiny until measured
    // low-frequency saturation data supports a larger value.
    auto transformerFrequency = 21000.0;
    auto highFrequency = 16731.984;
    auto highQ = 0.776793;
    auto highGainDb = -1.578630;
    if (rate >= 80000.0)
    {
        transformerFrequency = 23603.516;
        highFrequency = 27676.641;
        highQ = 0.380636;
        highGainDb = -0.766564;
    }
    else if (rate < 46000.0)
    {
        transformerFrequency = 19404.0;
        highFrequency = 14943.482;
        highQ = 0.858751;
        highGainDb = -2.357658;
    }
    const auto transformerK = std::tan(pi * transformerFrequency / rate);
    const auto transformerAlpha = (1.0 - transformerK) / (1.0 + transformerK);
    y = c.transformerLow.processLowPass(y, transformerAlpha);

    highFrequency = highFrequency < rate * 0.45 ? highFrequency : rate * 0.45;
    const auto highW = 2.0 * pi * highFrequency / rate;
    const auto highCos = std::cos(highW);
    const auto highSin = std::sin(highW);
    const auto highAlpha = highSin / (2.0 * highQ);
    const auto highA = std::pow(10.0, highGainDb / 40.0);
    const auto a0 = 1.0 + highAlpha / highA;
    const auto hb0 = (1.0 + highAlpha * highA) / a0;
    const auto hb1 = (-2.0 * highCos) / a0;
    const auto hb2 = (1.0 - highAlpha * highA) / a0;
    const auto ha1 = (-2.0 * highCos) / a0;
    const auto ha2 = (1.0 - highAlpha / highA) / a0;
    const auto highInput = y;
    y = hb0 * highInput + c.highShape.z1;
    c.highShape.z1 = hb1 * highInput - ha1 * y + c.highShape.z2;
    c.highShape.z2 = hb2 * highInput - ha2 * y;
    // ha1/ha2 are stored as denominator coefficients; the direct-form
    // difference equation subtracts both feedback terms.

    if (rate < 46000.0)
    {
        const auto nyquistShape = shelfCoefficients(rate, 20500.0, 0.70, 3.20, false);
        y = processBiquad(y, c.nearNyquistShape, nyquistShape);
    }

    c.flux = 0.995 * c.flux + 0.005 * y;
    y += 0.0008 * c.flux * c.flux * y;

    // Level and Output tables are anchored to the complete measured 1 kHz path.
    y *= outputGain;
    y = finiteOrZero(y);
    return y;
}

void Preamp610ADsp::process(const float* const* inputs, float* const* outputs, int channels,
                            int samples, const DspParameters& p) noexcept
{
    if (samples <= 0) return;
    channels = static_cast<int>(clamp(static_cast<double>(channels), 1.0, 2.0));
    if (p.power < 0.5 || std::fabs(p.inputGain - 0.5) < 0.01)
    {
        for (int c = 0; c < channels; ++c)
            for (int i = 0; i < samples; ++i)
                outputs[c][i] = inputs[c][i];
        return;
    }

    const auto levelTarget = levelGainDb(p.level, p.inputGain >= 0.75);
    const auto outputTarget = outputGainDb(p.output);
    const auto lowSteps = std::array<double, 3> { -6.0, 0.0, 6.0 };
    const auto highSteps = std::array<double, 4> { -6.0, 0.0, 3.0, 6.0 };
    const auto lowIndex = static_cast<int> (std::lround(clamp(p.lowEq, 0.0, 1.0) * 2.0));
    const auto highIndex = static_cast<int> (std::lround(clamp(p.hiEq, 0.0, 1.0) * 3.0));
    const auto lowTarget = lowSteps[lowIndex];
    const auto highTarget = highSteps[highIndex];
    const auto micTarget = p.inputSelect >= 0.5 ? 15.0 : 0.0; // measured UAD increment
    const auto padTarget = p.inputSelect >= 0.5 && p.inputPad >= 0.5 ? -20.0 : 0.0;

    const auto levelCoefficient = smoothCoefficient(rate, 0.015);
    const auto outputCoefficient = smoothCoefficient(rate, 0.010);
    const auto eqCoefficient = smoothCoefficient(rate, 0.020);
    const auto micCoefficient = smoothCoefficient(rate, 0.030);

    for (int i = 0; i < samples; ++i)
    {
        smoothedLevelGainDb = levelTarget + levelCoefficient * (smoothedLevelGainDb - levelTarget);
        smoothedOutputDb = outputTarget + outputCoefficient * (smoothedOutputDb - outputTarget);
        smoothedLowDb = lowTarget + eqCoefficient * (smoothedLowDb - lowTarget);
        smoothedHighDb = highTarget + eqCoefficient * (smoothedHighDb - highTarget);
        smoothedMic = micTarget + micCoefficient * (smoothedMic - micTarget);
        smoothedPad = padTarget + micCoefficient * (smoothedPad - padTarget);
        const auto linearGain = dbToGain(smoothedLevelGainDb);
        const auto outputGain = dbToGain(smoothedOutputDb);
        const auto micGain = dbToGain(smoothedMic);

        for (int c = 0; c < channels; ++c)
        {
            const auto input = static_cast<double>(inputs[c][i]);
            if (p.output <= outputDryThreshold)
            {
                outputs[c][i] = static_cast<float>(p.polarity >= 0.5 ? -input : input);
                continue;
            }
            const auto paddedInput = input * dbToGain(smoothedPad);
            outputs[c][i] = static_cast<float>(processChannel(
                paddedInput, channels == 1 ? this->channels[0] : this->channels[c], p,
                linearGain, outputGain, smoothedLowDb, smoothedHighDb, micGain));
        }
    }
}

} // namespace preamp610a
} // namespace minimixer
