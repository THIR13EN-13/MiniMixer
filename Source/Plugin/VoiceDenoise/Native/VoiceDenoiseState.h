#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace minimixer
{
namespace vd
{

inline constexpr std::size_t noiseBandCount = 64;
inline constexpr std::size_t maxNoiseBandCount = noiseBandCount;
inline constexpr std::size_t defaultNoiseBandCount = 64;
inline constexpr std::size_t protectModelBandCount = 32;
inline constexpr std::size_t legacyNoiseBandCount = 32;
inline constexpr std::size_t bandModeCount = 1;
inline constexpr std::size_t maxModelFeatureSize = 192; // 3 特征 × 64 频带
inline constexpr std::size_t maxModelHiddenSize = 96;
inline constexpr std::size_t maxModelGateSize = 288;
inline constexpr std::size_t maxModelOutputSize = 65;
inline constexpr std::uint32_t noiseBandConfigVersion = 1;
inline constexpr std::uint32_t personalizationProfileVersion = 1;
inline constexpr std::uint32_t stateMagic = 0x56444E31; // "VDN1"
inline constexpr std::uint32_t legacyStateVersion = 1;
inline constexpr std::uint32_t noiseOnlyStateVersion = 2;
inline constexpr std::uint32_t threeBandStateVersion = 3;
inline constexpr std::uint32_t stateVersion = 5;
inline constexpr int learningPreRollFrames = 750; // 点击后预留约 1 秒，忽略鼠标操作声。
inline constexpr int learningRequiredFrames = 2250; // 750Hz 控制率下约 3 秒有效音频。
inline constexpr std::uint32_t minimumValidLearningFrames = 64;

enum class LearningCommand : int
{
    none = 0,
    toggleNoise = 1,
    toggleVoice = 2,
    resetCurrentMode = 3
};

enum class LearningKind : int
{
    none = 0,
    noise = 1,
    voice = 2
};

enum class LearningMessage : int
{
    none = 0,
    noiseLearning,
    voiceLearning,
    voiceWaiting,
    noiseLearnedVoiceReset,
    voiceLearned,
    learnNoiseFirst,
    insufficientNoise,
    insufficientVoice,
    modeChanged,
    bypassed,
    cancelled,
    resetDone,
    starting
};

constexpr bool isSupportedBandCount (std::size_t bandCount) noexcept
{
    return bandCount == 64;
}

constexpr std::size_t bandCountForModeIndex (int index) noexcept
{
    (void) index;
    return noiseBandCount;
}

constexpr int bandModeIndexForCount (std::size_t bandCount) noexcept
{
    (void) bandCount;
    return 0;
}

struct Parameters
{
    float amountPercent = 90.0f;
    float maxReductionDb = 30.0f;
    bool adaptive = false;
    bool autoNoiseLearn = true;
    bool musicMode = false;
    float speechProtectPercent = 50.0f;
    bool bypass = false;
    float lowCutHz = 40.0f;   // 输入低切频率 Hz (20-400, 0=关)
    bool lowPerformance = true; // true=固定 4x (省 CPU), false=自适应 1x↔4x (保音质)
};

struct NoiseProfileState
{
    std::array<float, maxNoiseBandCount> meanEnergy {};
    std::array<float, maxNoiseBandCount> energyVariance {};
    double sampleRate = 0.0;
    std::uint32_t bandCount = static_cast<std::uint32_t> (defaultNoiseBandCount);
    std::uint32_t bandConfigVersion = noiseBandConfigVersion;
    bool valid = false;
};

struct PersonalizationProfile
{
    std::array<float, maxNoiseBandCount> noiseLogShape {};
    std::array<float, maxNoiseBandCount> noiseMaskMean {};
    std::array<float, maxNoiseBandCount> voiceLogShape {};
    std::array<float, maxNoiseBandCount> voiceMaskMean {};
    double sampleRate = 0.0;
    float noiseVoiceMean = 0.0f;
    float voiceVoiceMean = 0.0f;
    std::uint32_t noiseFrames = 0;
    std::uint32_t voiceFrames = 0;
    std::uint32_t bandCount = static_cast<std::uint32_t> (defaultNoiseBandCount);
    std::uint32_t version = personalizationProfileVersion;
    bool noiseValid = false;
    bool voiceValid = false;
};

} // namespace vd
} // namespace minimixer
