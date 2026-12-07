#pragma once

// ==============================================================================
// SpatialMixer 双耳渲染器（实测 HRIR 卷积版本）
//
// 每个虚拟音箱是一个单声道点声源：
//   1) 与 SADIE II D1（Neumann KU100）实测 HRIR（256 抽头、48 kHz，水平面 360°）卷积；
//   2) HRIR 已做最小相位化，因此 ITD 由 Woodworth 球头模型单独补在时域上；
//   3) ITD / 头影衰减 / 远耳低通旋钮在实测数据之上做额外缩放。
// 数据来源与署名见 HrtfData.h。
// ==============================================================================

#include "HrtfData.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace minimixer
{
namespace spatial
{

constexpr int kSpeakerCount = 8;

struct SpeakerDefinition
{
    const wchar_t* name;
    const wchar_t* shortName;
    float azimuthDegrees;   // 正值表示右侧
    bool lowFrequency;      // LFE：不做双耳定位，低频等量送入双耳
};

inline const std::array<SpeakerDefinition, kSpeakerCount>& speakerLayout()
{
    static const std::array<SpeakerDefinition, kSpeakerCount> layout {{
        { L"前左", L"L",   -30.0f, false },
        { L"前右", L"R",    30.0f, false },
        { L"中置", L"C",     0.0f, false },
        { L"低频", L"LFE",   0.0f, true  },
        { L"侧左", L"Ls", -110.0f, false },
        { L"侧右", L"Rs",  110.0f, false },
        { L"后左", L"Lb", -150.0f, false },
        { L"后右", L"Rb",  150.0f, false },
    }};
    return layout;
}

class BinauralDecoder
{
public:
    void prepare (double sampleRate)
    {
        currentSampleRate = sampleRate > 1.0 ? sampleRate : 48000.0;
        const auto ratio = currentSampleRate / static_cast<double> (kHrirSampleRate);
        tapCount = std::max (8, static_cast<int> (std::lround (kHrirTaps * ratio)));
        maximumItd = std::max (1, static_cast<int> (std::lround (currentSampleRate * 0.0008)));
        itdSize = 2 * maximumItd + 4;

        for (int speaker = 0; speaker < kSpeakerCount; ++speaker)
        {
            const auto index = static_cast<std::size_t> (speaker);
            histories[index].assign (static_cast<std::size_t> (tapCount), 0.0f);
            historyIndices[index] = 0;
            itdLeft[index].assign (static_cast<std::size_t> (itdSize), 0.0f);
            itdRight[index].assign (static_cast<std::size_t> (itdSize), 0.0f);
            itdIndices[index] = 0;
        }

        highpassInput1.fill (0.0f);
        highpassOutput1.fill (0.0f);
        highpassInput2.fill (0.0f);
        highpassOutput2.fill (0.0f);
        lowpassState.fill (0.0f);
        lowpassState2.fill (0.0f);
        farLowpassState.fill (0.0f);
        std::fill (&shelfState[0][0], &shelfState[0][0] + 4, 0.0f);
        std::fill (&peakState[0][0], &peakState[0][0] + 4, 0.0f);

        // 杜比低音管理：所有主声道 80 Hz 高通（12 dB/oct），LFE 声道 120 Hz 低通。
        highpassCoefficient = static_cast<float> (
            1.0 / (1.0 + 2.0 * 3.14159265358979323846 * crossoverHz / currentSampleRate));

        itdScales.fill (1.0f);
        shadowScales.fill (1.0f);
        lowpassScales.fill (1.0f);
        panValues.fill (0.0f);
        widthValues.fill (1.0f);
        for (int speaker = 0; speaker < kSpeakerCount; ++speaker)
            updateSpeaker (speaker);

        // 实测 HRIR 的脉冲峰值落在 ~115 抽头处（约 2.4 ms），这是真实存在的
        // 前导延迟；取各声道最小值上报给宿主，同时用于直达声的延时对齐。
        hrirLatencySamples = 0;
        auto firstSpeaker = true;
        for (int speaker = 0; speaker < kSpeakerCount; ++speaker)
        {
            const auto& fir = configs[static_cast<std::size_t> (speaker)].firLeft;
            if (fir.empty())
                continue;
            float peak = 0.0f;
            int peakIndex = 0;
            for (std::size_t tap = 0; tap < fir.size(); ++tap)
            {
                const auto magnitude = std::abs (fir[tap]);
                if (magnitude > peak)
                {
                    peak = magnitude;
                    peakIndex = static_cast<int> (tap);
                }
            }
            if (firstSpeaker || peakIndex < hrirLatencySamples)
                hrirLatencySamples = peakIndex;
            firstSpeaker = false;
        }
    }

    /** 实测 HRIR 的前导延迟（脉冲峰值位置），需上报给宿主做延迟补偿。 */
    int latencySamples() const noexcept { return hrirLatencySamples; }

    /** 低频补偿量：缩放 LFE 增益（0 = 无，1 = 默认，2 = 加倍）。 */
    void setBassGain (float scale)
    {
        bassScale = std::clamp (scale, 0.0f, 2.0f);
        for (int speaker = 0; speaker < kSpeakerCount; ++speaker)
            if (speakerLayout()[static_cast<std::size_t> (speaker)].lowFrequency)
                updateSpeaker (speaker);
    }

    /** 主声道高通分频点（Hz，杜比低音管理）。 */
    void setCrossover (float hertz)
    {
        crossoverHz = std::clamp (hertz, 20.0f, 400.0f);
        highpassCoefficient = static_cast<float> (
            1.0 / (1.0 + 2.0 * 3.14159265358979323846 * crossoverHz / currentSampleRate));
    }

    /** LFE 声道低通截止频率（Hz）。 */
    void setLfeCutoff (float hertz)
    {
        lfeCutoffHz = std::clamp (hertz, 40.0f, 400.0f);
        for (int speaker = 0; speaker < kSpeakerCount; ++speaker)
            if (speakerLayout()[static_cast<std::size_t> (speaker)].lowFrequency)
                updateSpeaker (speaker);
    }

    /** 总线输出电平（1 = 不改变）。 */
    void setOutputLevel (float gain)
    {
        outputLevel = std::clamp (gain, 0.0f, 4.0f);
    }

    /** 立体声低频量感：缩放并入前左 / 前右的低音总线。 */
    void setStereoBassGain (float gain)
    {
        stereoBassScale = std::clamp (gain, 0.0f, 2.0f);
    }

    /** 总线音色：高频高架（2.5 kHz，Q 0.707）与 250 Hz 钟形各自的增益（dB）。 */
    void setTone (float shelfDb, float peakDb)
    {
        shelfDesign = designFilter (shelfDb, 2500.0f, 0.707f, true);
        peakDesign = designFilter (peakDb, 250.0f, 1.0f, false);
        toneActive = std::abs (shelfDb) > 0.05f || std::abs (peakDb) > 0.05f;
        std::fill (&shelfState[0][0], &shelfState[0][0] + 4, 0.0f);
        std::fill (&peakState[0][0], &peakState[0][0] + 4, 0.0f);
    }

    /**
     * 每个虚拟音箱的双耳参数：
     * itd / shadow / lowpass 为 0~2 的强度（0 = 关闭，1 = 默认，2 = 加倍）；
     * pan 为 -1~1，把音箱方位左右移动最多 ±45°；
     * stereoWidth 为 0~2，缩放音箱相对中线的方位（0 = 靠中，1 = 原始，2 = 更靠外）。
     */
    void setSpeakerParameters (int speaker, float itdScale, float shadowScale, float lowpassScale,
                               float pan, float stereoWidth)
    {
        if (speaker < 0 || speaker >= kSpeakerCount)
            return;
        const auto index = static_cast<std::size_t> (speaker);
        itdScales[index] = std::clamp (itdScale, 0.0f, 2.0f);
        shadowScales[index] = std::clamp (shadowScale, 0.0f, 2.0f);
        lowpassScales[index] = std::clamp (lowpassScale, 0.0f, 2.0f);
        panValues[index] = std::clamp (pan, -1.0f, 1.0f);
        widthValues[index] = std::clamp (stereoWidth, 0.0f, 2.0f);
        updateSpeaker (speaker);
    }

    void process (const std::array<const float*, kSpeakerCount>& left,
                  const std::array<const float*, kSpeakerCount>& right,
                  float* outputLeft, float* outputRight, int numSamples)
    {
        if (outputLeft == nullptr || outputRight == nullptr || numSamples <= 0)
            return;
        std::fill (outputLeft, outputLeft + numSamples, 0.0f);
        std::fill (outputRight, outputRight + numSamples, 0.0f);
        if (tapCount <= 0)
            return;

        for (int sample = 0; sample < numSamples; ++sample)
        {
            // 第一遍：主声道高通并汇总低音总线（按左右分开），LFE 单独累计。
            float bassLeft = 0.0f;
            float bassRight = 0.0f;
            float lfeLeft = 0.0f;
            float lfeRight = 0.0f;
            std::array<float, kSpeakerCount> prepared {};
            for (int speaker = 0; speaker < kSpeakerCount; ++speaker)
            {
                const auto index = static_cast<std::size_t> (speaker);
                const auto* leftInput = left[index];
                const auto* rightInput = right[index];
                if (leftInput == nullptr && rightInput == nullptr)
                    continue;

                const auto mono = 0.5f * ((leftInput != nullptr ? leftInput[sample] : 0.0f)
                                          + (rightInput != nullptr ? rightInput[sample] : 0.0f));
                const auto& config = configs[index];

                if (config.lowFrequency)
                {
                    // LFE：120 Hz 二阶低通后平均分配到左右低音总线，
                    // 不再当作正前方单点声源（那是低频过度集中的原因）。
                    auto& state = lowpassState[index];
                    state += config.lowpassCoefficient * (mono - state);
                    auto& state2 = lowpassState2[index];
                    state2 += config.lowpassCoefficient * (state - state2);
                    const auto low = state2 * bassScale;
                    lfeLeft += 0.5f * low;
                    lfeRight += 0.5f * low;
                    prepared[index] = 0.0f;
                    continue;
                }

                auto value = mono;
                if (config.highpass)
                {
                    auto& input1 = highpassInput1[index];
                    auto& output1 = highpassOutput1[index];
                    const auto filtered1 = highpassCoefficient * (output1 + value - input1);
                    input1 = value;
                    output1 = filtered1;

                    auto& input2 = highpassInput2[index];
                    auto& output2 = highpassOutput2[index];
                    const auto filtered2 = highpassCoefficient * (output2 + filtered1 - input2);
                    input2 = filtered1;
                    output2 = filtered2;

                    const auto removed = mono - filtered2;
                    if (config.bassSide < 0)
                        bassLeft += removed;
                    else if (config.bassSide > 0)
                        bassRight += removed;
                    // 中置（bassSide == 0）截掉的低频直接丢弃，不参与低音重定向。
                    value = filtered2;
                }
                prepared[index] = value;
            }

            // 低音总线交给前左 / 前右两只虚拟音箱，保留左右差异，
            // 避免所有低频挤在正中间（单点超低）造成“过度集中”。
            prepared[0] += bassLeft * stereoBassScale + lfeLeft;
            if (kSpeakerCount > 1)
                prepared[1] += bassRight * stereoBassScale + lfeRight;

            float sumLeft = 0.0f;
            float sumRight = 0.0f;
            for (int speaker = 0; speaker < kSpeakerCount; ++speaker)
            {
                const auto index = static_cast<std::size_t> (speaker);
                const auto& config = configs[index];
                if (config.lowFrequency)
                    continue;
                auto value = prepared[index];

                // 写入卷积历史并计算两耳 FIR 输出。
                auto& history = histories[index];
                auto& historyIndex = historyIndices[index];
                history[static_cast<std::size_t> (historyIndex)]
                    = value;
                auto position = historyIndex;
                float earLeft = 0.0f;
                float earRight = 0.0f;
                for (int tap = 0; tap < tapCount; ++tap)
                {
                    const auto tapValue = history[static_cast<std::size_t> (position)];
                    earLeft += config.firLeft[static_cast<std::size_t> (tap)] * tapValue;
                    earRight += config.firRight[static_cast<std::size_t> (tap)] * tapValue;
                    position = position == 0 ? tapCount - 1 : position - 1;
                }
                historyIndex = (historyIndex + 1) % tapCount;

                // 用延迟线补上 Woodworth ITD。
                auto& ringLeft = itdLeft[index];
                auto& ringRight = itdRight[index];
                auto& itdIndex = itdIndices[index];
                ringLeft[static_cast<std::size_t> (itdIndex)] = earLeft;
                ringRight[static_cast<std::size_t> (itdIndex)] = earRight;
                const auto readLeft = (itdIndex + itdSize - config.delayLeft) % itdSize;
                const auto readRight = (itdIndex + itdSize - config.delayRight) % itdSize;
                earLeft = ringLeft[static_cast<std::size_t> (readLeft)];
                earRight = ringRight[static_cast<std::size_t> (readRight)];
                itdIndex = (itdIndex + 1) % itdSize;

                // 远耳额外处理：头影衰减增益与低通。
                if (config.lowpassEnabled)
                {
                    auto& state = farLowpassState[index];
                    state += config.lowpassCoefficient * ((config.farIsLeft ? earLeft : earRight) - state);
                    if (config.farIsLeft)
                        earLeft = state;
                    else
                        earRight = state;
                }
                if (config.farIsLeft)
                    earLeft *= config.farEarGain;
                else
                    earRight *= config.farEarGain;

                sumLeft += earLeft * config.leftGain;
                sumRight += earRight * config.rightGain;
            }

            auto outLeft = sumLeft * outputLevel;
            auto outRight = sumRight * outputLevel;
            if (toneActive)
            {
                outLeft = runFilter (peakDesign, peakState[0], runFilter (shelfDesign, shelfState[0], outLeft));
                outRight = runFilter (peakDesign, peakState[1],
                                      runFilter (shelfDesign, shelfState[1], outRight));
            }
            outputLeft[sample] = outLeft;
            outputRight[sample] = outRight;
        }
    }

private:
    struct SpeakerConfig
    {
        std::vector<float> firLeft;
        std::vector<float> firRight;
        bool lowFrequency = false;
        bool highpass = false;
        /** 低音归属：-1 左、1 右、0 左右均分。 */
        int bassSide = 0;
        bool lowpassEnabled = false;
        bool farIsLeft = false;
        float lowpassCoefficient = 0.0f;
        float lowpassCoefficient2 = 0.0f;
        float farEarGain = 1.0f;
        float leftGain = 1.0f;
        float rightGain = 1.0f;
        int delayLeft = 0;
        int delayRight = 0;
    };

    // 总线电平、分频点、音色均由界面旋钮控制，默认值保持中性。
    struct FilterCoefficients
    {
        float b0 = 1.0f;
        float b1 = 0.0f;
        float b2 = 0.0f;
        float a1 = 0.0f;
        float a2 = 0.0f;
    };

    /** RBJ 高架 / 钟形滤波器；增益为 0 时退化为直通。 */
    FilterCoefficients designFilter (float gainDb, float frequency, float q, bool shelf) const
    {
        FilterCoefficients result;
        if (std::abs (gainDb) < 0.05f)
            return result;
        const auto a = std::pow (10.0, static_cast<double> (gainDb) / 40.0);
        const auto w0 = 2.0 * 3.14159265358979323846 * static_cast<double> (frequency)
                        / currentSampleRate;
        const auto cosw = std::cos (w0);
        const auto alpha = std::sin (w0) / (2.0 * static_cast<double> (q));
        double b0 = 0.0, b1 = 0.0, b2 = 0.0, a0 = 0.0, a1 = 0.0, a2 = 0.0;
        if (shelf)
        {
            const auto sqrtA = std::sqrt (a);
            b0 = a * ((a + 1.0) + (a - 1.0) * cosw + 2.0 * sqrtA * alpha);
            b1 = -2.0 * a * ((a - 1.0) + (a + 1.0) * cosw);
            b2 = a * ((a + 1.0) + (a - 1.0) * cosw - 2.0 * sqrtA * alpha);
            a0 = (a + 1.0) - (a - 1.0) * cosw + 2.0 * sqrtA * alpha;
            a1 = 2.0 * ((a - 1.0) - (a + 1.0) * cosw);
            a2 = (a + 1.0) - (a - 1.0) * cosw - 2.0 * sqrtA * alpha;
        }
        else
        {
            b0 = 1.0 + alpha * a;
            b1 = -2.0 * cosw;
            b2 = 1.0 - alpha * a;
            a0 = 1.0 + alpha / a;
            a1 = -2.0 * cosw;
            a2 = 1.0 - alpha / a;
        }
        result.b0 = static_cast<float> (b0 / a0);
        result.b1 = static_cast<float> (b1 / a0);
        result.b2 = static_cast<float> (b2 / a0);
        result.a1 = static_cast<float> (a1 / a0);
        result.a2 = static_cast<float> (a2 / a0);
        return result;
    }

    static float runFilter (const FilterCoefficients& coefficients, float* state, float input)
    {
        const auto output = coefficients.b0 * input + state[0];
        state[0] = coefficients.b1 * input - coefficients.a1 * output + state[1];
        state[1] = coefficients.b2 * input - coefficients.a2 * output;
        return output;
    }

    float onePoleCoefficient (double cutoff) const
    {
        const auto coefficient = 1.0 - std::exp (-2.0 * 3.14159265358979323846 * cutoff
                                                 / currentSampleRate);
        return static_cast<float> (std::clamp (coefficient, 0.0, 1.0));
    }

    /** 结合 Pan / Stereo 旋钮后的实际方位（度，正值为右）。 */
    float azimuthDegrees (std::size_t index) const
    {
        const auto& definition = speakerLayout()[index];
        const auto azimuth = definition.azimuthDegrees * widthValues[index]
                             + panValues[index] * 45.0f;
        return std::clamp (azimuth, -180.0f, 180.0f);
    }

    /** 按方位在 72 个实测方向之间做双线性插值，并按采样率重采样抽头。 */
    static void blendHrir (float azimuth, int taps, std::vector<float>& firLeft,
                           std::vector<float>& firRight)
    {
        auto wrapped = std::fmod (azimuth, 360.0f);
        if (wrapped < 0.0f)
            wrapped += 360.0f;
        const auto directionPosition = wrapped / 5.0f;
        auto directionA = static_cast<int> (directionPosition);
        if (directionA >= kHrirDirections)
            directionA = 0;
        const auto directionB = (directionA + 1) % kHrirDirections;
        const auto directionMix = static_cast<float> (
            directionPosition - std::floor (directionPosition));

        const auto step = static_cast<double> (kHrirTaps - 1) / std::max (taps - 1, 1);
        for (int tap = 0; tap < taps; ++tap)
        {
            const auto source = tap * step;
            const auto sourceIndex = std::min (static_cast<int> (source), kHrirTaps - 1);
            const auto nextIndex = std::min (sourceIndex + 1, kHrirTaps - 1);
            const auto sourceMix = static_cast<float> (source - sourceIndex);

            const auto readTap = [&] (int direction, int ear)
            {
                const auto valueA = static_cast<float> (kHrir[direction][ear][sourceIndex]);
                const auto valueB = static_cast<float> (kHrir[direction][ear][nextIndex]);
                return (valueA + (valueB - valueA) * sourceMix) / kHrirScale;
            };

            const auto leftA = readTap (directionA, 0);
            const auto leftB = readTap (directionB, 0);
            const auto rightA = readTap (directionA, 1);
            const auto rightB = readTap (directionB, 1);
            firLeft[static_cast<std::size_t> (tap)] = leftA + (leftB - leftA) * directionMix;
            firRight[static_cast<std::size_t> (tap)] = rightA + (rightB - rightA) * directionMix;
        }
    }

    void updateSpeaker (int speaker)
    {
        const auto index = static_cast<std::size_t> (speaker);
        const auto& definition = speakerLayout()[index];
        auto& config = configs[index];
        config = SpeakerConfig {};
        config.firLeft.assign (static_cast<std::size_t> (tapCount), 0.0f);
        config.firRight.assign (static_cast<std::size_t> (tapCount), 0.0f);
        config.leftGain = 1.0f;
        config.rightGain = 1.0f;

        if (definition.lowFrequency)
        {
            // LFE：120 Hz 低通（杜比 LFE 声道带宽），不做额外增益。
            blendHrir (0.0f, tapCount, config.firLeft, config.firRight);
            config.lowFrequency = true;
            config.lowpassCoefficient = onePoleCoefficient (lfeCutoffHz);
            config.lowpassCoefficient2 = config.lowpassCoefficient;
            config.leftGain = bassScale;
            config.rightGain = config.leftGain;
            return;
        }

        // 杜比低音管理：所有主声道统一高通，截掉的低频按左右并入前左 / 前右。
        config.highpass = true;
        config.bassSide = definition.azimuthDegrees < -5.0f
                              ? -1
                              : (definition.azimuthDegrees > 5.0f ? 1 : 0);

        const auto azimuth = azimuthDegrees (index);
        blendHrir (azimuth, tapCount, config.firLeft, config.firRight);

        const auto radians = azimuth * 3.14159265358979323846f / 180.0f;
        const auto sine = std::sin (radians);
        config.farIsLeft = sine > 0.0f; // 右前方的音箱，远耳是左耳

        // Woodworth 球头模型：ITD ∝ (θ + sin θ)。
        const auto theta = std::min (
            static_cast<double> (std::abs (azimuth)) * 3.14159265358979323846 / 180.0,
            1.57079632679489661923);
        const auto itdRatio = (theta + std::sin (theta)) / (1.57079632679489661923 + 1.0);
        const auto itdMagnitude = static_cast<int> (std::lround (
            maximumItd * itdRatio * itdScales[index]));
        if (sine > 0.0f)
            config.delayLeft = itdMagnitude;
        else
            config.delayRight = itdMagnitude;

        // 头影衰减旋钮：100% 为中性（不叠加衰减），超过 100% 才按比例加强，
        // 90° 时每 100% 约 3 dB。
        const auto shadowAmount = std::max (0.0f, shadowScales[index] - 1.0f);
        config.farEarGain = std::pow (
            10.0f, -3.0f * std::abs (sine) * shadowAmount / 20.0f);

        // 100% 及以下不再叠加额外低通（实测 HRIR 的远耳响应已经包含头影滤波），
        // 超过 100% 才开始按比例加低通，避免默认状态人声发闷、偏后。
        if (lowpassScales[index] > 1.001f && std::abs (sine) > 0.001f)
        {
            const auto cutoff = std::clamp (
                6000.0 * std::pow (2.0, 1.0 - lowpassScales[index]), 800.0, 16000.0);
            config.lowpassEnabled = true;
            config.lowpassCoefficient = onePoleCoefficient (cutoff);
        }
    }

    std::array<SpeakerConfig, kSpeakerCount> configs {};
    std::array<std::vector<float>, kSpeakerCount> histories;
    std::array<int, kSpeakerCount> historyIndices {};
    std::array<std::vector<float>, kSpeakerCount> itdLeft;
    std::array<std::vector<float>, kSpeakerCount> itdRight;
    std::array<int, kSpeakerCount> itdIndices {};
    std::array<float, kSpeakerCount> highpassInput1 {};
    std::array<float, kSpeakerCount> highpassOutput1 {};
    std::array<float, kSpeakerCount> highpassInput2 {};
    std::array<float, kSpeakerCount> highpassOutput2 {};
    std::array<float, kSpeakerCount> lowpassState {};
    std::array<float, kSpeakerCount> lowpassState2 {};
    std::array<float, kSpeakerCount> farLowpassState {};
    std::array<float, kSpeakerCount> itdScales {};
    std::array<float, kSpeakerCount> shadowScales {};
    std::array<float, kSpeakerCount> lowpassScales {};
    std::array<float, kSpeakerCount> panValues {};
    std::array<float, kSpeakerCount> widthValues {};
    FilterCoefficients shelfDesign;
    FilterCoefficients peakDesign;
    bool toneActive = false;
    float shelfState[2][2] {};
    float peakState[2][2] {};
    float crossoverHz = 80.0f;
    float lfeCutoffHz = 120.0f;
    float outputLevel = 1.0f;
    float stereoBassScale = 0.6f;
    int hrirLatencySamples = 0;
    double currentSampleRate = 48000.0;
    float highpassCoefficient = 1.0f;
    float bassScale = 1.0f;
    int maximumItd = 0;
    int itdSize = 0;
    int tapCount = 0;
};

} // namespace spatial
} // namespace minimixer
