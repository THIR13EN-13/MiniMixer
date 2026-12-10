#include "NoiseProfileEstimator.h"

#include <cmath>

namespace minimixer
{
namespace vd
{

void NoiseProfileEstimator::prepare (double sampleRate, std::size_t bandCount) noexcept
{
    currentSampleRate = sampleRate;
    activeBandCount = isSupportedBandCount (bandCount) ? bandCount : defaultNoiseBandCount;
    reset();
}

void NoiseProfileEstimator::reset() noexcept
{
    if (! initialized)
    {
        noisePowers.fill (0.0f);
        powerVariance.fill (0.0f);
        validFrames = 0;
    }
}

const std::array<float, maxNoiseBandCount>& NoiseProfileEstimator::update (
    const std::array<float, maxNoiseBandCount>& bandPowers,
    const std::array<float, maxNoiseBandCount>& bandPresence,
    float globalVoiceFreeze, bool adaptive) noexcept
{
    if (! initialized)
    {
        // 冷启动第一次：直接把当前 bandPowers 当作噪声估计初始值，
        // validFrames 直接满额让 isValid() 立刻返回 true，后续 DD/IMCRA 正常工作。
        noisePowers = bandPowers;
        powerVariance.fill (0.0f);
        initialized = true;
        validFrames = 188;
        return noisePowers;
    }

    if (! adaptive)
        return noisePowers;

    float globalFreeze = globalVoiceFreeze;

    if (! std::isfinite (globalFreeze) || globalFreeze < 0.0f)
        globalFreeze = 0.0f;
    else if (globalFreeze > 1.0f)
        globalFreeze = 1.0f;

    // 冷启动保护：validFrames < 500（~0.67 秒）时弱化全局人声冻结，
    // 让噪声估计器在 DD/IMCRA 循环收敛前能快速爬升/下漂，
    // 避免冷启动时 Fused32 globalVAD 偏高把噪声估计锁死。
    if (validFrames < 500)
        globalFreeze *= 0.25f;

    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        const float power = bandPowers[band] >= 0.0f ? bandPowers[band] : 0.0f;
        float presence = bandPresence[band];

        if (! std::isfinite (presence) || presence < 0.0f)
            presence = 0.0f;
        else if (presence > 1.0f)
            presence = 1.0f;

        // IMCRA 加权并融合全局人声活动：讲话期间所有频带冻结噪声更新，
        // 防止气音、高频等弱语音频带把噪声轮廓抬高后反过来压制语音。
        // 冷启动保护：validFrames < 500 时 presence 强制归零，让噪声估计器自由收敛，
        // 等 DD/IMCRA 循环和 Fused32 globalVAD 稳定后再启用冻结逻辑。
        if (validFrames < 500)
            presence = 0.0f;
        else if (globalFreeze > presence)
            presence = globalFreeze;

        const float speechAlpha = 0.0002f + (1.0f - presence) * 0.0128f;
        const float currentNoise = noisePowers[band];
        const float difference = power - currentNoise;
        float alpha = speechAlpha;

        if (difference < 0.0f)
        {
            alpha += (1.0f - presence) * 0.025f;
        }
        else if (currentNoise > 1.0e-12f && power > currentNoise)
        {
            // 正差按噪声/信号比例稀释：远高于噪声的成分（大声语音）
            // 不再缓慢抬升噪声估计，避免说话越响、人声后续越小。
            alpha *= currentNoise / power;
        }

        // 冷启动保护：validFrames < 500 时用固定 alpha=0.1 让噪声估计器快速收敛
        if (validFrames < 500)
            alpha = 0.1f;

        noisePowers[band] += alpha * difference;

        const float varianceTarget = difference * difference;
        powerVariance[band] += 0.01f * (varianceTarget - powerVariance[band]);
    }

    if (validFrames < 188)
        ++validFrames;
    else if (validFrames < 500)
        ++validFrames;

    return noisePowers;
}

NoiseProfileState NoiseProfileEstimator::getProfile() const noexcept
{
    NoiseProfileState profile;
    profile.meanEnergy = noisePowers;
    profile.energyVariance = powerVariance;
    profile.sampleRate = currentSampleRate;
    profile.bandCount = static_cast<std::uint32_t> (activeBandCount);
    profile.valid = isValid();
    return profile;
}

void NoiseProfileEstimator::setProfile (const NoiseProfileState& profile) noexcept
{
    noisePowers.fill (0.0f);
    powerVariance.fill (0.0f);

    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        noisePowers[band] = profile.meanEnergy[band];
        powerVariance[band] = profile.energyVariance[band];
    }

    initialized = profile.valid && profile.bandCount == activeBandCount;
    validFrames = initialized ? 188 : 0;
}

} // namespace vd
} // namespace minimixer
