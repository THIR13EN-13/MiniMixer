#pragma once

#include "VoiceDenoiseState.h"

#include <array>

namespace minimixer
{
namespace vd
{

class NoiseProfileEstimator
{
public:
    void prepare (double sampleRate, std::size_t bandCount) noexcept;
    void reset() noexcept;

    const std::array<float, maxNoiseBandCount>& update (
        const std::array<float, maxNoiseBandCount>& bandPowers,
        const std::array<float, maxNoiseBandCount>& bandPresence,
        float globalVoiceFreeze, bool adaptive) noexcept;

    const std::array<float, maxNoiseBandCount>& getNoisePowers() const noexcept { return noisePowers; }
    bool isValid() const noexcept { return initialized && validFrames >= 188; }
    int getValidFrames() const noexcept { return validFrames; }

    NoiseProfileState getProfile() const noexcept;
    void setProfile (const NoiseProfileState& profile) noexcept;

private:
    std::array<float, maxNoiseBandCount> noisePowers {};
    std::array<float, maxNoiseBandCount> powerVariance {};
    double currentSampleRate = 44100.0;
    std::size_t activeBandCount = defaultNoiseBandCount;
    int validFrames = 0;
    bool initialized = false;
};

} // namespace vd
} // namespace minimixer
