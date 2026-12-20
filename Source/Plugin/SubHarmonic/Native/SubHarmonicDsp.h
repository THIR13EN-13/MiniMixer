#pragma once

// ==============================================================================
// SpatialMixer SUB 总线的独立 DSP。
//
// 信号链：
//   检测高通 -> 检测低通 -> 低频倾斜 -> 峰值包络 -> 施密特过零测频
//   -> 两个可调比例的正弦次谐波 -> 输出高通 -> 输出低通 -> 增益/限幅
//   -> 干声、SUB 与立体声交叉混合。
//
// 所有会影响声音的数值均由 ParameterId 对应参数实时提供，不在处理过程中
// 重新创建滤波器；频率、Q、时间常数和平滑系数只在参数变化时更新。
// ==============================================================================

#include <array>
#include <cmath>
#include <cstdint>

namespace minimixer
{
namespace subharmonic
{

/** 参数 ID。前四项保持与 1.0 版本一致，确保旧工程状态可以恢复。 */
enum ParameterId
{
    paramMix = 0,           // 次谐波生成量
    paramOutputDb,          // 总输出增益
    paramDetectorLevel,     // 检测输入增益
    paramSubOnly,           // 仅输出 SUB
    paramDryDb,             // 干声增益
    paramStereoCross,       // 左右 SUB 交叉量，原默认 0.3
    paramSmoothingMs,       // 输出、模式和交叉参数平滑时间

    paramDetectorHpFreq,    // 检测高通频率
    paramDetectorHpQ,       // 检测高通 Q
    paramDetectorLpFreq,    // 检测低通频率
    paramDetectorLpQ,       // 检测低通 Q
    paramTiltFreq,          // 低频倾斜频率
    paramTiltQ,             // 低频倾斜 Q
    paramTiltGainDb,        // 低频倾斜增益

    paramAttackMs,          // 包络起音
    paramReleaseMs,         // 包络释放
    paramSilenceThreshold,  // 静音与相位重置门限
    paramActiveThreshold,   // 允许测频的门限
    paramTriggerThreshold,  // 施密特触发相对门限
    paramMinFreq,           // 有效检测最低频率
    paramMaxFreq,           // 有效检测最高频率
    paramPitchSmoothingMs,  // 测频步进平滑
    paramInitialFreq,       // 启动后的初始振荡频率
    paramResetOnSilence,    // 静音后重新出现信号时重置相位

    paramTone1Ratio,        // 第一个振荡器相对检测频率的比例，原 1.0
    paramTone2Ratio,        // 第二个振荡器相对检测频率的比例，原 0.5
    paramTone1Level,        // 第一个振荡器电平
    paramTone2Level,        // 第二个振荡器电平

    paramOutputHpFreq,      // SUB 输出次声高通频率
    paramOutputHpQ,         // SUB 输出高通 Q
    paramCleanLpFreq,       // SUB 高频清理低通频率
    paramCleanLpQ,          // SUB 清理低通 Q

    paramSynthGainDb,       // 生成结果增益，原 2.8 倍约 +8.94 dB
    paramLimiterEnabled,    // 软拐点限幅开关
    paramLimitStart,        // 限幅开始电平
    paramLimitCeiling,      // 限幅趋近上限
    paramCompDepthDb,       // 随 SUB 量变化的平衡补偿深度
    paramCompFollow,        // 补偿对 SUB 量的跟随程度
    paramCompCurve,         // 补偿曲线指数，原 1.5

    paramCount
};

/** 参数归一化方式；频率和时间使用对数刻度。 */
enum class ParameterScale
{
    linear,
    logarithmic
};

/** 参数默认值与范围，界面、VST3 参数和状态序列化共用。 */
struct ParameterSpec
{
    const char* title;
    const char* units;
    float minimum;
    float maximum;
    float defaultValue;
    int stepCount;
    int decimals;
    bool percent;
    ParameterScale scale;
};

/** 返回指定参数的描述；非法 ID 会触发数组边界检查，调用前必须验证。 */
inline const ParameterSpec& parameterSpec (int index)
{
    static const std::array<ParameterSpec, paramCount> specs {{
        { "SUB Mix",            "",   0.0f,    1.0f,   0.4f,   0, 1, true,  ParameterScale::linear },
        { "SUB Output",         "dB", -24.0f,  12.0f,  0.0f,   0, 1, false, ParameterScale::linear },
        { "Detector Level",     "x",  0.0f,    4.0f,   0.6f,   0, 2, false, ParameterScale::linear },
        { "Sub Only",           "",   0.0f,    1.0f,   0.0f,   1, 0, false, ParameterScale::linear },

        { "Dry Level",          "dB", -60.0f,  12.0f,  0.0f,   0, 1, false, ParameterScale::linear },
        { "Stereo Cross",       "",   0.0f,    1.0f,   0.3f,   0, 1, true,  ParameterScale::linear },
        { "Output Smoothing",   "ms", 1.0f,    200.0f, 20.0f,  0, 1, false, ParameterScale::logarithmic },

        { "Detector HP Freq",   "Hz", 5.0f,    500.0f, 20.0f,  0, 1, false, ParameterScale::logarithmic },
        { "Detector HP Q",      "Q",  0.05f,   4.0f,   0.707f, 0, 3, false, ParameterScale::linear },
        { "Detector LP Freq",   "Hz", 40.0f,   1000.0f,120.0f, 0, 1, false, ParameterScale::logarithmic },
        { "Detector LP Q",      "Q",  0.05f,   4.0f,   0.707f, 0, 3, false, ParameterScale::linear },
        { "Tilt Freq",          "Hz", 20.0f,   500.0f, 60.0f,  0, 1, false, ParameterScale::logarithmic },
        { "Tilt Q",             "Q",  0.05f,   4.0f,   0.707f, 0, 3, false, ParameterScale::linear },
        { "Tilt Gain",          "dB", -24.0f,  24.0f,  6.0f,   0, 1, false, ParameterScale::linear },

        { "Envelope Attack",    "ms", 0.1f,    100.0f, 3.0f,   0, 2, false, ParameterScale::logarithmic },
        { "Envelope Release",   "ms", 5.0f,    1000.0f,80.0f,  0, 1, false, ParameterScale::logarithmic },
        { "Silence Threshold",  "",   0.0f,    0.01f,  0.0001f,0, 5, false, ParameterScale::linear },
        { "Active Threshold",   "",   0.0f,    0.01f,  0.00001f,0,5, false, ParameterScale::linear },
        { "Trigger Threshold",  "",   0.05f,   0.9f,   0.3f,   0, 2, false, ParameterScale::linear },
        { "Min Detect Freq",    "Hz", 20.0f,   120.0f, 35.0f,  0, 1, false, ParameterScale::logarithmic },
        { "Max Detect Freq",    "Hz", 60.0f,   300.0f, 140.0f, 0, 1, false, ParameterScale::logarithmic },
        { "Pitch Smoothing",    "ms", 1.0f,    250.0f, 25.0f,  0, 1, false, ParameterScale::logarithmic },
        { "Initial Freq",       "Hz", 20.0f,   200.0f, 60.0f,  0, 1, false, ParameterScale::logarithmic },
        { "Reset On Silence",   "",   0.0f,    1.0f,   1.0f,   1, 0, false, ParameterScale::linear },

        { "Tone 1 Ratio",       "x",  0.125f,  4.0f,   1.0f,   0, 3, false, ParameterScale::linear },
        { "Tone 2 Ratio",       "x",  0.125f,  4.0f,   0.5f,   0, 3, false, ParameterScale::linear },
        { "Tone 1 Level",       "x",  0.0f,    2.0f,   1.0f,   0, 3, false, ParameterScale::linear },
        { "Tone 2 Level",       "x",  0.0f,    2.0f,   1.0f,   0, 3, false, ParameterScale::linear },

        { "Output HP Freq",     "Hz", 5.0f,    500.0f, 22.0f,  0, 1, false, ParameterScale::logarithmic },
        { "Output HP Q",        "Q",  0.05f,   4.0f,   0.707f, 0, 3, false, ParameterScale::linear },
        { "Clean LP Freq",      "Hz", 30.0f,   1000.0f,60.0f,  0, 1, false, ParameterScale::logarithmic },
        { "Clean LP Q",         "Q",  0.05f,   4.0f,   1.0f,   0, 3, false, ParameterScale::linear },

        { "Synth Gain",         "dB", -24.0f,  24.0f,  8.943f,0, 2, false, ParameterScale::linear },
        { "Limiter",            "",   0.0f,    1.0f,   1.0f,   1, 0, false, ParameterScale::linear },
        { "Limit Start",        "",   0.05f,   1.5f,   0.8f,   0, 3, false, ParameterScale::linear },
        { "Limit Ceiling",      "",   0.1f,    2.0f,   1.0f,   0, 3, false, ParameterScale::linear },
        { "Comp Depth",         "dB", 0.0f,    12.0f,  2.6f,   0, 2, false, ParameterScale::linear },
        { "Comp Follow",        "",   0.0f,    1.0f,   1.0f,   0, 1, true,  ParameterScale::linear },
        { "Comp Curve",         "",   0.25f,   4.0f,   1.5f,   0, 2, false, ParameterScale::linear },
    }};
    return specs[static_cast<std::size_t> (index)];
}

/** 将数值限制在指定区间，避免依赖与 Windows 宏冲突的 std::min。 */
inline float clampFloat (float value, float low, float high) noexcept
{
    if (std::isnan (value))
        return low;
    return value < low ? low : (value > high ? high : value);
}

/** dB 转线性增益。 */
inline float decibelsToGain (float db) noexcept
{
    return std::pow (10.0f, db * 0.05f);
}

/** 普通参数值转归一化值，对数参数使用 min/max 之间的几何刻度。 */
inline float parameterToNormalized (int index, float plain) noexcept
{
    const auto& spec = parameterSpec (index);
    plain = clampFloat (plain, spec.minimum, spec.maximum);
    if (spec.scale == ParameterScale::logarithmic && spec.minimum > 0.0f)
    {
        const auto ratio = std::log (plain / spec.minimum)
                           / std::log (spec.maximum / spec.minimum);
        return static_cast<float> (clampFloat (ratio, 0.0f, 1.0f));
    }
    return (plain - spec.minimum) / (spec.maximum - spec.minimum);
}

/** 归一化值转普通参数值。 */
inline float parameterFromNormalized (int index, double normalized) noexcept
{
    const auto& spec = parameterSpec (index);
    if (! std::isfinite (normalized))
        normalized = 0.0;
    normalized = normalized < 0.0 ? 0.0 : (normalized > 1.0 ? 1.0 : normalized);
    if (spec.scale == ParameterScale::logarithmic && spec.minimum > 0.0f)
    {
        return static_cast<float> (
            static_cast<double> (spec.minimum)
            * std::pow (static_cast<double> (spec.maximum) / spec.minimum, normalized));
    }
    return spec.minimum + static_cast<float> (
        normalized * (spec.maximum - spec.minimum));
}

class SubHarmonicDsp
{
public:
    using ParameterValues = std::array<float, paramCount>;

    /** 按采样率清空所有历史状态；参数系数在首个音频块更新。 */
    void prepare (double sampleRate)
    {
        currentSampleRate = sampleRate > 1.0 ? sampleRate : 48000.0;
        filtersDirty = true;

        for (int channel = 0; channel < 2; ++channel)
        {
            const auto index = static_cast<std::size_t> (channel);
            subCleanState[index].fill (0.0f);
            subHighpassState[index].fill (0.0f);
            subLowpassState1[index].fill (0.0f);
            subTiltState[index].fill (0.0f);
            subOutputHighpassState[index].fill (0.0f);
            subEnvelope[index] = 0.0f;
            subPhase[index] = 0.0f;
            subPhase2[index] = 0.0f;
            subPhaseStep[index] = initialPhaseStep;
            subSchmittArmed[index] = false;
            subSilent[index] = true;
            subSampleCounter[index] = 0;
            subLastCrossing[index] = 0;
        }

        balanceGain = 1.0f;
        modeBlend = 0.0f;
        smoothedOutputGain = 1.0f;
        smoothedDryGain = 1.0f;
        smoothedMix = 0.4f;
        smoothedCross = 0.3f;
        firstBlock = true;
    }

    /**
     * 处理一个立体声块。parameters 必须包含 paramCount 个普通数值。
     * 输入和输出允许指向同一缓冲区；每个样本都会先保存原输入。
     */
    void process (const float* inputLeft, const float* inputRight,
                  float* outputLeft, float* outputRight, int numSamples,
                  const float* parameters) noexcept
    {
        if (numSamples <= 0 || outputLeft == nullptr || outputRight == nullptr
            || parameters == nullptr)
            return;

        ParameterValues p {};
        for (int index = 0; index < paramCount; ++index)
        {
            const auto& spec = parameterSpec (index);
            p[static_cast<std::size_t> (index)] =
                clampFloat (parameters[index], spec.minimum, spec.maximum);
        }

        updateCoefficients (p);

        const auto outputTarget = decibelsToGain (p[paramOutputDb]);
        const auto dryTarget = outputTarget * decibelsToGain (p[paramDryDb]);
        const auto synthGainTarget = decibelsToGain (p[paramSynthGainDb]);
        const auto modeTarget = p[paramSubOnly] >= 0.5f ? 1.0f : 0.0f;
        const auto follow = p[paramCompFollow];
        const auto depth = p[paramCompDepthDb] * follow
                           * std::pow (p[paramMix], p[paramCompCurve]);
        const auto balanceTarget = decibelsToGain (-depth);

        if (firstBlock)
        {
            balanceGain = balanceTarget;
            modeBlend = modeTarget;
            smoothedOutputGain = outputTarget;
            smoothedDryGain = dryTarget;
            smoothedMix = p[paramMix];
            smoothedCross = p[paramStereoCross];
            smoothedSynthGain = synthGainTarget;
            for (int channel = 0; channel < 2; ++channel)
                subPhaseStep[static_cast<std::size_t> (channel)] =
                    phaseStepForFrequency (p[paramInitialFreq]);
            firstBlock = false;
        }

        for (int sample = 0; sample < numSamples; ++sample)
        {
            const auto position = static_cast<std::size_t> (sample);
            const auto dryLeft = inputLeft != nullptr ? inputLeft[position] : 0.0f;
            const auto dryRight = inputRight != nullptr ? inputRight[position] : 0.0f;

            balanceGain += outputSmoothingCoefficient * (balanceTarget - balanceGain);
            modeBlend += outputSmoothingCoefficient * (modeTarget - modeBlend);
            smoothedOutputGain += outputSmoothingCoefficient
                                  * (outputTarget - smoothedOutputGain);
            smoothedDryGain += outputSmoothingCoefficient * (dryTarget - smoothedDryGain);
            smoothedMix += outputSmoothingCoefficient * (p[paramMix] - smoothedMix);
            smoothedCross += outputSmoothingCoefficient
                             * (p[paramStereoCross] - smoothedCross);
            smoothedSynthGain += outputSmoothingCoefficient
                                 * (synthGainTarget - smoothedSynthGain);

            float generatedLeft = 0.0f;
            float generatedRight = 0.0f;
            processSubharmonic (dryLeft, dryRight, p, generatedLeft, generatedRight);

            generatedLeft *= balanceGain * smoothedOutputGain;
            generatedRight *= balanceGain * smoothedOutputGain;

            const auto dryGain = (1.0f - modeBlend) * smoothedDryGain;
            const auto cross = smoothedCross;
            const auto direct = 1.0f - cross;
            outputLeft[position] = dryLeft * dryGain
                                   + direct * generatedLeft + cross * generatedRight;
            outputRight[position] = dryRight * dryGain
                                    + cross * generatedLeft + direct * generatedRight;
        }

        appliedParameters = p;
    }

private:
    struct FilterCoefficients
    {
        float b0 = 1.0f;
        float b1 = 0.0f;
        float b2 = 0.0f;
        float a1 = 0.0f;
        float a2 = 0.0f;
    };

    /** 仅在对应参数变化时重建滤波器，并更新时间相关系数。 */
    void updateCoefficients (const ParameterValues& p) noexcept
    {
        const auto changed = [&p, this] (int id)
        {
            return filtersDirty || p[static_cast<std::size_t> (id)]
                                      != appliedParameters[static_cast<std::size_t> (id)];
        };

        if (changed (paramDetectorHpFreq) || changed (paramDetectorHpQ))
            subHighpassDesign = designHighpass (p[paramDetectorHpFreq],
                                                p[paramDetectorHpQ]);
        if (changed (paramDetectorLpFreq) || changed (paramDetectorLpQ))
            subLowpassDesign = designLowpass (p[paramDetectorLpFreq],
                                              p[paramDetectorLpQ]);
        if (changed (paramTiltFreq) || changed (paramTiltQ) || changed (paramTiltGainDb))
            subTiltDesign = designLowShelf (p[paramTiltFreq], p[paramTiltQ],
                                            p[paramTiltGainDb]);
        if (changed (paramOutputHpFreq) || changed (paramOutputHpQ))
            subOutputHighpassDesign = designHighpass (p[paramOutputHpFreq],
                                                      p[paramOutputHpQ]);
        if (changed (paramCleanLpFreq) || changed (paramCleanLpQ))
            subCleanDesign = designLowpass (p[paramCleanLpFreq], p[paramCleanLpQ]);

        outputSmoothingCoefficient = timeCoefficient (p[paramSmoothingMs], false);
        subStepSmoothing = timeCoefficient (p[paramPitchSmoothingMs], false);
        subEnvelopeCoefficient = timeCoefficient (p[paramAttackMs], false);
        subReleaseCoefficient = timeCoefficient (p[paramReleaseMs], true);
        filtersDirty = false;
    }

    /** 毫秒时间转一阶系数；release 为每样本保留比例。 */
    float timeCoefficient (float milliseconds, bool release) const noexcept
    {
        const auto seconds = static_cast<double> (milliseconds) * 0.001;
        if (release)
            return static_cast<float> (std::exp (-1.0 / (currentSampleRate * seconds)));
        return static_cast<float> (1.0 - std::exp (-1.0 / (currentSampleRate * seconds)));
    }

    /** 输入频率转原测频算法使用的相位步进。 */
    float phaseStepForFrequency (float frequency) const noexcept
    {
        return static_cast<float> (3.14159265358979323846
                                   * static_cast<double> (frequency) / currentSampleRate);
    }

    /** 运行两个声道的次谐波生成链。 */
    void processSubharmonic (float inputLeft, float inputRight,
                             const ParameterValues& p,
                             float& outputLeft, float& outputRight) noexcept
    {
        outputLeft = processSubChannel (0, inputLeft, p);
        outputRight = processSubChannel (1, inputRight, p);
    }

    /** 处理单个声道；滤波器状态与施密特测频逻辑保持原始结构。 */
    float processSubChannel (int channel, float input,
                             const ParameterValues& p) noexcept
    {
        const auto index = static_cast<std::size_t> (channel);
        const auto detectorInput = input * p[paramDetectorLevel];
        const auto band = runFilter (
            subTiltDesign, subTiltState[index].data(),
            runFilter (subLowpassDesign, subLowpassState1[index].data(),
                       runFilter (subHighpassDesign, subHighpassState[index].data(),
                                  detectorInput)));

        const auto magnitude = std::abs (band);
        subEnvelope[index] = magnitude > subEnvelope[index]
                                 ? subEnvelope[index]
                                       + subEnvelopeCoefficient
                                             * (magnitude - subEnvelope[index])
                                 : subEnvelope[index] * subReleaseCoefficient;
        const auto level = subEnvelope[index];

        if (level < p[paramSilenceThreshold])
        {
            subSilent[index] = true;
        }
        else if (subSilent[index])
        {
            subSilent[index] = false;
            if (p[paramResetOnSilence] >= 0.5f)
            {
                subPhase[index] = 1.5707963267948966f;
                subPhase2[index] = 1.5707963267948966f;
            }
        }

        const auto threshold = p[paramTriggerThreshold] * level;
        ++subSampleCounter[index];
        if (level > p[paramActiveThreshold])
        {
            if (subSchmittArmed[index] && band > threshold)
            {
                subSchmittArmed[index] = false;
                const auto interval = subSampleCounter[index] - subLastCrossing[index];
                subLastCrossing[index] = subSampleCounter[index];
                if (interval >= 2)
                {
                    const auto candidate = static_cast<float> (
                        currentSampleRate / static_cast<double> (interval));
                    const auto low = p[paramMinFreq] < p[paramMaxFreq]
                                         ? p[paramMinFreq] : p[paramMaxFreq];
                    const auto high = p[paramMinFreq] < p[paramMaxFreq]
                                          ? p[paramMaxFreq] : p[paramMinFreq];
                    if (candidate > low && candidate < high)
                    {
                        const auto targetStep = static_cast<float> (
                            3.14159265358979323846) / static_cast<float> (interval);
                        subPhaseStep[index] += subStepSmoothing
                                               * (targetStep - subPhaseStep[index]);
                    }
                }
            }
            else if (band < -threshold)
            {
                subSchmittArmed[index] = true;
            }
        }

        subPhase[index] = wrapPhase (
            subPhase[index] + subPhaseStep[index] * p[paramTone1Ratio]);
        subPhase2[index] = wrapPhase (
            subPhase2[index] + subPhaseStep[index] * p[paramTone2Ratio]);

        const auto tone = std::sin (subPhase[index]) * p[paramTone1Level]
                          + std::sin (subPhase2[index]) * p[paramTone2Level];
        auto generated = runFilter (subOutputHighpassDesign,
                                    subOutputHighpassState[index].data(),
                                    tone * level * smoothedMix);
        generated = runFilter (subCleanDesign, subCleanState[index].data(), generated);
        generated *= smoothedSynthGain;
        return softLimit (generated, p[paramLimiterEnabled] >= 0.5f,
                          p[paramLimitStart], p[paramLimitCeiling]);
    }

    /** RBJ 二阶高通；频率范围由参数表限制在采样率之内。 */
    FilterCoefficients designHighpass (float frequency, float q) const
    {
        FilterCoefficients result;
        const auto w0 = 2.0 * 3.14159265358979323846
                        * static_cast<double> (frequency) / currentSampleRate;
        const auto cosw = std::cos (w0);
        const auto alpha = std::sin (w0) / (2.0 * static_cast<double> (q));
        const auto a0 = 1.0 + alpha;
        result.b0 = static_cast<float> ((1.0 + cosw) * 0.5 / a0);
        result.b1 = static_cast<float> (-(1.0 + cosw) / a0);
        result.b2 = static_cast<float> ((1.0 + cosw) * 0.5 / a0);
        result.a1 = static_cast<float> (-2.0 * cosw / a0);
        result.a2 = static_cast<float> ((1.0 - alpha) / a0);
        return result;
    }

    /** RBJ 二阶低通。 */
    FilterCoefficients designLowpass (float frequency, float q) const
    {
        FilterCoefficients result;
        const auto w0 = 2.0 * 3.14159265358979323846
                        * static_cast<double> (frequency) / currentSampleRate;
        const auto cosw = std::cos (w0);
        const auto alpha = std::sin (w0) / (2.0 * static_cast<double> (q));
        const auto a0 = 1.0 + alpha;
        result.b0 = static_cast<float> ((1.0 - cosw) * 0.5 / a0);
        result.b1 = static_cast<float> ((1.0 - cosw) / a0);
        result.b2 = static_cast<float> ((1.0 - cosw) * 0.5 / a0);
        result.a1 = static_cast<float> (-2.0 * cosw / a0);
        result.a2 = static_cast<float> ((1.0 - alpha) / a0);
        return result;
    }

    /** RBJ 低架滤波器，Q 与增益均可调。 */
    FilterCoefficients designLowShelf (float frequency, float q, float gainDb) const
    {
        FilterCoefficients result;
        const auto a = std::pow (10.0, static_cast<double> (gainDb) / 40.0);
        const auto w0 = 2.0 * 3.14159265358979323846
                        * static_cast<double> (frequency) / currentSampleRate;
        const auto cosw = std::cos (w0);
        const auto alpha = std::sin (w0) / (2.0 * static_cast<double> (q));
        const auto twoSqrtAAlpha = 2.0 * std::sqrt (a) * alpha;
        const auto a0 = (a + 1.0) + (a - 1.0) * cosw + twoSqrtAAlpha;
        result.b0 = static_cast<float> (
            a * ((a + 1.0) - (a - 1.0) * cosw + twoSqrtAAlpha) / a0);
        result.b1 = static_cast<float> (
            2.0 * a * ((a - 1.0) - (a + 1.0) * cosw) / a0);
        result.b2 = static_cast<float> (
            a * ((a + 1.0) - (a - 1.0) * cosw - twoSqrtAAlpha) / a0);
        result.a1 = static_cast<float> (
            -2.0 * ((a - 1.0) + (a + 1.0) * cosw) / a0);
        result.a2 = static_cast<float> (
            ((a + 1.0) + (a - 1.0) * cosw - twoSqrtAAlpha) / a0);
        return result;
    }

    /** 运行单个双二阶滤波器，state 保存两个延迟样本。 */
    static float runFilter (const FilterCoefficients& coefficients,
                            float* state, float input) noexcept
    {
        const auto output = coefficients.b0 * input + state[0];
        state[0] = coefficients.b1 * input - coefficients.a1 * output + state[1];
        state[1] = coefficients.b2 * input - coefficients.a2 * output;
        return output;
    }

    /** 将任意有限相位折回 [0, 2π)，避免高倍频比下浮点持续增长。 */
    static float wrapPhase (float phase) noexcept
    {
        constexpr auto twoPi = 6.28318530717958647692f;
        if (! std::isfinite (phase))
            return 0.0f;
        phase = std::fmod (phase, twoPi);
        return phase < 0.0f ? phase + twoPi : phase;
    }

    /** 可开关、可设置起点和上限的指数软拐点限幅。 */
    static float softLimit (float value, bool enabled, float start,
                            float ceiling) noexcept
    {
        if (! enabled)
            return value;

        ceiling = ceiling < 0.01f ? 0.01f : ceiling;
        start = start < 0.001f ? 0.001f : start;
        const auto magnitude = std::abs (value);
        if (magnitude <= start)
            return value;

        float compressed = ceiling;
        if (ceiling > start)
        {
            const auto headroom = ceiling - start;
            compressed = start + headroom
                * (1.0f - std::exp (-(magnitude - start) / headroom));
        }
        else
        {
            // 上限低于起点时仍保持连续，输出从起点向更低的上限回落。
            const auto decay = start * 0.25f;
            compressed = ceiling + (start - ceiling)
                * std::exp (-(magnitude - start) / decay);
        }
        return value < 0.0f ? -compressed : compressed;
    }

    double currentSampleRate = 48000.0;
    float initialPhaseStep = 3.14159265358979323846f * 60.0f / 48000.0f;

    FilterCoefficients subHighpassDesign;
    FilterCoefficients subLowpassDesign;
    FilterCoefficients subTiltDesign;
    FilterCoefficients subOutputHighpassDesign;
    FilterCoefficients subCleanDesign;

    std::array<std::array<float, 2>, 2> subCleanState {};
    std::array<std::array<float, 2>, 2> subHighpassState {};
    std::array<std::array<float, 2>, 2> subLowpassState1 {};
    std::array<std::array<float, 2>, 2> subTiltState {};
    std::array<std::array<float, 2>, 2> subOutputHighpassState {};

    std::array<float, 2> subEnvelope {};
    std::array<float, 2> subPhase {};
    std::array<float, 2> subPhase2 {};
    std::array<float, 2> subPhaseStep {};
    std::array<bool, 2> subSchmittArmed {};
    std::array<bool, 2> subSilent {};
    std::array<std::int64_t, 2> subSampleCounter {};
    std::array<std::int64_t, 2> subLastCrossing {};

    ParameterValues appliedParameters {};
    bool filtersDirty = true;

    float subStepSmoothing = 0.0f;
    float subEnvelopeCoefficient = 0.0f;
    float subReleaseCoefficient = 0.0f;
    float outputSmoothingCoefficient = 0.0f;
    float balanceGain = 1.0f;
    float modeBlend = 0.0f;
    float smoothedOutputGain = 1.0f;
    float smoothedDryGain = 1.0f;
    float smoothedMix = 0.4f;
    float smoothedCross = 0.3f;
    float smoothedSynthGain = 1.0f;
    bool firstBlock = true;
};

} // namespace subharmonic
} // namespace minimixer
