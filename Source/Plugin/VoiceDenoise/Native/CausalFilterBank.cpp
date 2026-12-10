#include "CausalFilterBank.h"

#include <cmath>

namespace minimixer
{
namespace vd
{

void CausalFilterBank::prepare (double sampleRate, std::size_t bandCount) noexcept
{
    if (sampleRate < 8000.0)
        sampleRate = 8000.0;

    activeBandCount = isSupportedBandCount (bandCount) ? bandCount : defaultNoiseBandCount;
    lowPassCoefficients.fill (0.0f);

    double highestCutoff = 16000.0;
    const double nyquistSafeCutoff = sampleRate * 0.45;

    if (highestCutoff > nyquistSafeCutoff)
        highestCutoff = nyquistSafeCutoff;

    const double ratio = highestCutoff / 40.0;

    for (std::size_t band = 0; band + 1 < activeBandCount; ++band)
    {
        const double position = static_cast<double> (band) / static_cast<double> (activeBandCount - 2);
        const double cutoff = 40.0 * std::pow (ratio, position);
        lowPassCoefficients[band] = static_cast<float> (
            1.0 - std::exp (-2.0 * 3.14159265358979323846 * cutoff / sampleRate));
    }

    envelopeCoefficient = static_cast<float> (1.0 - std::exp (-1.0 / (sampleRate * 0.010)));
    reset();
}

void CausalFilterBank::reset() noexcept
{
    lowPassStates.fill (0.0f);
    bandPowers.fill (0.0f);
    bandSnrLinear.fill (1.0f);
    currentGains.fill (1.0f);
}

float CausalFilterBank::processSample (
    float input,
    const std::array<float, maxNoiseBandCount>& targetGains,
    float attackCoefficient,
    float releaseCoefficient) noexcept
{
    float remainder = input;
    float output = 0.0f;

    // 融合循环: IIR 滤波 + gain 平滑 + 应用 + power envelope
    for (std::size_t band = 0; band + 1 < activeBandCount; ++band)
    {
        const float low = lowPassStates[band]
                          + lowPassCoefficients[band] * (remainder - lowPassStates[band]);
        lowPassStates[band] = low;
        remainder -= low;

        const bool isAttack = targetGains[band] < currentGains[band];
        const float coeff = isAttack ? attackCoefficient : releaseCoefficient;
        currentGains[band] += coeff * (targetGains[band] - currentGains[band]);

        output += low * currentGains[band];

        // RMS envelope, 每 sample 更新 (Wiene r算法对 bandPowers 时间常数敏感)
        const float sq = low * low;
        bandPowers[band] += envelopeCoefficient * (sq - bandPowers[band]);
    }

    const std::size_t finalBand = activeBandCount - 1;
    const bool isAttackFinal = targetGains[finalBand] < currentGains[finalBand];
    const float coeffFinal = isAttackFinal ? attackCoefficient : releaseCoefficient;
    currentGains[finalBand] += coeffFinal * (targetGains[finalBand] - currentGains[finalBand]);

    output += remainder * currentGains[finalBand];
    const float sqR = remainder * remainder;
    bandPowers[finalBand] += envelopeCoefficient * (sqR - bandPowers[finalBand]);
    return output;
}

} // namespace vd
} // namespace minimixer
