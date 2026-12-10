#pragma once

#include "VoiceDenoiseState.h"

#include <array>

namespace minimixer
{
namespace vd
{

// 互补因果低通分解。全部增益为 1 时，各有效带与最终余量之和等于原始输入。
class CausalFilterBank
{
public:
    void prepare (double sampleRate, std::size_t bandCount) noexcept;
    void reset() noexcept;

    // 融合版: 内部同时做 IIR 滤波 + gain 平滑 + gain 应用 + power 估计
    float processSample (float input,
                         const std::array<float, maxNoiseBandCount>& targetGains,
                         float attackCoefficient,
                         float releaseCoefficient) noexcept;

    const std::array<float, maxNoiseBandCount>& getBandPowers() const noexcept { return bandPowers; }
    const std::array<float, maxNoiseBandCount>& getCurrentGains() const noexcept { return currentGains; }

    void setSubBandSnr (const std::array<float, maxNoiseBandCount>& /*snrLinear*/) noexcept {}
    std::size_t getBandCount() const noexcept { return activeBandCount; }

private:
    std::array<float, maxNoiseBandCount - 1> lowPassCoefficients {};
    std::array<float, maxNoiseBandCount - 1> lowPassStates {};
    std::array<float, maxNoiseBandCount> bandPowers {};
    std::array<float, maxNoiseBandCount> bandSnrLinear {};

    std::array<float, maxNoiseBandCount> currentGains {};

    std::size_t activeBandCount = defaultNoiseBandCount;
    float envelopeCoefficient = 0.0f;
};

} // namespace vd
} // namespace minimixer
