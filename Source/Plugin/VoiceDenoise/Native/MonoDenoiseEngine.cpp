#include "MonoDenoiseEngine.h"

#include <cmath>

namespace minimixer
{
namespace vd
{
namespace
{
    // outputRms 累加器: processSample 累加, processControlTick 读
    float mainOutAcc = 0.0f;
    int mainOutCount = 0;

    inline float clampUnit (float value) noexcept
    {
        return value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
    }

    inline float clampSigned (float value) noexcept
    {
        return value < -1.0f ? -1.0f : (value > 1.0f ? 1.0f : value);
    }

    inline float powerToDb (float power) noexcept
    {
        return 10.0f * std::log10 (power + 1.0e-12f);
    }

    // Decision-Directed 先验 SNR 平滑系数，750Hz 控制率下时间常数约 44ms
    constexpr float ddAlpha = 0.97f;
}

MonoDenoiseEngine::MonoDenoiseEngine() noexcept
{
    for (std::size_t mode = 0; mode < bandModeCount; ++mode)
    {
        savedNoiseProfiles[mode].bandCount = static_cast<std::uint32_t> (
            bandCountForModeIndex (static_cast<int> (mode)));
        savedPersonalizationProfiles[mode].bandCount = static_cast<std::uint32_t> (
            bandCountForModeIndex (static_cast<int> (mode)));
    }

    targetGains.fill (1.0f);
}

void MonoDenoiseEngine::prepare (double sampleRate, int /*maxSamplesPerBlock*/)
{
    savedNoiseProfiles[static_cast<std::size_t> (bandModeIndexForCount (activeBandCount))]
        = noiseEstimator.getProfile();
    currentSampleRate = sampleRate > 8000.0 ? sampleRate : 48000.0;
    controlIntervalSamples = static_cast<int> (currentSampleRate / 750.0 + 0.5);

    if (controlIntervalSamples < 1)
        controlIntervalSamples = 1;

    attackCoefficient = static_cast<float> (1.0 - std::exp (-1.0 / (currentSampleRate * 0.005)));
    // 增益上升（静音→语音）使用快系数，避免开口前几个字偏小；
    // 增益下降（语音→静音）方向由 attack 系数快速压制，不受此处影响。
    dialogueReleaseCoefficient = static_cast<float> (1.0 - std::exp (-1.0 / (currentSampleRate * 0.015)));
    personalizedReleaseCoefficient = static_cast<float> (1.0 - std::exp (-1.0 / (currentSampleRate * 0.060)));

    const double controlRate = currentSampleRate / static_cast<double> (controlIntervalSamples);
    voiceOnsetCoefficient = static_cast<float> (1.0 - std::exp (-1.0 / (controlRate * 0.040)));
    voiceReleaseCoefficient = static_cast<float> (1.0 - std::exp (-1.0 / (controlRate * 0.120)));
    // 语音存在概率的起音单独加速，与全局人声活动的平滑解耦
    presenceOnsetCoefficient = static_cast<float> (1.0 - std::exp (-1.0 / (controlRate * 0.015)));

    // Smart Gate 时间常数不再预计算（由 VST 参数动态驱动，每 sample 算）

    for (std::size_t mode = 0; mode < bandModeCount; ++mode)
    {
        const auto bandCount = bandCountForModeIndex (static_cast<int> (mode));
        savedNoiseProfiles[mode] = validateProfile (savedNoiseProfiles[mode], bandCount);
        savedPersonalizationProfiles[mode] = validatePersonalizationProfile (
            savedPersonalizationProfiles[mode], bandCount);
    }

    filterBank.prepare (currentSampleRate, activeBandCount);
    preFilterBank.prepare (currentSampleRate, activeBandCount);
    voiceModel.prepare (activeBandCount);
    voiceModelProtect.prepare (protectModelBandCount);
    fftPathB.prepare (currentSampleRate, activeBandCount);
    noiseEstimator.prepare (currentSampleRate, activeBandCount);
    noiseEstimator.setProfile (savedNoiseProfiles[
        static_cast<std::size_t> (bandModeIndexForCount (activeBandCount))]);
    reset();
}

void MonoDenoiseEngine::beginBlock (
    const Parameters& parameters, LearningCommand command) noexcept
{
    if (command == LearningCommand::resetCurrentMode)
    {
        resetCurrentModeLearning();
        return;
    }

    if (parameters.bypass)
    {
        controlInputPeak = 0.0f;
        lastControlInputPeak = 0.0f;

        if (learningKind != LearningKind::none || command != LearningCommand::none)
        {
            learningKind = LearningKind::none;
            learningAcceptedFrames = 0;
            clearLearningAccumulators();
            learningMessage = LearningMessage::bypassed;
        }

        return;
    }

    handleLearningCommand (command);
}

void MonoDenoiseEngine::switchBandCount (std::size_t bandCount) noexcept
{
    if (! isSupportedBandCount (bandCount))
        bandCount = defaultNoiseBandCount;

    if (bandCount == activeBandCount)
        return;

    if (learningKind != LearningKind::none)
        cancelLearning (LearningMessage::modeChanged);
    else
        learningMessage = LearningMessage::none;

    const auto previousMode = static_cast<std::size_t> (bandModeIndexForCount (activeBandCount));
    savedNoiseProfiles[previousMode] = noiseEstimator.getProfile();
    activeBandCount = bandCount;

    const auto nextMode = static_cast<std::size_t> (bandModeIndexForCount (activeBandCount));
    savedNoiseProfiles[nextMode] = validateProfile (savedNoiseProfiles[nextMode], activeBandCount);
    filterBank.prepare (currentSampleRate, activeBandCount);
    preFilterBank.prepare (currentSampleRate, activeBandCount);
    voiceModel.prepare (activeBandCount);
    fftPathB.prepare (currentSampleRate, activeBandCount);
    noiseEstimator.prepare (currentSampleRate, activeBandCount);
    noiseEstimator.setProfile (savedNoiseProfiles[nextMode]);
    reset();
}

void MonoDenoiseEngine::reset() noexcept
{
    if (learningKind != LearningKind::none)
        cancelLearning (LearningMessage::cancelled);

    filterBank.reset();
    preFilterBank.reset();
    preNoiseFloor.fill (1.0f);   // 较大初始值, 让 minimum tracker 启动时快速降到位
    preTargetGains.fill (1.0f);
    noiseEstimator.reset();
    voiceModel.reset();
    voiceModelProtect.reset();
    fftPathB.reset();
    targetGains.fill (1.0f);
    features.fill (0.0f);
    currentLogShape.fill (0.0f);
    priorSnr.fill (0.0f);
    prevGainPower.fill (0.0f);
    prevBandPower.fill (0.0f);
    speechPresence.fill (0.0f);
    lastVoiceProbability = 0.0f;
    confirmedVoiceActivity = 0.0f;
    lastNoiseSimilarity = 0.0f;
    lastVoiceSimilarity = 0.0f;
    lastProcessingVoiceActivity = 0.0f;
    controlInputPeak = 0.0f;
    lastControlInputPeak = 0.0f;
    controlCounter = 0;

    // 保护模型固定 4x 降频
    protectFrameCounter = 0;
    cachedProtectOutput.bandSpeechProbability.fill (1.0f);
    cachedProtectOutput.globalVoiceProbability = 0.0f;
    interpolatedProtectOutput = cachedProtectOutput;
    prevProtectBandMask.fill (1.0f);
    prevProtectGlobal = 0.0f;
    protectUpsampledMask.fill (1.0f);
    lowCutX1 = lowCutX2 = lowCutY1 = lowCutY2 = 0.0f;
    autoNoisePowerSum.fill (0.0);
    autoNoisePowerSquaredSum.fill (0.0);
    autoNoiseLogShapeSum.fill (0.0);
    autoNoiseMaskSum.fill (0.0);
    autoNoiseVoiceProbSum = 0.0;
    autoNoiseFrames = 0;
}

float MonoDenoiseEngine::processSample (float input, const Parameters& parameters) noexcept
{
    if (parameters.bypass)
        return input;

    // ── 输入低切 (2 阶 Butterworth HPF, 20-400Hz) ──
    float x = input;
    if (parameters.lowCutHz > 20.0f)
    {
        const float sr = static_cast<float> (currentSampleRate);
        const float w0 = 2.0f * 3.14159265358979323846f * parameters.lowCutHz / sr;
        const float cosw0 = std::cos (w0);
        const float sinw0 = std::sin (w0);
        const float alpha = sinw0 / (2.0f * 0.7071067811865476f); // Q = 1/√2 Butterworth
        const float b0 = (1.0f + cosw0) * 0.5f;
        const float b1 = -(1.0f + cosw0);
        const float b2 = (1.0f + cosw0) * 0.5f;
        const float a0 = 1.0f + alpha;
        lowCutBqA1 = (-2.0f * cosw0) / a0;
        lowCutBqA2 = (1.0f - alpha) / a0;
        const float y = b0 * x + b1 * lowCutX1 + b2 * lowCutX2
                      - lowCutBqA1 * lowCutY1 - lowCutBqA2 * lowCutY2;
        lowCutX2 = lowCutX1; lowCutX1 = x;
        lowCutY2 = lowCutY1; lowCutY1 = y;
        x = y;
    }

    // ── 前置轻量 Wiener: 让后续 AI / FftPathB 收到 SNR 更高的信号 ──
    // 算法: minimum tracker 估计每 band 噪声地板 → Wiener gain, 下限 0.5 (最多压 6dB)
    // 优势: 零延迟 (IIR 因果), 极低 CPU (~3%), 对 AI 输入分布扰动小
    {
        const auto& preBandPowers = preFilterBank.getBandPowers();
        for (std::size_t band = 0; band < activeBandCount; ++band)
        {
            const float power = preBandPowers[band] > 1.0e-12f ? preBandPowers[band] : 1.0e-12f;
            float& nf = preNoiseFloor[band];

            // minimum tracker: power 低 → 立即跟随下降; power 高 → 慢速上升 (~1s 时间常数)
            if (power < nf)
                nf = power;
            else
                nf = nf * 1.00002f + 1.0e-12f;

            // Wiener gain: snr / (1 + snr), 下限 0.5 (最多压 6dB)
            const float snr = power / (nf + 1.0e-12f);
            float g = snr / (1.0f + snr);
            if (g < 0.5f) g = 0.5f;
            if (g > 1.0f) g = 1.0f;
            preTargetGains[band] = g;
        }

        // 复用主路径时间常数, attack=5ms / release=15ms
        x = preFilterBank.processSample (x, preTargetGains,
                                          attackCoefficient, dialogueReleaseCoefficient);
    }

    // FFT 路径 B：每 sample 喂数据，buffer 满时自动跑分析
    fftPathB.processSample (x);

    if (controlCounter == 0)
    {
        lastControlInputPeak = controlInputPeak;
        controlInputPeak = 0.0f;
        processControlTick (parameters);
    }

    const float releaseCoefficient = lastVoiceSimilarity > 0.35f
                                     ? personalizedReleaseCoefficient : dialogueReleaseCoefficient;

    // FilterBank 内部融合了 gain 平滑 + 应用 (省掉外部循环)
    const float output = filterBank.processSample (x, targetGains, attackCoefficient, releaseCoefficient);

    // outputRms 累加 (降噪后输出, 用来做自适应触发信号)
    mainOutAcc += output * output;
    ++mainOutCount;

    controlInputPeak = std::fmax (controlInputPeak, std::abs (x));
    ++controlCounter;

    if (controlCounter >= controlIntervalSamples)
        controlCounter = 0;

    return output;
}

void MonoDenoiseEngine::processControlTick (const Parameters& parameters) noexcept
{
    const auto& bandPowers = filterBank.getBandPowers();
    const bool learningActive = learningKind != LearningKind::none;

    // Decision-Directed 先验 SNR 与 IMCRA 式逐频带语音存在概率，
    // 使用更新前的噪声估计计算，随后用于加权噪声更新。
    const auto& preNoisePowers = noiseEstimator.getNoisePowers();

    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        const float power = bandPowers[band] > 1.0e-12f ? bandPowers[band] : 1.0e-12f;
        const float noise = preNoisePowers[band] > 1.0e-12f ? preNoisePowers[band] : 1.0e-12f;
        const float gamma = power / noise;

        // 语音出现时降低 DD 平滑系数，加快辅音与瞬态的先验 SNR 跟随
        const float localDdAlpha = gamma > 2.0f ? 0.90f : ddAlpha;
        const float ddTerm = localDdAlpha * prevGainPower[band] * prevBandPower[band] / noise;
        const float mmseTerm = (1.0f - localDdAlpha) * (gamma > 1.0f ? gamma - 1.0f : 0.0f);
        float xi = ddTerm + mmseTerm;

        if (! std::isfinite (xi) || xi < 0.02f)
            xi = 0.02f;
        else if (xi > 100.0f)
            xi = 100.0f;

        priorSnr[band] = xi;
        prevBandPower[band] = power;

        const float v = gamma * xi / (1.0f + xi);
        const float likelihood = std::exp (v < 30.0f ? v : 30.0f) / (1.0f + xi);
        float qPrior = 1.0f - speechPresence[band];

        if (! std::isfinite (qPrior) || qPrior < 0.02f)
            qPrior = 0.02f;
        else if (qPrior > 0.98f)
            qPrior = 0.98f;

        float presence = (1.0f - qPrior) * likelihood
                         / ((1.0f - qPrior) * likelihood + qPrior);

        if (! std::isfinite (presence))
            presence = 0.0f;

        presence = clampUnit (presence);
        const float presenceCoefficient = presence > speechPresence[band]
                                          ? presenceOnsetCoefficient : voiceReleaseCoefficient;
        speechPresence[band] += presenceCoefficient * (presence - speechPresence[band]);
    }

    const auto& noisePowers = noiseEstimator.update (
        bandPowers, speechPresence, confirmedVoiceActivity * 0.85f,
        parameters.adaptive && ! learningActive);

    float totalPower = 0.0f;
    float totalNoise = 0.0f;
    float meanFastDb = 0.0f;

    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        const float fastDb = powerToDb (bandPowers[band]);
        const float noiseDb = powerToDb (noisePowers[band]);
        features[band] = clampSigned ((fastDb + 60.0f) / 60.0f);
        features[activeBandCount + band] = clampSigned ((noiseDb + 60.0f) / 60.0f);
        features[activeBandCount * 2 + band] = clampSigned ((fastDb - noiseDb) / 30.0f);
        currentLogShape[band] = fastDb;
        meanFastDb += fastDb;
        totalPower += bandPowers[band];
        totalNoise += noisePowers[band];
    }

    meanFastDb /= static_cast<float> (activeBandCount);

    for (std::size_t band = 0; band < activeBandCount; ++band)
        currentLogShape[band] -= meanFastDb;

    // === GRU 执行: 主模型自适应 (outputRms 触发, static 版本), 保护模型固定 4x ===
    const bool mainAvailable = voiceModel.isAvailable();
    const bool protectAvailable = voiceModelProtect.isAvailable();

    // 读 outputRms (降噪后输出) — 文件级 static, 两个函数共享
    float outputRms = 0.0f;
    if (mainOutCount > 0) outputRms = std::sqrt (mainOutAcc / static_cast<float> (mainOutCount));
    mainOutAcc = 0.0f;
    mainOutCount = 0;

    // 主模型: 自适应 1x (说话) ↔ 4x (静音), 全部 static
    static auto mainState = [] {
        VoiceModelOutput c {};
        c.bandSpeechProbability.fill (1.0f);
        VoiceModelOutput i {};
        i.bandSpeechProbability.fill (1.0f);
        std::array<float, maxNoiseBandCount> pm {};
        pm.fill (1.0f);
        struct { int fc = 0; int hold = 0; bool full = false; float pg = 0.0f; } s {};
        return std::make_tuple (c, i, pm, s);
    }();
    auto& [mainCached, mainInterpolated, mainPrevMask, mainS] = mainState;

    // 状态机: outputRms 阈值 (仅 lowPerformance=false 时启用自适应)
    //   lowPerformance=true  → 固定 4x 降频 (省 CPU, 说话时可能漏噪)
    //   lowPerformance=false → 自适应: 静音 4x, 说话 1x 全速 (保音质, CPU 动态)
    //   4x → 1x: outputRms > 2e-3 (-54dB) 连续 2 tick → 说话开始, 全速!
    //   1x → 4x: outputRms < 1e-3 (-60dB) 连续 150 tick = 200ms → 真静音, 降频
    bool runMainGRU = false;
    mainS.fc = (mainS.fc + 1) & 1023;

    int mainDS;
    if (parameters.lowPerformance)
    {
        // 固定 4x 模式: 跳过状态机, 直接降频
        mainS.full = false;
        mainS.hold = 0;
        mainDS = 4;
    }
    else
    {
        // 自适应模式
        if (! mainS.full)
        {
            if (outputRms > 2.0e-3f)
            {
                if (++mainS.hold >= 2)
                {
                    mainS.full = true;
                    mainS.hold = 0;
                    runMainGRU = true; // 切换瞬间强制跑
                }
            }
            else
            {
                mainS.hold = 0;
            }
        }
        else
        {
            if (outputRms < 1.0e-3f)
            {
                if (++mainS.hold >= 150)
                {
                    mainS.full = false;
                    mainS.hold = 0;
                }
            }
            else
            {
                mainS.hold = 0;
            }
        }
        mainDS = mainS.full ? 1 : 4;
    }
    const int mainDownTick = mainS.fc % mainDS;
    if (! runMainGRU) runMainGRU = (mainDownTick == 0);

    if (runMainGRU && mainAvailable)
    {
        mainPrevMask = mainCached.bandSpeechProbability;
        mainS.pg = mainCached.globalVoiceProbability;
        mainCached = voiceModel.process (features);
    }

    const float mainFrac = static_cast<float> (mainDownTick) / static_cast<float> (mainDS);
    mainInterpolated = mainCached;

    if (mainAvailable && mainFrac < 1.0f)
    {
        for (std::size_t band = 0; band < activeBandCount; ++band)
        {
            mainInterpolated.bandSpeechProbability[band] =
                mainPrevMask[band] * (1.0f - mainFrac)
                + mainCached.bandSpeechProbability[band] * mainFrac;
        }
        mainInterpolated.globalVoiceProbability =
            mainS.pg * (1.0f - mainFrac)
            + mainCached.globalVoiceProbability * mainFrac;
    }

    // 保护模型: 4x 降频 + 线性插值
    protectFrameCounter = (protectFrameCounter + 1) & 1023;
    const int protectDownTick = protectFrameCounter % kProtectDownsample;
    const bool runProtectGRU = (protectDownTick == 0);

    if (runProtectGRU)
    {
        if (protectAvailable)
        {
            prevProtectBandMask = cachedProtectOutput.bandSpeechProbability;
            prevProtectGlobal = cachedProtectOutput.globalVoiceProbability;
            cachedProtectOutput = voiceModelProtect.process (features);
        }
    }

    const float protectFrac = static_cast<float> (protectDownTick) / static_cast<float> (kProtectDownsample);

    interpolatedProtectOutput = cachedProtectOutput;

    if (protectAvailable && protectFrac < 1.0f)
    {
        for (std::size_t band = 0; band < activeBandCount; ++band)
        {
            interpolatedProtectOutput.bandSpeechProbability[band] =
                prevProtectBandMask[band] * (1.0f - protectFrac)
                + cachedProtectOutput.bandSpeechProbability[band] * protectFrac;
        }
        interpolatedProtectOutput.globalVoiceProbability =
            prevProtectGlobal * (1.0f - protectFrac)
            + cachedProtectOutput.globalVoiceProbability * protectFrac;
    }

    // 32→64 线性插值上采样保护模型 mask (用插值后的保护模型 mask)
    if (protectAvailable)
    {
        constexpr auto n32 = static_cast<std::size_t> (protectModelBandCount);
        constexpr auto n64 = noiseBandCount;

        for (std::size_t band = 0; band < n64; ++band)
        {
            const float srcPos = static_cast<float> (band) * 0.5f; // 64→32 映射位置
            const std::size_t idx0 = static_cast<std::size_t> (srcPos);
            const std::size_t idx1 = idx0 < n32 - 1 ? idx0 + 1 : idx0;
            const float fracBand = srcPos - static_cast<float> (idx0);
            protectUpsampledMask[band] =
                interpolatedProtectOutput.bandSpeechProbability[idx0] * (1.0f - fracBand)
                + interpolatedProtectOutput.bandSpeechProbability[idx1] * fracBand;
        }
    }
    else
    {
        protectUpsampledMask.fill (1.0f); // 保护模型不可用时中性
    }

    const VoiceModelOutput* modelOutput = mainAvailable ? &mainInterpolated : nullptr;
    const VoiceModelOutput* protectOutput = protectAvailable ? &interpolatedProtectOutput : nullptr;

    // globalVoiceProbability 取两模型更确信者（对异常更保守）
    float fusedGlobalVoice = 0.0f;
    if (modelOutput != nullptr)
        fusedGlobalVoice = modelOutput->globalVoiceProbability;
    if (protectOutput != nullptr)
        fusedGlobalVoice = fusedGlobalVoice > protectOutput->globalVoiceProbability
                           ? fusedGlobalVoice : protectOutput->globalVoiceProbability;

    updateLearning (modelOutput, totalPower, totalNoise);
    autoNoiseTick (modelOutput, parameters);

    const auto& personalization = savedPersonalizationProfiles[
        static_cast<std::size_t> (bandModeIndexForCount (activeBandCount))];
    const float noiseSimilarity = personalization.noiseValid
                                  ? std::sqrt (computeSimilarity (personalization.noiseLogShape)) : 0.0f;
    const float voiceSimilarity = personalization.voiceValid
                                  ? computeSimilarity (personalization.voiceLogShape) : 0.0f;
    lastNoiseSimilarity = noiseSimilarity;
    lastVoiceSimilarity = voiceSimilarity;
    const float calibratedVoiceMatch = clampUnit ((voiceSimilarity - 0.25f) / 0.75f);
    const float personalVoiceActivity = personalization.voiceValid
                                        ? clampUnit (calibratedVoiceMatch
                                                     * (1.0f - 0.25f * noiseSimilarity)) : 0.0f;
    float learningVoiceActivity = confirmedVoiceActivity
                                  * clampUnit (1.0f - noiseSimilarity
                                               + (personalization.voiceValid ? voiceSimilarity : 0.0f));

    const float globalSnrDb = 10.0f * std::log10 ((totalPower + 1.0e-12f) / (totalNoise + 1.0e-12f));
    const float heuristicVoice = clampUnit ((globalSnrDb - 3.0f) / 15.0f);
    float rawVoiceProbability = (modelOutput != nullptr || protectOutput != nullptr)
                                ? fusedGlobalVoice : heuristicVoice;

    if (modelOutput != nullptr && (personalization.noiseValid || personalization.voiceValid))
    {
        float calibratedVoice = rawVoiceProbability;

        if (personalization.noiseValid)
        {
            float noiseCorrection = 0.45f * noiseSimilarity * personalization.noiseVoiceMean;
            noiseCorrection *= 1.0f - 0.60f * learningVoiceActivity;
            calibratedVoice -= noiseCorrection;
        }

        if (personalization.voiceValid)
            calibratedVoice += 0.35f * voiceSimilarity * (0.75f - personalization.voiceVoiceMean);

        if (std::isfinite (calibratedVoice))
            rawVoiceProbability = clampUnit (calibratedVoice);
    }

    const float voiceProbability = clampUnit ((rawVoiceProbability - 0.20f) / 0.70f);
    const float voiceCoefficient = voiceProbability > confirmedVoiceActivity
                                   ? voiceOnsetCoefficient : voiceReleaseCoefficient;
    confirmedVoiceActivity += voiceCoefficient * (voiceProbability - confirmedVoiceActivity);
    learningVoiceActivity = confirmedVoiceActivity
                            * clampUnit (1.0f - noiseSimilarity
                                         + (personalization.voiceValid ? voiceSimilarity : 0.0f));
    const float personalProtectionActivity = 0.75f * personalVoiceActivity;
    const float processingVoiceActivity = personalization.noiseValid
                                          ? (learningVoiceActivity > personalProtectionActivity
                                             ? learningVoiceActivity : personalProtectionActivity)
                                          : (confirmedVoiceActivity > personalProtectionActivity
                                             ? confirmedVoiceActivity : personalProtectionActivity);
    lastProcessingVoiceActivity = processingVoiceActivity;
    // 停顿额外衰减需同时获得人声活动认可，防止气音、弱音节被当作停顿压制
    const float silenceWeight = clampUnit ((0.45f - voiceProbability) / 0.45f)
                                * (1.0f - processingVoiceActivity);
    lastVoiceProbability = voiceProbability;

    const float amount = parameters.amountPercent * 0.01f;
    const float speechProtect = parameters.speechProtectPercent * 0.01f;
    // 讲话期间降低 AI 权重，更信任对语音更宽松的维纳路径；停顿时恢复完整降噪
    const float aiWeight = (noiseEstimator.isValid() ? 0.65f : 0.35f)
                           * (1.0f - 0.5f * processingVoiceActivity);

    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        // AI 频带掩码（含个人校准 + 保护模型低频融合）
        float aiGain = 0.0f;

        if (mainAvailable)
        {
            const float factoryAiGain = clampUnit (modelOutput->bandSpeechProbability[band]);
            aiGain = factoryAiGain;

            // === 方案 C：逐频带分歧感知加权融合 ===
            // 两模型 mask 一致 → 正常加权；出现分歧 → 按分歧方向决定偏向谁
            if (protectAvailable)
            {
                const float mainMask = clampUnit (factoryAiGain);
                const float protectMask = clampUnit (protectUpsampledMask[band]);
                const float consensus = 1.0f - std::abs (mainMask - protectMask);
                float protectWeight = 0.5f;

                if (consensus > 0.6f)
                {
                    // 两模型基本同意 → 50/50
                    protectWeight = 0.5f;
                }
                else if (protectMask > mainMask + 0.20f)
                {
                    // 32 保护模型说人声，64 主模型说噪声 → 偏保护
                    protectWeight = 0.70f;
                }
                else if (mainMask > protectMask + 0.20f)
                {
                    // 64 主模型说人声，32 保护模型说噪声 → 信 64
                    protectWeight = 0.30f;
                }
                else
                {
                    protectWeight = 0.5f;
                }

                aiGain = mainMask * (1.0f - protectWeight) + protectMask * protectWeight;
            }

            if (personalization.noiseValid && noiseSimilarity > 0.0f)
            {
                float correction = noiseSimilarity * personalization.noiseMaskMean[band];
                correction *= 1.0f - 0.60f * learningVoiceActivity;

                const float calibratedGain = aiGain - correction;
                aiGain = std::isfinite (calibratedGain) ? clampUnit (calibratedGain) : aiGain;
                const float minimumGain = factoryAiGain * (0.10f + 0.15f * learningVoiceActivity);

                if (aiGain < minimumGain)
                    aiGain = minimumGain;
            }

            // 讲话期间轻度抬升 AI 掩码：弱语音频带（气音/高频）受益最大，
            // 强语音与停顿噪声频带几乎不受影响
            aiGain += (1.0f - aiGain) * (0.25f * processingVoiceActivity * speechProtect);
        }

        // OMLSA 式基础增益：AI 语音证据抬升存在概率，弱语音频带不再被统计路径二次压制
        const float wienerAmp = std::sqrt (priorSnr[band] / (1.0f + priorSnr[band]));
        const float effectivePresence = aiGain > speechPresence[band] ? aiGain : speechPresence[band];
        float spectralGain = effectivePresence * wienerAmp;

        if (! noiseEstimator.isValid() && ! mainAvailable)
            spectralGain = 1.0f;

        float gain = spectralGain;
        float bandVoiceProbability = processingVoiceActivity;

        if (mainAvailable)
        {
            const float aiReductionDb = -20.0f * std::log10 (aiGain + 1.0e-12f);
            const float spectralReductionDb = -20.0f * std::log10 (spectralGain + 1.0e-12f);
            const float blendedReductionDb = aiWeight * aiReductionDb
                                             + (1.0f - aiWeight) * spectralReductionDb;
            gain = std::pow (10.0f, -blendedReductionDb * 0.05f);
            bandVoiceProbability = clampUnit (processingVoiceActivity * (0.35f + 0.65f * aiGain));
        }

        const float bandProtection = speechProtect * bandVoiceProbability;
        gain += (1.0f - gain) * (0.60f * bandProtection);

        if (personalization.voiceValid && voiceSimilarity > 0.0f)
        {
            const float voiceHold = confirmedVoiceActivity > personalVoiceActivity
                                    ? confirmedVoiceActivity : personalVoiceActivity;
            const float personalProtection = 0.20f * voiceSimilarity * voiceHold
                                             * personalization.voiceMaskMean[band];
            gain += (1.0f - gain) * personalProtection;
        }

        gain = clampUnit (gain);

        float reductionDb = -20.0f * std::log10 (gain + 1.0e-12f);
        reductionDb = reductionDb * amount + 8.0f * silenceWeight * silenceWeight * amount;

        float protectionRelief = 0.55f * speechProtect * bandVoiceProbability;
        const bool highFrequencyVoiceBand = (band + 1) * 4 >= activeBandCount * 3;

        if (highFrequencyVoiceBand)
            protectionRelief += 0.20f * speechProtect * bandVoiceProbability;

        const float bandReductionLimit = parameters.maxReductionDb
                                         * (1.0f - clampUnit (protectionRelief));

        if (reductionDb > bandReductionLimit)
            reductionDb = bandReductionLimit;

        targetGains[band] = std::pow (10.0f, -reductionDb * 0.05f);
        prevGainPower[band] = priorSnr[band] / (1.0f + priorSnr[band]);
    }

    // 把子带分裂决策需要的 band SNR 传给滤波器组
    filterBank.setSubBandSnr (priorSnr);

    // FFT 路径 B：bin 级 Wiener → band 级建议 gain，低通融合
    fftPathB.setVoiceActivity (confirmedVoiceActivity);
    fftPathB.applySuggestion (targetGains, confirmedVoiceActivity);
}

void MonoDenoiseEngine::handleLearningCommand (LearningCommand command) noexcept
{
    switch (command)
    {
        case LearningCommand::toggleNoise:
            startLearning (LearningKind::noise);
            break;

        case LearningCommand::toggleVoice:
            startLearning (LearningKind::voice);
            break;

        case LearningCommand::resetCurrentMode:
            resetCurrentModeLearning();
            break;

        case LearningCommand::none:
        default:
            break;
    }
}

void MonoDenoiseEngine::startLearning (LearningKind kind) noexcept
{
    if (learningKind == kind)
    {
        cancelLearning (kind == LearningKind::noise ? LearningMessage::insufficientNoise
                                                    : LearningMessage::insufficientVoice);
        return;
    }

    if (learningKind != LearningKind::none)
        cancelLearning (LearningMessage::cancelled);

    clearLearningAccumulators();
    learningAcceptedFrames = 0;

    if (kind == LearningKind::voice && ! noiseEstimator.isValid())
    {
        learningKind = LearningKind::none;
        learningMessage = LearningMessage::learnNoiseFirst;
        return;
    }

    learningKind = kind;
    learningPendingFrames = learningPreRollFrames;
    learningMessage = LearningMessage::starting;
}

void MonoDenoiseEngine::cancelLearning (LearningMessage message) noexcept
{
    learningKind = LearningKind::none;
    learningAcceptedFrames = 0;
    clearLearningAccumulators();
    learningMessage = message;
}

void MonoDenoiseEngine::clearLearningAccumulators() noexcept
{
    learningPowerSum.fill (0.0);
    learningPowerSquaredSum.fill (0.0);
    learningLogShapeSum.fill (0.0);
    learningMaskSum.fill (0.0);
    learningVoiceProbabilitySum = 0.0;
    learningPendingFrames = 0;
}

void MonoDenoiseEngine::updateLearning (
    const VoiceModelOutput* modelOutput, float totalPower, float totalNoise) noexcept
{
    if (learningKind == LearningKind::none)
        return;

    if (learningPendingFrames > 0)
    {
        --learningPendingFrames;
        learningMessage = LearningMessage::starting;
        return;
    }

    if (modelOutput == nullptr || ! std::isfinite (totalPower) || ! std::isfinite (totalNoise))
    {
        learningMessage = LearningMessage::voiceWaiting;
        return;
    }

    const auto& bandPowers = filterBank.getBandPowers();

    if (learningKind == LearningKind::noise)
    {
        learningMessage = LearningMessage::noiseLearning;

        if (totalPower <= 1.0e-12f || lastControlInputPeak >= 0.999f)
            return;

        for (std::size_t band = 0; band < activeBandCount; ++band)
        {
            if (! std::isfinite (bandPowers[band]) || bandPowers[band] < 0.0f
                || ! std::isfinite (currentLogShape[band])
                || ! std::isfinite (modelOutput->bandSpeechProbability[band]))
                return;
        }

        if (! std::isfinite (modelOutput->globalVoiceProbability))
            return;

        for (std::size_t band = 0; band < activeBandCount; ++band)
        {
            const double power = bandPowers[band];
            learningPowerSum[band] += power;
            learningPowerSquaredSum[band] += power * power;
            learningLogShapeSum[band] += currentLogShape[band];
            learningMaskSum[band] += modelOutput->bandSpeechProbability[band];
        }

        learningVoiceProbabilitySum += modelOutput->globalVoiceProbability;
        ++learningAcceptedFrames;

        if (learningAcceptedFrames >= learningRequiredFrames)
            commitNoiseLearning();

        return;
    }

    const float snrDb = 10.0f * std::log10 ((totalPower + 1.0e-12f) / (totalNoise + 1.0e-12f));

    if (! std::isfinite (snrDb) || snrDb < 6.0f || lastControlInputPeak >= 0.98f)
    {
        learningMessage = LearningMessage::voiceWaiting;
        return;
    }

    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        if (! std::isfinite (bandPowers[band]) || bandPowers[band] < 0.0f
            || ! std::isfinite (currentLogShape[band])
            || ! std::isfinite (modelOutput->bandSpeechProbability[band]))
        {
            learningMessage = LearningMessage::voiceWaiting;
            return;
        }
    }

    if (! std::isfinite (modelOutput->globalVoiceProbability))
    {
        learningMessage = LearningMessage::voiceWaiting;
        return;
    }

    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        learningLogShapeSum[band] += currentLogShape[band];
        learningMaskSum[band] += modelOutput->bandSpeechProbability[band];
    }

    learningVoiceProbabilitySum += modelOutput->globalVoiceProbability;
    ++learningAcceptedFrames;
    learningMessage = LearningMessage::voiceLearning;

    if (learningAcceptedFrames >= learningRequiredFrames)
        commitVoiceLearning();
}

void MonoDenoiseEngine::commitNoiseLearning() noexcept
{
    const auto mode = static_cast<std::size_t> (bandModeIndexForCount (activeBandCount));
    auto& personalization = savedPersonalizationProfiles[mode];
    const double inverseFrames = 1.0 / static_cast<double> (learningAcceptedFrames);
    NoiseProfileState noiseProfile;
    noiseProfile.sampleRate = currentSampleRate;
    noiseProfile.bandCount = static_cast<std::uint32_t> (activeBandCount);
    noiseProfile.valid = true;

    personalization.noiseLogShape.fill (0.0f);
    personalization.noiseMaskMean.fill (0.0f);
    personalization.voiceLogShape.fill (0.0f);
    personalization.voiceMaskMean.fill (0.0f);

    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        const double mean = learningPowerSum[band] * inverseFrames;
        const double variance = learningPowerSquaredSum[band] * inverseFrames - mean * mean;
        noiseProfile.meanEnergy[band] = static_cast<float> (mean);
        noiseProfile.energyVariance[band] = static_cast<float> (variance > 0.0 ? variance : 0.0);
        personalization.noiseLogShape[band] = static_cast<float> (
            learningLogShapeSum[band] * inverseFrames);
        personalization.noiseMaskMean[band] = clampUnit (static_cast<float> (
            learningMaskSum[band] * inverseFrames));
    }

    personalization.sampleRate = currentSampleRate;
    personalization.bandCount = static_cast<std::uint32_t> (activeBandCount);
    personalization.version = personalizationProfileVersion;
    personalization.noiseVoiceMean = clampUnit (static_cast<float> (
        learningVoiceProbabilitySum * inverseFrames));
    personalization.noiseFrames = static_cast<std::uint32_t> (learningAcceptedFrames);
    personalization.noiseValid = true;
    personalization.voiceVoiceMean = 0.0f;
    personalization.voiceFrames = 0;
    personalization.voiceValid = false;

    savedNoiseProfiles[mode] = noiseProfile;
    noiseEstimator.setProfile (noiseProfile);
    learningKind = LearningKind::none;
    learningMessage = LearningMessage::noiseLearnedVoiceReset;
    clearLearningAccumulators();
}

void MonoDenoiseEngine::commitVoiceLearning() noexcept
{
    auto& personalization = savedPersonalizationProfiles[
        static_cast<std::size_t> (bandModeIndexForCount (activeBandCount))];
    const double inverseFrames = 1.0 / static_cast<double> (learningAcceptedFrames);
    personalization.voiceLogShape.fill (0.0f);
    personalization.voiceMaskMean.fill (0.0f);

    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        personalization.voiceLogShape[band] = static_cast<float> (
            learningLogShapeSum[band] * inverseFrames);
        personalization.voiceMaskMean[band] = clampUnit (static_cast<float> (
            learningMaskSum[band] * inverseFrames));
    }

    personalization.sampleRate = currentSampleRate;
    personalization.bandCount = static_cast<std::uint32_t> (activeBandCount);
    personalization.version = personalizationProfileVersion;
    personalization.voiceVoiceMean = clampUnit (static_cast<float> (
        learningVoiceProbabilitySum * inverseFrames));
    personalization.voiceFrames = static_cast<std::uint32_t> (learningAcceptedFrames);
    personalization.voiceValid = true;
    learningKind = LearningKind::none;
    learningMessage = LearningMessage::voiceLearned;
    clearLearningAccumulators();
}

void MonoDenoiseEngine::resetCurrentModeLearning() noexcept
{
    const auto mode = static_cast<std::size_t> (bandModeIndexForCount (activeBandCount));
    learningKind = LearningKind::none;
    learningAcceptedFrames = 0;
    clearLearningAccumulators();

    PersonalizationProfile personalization;
    personalization.bandCount = static_cast<std::uint32_t> (activeBandCount);
    savedPersonalizationProfiles[mode] = personalization;

    NoiseProfileState noiseProfile;
    noiseProfile.sampleRate = currentSampleRate;
    noiseProfile.bandCount = static_cast<std::uint32_t> (activeBandCount);
    savedNoiseProfiles[mode] = noiseProfile;
    noiseEstimator.setProfile (noiseProfile);
    reset();
    learningMessage = LearningMessage::resetDone;
}

float MonoDenoiseEngine::computeSimilarity (
    const std::array<float, maxNoiseBandCount>& reference) const noexcept
{
    float error = 0.0f;

    for (std::size_t band = 0; band < activeBandCount; ++band)
        error += std::abs (currentLogShape[band] - reference[band]);

    error /= static_cast<float> (activeBandCount);
    return std::isfinite (error) ? clampUnit (1.0f - error / 12.0f) : 0.0f;
}

bool MonoDenoiseEngine::isNoisePersonalizationValid() const noexcept
{
    return savedPersonalizationProfiles[
        static_cast<std::size_t> (bandModeIndexForCount (activeBandCount))].noiseValid;
}

bool MonoDenoiseEngine::isVoicePersonalizationValid() const noexcept
{
    return savedPersonalizationProfiles[
        static_cast<std::size_t> (bandModeIndexForCount (activeBandCount))].voiceValid;
}

MonoDenoiseEngine::NoiseProfileSet MonoDenoiseEngine::getNoiseProfiles() const noexcept
{
    auto profiles = savedNoiseProfiles;
    profiles[static_cast<std::size_t> (bandModeIndexForCount (activeBandCount))]
        = noiseEstimator.getProfile();
    return profiles;
}

void MonoDenoiseEngine::setNoiseProfiles (const NoiseProfileSet& profiles) noexcept
{
    if (learningKind != LearningKind::none)
        cancelLearning (LearningMessage::cancelled);

    for (std::size_t mode = 0; mode < bandModeCount; ++mode)
    {
        const auto bandCount = bandCountForModeIndex (static_cast<int> (mode));
        savedNoiseProfiles[mode] = validateProfile (profiles[mode], bandCount);
    }

    noiseEstimator.setProfile (savedNoiseProfiles[
        static_cast<std::size_t> (bandModeIndexForCount (activeBandCount))]);
}

void MonoDenoiseEngine::setPersonalizationProfiles (
    const PersonalizationProfileSet& profiles) noexcept
{
    if (learningKind != LearningKind::none)
        cancelLearning (LearningMessage::cancelled);

    for (std::size_t mode = 0; mode < bandModeCount; ++mode)
    {
        const auto bandCount = bandCountForModeIndex (static_cast<int> (mode));
        savedPersonalizationProfiles[mode] = validatePersonalizationProfile (
            profiles[mode], bandCount);
    }
}

NoiseProfileState MonoDenoiseEngine::validateProfile (
    const NoiseProfileState& profile, std::size_t bandCount) const noexcept
{
    auto adjusted = profile;
    const double rateDifference = adjusted.sampleRate - currentSampleRate;

    if (! isSupportedBandCount (adjusted.bandCount) || adjusted.bandCount != bandCount
        || adjusted.bandConfigVersion != noiseBandConfigVersion
        || ! std::isfinite (adjusted.sampleRate)
        || rateDifference > 0.01 || rateDifference < -0.01)
        adjusted.valid = false;

    adjusted.bandCount = static_cast<std::uint32_t> (bandCount);
    return adjusted;
}

PersonalizationProfile MonoDenoiseEngine::validatePersonalizationProfile (
    const PersonalizationProfile& profile, std::size_t bandCount) const noexcept
{
    auto adjusted = profile;
    const double rateDifference = adjusted.sampleRate - currentSampleRate;
    const bool dimensionsValid = isSupportedBandCount (adjusted.bandCount)
                                 && adjusted.bandCount == bandCount
                                 && adjusted.version == personalizationProfileVersion
                                 && std::isfinite (adjusted.sampleRate)
                                 && adjusted.sampleRate > 0.0
                                 && rateDifference <= 0.01 && rateDifference >= -0.01;
    bool noiseValid = adjusted.noiseValid && dimensionsValid
                      && adjusted.noiseFrames >= minimumValidLearningFrames
                      && std::isfinite (adjusted.noiseVoiceMean)
                      && adjusted.noiseVoiceMean >= 0.0f && adjusted.noiseVoiceMean <= 1.0f;
    bool voiceValid = adjusted.voiceValid && dimensionsValid
                      && adjusted.voiceFrames >= minimumValidLearningFrames
                      && std::isfinite (adjusted.voiceVoiceMean)
                      && adjusted.voiceVoiceMean >= 0.0f && adjusted.voiceVoiceMean <= 1.0f;

    for (std::size_t band = 0; band < bandCount; ++band)
    {
        if (noiseValid && (! std::isfinite (adjusted.noiseLogShape[band])
                           || ! std::isfinite (adjusted.noiseMaskMean[band])
                           || adjusted.noiseMaskMean[band] < 0.0f
                           || adjusted.noiseMaskMean[band] > 1.0f))
            noiseValid = false;

        if (voiceValid && (! std::isfinite (adjusted.voiceLogShape[band])
                           || ! std::isfinite (adjusted.voiceMaskMean[band])
                           || adjusted.voiceMaskMean[band] < 0.0f
                           || adjusted.voiceMaskMean[band] > 1.0f))
            voiceValid = false;
    }

    adjusted.noiseValid = noiseValid;
    adjusted.voiceValid = voiceValid;
    adjusted.bandCount = static_cast<std::uint32_t> (bandCount);
    adjusted.version = personalizationProfileVersion;
    return adjusted;
}

void MonoDenoiseEngine::autoNoiseTick (const VoiceModelOutput* modelOutput,
                                       const Parameters& parameters) noexcept
{
    if (! parameters.autoNoiseLearn || parameters.bypass)
    {
        autoNoiseFrames = 0;
        return;
    }

    // 手动学习正在跑 → 自动让道
    if (learningKind != LearningKind::none)
    {
        autoNoiseFrames = 0;
        return;
    }

    // 检测到人声 → 累积器归零，重新等下一段静音
    if (confirmedVoiceActivity > autoNoiseVoiceThreshold)
    {
        autoNoiseFrames = 0;
        return;
    }

    // 削波保护：peak 接近 0dB 不收集
    if (lastControlInputPeak >= 0.99f)
    {
        autoNoiseFrames = 0;
        return;
    }

    // 冷启动保护：AI 模型还没稳定
    if (confirmedVoiceActivity <= 0.01f && autoNoiseFrames < 150)
    {
        // 前 ~200ms 是冷启动噪声估计器在收敛，跳过
    }

    if (modelOutput == nullptr)
    {
        autoNoiseFrames = 0;
        return;
    }

    const auto& bandPowers = filterBank.getBandPowers();

    // 数值安全检查
    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        if (! std::isfinite (bandPowers[band]) || ! std::isfinite (currentLogShape[band])
            || ! std::isfinite (modelOutput->bandSpeechProbability[band]))
        {
            autoNoiseFrames = 0;
            return;
        }
    }

    // 累积帧
    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        const double power = bandPowers[band];
        autoNoisePowerSum[band] += power;
        autoNoisePowerSquaredSum[band] += power * power;
        autoNoiseLogShapeSum[band] += currentLogShape[band];
        autoNoiseMaskSum[band] += modelOutput->bandSpeechProbability[band];
    }

    autoNoiseVoiceProbSum += modelOutput->globalVoiceProbability;
    ++autoNoiseFrames;

    if (autoNoiseFrames >= autoNoiseTargetFrames)
        commitAutoNoiseLearning();
}

void MonoDenoiseEngine::commitAutoNoiseLearning() noexcept
{
    if (autoNoiseFrames < autoNoiseTargetFrames / 2)
        return;

    const auto mode = static_cast<std::size_t> (bandModeIndexForCount (activeBandCount));
    auto& personalization = savedPersonalizationProfiles[mode];
    const double inverseFrames = 1.0 / static_cast<double> (autoNoiseFrames);

    NoiseProfileState noiseProfile;
    noiseProfile.sampleRate = currentSampleRate;
    noiseProfile.bandCount = static_cast<std::uint32_t> (activeBandCount);
    noiseProfile.valid = true;

    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        const double mean = autoNoisePowerSum[band] * inverseFrames;
        const double variance = autoNoisePowerSquaredSum[band] * inverseFrames - mean * mean;
        noiseProfile.meanEnergy[band] = static_cast<float> (mean);
        noiseProfile.energyVariance[band] = static_cast<float> (variance > 0.0 ? variance : 0.0);
        personalization.noiseLogShape[band] = static_cast<float> (
            autoNoiseLogShapeSum[band] * inverseFrames);
        personalization.noiseMaskMean[band] = clampUnit (static_cast<float> (
            autoNoiseMaskSum[band] * inverseFrames));
    }

    personalization.sampleRate = currentSampleRate;
    personalization.bandCount = static_cast<std::uint32_t> (activeBandCount);
    personalization.version = personalizationProfileVersion;
    personalization.noiseVoiceMean = clampUnit (static_cast<float> (
        autoNoiseVoiceProbSum * inverseFrames));
    personalization.noiseFrames = static_cast<std::uint32_t> (autoNoiseFrames);
    personalization.noiseValid = true;

    savedNoiseProfiles[mode] = noiseProfile;
    noiseEstimator.setProfile (noiseProfile);

    // 重置
    autoNoisePowerSum.fill (0.0);
    autoNoisePowerSquaredSum.fill (0.0);
    autoNoiseLogShapeSum.fill (0.0);
    autoNoiseMaskSum.fill (0.0);
    autoNoiseVoiceProbSum = 0.0;
    autoNoiseFrames = 0;
}

} // namespace vd
} // namespace minimixer
