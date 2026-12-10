#pragma once

#include "VoiceDenoiseState.h"

#include <array>

namespace minimixer
{
namespace vd
{

struct VoiceModelOutput
{
    std::array<float, maxNoiseBandCount> bandSpeechProbability {};
    float globalVoiceProbability = 0.0f;
};

struct VoiceModelDescriptor;

class CausalVoiceModel
{
public:
    CausalVoiceModel() noexcept;

    void prepare (std::size_t bandCount) noexcept;
    void reset() noexcept;
    bool isAvailable() const noexcept;
    const VoiceModelOutput& process (const std::array<float, maxModelFeatureSize>& features) noexcept;

private:
    const VoiceModelDescriptor* descriptor = nullptr;
    std::array<float, maxModelHiddenSize> hiddenLayer0 {};
    std::array<float, maxModelHiddenSize> hiddenLayer1 {};
    std::array<float, maxModelHiddenSize> nextHidden {};
    std::array<float, maxModelGateSize> inputTerms {};
    std::array<float, maxModelGateSize> recurrentTerms {};
    VoiceModelOutput output {};
};

} // namespace vd
} // namespace minimixer
