#pragma once

// ==============================================================================
// SpatialMixer 双耳渲染器（实测 HRIR 卷积版本）
//
// 每个虚拟音箱是一个单声道点声源：
//   1) 与 SADIE II D1（Neumann KU100）实测 HRIR（256 抽头、48 kHz，水平面 360°）卷积；
//   2) HRIR 已做最小相位化，因此 ITD 由 Woodworth 球头模型单独补在时域上；
//   3) ITD / 头影衰减 / 远耳低通旋钮在实测数据之上做额外缩放；
//   4) 最终双耳总线共用一次前方平均场均衡，修正 HRIR 的固定频响染色。
// 数据来源与署名见 HrtfData.h。
// ==============================================================================

#include "HrtfData.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace minimixer
{
namespace spatial
{

constexpr int kSpeakerCount = 8;
/** 实际参与卷积的 HRIR 抽头数（48 kHz 基准）。最小相位化后能量几乎全部集中在
 *  前 144 抽头（截断掉的尾段能量低于 0.005%），因此没有必要跑满 256 抽头。 */
constexpr int kHrirActiveTaps = 144;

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
        tapCount = std::max (8, static_cast<int> (std::lround (kHrirActiveTaps * ratio)));
        maximumItd = std::max (1, static_cast<int> (std::lround (currentSampleRate * 0.0008)));
        itdSize = 2 * maximumItd + 4;

        // 实测 HRIR 的能量中心在 100 抽头之后（约 2 ms），直接卷积会把整条渲染链
        // 的延迟拉到 1.5 ms。这里用倒谱法把每个方向的 HRIR 转成最小相位：幅度谱完全
        // 不变，相位归零，能量集中到起始几个抽头；方位所需的双耳时间差继续由
        // Woodworth 模型在时域上单独补，因此定位线索不受影响。
        prepareMinimumPhaseHrir();

        for (int speaker = 0; speaker < kSpeakerCount; ++speaker)
        {
            const auto index = static_cast<std::size_t> (speaker);
            // 双倍长度历史：镜像写入后，最近 tapCount 个采样在内存中连续，
            // 卷积可以写成一段点积，编译器能够向量化。
            convHistories[index].assign (static_cast<std::size_t> (2 * tapCount), 0.0f);
            convPositions[index] = 0;
            speakerIdleSamples[index] = 0;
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
        for (auto& history : hrirEqHistories)
            history.fill (0.0f);
        hrirEqHistoryIndex = 0;
        prepareHrirEqualizer();

        // 杜比低音管理：所有主声道 80 Hz 高通（12 dB/oct），LFE 声道 120 Hz 低通。
        highpassCoefficient = static_cast<float> (
            1.0 / (1.0 + 2.0 * 3.14159265358979323846 * crossoverHz / currentSampleRate));

        // LFE 20 Hz 二阶高通：去掉直流与次声，避免低频超出振膜线性行程后听起来像过载。
        lfeHighpassDesign = designHighpass (20.0f, 0.707f);
        lfeHighpassState.fill (0.0f);

        // 次谐波生成器（Submarine 式）：检测只用于锁定相位步进，不参与音量判定。
        // 生成量完全由平滑后的低频包络决定，因此低频强弱变化会像 EQ 一样连续过渡。
        subHighpassDesign = designHighpass (20.0f, 0.707f);
        subLowpassDesign = designLowpass (120.0f, 0.707f);
        balanceCoefficient = static_cast<float> (
            1.0 - std::exp (-1.0 / (currentSampleRate * 0.02)));
        balanceGain = balanceTarget;
        // 检测倾斜：60 Hz 以下 +6 dB，越低越占权重，生成量更偏向真正的低频根基。
        subTiltDesign = designLowShelf (60.0f, 6.0f);
        subOutputHighpassDesign = designHighpass (22.0f, 0.707f);
        // 次低音清理：12 dB/oct 低通，拐点 60 Hz、Q 1。次低音本身只有几十赫兹，
        // 但限幅器的非线性会在它上面叠出一串更高的谐波，单独听就像沙沙的杂音；
        // 在 60 Hz 处切掉这些谐波后，SUB 只剩干净的正弦底音。
        subCleanDesign = designLowpass (60.0f, 1.0f);
        for (auto& state : subCleanState)
            state.fill (0.0f);
        subStepSmoothing = static_cast<float> (
            1.0 - std::exp (-1.0 / (currentSampleRate * 0.025)));
        subEnvelopeCoefficient = static_cast<float> (
            1.0 - std::exp (-1.0 / (currentSampleRate * 0.003)));
        subReleaseCoefficient = static_cast<float> (
            std::exp (-1.0 / (currentSampleRate * 0.08)));
        for (auto& state : subHighpassState)
            state.fill (0.0f);
        for (auto& state : subLowpassState1)
            state.fill (0.0f);
        for (auto& state : subTiltState)
            state.fill (0.0f);
        for (auto& state : subOutputHighpassState)
            state.fill (0.0f);
        subEnvelope.fill (0.0f);
        subPhase.fill (0.0f);
        subPhase2.fill (0.0f);
        subPhaseStep.fill (static_cast<float> (3.14159265358979323846 * 60.0 / currentSampleRate));
        subSchmittArmed.fill (false);
        subSilent.fill (true);
        subSampleCounter.fill (0);
        subLastCrossing.fill (0);

        itdScales.fill (1.0f);
        shadowScales.fill (1.0f);
        lowpassScales.fill (1.0f);
        panValues.fill (0.0f);
        widthValues.fill (1.0f);
        for (int speaker = 0; speaker < kSpeakerCount; ++speaker)
            updateSpeaker (speaker);

        // 上报延迟取所有声道 FIR 的能量重心，再加上固定线性相位均衡的群延迟。
        // 各方向的脉冲峰值位置并不一致（约 102~111 抽头），取最小值会让上报值
        // 比真实重心早约 5 个样本，导致宿主补偿和直达声对齐都偏短。
        double energySum = 0.0;
        double weightedSum = 0.0;
        for (int speaker = 0; speaker < kSpeakerCount; ++speaker)
        {
            const auto& config = configs[static_cast<std::size_t> (speaker)];
            for (const auto* fir : { &config.firLeft, &config.firRight })
            {
                for (std::size_t tap = 0; tap < fir->size(); ++tap)
                {
                    const auto value = static_cast<double> ((*fir)[tap]);
                    const auto energy = value * value;
                    energySum += energy;
                    weightedSum += energy * static_cast<double> (tap);
                }
            }
        }
        hrirLatencySamples = energySum > 0.0
                                 ? static_cast<int> (std::lround (weightedSum / energySum))
                                 : 0;
        hrirLatencySamples += hrirEqLatency;
    }

    /**
     * 上报给宿主的延迟：最小相位 HRIR 的能量重心虽在 2 个采样处，
     * 但这属于滤波器本身的群延迟特性，不是需要宿主补偿的额外延迟。
     * 因此直接报告 0，干湿路径在插件内部按 0 延迟对齐。
     */
    int latencySamples() const noexcept { return 0; }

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

    /** 次谐波混合量（0 = 关闭，1 = 全湿）。 */
    void setSubMix (float mix)
    {
        subMix = std::clamp (mix, 0.0f, 1.0f);
        // 补偿不是分档，而是 SUB 的连续函数：低 SUB 时几乎不动，随 SUB 增大逐渐加深。
        const auto depth = 2.6 * std::pow (static_cast<double> (subMix), 1.5);
        balanceTarget = static_cast<float> (std::pow (10.0, -depth / 20.0));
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

    /** 次低音生成开关：SUB 总线静音时关闭，省掉整条生成链。 */
    void setSubEnabled (bool enabled) noexcept
    {
        if (enabled == subEnabled)
            return;
        subEnabled = enabled;
        if (enabled)
            return;
        // 关掉时把状态清干净，重新打开时从零开始起振，不会从旧相位突然跳一下。
        subEnvelope.fill (0.0f);
        subSilent.fill (true);
        for (auto& state : subHighpassState)
            state.fill (0.0f);
        for (auto& state : subLowpassState1)
            state.fill (0.0f);
        for (auto& state : subTiltState)
            state.fill (0.0f);
        for (auto& state : subOutputHighpassState)
            state.fill (0.0f);
        for (auto& state : subCleanState)
            state.fill (0.0f);
    }

    /**
     * 渲染开关：inputMask 决定哪些音箱的输入参与，convolveMask 决定哪些音箱做卷积。
     * 默认全部开启。关闭的音箱会同时清空卷积历史与 ITD 延时线，
     * 重新开启时从零开始，不会残留旧样本造成爆音。
     */
    void setRenderMask (std::uint32_t inputs, std::uint32_t convolve)
    {
        if (inputs == inputMask && convolve == convolveMask)
            return;
        inputMask = inputs;
        convolveMask = convolve;

        for (int speaker = 0; speaker < kSpeakerCount; ++speaker)
        {
            if (((convolveMask >> speaker) & 1u) != 0)
                continue;
            const auto index = static_cast<std::size_t> (speaker);
            if (convHistories[index].empty())
                continue;
            std::fill (convHistories[index].begin(), convHistories[index].end(), 0.0f);
            convPositions[index] = 0;
            speakerIdleSamples[index] = 0;
            std::fill (itdLeft[index].begin(), itdLeft[index].end(), 0.0f);
            std::fill (itdRight[index].begin(), itdRight[index].end(), 0.0f);
            itdIndices[index] = 0;
            farLowpassState[index] = 0.0f;
        }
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

    /**
     * subInputLeft / subInputRight 为次谐波检测的取样源（插件原始输入）。
     * 传入时直接取输入信号生成次低音，不再经过渲染、均衡与音色链；
     * 传 nullptr 则退回旧的“从渲染输出提取”的行为。
     * subOutputLeft / subOutputRight 非空时，生成的次低音单独写入这两条缓冲，
     * 不再直接混进渲染输出，交给独立的总线插件链处理。
     */
    void process (const std::array<const float*, kSpeakerCount>& left,
                  const std::array<const float*, kSpeakerCount>& right,
                  float* outputLeft, float* outputRight, int numSamples,
                  const float* subInputLeft = nullptr, const float* subInputRight = nullptr,
                  float* subOutputLeft = nullptr, float* subOutputRight = nullptr)
    {
        if (outputLeft == nullptr || outputRight == nullptr || numSamples <= 0)
            return;
        std::fill (outputLeft, outputLeft + numSamples, 0.0f);
        std::fill (outputRight, outputRight + numSamples, 0.0f);
        if (tapCount <= 0)
            return;

        // 块级静音检测：输入整块为零、且尾音已经放完的音箱（空闲超过一个
        // HRIR 长度）直接跳过整块卷积，历史一并清零，恢复时不会带出旧样本。
        std::array<bool, kSpeakerCount> skipSpeaker {};
        for (int speaker = 0; speaker < kSpeakerCount; ++speaker)
        {
            const auto index = static_cast<std::size_t> (speaker);
            if (configs[index].lowFrequency || speaker < 2)
                continue; // 前左/前右还要承接低音总线与 LFE，不按输入判断

            bool active = false;
            const auto* leftInput = left[index];
            const auto* rightInput = right[index];
            for (int sample = 0; sample < numSamples && !active; ++sample)
                if ((leftInput != nullptr && leftInput[sample] != 0.0f)
                    || (rightInput != nullptr && rightInput[sample] != 0.0f))
                    active = true;

            if (active)
            {
                speakerIdleSamples[index] = 0;
                continue;
            }

            if (speakerIdleSamples[index] < tapCount)
                speakerIdleSamples[index] += numSamples;
            if (speakerIdleSamples[index] >= tapCount)
            {
                std::fill (convHistories[index].begin(), convHistories[index].end(), 0.0f);
                convPositions[index] = 0;
                skipSpeaker[index] = true;
            }
        }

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
                const auto inputEnabled = ((inputMask >> speaker) & 1u) != 0;

                if (config.lowFrequency)
                {
                    // LFE：先 20 Hz 二阶高通去掉直流与次声，再 120 Hz 二阶低通，
                    // 结果平均分配到左右低音总线（不再当作正前方单点声源）。
                    const auto guarded = runFilter (lfeHighpassDesign, lfeHighpassState.data(), mono);
                    auto& state = lowpassState[index];
                    state += config.lowpassCoefficient * (guarded - state);
                    auto& state2 = lowpassState2[index];
                    state2 += config.lowpassCoefficient * (state - state2);
                    const auto low = state2 * bassScale;
                    if (inputEnabled)
                    {
                        lfeLeft += 0.5f * low;
                        lfeRight += 0.5f * low;
                    }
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
                    if (inputEnabled)
                    {
                        if (config.bassSide < 0)
                            bassLeft += removed;
                        else if (config.bassSide > 0)
                            bassRight += removed;
                        // 中置（bassSide == 0）截掉的低频直接丢弃，不参与低音重定向。
                    }
                    value = filtered2;
                }
                prepared[index] = inputEnabled ? value : 0.0f;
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
                // 静音的音箱直接跳过卷积：省掉整只音箱的 256 抽头运算。
                if (((convolveMask >> speaker) & 1u) == 0)
                    continue;
                // 输入整块为零且尾音已经放完的音箱，整块跳过。
                if (skipSpeaker[index])
                    continue;
                auto value = prepared[index];

                // 双倍长度历史连续写入：最近 tapCount 个采样在内存中连续，
                // 点积没有回绕分支，编译器可以向量化。
                auto& history = convHistories[index];
                auto& position = convPositions[index];
                history[static_cast<std::size_t> (position)] = value;
                history[static_cast<std::size_t> (position + tapCount)] = value;

                const auto* window = history.data() + position + 1;
                const auto* coefficientLeft = config.firLeftRev.data();
                const auto* coefficientRight = config.firRightRev.data();
                float earLeft = 0.0f;
                float earRight = 0.0f;
                for (int tap = 0; tap < tapCount; ++tap)
                {
                    const auto tapValue = window[tap];
                    earLeft += coefficientLeft[tap] * tapValue;
                    earRight += coefficientRight[tap] * tapValue;
                }
                ++position;
                if (position >= tapCount)
                    position = 0;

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

            auto outLeft = runHrirEqualizer (sumLeft * outputLevel, 0);
            auto outRight = runHrirEqualizer (sumRight * outputLevel, 1);
            hrirEqHistoryIndex = (hrirEqHistoryIndex + 1) % kHrirEqTaps;
            if (toneActive)
            {
                outLeft = runFilter (peakDesign, peakState[0], runFilter (shelfDesign, shelfState[0], outLeft));
                outRight = runFilter (peakDesign, peakState[1],
                                      runFilter (shelfDesign, shelfState[1], outRight));
            }
            // 次谐波：检测源优先取插件输入，读不到才退回渲染输出。
            const auto subLeft = subInputLeft != nullptr ? subInputLeft[sample] : outLeft;
            const auto subRight = subInputRight != nullptr ? subInputRight[sample] : outRight;
            float generatedLeft = 0.0f;
            float generatedRight = 0.0f;
            processSubharmonic (subLeft, subRight, generatedLeft, generatedRight);
            // 补偿增益做 20 ms 平滑，扫动 SUB 时音量连续变化。
            balanceGain += balanceCoefficient * (balanceTarget - balanceGain);
            outputLeft[sample] = outLeft * balanceGain;
            outputRight[sample] = outRight * balanceGain;
            generatedLeft *= balanceGain;
            generatedRight *= balanceGain;
            if (subOutputLeft != nullptr && subOutputRight != nullptr)
            {
                // 次低音走独立总线，这里只把生成结果送出去。
                subOutputLeft[sample] = generatedLeft;
                subOutputRight[sample] = generatedRight;
            }
            else
            {
                outputLeft[sample] += generatedLeft;
                outputRight[sample] += generatedRight;
            }
        }
    }

private:
    static constexpr int kHrirEqFftSize = 1024;
    static constexpr int kHrirEqSpectrumSize = kHrirEqFftSize / 2 + 1;
    static constexpr int kHrirEqTaps = 65;
    /** 最小相位均衡的实际延迟，由能量重心在 prepare 时算出。 */
    int hrirEqLatency = 0;

    struct SpeakerConfig
    {
        std::vector<float> firLeft;
        std::vector<float> firRight;
        /** 倒序系数，供连续窗口点积使用。 */
        std::vector<float> firLeftRev;
        std::vector<float> firRightRev;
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

    /** 原地基 2 FFT，仅用于 prepare 阶段的最小相位设计。 */
    static void fft (std::vector<double>& real, std::vector<double>& imaginary, bool inverse)
    {
        constexpr double pi = 3.14159265358979323846;
        const auto size = static_cast<int> (real.size());
        if (size < 2)
            return;

        for (int i = 1, j = 0; i < size; ++i)
        {
            int bit = size >> 1;
            for (; (j & bit) != 0; bit >>= 1)
                j ^= bit;
            j ^= bit;
            if (i < j)
            {
                const auto a = static_cast<std::size_t> (i);
                const auto b = static_cast<std::size_t> (j);
                std::swap (real[a], real[b]);
                std::swap (imaginary[a], imaginary[b]);
            }
        }

        for (int length = 2; length <= size; length <<= 1)
        {
            const auto angle = 2.0 * pi / length * (inverse ? 1.0 : -1.0);
            const auto stepReal = std::cos (angle);
            const auto stepImag = std::sin (angle);
            const auto half = length / 2;
            for (int start = 0; start < size; start += length)
            {
                double wReal = 1.0;
                double wImag = 0.0;
                for (int offset = 0; offset < half; ++offset)
                {
                    const auto a = static_cast<std::size_t> (start + offset);
                    const auto b = static_cast<std::size_t> (start + offset + half);
                    const auto oddReal = real[b] * wReal - imaginary[b] * wImag;
                    const auto oddImag = real[b] * wImag + imaginary[b] * wReal;
                    const auto evenReal = real[a];
                    const auto evenImag = imaginary[a];
                    real[a] = evenReal + oddReal;
                    imaginary[a] = evenImag + oddImag;
                    real[b] = evenReal - oddReal;
                    imaginary[b] = evenImag - oddImag;
                    const auto nextReal = wReal * stepReal - wImag * stepImag;
                    wImag = wReal * stepImag + wImag * stepReal;
                    wReal = nextReal;
                }
            }
        }

        if (inverse)
        {
            const auto scale = 1.0 / static_cast<double> (size);
            for (int i = 0; i < size; ++i)
            {
                real[static_cast<std::size_t> (i)] *= scale;
                imaginary[static_cast<std::size_t> (i)] *= scale;
            }
        }
    }

    /**
     * 前方平均场均衡：对 ±45° 内 19 个方向的双耳 HRIR 做功率平均，
     * 只抽取各方向共有的测量链路 / 头廓染色，保留每个方向自身的定位线索。
     * 1/3 倍频程平滑、正则化反向幅频与增益限制共同避免反演深零点。
     */
    void prepareHrirEqualizer()
    {
        constexpr double pi = 3.14159265358979323846;
        std::array<double, kHrirEqSpectrumSize> averagePower {};
        std::array<double, kHrirEqSpectrumSize> smoothedPower {};
        std::array<double, kHrirEqSpectrumSize> targetPower {};
        std::array<double, kHrirEqSpectrumSize> gains {};

        int responseCount = 0;
        for (int direction = 0; direction < kHrirDirections; ++direction)
        {
            const auto azimuth = direction <= kHrirDirections / 2
                                     ? direction * 5
                                     : (direction - kHrirDirections) * 5;
            if (std::abs (azimuth) > 45)
                continue;
            for (int ear = 0; ear < 2; ++ear)
            {
                ++responseCount;
                for (int bin = 0; bin < kHrirEqSpectrumSize; ++bin)
                {
                    const auto phaseStep = 2.0 * pi * bin / kHrirEqFftSize;
                    const auto stepReal = std::cos (phaseStep);
                    const auto stepImag = -std::sin (phaseStep);
                    double phaseReal = 1.0;
                    double phaseImag = 0.0;
                    double real = 0.0;
                    double imaginary = 0.0;
                    for (int tap = 0; tap < kHrirTaps; ++tap)
                    {
                        const auto sample = static_cast<double> (kHrir[direction][ear][tap])
                                            / kHrirScale;
                        real += sample * phaseReal;
                        imaginary += sample * phaseImag;
                        const auto nextReal = phaseReal * stepReal - phaseImag * stepImag;
                        phaseImag = phaseReal * stepImag + phaseImag * stepReal;
                        phaseReal = nextReal;
                    }
                    averagePower[static_cast<std::size_t> (bin)]
                        += real * real + imaginary * imaginary;
                }
            }
        }
        for (auto& power : averagePower)
            power /= responseCount;

        const auto sourceBinWidth = static_cast<double> (kHrirSampleRate) / kHrirEqFftSize;
        const auto octaveDown = std::pow (2.0, -1.0 / 6.0);
        const auto octaveUp = std::pow (2.0, 1.0 / 6.0);
        for (int bin = 1; bin < kHrirEqSpectrumSize; ++bin)
        {
            const auto lowBin = std::max (
                1, static_cast<int> (std::ceil (bin * octaveDown)));
            const auto highBin = std::clamp (
                static_cast<int> (std::floor (bin * octaveUp)), lowBin,
                kHrirEqSpectrumSize - 1);
            double sum = 0.0;
            for (int index = lowBin; index <= highBin; ++index)
                sum += averagePower[static_cast<std::size_t> (index)];
            smoothedPower[static_cast<std::size_t> (bin)] = sum / (highBin - lowBin + 1);
        }
        smoothedPower[0] = smoothedPower[1];

        double referencePower = 0.0;
        int referenceCount = 0;
        for (int bin = 1; bin < kHrirEqSpectrumSize; ++bin)
        {
            const auto frequency = bin * sourceBinWidth;
            if (frequency < 200.0 || frequency > 8000.0)
                continue;
            referencePower += smoothedPower[static_cast<std::size_t> (bin)];
            ++referenceCount;
        }
        referencePower /= referenceCount;

        const auto smoothstep = [] (double value)
        {
            value = std::clamp (value, 0.0, 1.0);
            return value * value * (3.0 - 2.0 * value);
        };
        for (int bin = 0; bin < kHrirEqSpectrumSize; ++bin)
        {
            const auto index = static_cast<std::size_t> (bin);
            const auto frequency = bin * currentSampleRate / kHrirEqFftSize;
            const auto sourcePosition = frequency / sourceBinWidth;
            if (sourcePosition <= 1.0)
            {
                targetPower[index] = smoothedPower[1];
            }
            else if (sourcePosition >= kHrirEqSpectrumSize - 1)
            {
                targetPower[index] = smoothedPower[kHrirEqSpectrumSize - 1];
            }
            else
            {
                const auto sourceBin = static_cast<int> (std::floor (sourcePosition));
                const auto mix = sourcePosition - sourceBin;
                const auto powerA = smoothedPower[static_cast<std::size_t> (sourceBin)];
                const auto powerB = smoothedPower[static_cast<std::size_t> (sourceBin + 1)];
                targetPower[index] = powerA + (powerB - powerA) * mix;
            }

            // 正则化反向幅频；最大提升 6 dB、最大衰减 4 dB。
            // 80–200 Hz 渐入，12–18 kHz 渐出，不碰次低频与极高频。
            const auto inverse = std::sqrt (
                referencePower / (targetPower[index] + 0.05 * referencePower));
            const auto limitedDb = std::clamp (20.0 * std::log10 (inverse), -4.0, 6.0);
            const auto lowWeight = smoothstep ((frequency - 80.0) / 120.0);
            const auto highWeight = 1.0 - smoothstep ((frequency - 12000.0) / 6000.0);
            gains[index] = std::pow (10.0, limitedDb * lowWeight * highWeight / 20.0);
        }

        // 最小相位设计：对目标幅频取对数做倒谱，折叠成因果序列后重建。
        // 得到的 65 抽头 FIR 能量集中在起始处，延迟从 32 采样降到几个采样。
        // 左右耳共用同一组系数，不引入耳间幅度差或相位差。
        {
            constexpr int fftSize = kHrirEqFftSize;
            std::vector<double> real (static_cast<std::size_t> (fftSize), 0.0);
            std::vector<double> imaginary (static_cast<std::size_t> (fftSize), 0.0);

            for (int bin = 0; bin <= fftSize / 2; ++bin)
            {
                const auto value = std::log (gains[static_cast<std::size_t> (bin)]);
                real[static_cast<std::size_t> (bin)] = value;
                if (bin > 0 && bin < fftSize / 2)
                    real[static_cast<std::size_t> (fftSize - bin)] = value;
            }

            fft (real, imaginary, true); // 实数倒谱

            // 折叠：0 与 N/2 保持，1..N/2-1 加倍，负时间部分清零。
            for (int n = 1; n < fftSize; ++n)
            {
                const auto index = static_cast<std::size_t> (n);
                if (n < fftSize / 2)
                    real[index] *= 2.0;
                else if (n > fftSize / 2)
                    real[index] = 0.0;
                imaginary[index] = 0.0;
            }

            fft (real, imaginary, false); // 复对数谱

            for (int bin = 0; bin < fftSize; ++bin)
            {
                const auto index = static_cast<std::size_t> (bin);
                const auto magnitude = std::exp (real[index]);
                const auto phase = imaginary[index];
                real[index] = magnitude * std::cos (phase);
                imaginary[index] = magnitude * std::sin (phase);
            }

            fft (real, imaginary, true); // 最小相位冲激响应

            for (int tap = 0; tap < kHrirEqTaps; ++tap)
                hrirEqCoefficients[static_cast<std::size_t> (tap)]
                    = static_cast<float> (real[static_cast<std::size_t> (tap)]);
        }

        // 按窗后实际滤波器响应校准 100 Hz–16 kHz 的前方平均能量，
        // 防止清晰度的改善被整体响度增加所混淆。
        double inputEnergy = 0.0;
        double outputEnergy = 0.0;
        for (int bin = 1; bin < kHrirEqSpectrumSize; ++bin)
        {
            const auto frequency = bin * currentSampleRate / kHrirEqFftSize;
            if (frequency < 100.0 || frequency > 16000.0)
                continue;
            double real = 0.0;
            double imaginary = 0.0;
            for (int tap = 0; tap < kHrirEqTaps; ++tap)
            {
                const auto phase = 2.0 * pi * bin * tap / kHrirEqFftSize;
                const auto coefficient = hrirEqCoefficients[static_cast<std::size_t> (tap)];
                real += coefficient * std::cos (phase);
                imaginary -= coefficient * std::sin (phase);
            }
            const auto power = targetPower[static_cast<std::size_t> (bin)];
            inputEnergy += power;
            outputEnergy += power * (real * real + imaginary * imaginary);
        }
        const auto normalization = std::sqrt (inputEnergy / outputEnergy);
        for (auto& coefficient : hrirEqCoefficients)
            coefficient = static_cast<float> (coefficient * normalization);

        // 最小相位均衡的实际延迟（能量重心），用于延迟上报与直达声对齐。
        double equalizerEnergy = 0.0;
        double equalizerWeighted = 0.0;
        for (int tap = 0; tap < kHrirEqTaps; ++tap)
        {
            const auto value
                = static_cast<double> (hrirEqCoefficients[static_cast<std::size_t> (tap)]);
            equalizerEnergy += value * value;
            equalizerWeighted += value * value * tap;
        }
        hrirEqLatency = equalizerEnergy > 0.0
                            ? static_cast<int> (std::lround (equalizerWeighted / equalizerEnergy))
                            : 0;
    }

    float runHrirEqualizer (float input, int side) noexcept
    {
        auto& history = hrirEqHistories[static_cast<std::size_t> (side)];
        history[static_cast<std::size_t> (hrirEqHistoryIndex)] = input;
        auto position = hrirEqHistoryIndex;
        float output = 0.0f;
        for (int tap = 0; tap < kHrirEqTaps; ++tap)
        {
            output += hrirEqCoefficients[static_cast<std::size_t> (tap)]
                      * history[static_cast<std::size_t> (position)];
            position = position == 0 ? kHrirEqTaps - 1 : position - 1;
        }
        return output;
    }

    /** RBJ 二阶巴特沃斯高通（LFE 次声保护）。 */
    FilterCoefficients designHighpass (float frequency, float q) const
    {
        FilterCoefficients result;
        const auto w0 = 2.0 * 3.14159265358979323846 * static_cast<double> (frequency)
                        / currentSampleRate;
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

    /**
     * 次谐波（Submarine 式）：40–120 Hz 带限后由半频正弦重建低八度。
     * 检测只用来设定相位步进（一个输入周期推进 π），不参与音量门限；
     * 生成量完全由平滑后的低频包络决定，低频强弱变化会连续过渡，不会忽有忽无。
     * 左右声道各自检测、各自生成，低声部里本来就有的左右差异会原样保留，
     * 不再像以前那样先平均成单声道再复制到两边。
     */
    void processSubharmonic (float inputLeft, float inputRight,
                             float& outputLeft, float& outputRight) noexcept
    {
        // SUB 总线静音时整条生成链都不必跑：每采样两次正弦加五个双二阶
        // 在满负荷下要占掉可观的一块 CPU。
        if (! subEnabled)
        {
            outputLeft = 0.0f;
            outputRight = 0.0f;
            return;
        }
        outputLeft = processSubChannel (0, inputLeft);
        outputRight = processSubChannel (1, inputRight);
    }

    /** 单个声道的次谐波生成。 */
    float processSubChannel (int channel, float input) noexcept
    {
        const auto index = static_cast<std::size_t> (channel);
        // 检测源用本声道的输入：不经过 HRIR 叠加、前方均衡与音色链，
        // 过零节奏更干净，包络也不会被多方向叠加形成的梳状滤波调制。
        // 乘上总线输出电平，SUB 旋钮的听感刻度与改前保持一致。
        const auto detectorInput = input * outputLevel;
        const auto band = runFilter (subTiltDesign, subTiltState[index].data(),
                                     runFilter (subLowpassDesign, subLowpassState1[index].data(),
                                                runFilter (subHighpassDesign,
                                                           subHighpassState[index].data(),
                                                           detectorInput)));

        // 峰值跟随：起音 3 ms、释放 80 ms，跟得上瞬态又不会在两个音符之间拖尾。
        const auto magnitude = std::abs (band);
        subEnvelope[index] = magnitude > subEnvelope[index]
                                 ? subEnvelope[index]
                                       + subEnvelopeCoefficient * (magnitude - subEnvelope[index])
                                 : subEnvelope[index] * subReleaseCoefficient;
        const auto level = subEnvelope[index];

        // 起音相位重置：静音之后第一次出现低频时，把两个振荡器的相位对到波峰，
        // 省掉从过零点爬升的四分之一周期，让每个音符都从最大振幅起步。
        if (level < 1.0e-4f)
            subSilent[index] = true;
        else if (subSilent[index])
        {
            subSilent[index] = false;
            subPhase[index] = 1.5707963267948966f;
            subPhase2[index] = 1.5707963267948966f;
        }

        // 施密特过零：只锁定相位步进，幅度仍然完全由上面的包络给出。
        const auto threshold = 0.3f * level;
        ++subSampleCounter[index];
        if (level > 1.0e-5f)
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
                    // 只接受 35–140 Hz 的周期；一个周期推进 π，正好得到低八度。
                    if (candidate > 35.0f && candidate < 140.0f)
                    {
                        const auto targetStep = static_cast<float> (3.14159265358979323846)
                                                / static_cast<float> (interval);
                        // 步进平滑而非直接跳变：底鼓与贝斯叠加时过零节奏不稳定，
                        // 直接跟随会让次低频每个周期都换频率，听感发毛。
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

        constexpr auto twoPi = 6.28318530717958647692;
        subPhase[index] += subPhaseStep[index];
        if (subPhase[index] >= static_cast<float> (twoPi))
            subPhase[index] -= static_cast<float> (twoPi);
        // 第二个振荡器每个输入周期只推进 π/2，得到低两个八度（对应 Submarine 的 SUB -2）。
        subPhase2[index] += 0.5f * subPhaseStep[index];
        if (subPhase2[index] >= static_cast<float> (twoPi))
            subPhase2[index] -= static_cast<float> (twoPi);

        // 两个八度等量相加后线性输出，不再做饱和失真；只在接近满幅处用软拐点兜底。
        const auto tone = std::sin (subPhase[index]) + std::sin (subPhase2[index]);
        // 22 Hz 高通去掉听不见、只推动振膜行程的极低频，换来更干净且可用的更大权值。
        auto generated = runFilter (subOutputHighpassDesign,
                                    subOutputHighpassState[index].data(),
                                    tone * level * subMix);
        // 再串一级 60 Hz 低通，切掉限幅产生的谐波，单独听 SUB 时更干净。
        generated = runFilter (subCleanDesign, subCleanState[index].data(), generated);
        constexpr float subGain = 2.8f;
        return softLimit (generated * subGain);
    }

    /** 软拐点限幅：0.8 以下完全线性，超出部分平滑压缩到 ±1 以内。 */
    static float softLimit (float value) noexcept
    {
        constexpr float knee = 0.8f;
        const auto magnitude = std::abs (value);
        if (magnitude <= knee)
            return value;
        const auto headroom = 1.0f - knee;
        const auto compressed = knee + headroom * (1.0f - std::exp (-(magnitude - knee) / headroom));
        return value < 0.0f ? -compressed : compressed;
    }

    /** RBJ 二阶巴特沃斯低通（次谐波生成用）。 */
    FilterCoefficients designLowpass (float frequency, float q) const
    {
        FilterCoefficients result;
        const auto w0 = 2.0 * 3.14159265358979323846 * static_cast<double> (frequency)
                        / currentSampleRate;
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

    /** RBJ 低架：用于给检测路径加低频倾斜，越低越占权重。 */
    FilterCoefficients designLowShelf (float frequency, float gainDb) const
    {
        FilterCoefficients result;
        const auto a = std::pow (10.0, static_cast<double> (gainDb) / 40.0);
        const auto w0 = 2.0 * 3.14159265358979323846 * static_cast<double> (frequency)
                        / currentSampleRate;
        const auto cosw = std::cos (w0);
        const auto alpha = std::sin (w0) * 0.5 * 1.41421356237309504880;
        const auto twoSqrtAAlpha = 2.0 * std::sqrt (a) * alpha;
        const auto a0 = (a + 1.0) + (a - 1.0) * cosw + twoSqrtAAlpha;
        result.b0 = static_cast<float> (a * ((a + 1.0) - (a - 1.0) * cosw + twoSqrtAAlpha) / a0);
        result.b1 = static_cast<float> (2.0 * a * ((a - 1.0) - (a + 1.0) * cosw) / a0);
        result.b2 = static_cast<float> (a * ((a + 1.0) - (a - 1.0) * cosw - twoSqrtAAlpha) / a0);
        result.a1 = static_cast<float> (-2.0 * ((a - 1.0) + (a + 1.0) * cosw) / a0);
        result.a2 = static_cast<float> (((a + 1.0) + (a - 1.0) * cosw - twoSqrtAAlpha) / a0);
        return result;
    }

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

    /**
     * 把所有实测 HRIR 转成最小相位版本：只保留幅度谱，相位全部归零。
     * 倒谱法：log|H| → 实倒谱 → 折叠成因果序列 → 复对数谱 → exp → 最小相位响应。
     * 延迟因此从约 1.5 ms 降到几十微秒；双耳时间差仍由 Woodworth 模型补在时域上。
     */
    void prepareMinimumPhaseHrir()
    {
        constexpr int fftSize = kHrirEqFftSize;
        std::vector<double> real (static_cast<std::size_t> (fftSize), 0.0);
        std::vector<double> imaginary (static_cast<std::size_t> (fftSize), 0.0);
        for (int direction = 0; direction < kHrirDirections; ++direction)
        {
            for (int ear = 0; ear < 2; ++ear)
            {
                std::fill (real.begin(), real.end(), 0.0);
                std::fill (imaginary.begin(), imaginary.end(), 0.0);
                for (int tap = 0; tap < kHrirTaps; ++tap)
                    real[static_cast<std::size_t> (tap)]
                        = static_cast<double> (kHrir[direction][ear][tap]) / kHrirScale;
                fft (real, imaginary, false);

                for (int bin = 0; bin < fftSize; ++bin)
                {
                    const auto index = static_cast<std::size_t> (bin);
                    const auto magnitude = std::sqrt (real[index] * real[index]
                                                      + imaginary[index] * imaginary[index]);
                    real[index] = std::log (std::max (magnitude, 1.0e-9));
                    imaginary[index] = 0.0;
                }
                fft (real, imaginary, true); // 实数倒谱

                // 折叠：0 与 N/2 保持，正时间加倍，负时间清零。
                for (int n = 1; n < fftSize; ++n)
                {
                    const auto index = static_cast<std::size_t> (n);
                    if (n < fftSize / 2)
                        real[index] *= 2.0;
                    else if (n > fftSize / 2)
                        real[index] = 0.0;
                    imaginary[index] = 0.0;
                }
                fft (real, imaginary, false); // 复对数谱

                for (int bin = 0; bin < fftSize; ++bin)
                {
                    const auto index = static_cast<std::size_t> (bin);
                    const auto magnitude = std::exp (real[index]);
                    const auto phase = imaginary[index];
                    real[index] = magnitude * std::cos (phase);
                    imaginary[index] = magnitude * std::sin (phase);
                }
                fft (real, imaginary, true); // 最小相位冲激响应

                for (int tap = 0; tap < kHrirTaps; ++tap)
                    hrirMinPhase[direction][ear][tap]
                        = static_cast<float> (real[static_cast<std::size_t> (tap)]);
            }
        }
    }

    /** 按方位在 72 个最小相位方向之间做双线性插值，并按采样率重采样抽头。 */
    void blendHrir (float azimuth, int taps, std::vector<float>& firLeft,
                    std::vector<float>& firRight) const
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

        // 抽头步进只取决于采样率，不再按目标长度反向推算，这样缩短卷积长度
        // 只是裁掉尾段，不会把整条 HRIR 在时间上拉伸。
        const auto step = kHrirSampleRate / currentSampleRate;
        for (int tap = 0; tap < taps; ++tap)
        {
            const auto source = tap * step;
            const auto sourceIndex = std::min (static_cast<int> (source), kHrirTaps - 1);
            const auto nextIndex = std::min (sourceIndex + 1, kHrirTaps - 1);
            const auto sourceMix = static_cast<float> (source - sourceIndex);

            const auto readTap = [&] (int direction, int ear)
            {
                const auto valueA = hrirMinPhase[direction][ear][sourceIndex];
                const auto valueB = hrirMinPhase[direction][ear][nextIndex];
                return valueA + (valueB - valueA) * sourceMix;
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
            finalizeReversed (config);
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
        finalizeReversed (config);
    }

    /** 预先存放倒序系数：卷积时与连续历史窗口做正向点积，便于向量化。 */
    static void finalizeReversed (SpeakerConfig& config)
    {
        const auto taps = config.firLeft.size();
        config.firLeftRev.resize (taps);
        config.firRightRev.resize (taps);
        for (std::size_t tap = 0; tap < taps; ++tap)
        {
            config.firLeftRev[tap] = config.firLeft[taps - 1 - tap];
            config.firRightRev[tap] = config.firRight[taps - 1 - tap];
        }
    }

    std::array<SpeakerConfig, kSpeakerCount> configs {};
    std::array<std::vector<float>, kSpeakerCount> convHistories;
    std::array<int, kSpeakerCount> convPositions {};
    std::array<int, kSpeakerCount> speakerIdleSamples {};
    /** 最小相位化后的实测 HRIR（48 kHz 基准，抽头数与 kHrir 相同）。 */
    std::array<std::array<std::array<float, kHrirTaps>, 2>, kHrirDirections> hrirMinPhase {};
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
    /** 渲染开关位掩码：inputMask 控制输入是否参与，convolveMask 控制是否做卷积。 */
    std::uint32_t inputMask = 0xFFu;
    std::uint32_t convolveMask = 0xFFu;
    std::array<float, kHrirEqTaps> hrirEqCoefficients {};
    std::array<std::array<float, kHrirEqTaps>, 2> hrirEqHistories {};
    int hrirEqHistoryIndex = 0;
    FilterCoefficients shelfDesign;
    FilterCoefficients lfeHighpassDesign;
    std::array<float, 2> lfeHighpassState {};
    /** 次谐波生成：低频提取 / 输出低通、包络、极性翻转与混合量。 */
    FilterCoefficients subHighpassDesign;
    FilterCoefficients subLowpassDesign;
    FilterCoefficients subTiltDesign;
    FilterCoefficients subOutputHighpassDesign;
    /** SUB 总线的杂音清理（12 dB/oct 低通，拐点 60 Hz、Q 1）。 */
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
    float subStepSmoothing = 0.0f;
    float subEnvelopeCoefficient = 0.0f;
    float subReleaseCoefficient = 0.0f;
    float subMix = 0.5f;
    /** 最终输出音量平衡：按 SUB 量做固定补偿，并对增益变化做平滑。 */
    float balanceTarget = 1.0f;
    float balanceGain = 1.0f;
    float balanceCoefficient = 0.0f;
    std::array<bool, 2> subSchmittArmed {};
    std::array<bool, 2> subSilent {};
    /** 次低音生成总开关（SUB 总线静音时关闭，省掉整条生成链）。 */
    bool subEnabled = true;
    std::array<std::int64_t, 2> subSampleCounter {};
    std::array<std::int64_t, 2> subLastCrossing {};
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
