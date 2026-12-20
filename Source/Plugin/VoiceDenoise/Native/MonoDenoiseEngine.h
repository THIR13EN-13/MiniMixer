#pragma once

#include "CausalFilterBank.h"
#include "CausalVoiceModel.h"
#include "FftPathB.h"
#include "NoiseProfileEstimator.h"
#include "VoiceDenoiseState.h"

#include <array>

namespace minimixer
{
namespace vd
{

// 纯单声道实时核心。宿主 Mono/Stereo 布局不会传入此层。
class MonoDenoiseEngine
{
public:
    using NoiseProfileSet = std::array<NoiseProfileState, bandModeCount>;
    using PersonalizationProfileSet = std::array<PersonalizationProfile, bandModeCount>;

    MonoDenoiseEngine() noexcept;

    void prepare (double sampleRate, int maxSamplesPerBlock);
    void reset() noexcept;
    void beginBlock (const Parameters& parameters, LearningCommand command) noexcept;

    float processSample (float input, const Parameters& parameters) noexcept;

    NoiseProfileSet getNoiseProfiles() const noexcept;
    void setNoiseProfiles (const NoiseProfileSet& profiles) noexcept;
    PersonalizationProfileSet getPersonalizationProfiles() const noexcept { return savedPersonalizationProfiles; }
    void setPersonalizationProfiles (const PersonalizationProfileSet& profiles) noexcept;
    int getControlIntervalSamples() const noexcept { return controlIntervalSamples; }
    bool isModelAvailable() const noexcept { return voiceModel.isAvailable(); }
    bool isNoiseProfileValid() const noexcept { return noiseEstimator.isValid(); }
    float getVoiceProbability() const noexcept { return lastProcessingVoiceActivity; }
    float getNoiseSimilarity() const noexcept { return lastNoiseSimilarity; }
    float getVoiceSimilarity() const noexcept { return lastVoiceSimilarity; }
    std::size_t getBandCount() const noexcept { return activeBandCount; }
    int getLearningKind() const noexcept { return static_cast<int> (learningKind); }
    int getLearningMessage() const noexcept { return static_cast<int> (learningMessage); }
    int getLearningAcceptedFrames() const noexcept { return learningAcceptedFrames; }
    int getLearningPendingFrames() const noexcept { return learningPendingFrames; }
    int getLearningTargetFrames() const noexcept { return learningRequiredFrames; }
    bool isNoisePersonalizationValid() const noexcept;
    bool isVoicePersonalizationValid() const noexcept;
    const std::array<float, maxNoiseBandCount>& getCurrentGains() const noexcept { return filterBank.getCurrentGains(); }

private:
    void processControlTick (const Parameters& parameters) noexcept;
    void runDualModelsAndFuse() noexcept;
    void switchBandCount (std::size_t bandCount) noexcept;
    void handleLearningCommand (LearningCommand command) noexcept;
    void startLearning (LearningKind kind) noexcept;
    void cancelLearning (LearningMessage message) noexcept;
    void clearLearningAccumulators() noexcept;
    void updateLearning (const VoiceModelOutput* modelOutput, float totalPower, float totalNoise) noexcept;
    void commitNoiseLearning() noexcept;
    void commitVoiceLearning() noexcept;
    void resetCurrentModeLearning() noexcept;
    void autoNoiseTick (const VoiceModelOutput* modelOutput, const Parameters& parameters) noexcept;
    void commitAutoNoiseLearning() noexcept;
    float computeSimilarity (const std::array<float, maxNoiseBandCount>& reference) const noexcept;
    NoiseProfileState validateProfile (const NoiseProfileState& profile,
                                       std::size_t bandCount) const noexcept;
    PersonalizationProfile validatePersonalizationProfile (
        const PersonalizationProfile& profile, std::size_t bandCount) const noexcept;

    CausalFilterBank filterBank;
    // 前置轻量 Wiener: 独立 CausalFilterBank 实例 + minimum tracker 噪声追踪
    // 在主路径之前对输入做温和降噪 (最多压 6dB), 让 AI 收到 SNR 更高的信号
    CausalFilterBank preFilterBank;
    std::array<float, maxNoiseBandCount> preNoiseFloor {};
    std::array<float, maxNoiseBandCount> preTargetGains {};
    NoiseProfileEstimator noiseEstimator;
    CausalVoiceModel voiceModel;          // 主模型：64 频带 hard_v2
    CausalVoiceModel voiceModelProtect;   // 保护模型：32 频带，低频更稳
    FftPathB fftPathB;                    // FFT 路径 B：bin 级 Wiener 分析，只给建议
    std::array<float, maxNoiseBandCount> protectUpsampledMask {}; // 32→64 上采样后的 mask
    NoiseProfileSet savedNoiseProfiles {};
    PersonalizationProfileSet savedPersonalizationProfiles {};
    std::array<float, maxNoiseBandCount> targetGains {};
    std::array<float, maxModelFeatureSize> features {};
    std::array<float, maxNoiseBandCount> currentLogShape {};
    std::array<float, maxNoiseBandCount> priorSnr {};
    std::array<float, maxNoiseBandCount> prevGainPower {};
    std::array<float, maxNoiseBandCount> prevBandPower {};
    std::array<float, maxNoiseBandCount> speechPresence {};
    std::array<double, maxNoiseBandCount> learningPowerSum {};
    std::array<double, maxNoiseBandCount> learningPowerSquaredSum {};
    std::array<double, maxNoiseBandCount> learningLogShapeSum {};
    std::array<double, maxNoiseBandCount> learningMaskSum {};
    double learningVoiceProbabilitySum = 0.0;
    double currentSampleRate = 44100.0;
    std::size_t activeBandCount = defaultNoiseBandCount;
    float attackCoefficient = 0.0f;
    float dialogueReleaseCoefficient = 0.0f;
    float personalizedReleaseCoefficient = 0.0f;
    float voiceOnsetCoefficient = 0.0f;
    float voiceReleaseCoefficient = 0.0f;
    float presenceOnsetCoefficient = 0.0f;
    float lastVoiceProbability = 0.0f;
    float confirmedVoiceActivity = 0.0f;
    float lastNoiseSimilarity = 0.0f;
    float lastVoiceSimilarity = 0.0f;
    float lastProcessingVoiceActivity = 0.0f;
    float controlInputPeak = 0.0f;
    float lastControlInputPeak = 0.0f;

    // 输入低切: 2 阶 Butterworth HPF (biquad)
    float lowCutX1 = 0.0f, lowCutX2 = 0.0f;
    float lowCutY1 = 0.0f, lowCutY2 = 0.0f;
    float lowCutBqA1 = 0.0f, lowCutBqA2 = 0.0f;
    int learningAcceptedFrames = 0;
    int learningPendingFrames = 0;
    LearningKind learningKind = LearningKind::none;
    LearningMessage learningMessage = LearningMessage::none;
    int controlIntervalSamples = 64;
    int controlCounter = 0;

    // 主模型 (hard_v2, 64 band) 全速保证不漏噪; 保护模型固定 4x 降频省 CPU
    int protectFrameCounter = 0;
    static constexpr int kProtectDownsample = 4;
    VoiceModelOutput cachedProtectOutput {};
    VoiceModelOutput interpolatedProtectOutput {};
    std::array<float, maxNoiseBandCount> prevProtectBandMask {};
    float prevProtectGlobal = 0.0f;

    // 自动噪声学习（独立于手动 Learn Noise）
    std::array<double, maxNoiseBandCount> autoNoisePowerSum {};
    std::array<double, maxNoiseBandCount> autoNoisePowerSquaredSum {};
    std::array<double, maxNoiseBandCount> autoNoiseLogShapeSum {};
    std::array<double, maxNoiseBandCount> autoNoiseMaskSum {};
    double autoNoiseVoiceProbSum = 0.0;
    int autoNoiseFrames = 0;
    static constexpr int autoNoiseTargetFrames = 4500; // 750Hz × 6s
    static constexpr float autoNoiseVoiceThreshold = 0.15f;
};

} // namespace vd
} // namespace minimixer
