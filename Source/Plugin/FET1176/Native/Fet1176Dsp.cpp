#include "Fet1176Dsp.h"
#include "Fet1176Calibration.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace minimixer {
namespace fet1176 {
namespace {
constexpr double pi = 3.14159265358979323846;

// 以下半导体/变压器数据没有真机曲线，属于 UNCALIBRATED typical estimates。
constexpr double idleRds = 1200000.0;
constexpr double minimumRds = 180.0;
constexpr double maxRds = 1600000.0;
constexpr double idleCellGain = idleRds / (RevDConstants::r5 + idleRds);

double clampDouble (double x, double low, double high) noexcept
{
    if (! (x >= low)) return low;
    if (! (x <= high)) return high;
    return x;
}

float sanitize (float x) noexcept
{
    return std::isfinite (x) ? x : 0.0f;
}

double calibratedHarmonicColoration (double x, double outputReference,
                                     const HarmonicFit& fit, double& previousX,
                                     double rate) noexcept
{
    const auto priorX = previousX;
    previousX = x;
    if (outputReference < 1.0e-5 || ! std::isfinite (x)) return x;
    const auto rawU = x / outputReference;
    // RMS 包络尚未建立时，不能用过小的参考放大启动瞬态。
    if (std::fabs (rawU) > 1.25 && outputReference < 0.02) return x;

    // 稳态正弦的参考包络约等于峰值，|u|<=1 时保留原 Chebyshev 校准。
    // 多频/瞬态的瞬时峰值可高于 RMS 参考；直接外推到 |u|>>1 会让
    // 高次项急剧增大并反复撞 ±8% 限制，产生过载样毛刺。超出后使用
    // 一阶连续、有界的映射，在 u=±1 处与原函数及其斜率衔接。
    auto u = rawU;
    const auto absoluteU = std::fabs (rawU);
    if (absoluteU > 1.0)
    {
        constexpr double knee = 0.05;
        const auto excess = absoluteU - 1.0;
        const auto mapped = 1.0 + knee * (1.0 - std::exp (-excess / knee));
        u = std::copysign (mapped, rawU);
    }

    const auto envelopeGate = clampDouble ((outputReference - 1.0e-5) / 0.001, 0.0, 1.0);
    double chebyshev[7] { 1.0, u, 0.0, 0.0, 0.0, 0.0, 0.0 };
    for (int n = 2; n <= 6; ++n)
        chebyshev[n] = 2.0 * u * chebyshev[n - 1] - chebyshev[n - 2];
    // 原实现用 x 的升降方向表示正弦正交相位。对复色信号，方向可能在
    // 任意 |u| 处翻转，造成谐波注入瞬间跳变。按内部采样率缩放的窄带
    // tanh 仅平滑转向附近，1 kHz 稳态下与原符号几乎完全一致。
    const auto directionScale = outputReference * 0.1 * (2.0 * pi * 20.0 / rate);
    const auto direction = std::tanh ((x - priorX) / (std::max) (1.0e-12, directionScale));
    const auto cosine = std::sqrt ((std::max) (0.0, 1.0 - u * u)) * direction;
    const auto quadratureH3 = cosine * (1.0 - 4.0 * u * u);
    const auto quadratureH5 = cosine * (16.0 * u * u * u * u
                                        - 12.0 * u * u + 1.0);
    const auto addition = outputReference
        * (fit.h2 * chebyshev[2] + fit.h3 * chebyshev[3]
           + fit.h4 * chebyshev[4] + fit.h5 * chebyshev[5]
           + fit.h6 * chebyshev[6] + fit.h3Quadrature * quadratureH3
           + fit.h5Quadrature * quadratureH5);
    return x + envelopeGate * clampDouble (addition, -0.08, 0.08);
}

double dbToGain (double db) noexcept
{
    return std::pow (10.0, db * 0.05);
}

double gainToDb (double gain) noexcept
{
    return gain > 1.0e-9 ? 20.0 * std::log10 (gain) : -180.0;
}

double coefficient (double rate, double seconds) noexcept
{
    if (seconds <= 1.0e-9) return 0.0;
    const auto x = -1.0 / (rate * seconds);
    return x < -80.0 ? 0.0 : std::exp (x);
}

double rdsFromGainDb (double reductionDb) noexcept
{
    const auto relativeGain = dbToGain (-clampDouble (reductionDb, 0.0, 46.0));
    const auto absoluteGain = idleCellGain * relativeGain;
    if (absoluteGain >= 0.999) return maxRds;
    return RevDConstants::r5 * absoluteGain / (1.0 - absoluteGain);
}
}

double Fet1176Dsp::OnePole::process (double x, double c) noexcept
{
    z = x + (z - x) * c;
    if (! std::isfinite (z)) z = 0.0;
    return z;
}

void Fet1176Dsp::Biquad::lowPass (double rate, double frequency, double q) noexcept
{
    frequency = clampDouble (frequency, 10.0, rate * 0.45);
    const auto w = 2.0 * pi * frequency / rate;
    const auto cs = std::cos (w);
    const auto sn = std::sin (w);
    const auto alpha = sn / (2.0 * q);
    const auto a0 = 1.0 + alpha;
    b0 = ((1.0 - cs) * 0.5) / a0;
    b1 = (1.0 - cs) / a0;
    b2 = b0;
    a1 = (-2.0 * cs) / a0;
    a2 = (1.0 - alpha) / a0;
}

double Fet1176Dsp::Biquad::process (double x) noexcept
{
    const auto y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    if (! std::isfinite (y) || ! std::isfinite (z1) || ! std::isfinite (z2))
    {
        reset();
        return 0.0;
    }
    return y;
}

Fet1176Dsp::Fet1176Dsp() = default;

void Fet1176Dsp::prepare (double rate, int channels)
{
    sampleRate = rate > 1000.0 ? rate : 48000.0;
    channelCount = channels < 1 ? 1 : (channels > 2 ? 2 : channels);
    reset();
}

void Fet1176Dsp::configureOversampling() noexcept
{
    const auto internalRate = sampleRate * oversampling;
    constexpr double q[4] { 0.5097956, 0.6013449, 0.8999762, 2.5629154 };
    for (int i = 0; i < 4; ++i)
    {
        const auto index = static_cast<std::size_t> (i);
        inputFilterLeft[index].lowPass (internalRate, sampleRate * 0.47, q[i]);
        inputFilterRight[index].lowPass (internalRate, sampleRate * 0.47, q[i]);
        outputFilterLeft[index].lowPass (internalRate, sampleRate * 0.47, q[i]);
        outputFilterRight[index].lowPass (internalRate, sampleRate * 0.47, q[i]);
    }
}

void Fet1176Dsp::reset() noexcept
{
    for (auto& c : channels)
    {
        c = ChannelState {};
    }
    for (auto& f : inputFilterLeft) f.reset();
    for (auto& f : inputFilterRight) f.reset();
    for (auto& f : outputFilterLeft) f.reset();
    for (auto& f : outputFilterRight) f.reset();
    gateVoltage = 0.0;
    detectorStorage = 0.0;
    fastEnvelope = 0.0;
    sustained = 0.0;
    smoothedRds = idleRds;
    smoothedGrDb = 0.0;
    attackTailGrDb = 0.0;
    actualGainDb = 0.0;
    ratioMakeupGainDb = 0.0;
    currentRatioMask = 1u;
    displayedGrDb = 0.0f;
    outputMeterDb = -60.0f;
    grAverage = 0.0;
    grAverageCount = 0;
    oversampling = 1;
    configureOversampling();
}

double Fet1176Dsp::inputStage (double x, double drive, ChannelState& c) const noexcept
{
    // 实测 Input 表增益最高约 +42 dB，正常测试信号在进入 FET 前可能达到
    // 30。此处必须保持小信号和中等信号近似线性，不能再用低阈值 tanh
    // 提前施加一轮压缩；仅在很高电平使用四阶软限幅和轻微磁化染色。
    const auto magnitude = std::abs (x);
    const auto normalized = magnitude / 64.0;
    auto y = x / std::pow (1.0 + normalized * normalized * normalized * normalized, 0.25);
    c.transformerFlux = c.transformerFlux * 0.995
                        + std::tanh (y / 4.0) * 0.005;
    y += (0.0015 + 0.001 * clampDouble (drive, 0.0, 2.0))
         * c.transformerFlux * c.transformerFlux * y;
    return clampDouble (y, -64.0, 64.0);
}

double Fet1176Dsp::fetGainCell (double x, double gain) const noexcept
{
    // 当前校准的 Vds curvature 恒为 0，因此这里等价于 x*gain；
    // 不再为每个声道计算乘以 0 的 tanh。
    return x * gain;
}

double Fet1176Dsp::amplifierAndTransformer (double x, double inputPosition,
                                             ChannelState& c) noexcept
{
    // 未校准的 tanh 前级/输出饱和已由 UAD 实测分 Ratio 谐波模型替代。
    // 这里保持近似单位增益，避免额外非线性改变稳态 GR 或谐波对消。
    c.transformerFlux = c.transformerFlux * 0.992 + x * 0.008;
    (void) inputPosition;
    const auto magnitude = std::fabs (x);
    if (magnitude <= 4.0) return x;
    return std::copysign (4.0 + 0.25 * std::tanh ((magnitude - 4.0) / 0.25), x);
}

void Fet1176Dsp::processControl (double sidechainPeak, double measuredDriveGain,
                                 const DspParameters& p, double rate,
                                 const ControlCalibration& calibration) noexcept
{
    const auto& ratio = calibration.ratio;
    // UADx 回归横坐标为 20log10(输入正弦幅度) + Input 表增益；
    // Output=0.75 的固定贡献不在该横坐标内，不能再次扣减。
    const auto detectorPeak = clampDouble (
        sidechainPeak * measuredDriveGain, 0.0, 128.0);
    const auto rectified = std::pow (detectorPeak, ratio.injection);

    const auto attack = calibration.attackSeconds;
    const auto release = calibration.releaseSeconds;
    const auto compressionDisabled = calibration.compressionDisabled;

    // CR2/CR3 全波整流后的快速滤波；主 Attack/Release 在 Q1 栅极
    // 控制级执行，避免把同一时间常数串联两次。
    const auto fastTiming = rectified > fastEnvelope
        ? (std::max) (0.000002, attack * 0.25) : 0.00005;
    fastEnvelope = rectified + (fastEnvelope - rectified)
                   * coefficient (rate, fastTiming);
    const auto detectorTiming = detectorStorage < fastEnvelope
        ? (std::max) (0.000002, attack * 0.50)
        : (std::max) (0.00005, release * 0.20);
    detectorStorage = fastEnvelope + (detectorStorage - fastEnvelope)
                      * coefficient (rate, detectorTiming);
    if (detectorStorage < 1.0e-9) detectorStorage = 0.0;

    const auto detectorDb = gainToDb (detectorStorage);
    const auto& staticFit = calibration.staticFit;
    const auto slope = staticFit.slope;
    const auto knee = staticFit.kneeDb;
    const auto thresholdDb = staticFit.thresholdDb;
    ratioMakeupGainDb = staticFit.makeupDb;
    currentRatioMask = p.ratioMask;
    auto curve = [&] (double driveDb, double& derivative)
    {
        const auto over = driveDb - thresholdDb;
        if (2.0 * over >= knee)
        {
            derivative = -slope;
            return -slope * over;
        }
        if (2.0 * over > -knee)
        {
            const auto kneeOver = over + knee * 0.5;
            derivative = -slope * kneeOver / knee;
            return -slope * kneeOver * kneeOver / (2.0 * knee);
        }
        derivative = 0.0;
        return 0.0;
    };

    // 前馈稳态：检测使用压缩前峰值，软拐点曲线直接给出目标 GR。
    auto driveDb = detectorDb;
    double finalDerivative = 0.0;
    auto targetGr = -curve (driveDb, finalDerivative);
    const auto rawTargetGr = targetGr;
    if (compressionDisabled)
        targetGr = 0.0;
    targetGr = targetGr * staticFit.grScale;
    if (! compressionDisabled && p.ratioMask == 15u
        && rawTargetGr > 0.0 && targetGr < 6.0)
    {
        const auto kneeEntry = clampDouble (rawTargetGr / 0.5, 0.0, 1.0);
        targetGr += 1.1 * kneeEntry * (1.0 - targetGr / 6.0);
    }
    if (! compressionDisabled && p.ratioMask == 15u
        && rawTargetGr > 0.0 && targetGr < 20.0)
    {
        const auto kneeEntry = clampDouble (rawTargetGr / 0.5, 0.0, 1.0);
        targetGr += 0.7 * kneeEntry * (1.0 - targetGr / 20.0);
    }
    targetGr = clampDouble (targetGr, 0.0, 46.0);

    const auto sustainTarget = clampDouble ((actualGainDb - 2.0) / 14.0, 0.0, 1.0);
    sustained = sustainTarget + (sustained - sustainTarget)
                * coefficient (rate, sustainTarget > sustained ? 0.8 : 1.5);
    const auto releaseWithProgram = release * (1.0 + 0.25 * sustained);

    // UADx 阶跃在快速建立后还有一段与面板 Attack 位置近似无关的慢尾。
    // 首段到达目标的 92%，剩余 8% 由约 250 ms 的二次建立补齐。
    const auto goingIntoReduction = targetGr > smoothedGrDb;
    const auto tailSeconds = targetGr > attackTailGrDb ? 0.25 : releaseWithProgram;
    attackTailGrDb = targetGr + (attackTailGrDb - targetGr)
                     * coefficient (rate, tailSeconds);
    const auto initialTarget = goingIntoReduction
        ? targetGr - 0.08 * (targetGr - attackTailGrDb) : targetGr;

    // 在 dB 增益域执行时间常数，再映射到 Q1 的 Rds。直接对欧姆值做
    // 指数会使高阻值区的 dB 释放过快，不符合 VU 表与听觉时间尺度。
    const auto timeSeconds = goingIntoReduction ? attack : releaseWithProgram;
    smoothedGrDb = initialTarget + (smoothedGrDb - initialTarget)
                   * coefficient (rate, timeSeconds);
    smoothedGrDb = clampDouble (smoothedGrDb, 0.0, 46.0);
    smoothedRds = clampDouble (rdsFromGainDb (smoothedGrDb), minimumRds, maxRds);
    gateVoltage = smoothedGrDb / 46.0;
    actualGainDb = -20.0 * std::log10 ((smoothedRds / (RevDConstants::r5 + smoothedRds))
                                       / idleCellGain);
    actualGainDb = clampDouble (actualGainDb, 0.0, 46.0);
}

void Fet1176Dsp::process (const float* const* inputs, float* const* outputs,
                          int numChannels, int samples, const DspParameters& p) noexcept
{
    if (samples <= 0) return;
    const auto count = numChannels < 1 ? 1 : (numChannels > 2 ? 2 : numChannels);

    if (! p.power)
    {
        auto peak = 0.0;
        for (int c = 0; c < count; ++c)
        {
            if (outputs == nullptr || outputs[c] == nullptr) continue;
            for (int i = 0; i < samples; ++i)
            {
                const auto x = inputs != nullptr && inputs[c] != nullptr
                                   ? inputs[c][i] : 0.0f;
                const auto valid = std::isfinite (x) ? x : 0.0f;
                outputs[c][i] = valid;
                peak = (std::max) (peak, static_cast<double> (std::abs (valid)));
            }
        }
        reset();
        outputMeterDb = static_cast<float> (clampDouble (gainToDb (peak), -60.0, 12.0));
        return;
    }

    const auto requested = p.quality == 2 ? 8 : (p.quality == 1 ? 4 : 1);
    if (requested != oversampling)
    {
        oversampling = requested;
        configureOversampling();
    }

    const auto parameterCoefficient = coefficient (sampleRate, 0.005);
    const auto rate = sampleRate * oversampling;
    const auto dcCoefficient = coefficient (sampleRate, 12.0);
    const auto silenceDcCoefficient = coefficient (sampleRate, 0.100);
    const auto harmonicEnvelopeCoefficient = coefficient (rate, 0.050);
    const auto& ratioPoint = network.point (p.ratioMask);
    const ControlCalibration calibration {
        ratioPoint,
        calibratedStaticFit (p.ratioMask,
                             { ratioPoint.thresholdDb, ratioPoint.slope,
                               ratioPoint.kneeDb, 0.0 }),
        RevDNetwork::attackSeconds (p.attackPosition)
            * calibratedAttackScale (p.attackPosition, p.ratioMask),
        RevDNetwork::releaseSeconds (p.releasePosition),
        p.ratioMask == 0
    };
    auto outputPeak = 0.0;
    auto previousRatioMakeupDb = std::numeric_limits<double>::quiet_NaN();
    auto ratioMakeup = 1.0;

    for (int i = 0; i < samples; ++i)
    {
        auto rawL = inputs != nullptr && inputs[0] != nullptr ? sanitize (inputs[0][i]) : 0.0f;
        auto rawR = count > 1 && inputs != nullptr && inputs[1] != nullptr
                        ? sanitize (inputs[1][i]) : rawL;
        const auto rawLinkedPeak = (std::max) (std::abs (rawL), std::abs (rawR));
        smoothedInput = p.input + (smoothedInput - p.input) * parameterCoefficient;
        smoothedOutput = p.outputDb + (smoothedOutput - p.outputDb) * parameterCoefficient;
        // Input 表的拟合值已扣除 Output=0.75 的 -3.810 dB 贡献；音频
        // 通路则使用两张表的绝对增益，故 Output=0.75 时仍保留 -3.810 dB。
        const auto inputPosition = clampDouble (smoothedInput / 10.0, 0.0, 1.0);
        const auto inputGainDb = panelInputGainDb (inputPosition);
        const auto inputGain = dbToGain (inputGainDb);
        const auto outputGainDb = panelOutputGainDb (smoothedOutput);
        const auto outputGain = dbToGain (outputGainDb);
        const auto drive = 0.72 + 0.075 * smoothedInput;
        const auto harmonicFit = calibratedHarmonics (p.ratioMask, actualGainDb);
        if (ratioMakeupGainDb != previousRatioMakeupDb)
        {
            ratioMakeup = dbToGain (ratioMakeupGainDb);
            previousRatioMakeupDb = ratioMakeupGainDb;
        }
        const auto fetGain = smoothedRds / (RevDConstants::r5 + smoothedRds) / idleCellGain;

        auto finalL = 0.0;
        auto finalR = 0.0;

        for (int over = 0; over < oversampling; ++over)
        {
            const auto fraction = static_cast<double> (over + 1) / oversampling;
            auto l = channels[0].previousInput + (rawL - channels[0].previousInput) * fraction;
            auto r = channels[1].previousInput + (rawR - channels[1].previousInput) * fraction;

            if (oversampling > 1)
            {
                for (auto& f : inputFilterLeft) l = f.process (l);
                for (auto& f : inputFilterRight) r = f.process (r);
            }

            l = inputStage (l * inputGain, drive, channels[0]);
            r = inputStage (r * inputGain, drive, channels[1]);
            l = fetGainCell (l, fetGain);
            r = fetGainCell (r, fetGain);

            processControl (rawLinkedPeak, inputGain, p, rate, calibration);

            l = amplifierAndTransformer (l, smoothedInput, channels[0]);
            r = amplifierAndTransformer (r, smoothedInput, channels[1]);
            l *= outputGain * ratioMakeup;
            r *= outputGain * ratioMakeup;
            const auto cleanL = l;
            const auto cleanR = r;
            // 压缩/检波由左右峰值联动，但染色包络必须属于各声道；否则
            // 一个声道的强信号会通过谐波模型注入另一个静音声道。
            const auto updateHarmonicReference = [&] (double x, ChannelState& c)
            {
                // 左右同信号时，旧共享口径 0.5*(L²+R²) 等于 x²；
                // 保留该系数，避免改变已校准的双单声道谐波电平。
                const auto outputPower = x * x;
                c.harmonicOutputPower = outputPower
                    + (c.harmonicOutputPower - outputPower) * harmonicEnvelopeCoefficient;
                return std::sqrt (2.0 * c.harmonicOutputPower);
            };
            const auto harmonicReferenceL = updateHarmonicReference (cleanL, channels[0]);
            const auto harmonicReferenceR = updateHarmonicReference (cleanR, channels[1]);
            l = calibratedHarmonicColoration (cleanL, harmonicReferenceL, harmonicFit,
                                              channels[0].previousColorationInput, rate);
            r = calibratedHarmonicColoration (cleanR, harmonicReferenceR, harmonicFit,
                                              channels[1].previousColorationInput, rate);

            if (oversampling > 1)
            {
                for (auto& f : outputFilterLeft) l = f.process (l);
                for (auto& f : outputFilterRight) r = f.process (r);
            }

            finalL = l;
            finalR = r;
        }

        channels[0].previousInput = rawL;
        channels[1].previousInput = rawR;

        // inputDc/outputDc 分别保存上一输入和上一输出。
        const auto silentInput = rawL == 0.0 && rawR == 0.0;
        auto dcBlock = [dcCoefficient, silenceDcCoefficient, silentInput] (ChannelState& c, double x)
        {
            const auto blockCoefficient = silentInput ? silenceDcCoefficient : dcCoefficient;
            auto y = x - c.inputDc.z + blockCoefficient * c.outputDc.z;
            c.inputDc.z = x;
            c.outputDc.z = y;
            if (! std::isfinite (y)) y = 0.0;
            return y;
        };
        finalL = dcBlock (channels[0], finalL);
        finalR = dcBlock (channels[1], finalR);

        if (outputs != nullptr && outputs[0] != nullptr)
            outputs[0][i] = static_cast<float> (finalL);
        if (count > 1 && outputs != nullptr && outputs[1] != nullptr
            && outputs[1] != outputs[0])
            outputs[1][i] = static_cast<float> (finalR);
        else if (count > 1 && outputs != nullptr && outputs[1] == outputs[0])
            outputs[0][i] = static_cast<float> (0.5 * (finalL + finalR));
        outputPeak = (std::max) (outputPeak, std::abs (finalL));
        if (count > 1) outputPeak = (std::max) (outputPeak, std::abs (finalR));

        grAverage += actualGainDb;
        ++grAverageCount;
    }

    if (grAverageCount > 0)
    {
        displayedGrDb = static_cast<float> (clampDouble (grAverage / grAverageCount, 0.0, 46.0));
        grAverage = 0.0;
        grAverageCount = 0;
    }
    outputMeterDb = static_cast<float> (clampDouble (gainToDb (outputPeak), -60.0, 12.0));
}

} // namespace fet1176
} // namespace minimixer
