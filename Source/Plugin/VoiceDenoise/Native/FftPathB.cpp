#include "FftPathB.h"

#include <algorithm>
#include <cmath>

namespace minimixer
{
namespace vd
{

// ============================================================
// radix-2 forward FFT
// ============================================================
void FftPathB::fft (std::array<float, kFftSize>& real,
                    std::array<float, kFftSize>& imag) noexcept
{
    constexpr float pi = 3.14159265358979323846f;
    constexpr int size = kFftSize;

    for (int i = 1, j = 0; i < size; ++i)
    {
        int bit = size >> 1;
        for (; (j & bit) != 0; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j)
        {
            std::swap (real[i], real[j]);
            std::swap (imag[i], imag[j]);
        }
    }

    for (int length = 2; length <= size; length <<= 1)
    {
        const float angle = -2.0f * pi / length;
        const float stepReal = std::cos (angle);
        const float stepImag = std::sin (angle);
        const int half = length / 2;

        for (int start = 0; start < size; start += length)
        {
            float wReal = 1.0f;
            float wImag = 0.0f;
            for (int offset = 0; offset < half; ++offset)
            {
                const float oddReal = real[start + offset + half] * wReal
                                    - imag[start + offset + half] * wImag;
                const float oddImag = real[start + offset + half] * wImag
                                    + imag[start + offset + half] * wReal;
                const float evenReal = real[start + offset];
                const float evenImag = imag[start + offset];
                real[start + offset] = evenReal + oddReal;
                imag[start + offset] = evenImag + oddImag;
                real[start + offset + half] = evenReal - oddReal;
                imag[start + offset + half] = evenImag - oddImag;

                const float nextReal = wReal * stepReal - wImag * stepImag;
                wImag = wReal * stepImag + wImag * stepReal;
                wReal = nextReal;
            }
        }
    }
}

void FftPathB::prepare (double sr, std::size_t bandCount) noexcept
{
    if (sr < 8000.0) sr = 8000.0;
    sampleRate = sr;
    binHz = sr / kFftSize;
    activeBandCount = isSupportedBandCount (bandCount) ? bandCount : defaultNoiseBandCount;

    for (int n = 0; n < kFftSize; ++n)
        hannWindow[n] = 0.5f * (1.0f - std::cos (2.0f * 3.14159265358979323846f * n / (kFftSize - 1)));

    double highestCutoff = 16000.0;
    const double nyquistSafeCutoff = sr * 0.45;
    if (highestCutoff > nyquistSafeCutoff) highestCutoff = nyquistSafeCutoff;
    const double ratio = highestCutoff / 40.0;

    std::array<double, maxNoiseBandCount + 1> cutoffs {};
    cutoffs[0] = 40.0;
    for (std::size_t band = 0; band + 1 < activeBandCount; ++band)
    {
        const double pos = static_cast<double> (band) / static_cast<double> (activeBandCount - 2);
        cutoffs[band + 1] = 40.0 * std::pow (ratio, pos);
    }
    cutoffs[activeBandCount] = highestCutoff;

    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        int startBin = static_cast<int> (cutoffs[band] / binHz);
        int endBin   = static_cast<int> (cutoffs[band + 1] / binHz);
        if (startBin < 0) startBin = 0;
        if (endBin > kHalfBins) endBin = kHalfBins;
        if (endBin <= startBin) endBin = startBin + 1;
        bandBins[band] = { startBin, endBin };
    }

    prepared = true;
    reset();
}

void FftPathB::reset() noexcept
{
    inputBuffer.fill (0.0f);
    binNoisePower.fill (0.0f);
    binSmoothPower.fill (0.0f);
    harmonicMask.fill (1.0f);
    suggestedGains.fill (1.0f);
    lastSuggestedGains.fill (1.0f);
    bufferIndex = 0;
    voiceActivity = 0.0f;
    lastF0Hz = 0.0f;
    lastF0Confidence = 0.0f;
}

void FftPathB::processSample (float input) noexcept
{
    if (!prepared) return;
    inputBuffer[bufferIndex++] = input;
    if (bufferIndex >= kFftSize)
    {
        bufferIndex = 0;
        runAnalysis();
    }
}

// ============================================================
// cepstrum f0 估计
//   输入：正频率 bin 功率（长度 kHalfBins）
//   输出：f0Hz（0=不可靠），confidence (0-1)
//
// cepstrum 用倒谱的物理含义：
//   对数功率谱 → IFFT → 倒谱 c[n]
//   c[n] 的最大值位置 = 基频的倒数（quefrency）
//   搜索范围：n ∈ [n_min, n_max] 对应 f0 ∈ [500, 50] Hz
//   256pt FFT 下 cepstrum 长度 = kHalfBins = 128
//     n=128 → f0 ≈ sr/(2*128) = 187.5 Hz（最低可检测 f0）
// ============================================================
void FftPathB::estimateF0Cepstrum (const std::array<float, kHalfBins>& power,
                                   float& f0Hz, float& confidence) const noexcept
{
    f0Hz = 0.0f;
    confidence = 0.0f;

    // 静音/几乎没能量 → 不跑 cepstrum
    float totalPower = 0.0f;
    for (int bin = 0; bin < kHalfBins; ++bin) totalPower += power[bin];
    if (totalPower < 1.0e-12f) return;

    // 1. 构造完整的实数对称序列做 IFFT（对 log 功率）
    //    y[k] = log(power[k])  for k=0..kHalfBins-1
    //    y[k] = log(power[N-k])  for k=kHalfBins..kFftSize-1
    std::array<float, kFftSize> real {};
    std::array<float, kFftSize> imag {};

    for (int bin = 0; bin < kHalfBins; ++bin)
    {
        float p = power[bin];
        if (p < 1.0e-30f) p = 1.0e-30f;
        real[bin] = std::log (p);
        real[kFftSize - 1 - bin] = real[bin];
    }
    // DC bin 修正
    real[0] *= 0.5f;
    real[kHalfBins] = real[0];

    // 2. FFT（对实数对称序列做 FFT 等价于 IFFT）
    fft (real, imag);
    // 取实部（因为输入是实数对称的，结果应该也是实数对称的）
    std::array<float, kHalfBins> cepstrum {};
    for (int n = 0; n < kHalfBins; ++n)
        cepstrum[n] = real[n];

    // 3. 搜索有效范围：n ∈ [n_min, n_max]
    //    f0 = sr / (2 * n)，所以 n = sr / (2 * f0)
    constexpr float f0Min = 180.0f;   // 256pt 下理论下限 ~187Hz，留点 margin
    constexpr float f0Max = 450.0f;   // 女高音上限
    const int nMin = static_cast<int> (sampleRate / (2.0 * f0Max));   // ≈ 53
    const int nMax = static_cast<int> (sampleRate / (2.0 * f0Min));    // ≈ 133
    if (nMin >= nMax || nMax > kHalfBins) return;

    // 4. 在 [nMin, nMax] 内找最大 cepstrum 值
    int bestPeak = nMin;
    float bestVal = -1.0e30f;
    float secondVal = -1.0e30f;
    for (int n = nMin; n < nMax; ++n)
    {
        if (cepstrum[n] > bestVal)
        {
            secondVal = bestVal;
            bestVal = cepstrum[n];
            bestPeak = n;
        }
        else if (cepstrum[n] > secondVal)
        {
            secondVal = cepstrum[n];
        }
    }

    if (bestVal < -1.0e20f) return;  // 没找到有效峰

    // 5. parabola 精化峰值位置（亚 sample 精度）
    float refinedN = static_cast<float> (bestPeak);
    if (bestPeak > nMin && bestPeak < nMax - 1)
    {
        const float y1 = cepstrum[bestPeak - 1];
        const float y2 = cepstrum[bestPeak];
        const float y3 = cepstrum[bestPeak + 1];
        const float denom = y1 - 2.0f * y2 + y3;
        if (std::abs (denom) > 1.0e-12f)
            refinedN = bestPeak + 0.5f * (y1 - y3) / denom;
    }
    if (refinedN < 1.0f) refinedN = 1.0f;

    f0Hz = static_cast<float> (sampleRate / (2.0 * refinedN));

    // 6. confidence = (best - second) / best（sharpness），范围 0-1
    const float denom = std::abs (bestVal) + 1.0e-10f;
    confidence = std::clamp ((bestVal - secondVal) / denom, 0.0f, 1.0f);

    // 额外：如果 f0 在合理范围边缘，降低 confidence
    if (f0Hz < 120.0f || f0Hz > 350.0f) confidence *= 0.6f;
}

// ============================================================
// 谐波掩码：根据 f0 生成 bin 级保护/抑制系数
//   谐波位置 ±Δbin → 高系数（少压）
//   远离谐波位置 → 低系数（多压）
//   confidence 低 → 全部系数趋近 1.0（不影响 Wiener）
// ============================================================
void FftPathB::buildHarmonicMask (float f0Hz, float confidence,
                                  std::array<float, kHalfBins>& mask) const noexcept
{
    // 先 fill 默认值 1.0
    for (int bin = 0; bin < kHalfBins; ++bin) mask[bin] = 1.0f;

    // 没检测到 f0 或 confidence 极低 → 不应用掩码
    if (f0Hz < 50.0f || confidence < 0.15f) return;

    // confidence 越高，掩码强度越大（protectFactor 越大，suppressFactor 越小）
    const float strength = confidence;   // 0-1
    const float protectFactor = 1.0f + 0.4f * strength;   // 1.0 - 1.4（谐波区多保 0-40%）
    const float suppressFactor = 1.0f - 0.3f * strength;  // 1.0 - 0.7（非谐波区多压 0-30%）

    // 谐波次数上限：限制到最高 10kHz 或到 kHalfBins
    const float f0Bin = f0Hz / static_cast<float> (binHz);  // f0 占几个 bin
    constexpr int maxHarmonics = 12;
    // Δbin：每个谐波的保护窗口宽度，随谐波次数略增（f0 绝对误差随谐波数累加）
    // 取 base 1.5 bin，高次谐波宽一些，但最多 4 bin
    constexpr float baseDeltaBin = 2.0f;

    // 第一步：标记所有谐波位置
    std::array<bool, kHalfBins> isHarmonic {};
    for (int k = 1; k <= maxHarmonics; ++k)
    {
        const float harmonicBin = k * f0Bin;
        const float delta = std::min (baseDeltaBin + 0.3f * k, 5.0f);

        int lo = static_cast<int> (harmonicBin - delta);
        int hi = static_cast<int> (harmonicBin + delta);
        if (lo < 0) lo = 0;
        if (hi >= kHalfBins) hi = kHalfBins - 1;
        if (lo > hi) continue;

        for (int bin = lo; bin <= hi; ++bin) isHarmonic[bin] = true;
    }

    // 第二步：根据是否在谐波位置设置系数
    for (int bin = 0; bin < kHalfBins; ++bin)
        mask[bin] = isHarmonic[bin] ? protectFactor : suppressFactor;

    // 第三步：DC 和 bin 0-3 附近（低频），额外保护
    // 因为 f0 估计在低频可能不准，但人声基频/一次谐波很重要
    if (confidence > 0.4f)
    {
        for (int bin = 0; bin < 4 && bin < kHalfBins; ++bin)
            mask[bin] = std::max (mask[bin], 1.15f * protectFactor);
    }
}

// ============================================================
// 主分析流程
//   1. 加窗 + FFT
//   2. bin 功率 → cepstrum f0 + 谐波掩码
//   3. bin IMCRA 噪声估计
//   4. bin Wiener × 谐波掩码
//   5. 聚合到 band
// ============================================================
void FftPathB::runAnalysis() noexcept
{
    // 1. 加窗 + FFT
    std::array<float, kFftSize> real {};
    std::array<float, kFftSize> imag {};
    for (int n = 0; n < kFftSize; ++n)
    {
        real[n] = inputBuffer[n] * hannWindow[n];
        imag[n] = 0.0f;
    }
    fft (real, imag);

    // 2. bin 功率
    std::array<float, kHalfBins> binPower {};
    for (int bin = 0; bin < kHalfBins; ++bin)
    {
        binPower[bin] = real[bin] * real[bin] + imag[bin] * imag[bin];
        if (binPower[bin] < 1.0e-20f) binPower[bin] = 1.0e-20f;
    }

    // 3. cepstrum f0 估计 + 谐波掩码
    float f0Hz = 0.0f;
    float f0Conf = 0.0f;
    estimateF0Cepstrum (binPower, f0Hz, f0Conf);

    // 简单平滑：用历史值稳定 f0，防止帧间跳变
    if (f0Hz > 0.0f && lastF0Hz > 0.0f)
    {
        if (std::abs (f0Hz - lastF0Hz) < lastF0Hz * 0.3f)
            f0Hz = 0.7f * lastF0Hz + 0.3f * f0Hz;
        else if (f0Conf < lastF0Confidence * 0.8f)
        {
            f0Hz = lastF0Hz;
            f0Conf = 0.5f * (f0Conf + lastF0Confidence);
        }
    }
    lastF0Hz = f0Hz;
    lastF0Confidence = f0Conf;

    buildHarmonicMask (f0Hz, f0Conf, harmonicMask);

    // ── 气音保护层：f0Conf 低 + va 高 → 全 bin 保护 ──
    // 气音/呼吸/清辅音没有谐波结构, buildHarmonicMask 返回全 1.0
    // 这里给所有 bin 加 1.3 保护系数, Wiener 不会压太狠
    if (f0Conf < 0.20f && voiceActivity > 0.30f)
        for (int bin = 0; bin < kHalfBins; ++bin)
            harmonicMask[bin] = std::min (harmonicMask[bin] * 1.3f, 1.5f);

    // 4. bin 级 IMCRA 噪声估计
    const bool freezeNoise = voiceActivity > 0.4f;
    const float noiseAlpha = freezeNoise ? 0.002f : 0.05f;
    const float powerSmoothAlpha = 0.3f;

    for (int bin = 0; bin < kHalfBins; ++bin)
    {
        binSmoothPower[bin] += powerSmoothAlpha * (binPower[bin] - binSmoothPower[bin]);

        if (! freezeNoise)
        {
            const float threshold = 2.0f * binNoisePower[bin];
            if (binSmoothPower[bin] < threshold)
                binNoisePower[bin] += noiseAlpha * (binSmoothPower[bin] - binNoisePower[bin]);
            else
                binNoisePower[bin] += 0.0005f * (binSmoothPower[bin] - binNoisePower[bin]);
        }

        if (binNoisePower[bin] < 1.0e-20f) binNoisePower[bin] = 1.0e-20f;
    }

    // 5. bin Wiener × 谐波掩码
    std::array<float, kHalfBins> binGain {};
    // ── 气音保护: Wiener 下限提升 ──
    // 非气音: 0.22 (≈13dB)
    // 气音  : 0.40 (≈8dB), 进一步保住气音能量
    const float wienerFloor = (f0Conf < 0.20f && voiceActivity > 0.30f) ? 0.40f : 0.22f;

    for (int bin = 0; bin < kHalfBins; ++bin)
    {
        const float snrLin = binSmoothPower[bin] / binNoisePower[bin];
        float g = snrLin / (1.0f + snrLin);

        // Wiener 下限（气音时更高，防止压掉非谐波人声）
        if (g < wienerFloor) g = wienerFloor;
        if (g > 1.0f) g = 1.0f;

        // 谐波掩码修正
        g *= harmonicMask[bin];
        if (g < 0.05f) g = 0.05f;
        if (g > 1.0f) g = 1.0f;

        binGain[bin] = g;
    }

    // 6. 聚合到 band
    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        const int start = bandBins[band].start;
        const int end   = bandBins[band].end;
        const int count = end - start;
        if (count <= 0)
        {
            suggestedGains[band] = 1.0f;
            continue;
        }

        std::array<float, kHalfBins> tmp {};
        for (int i = 0; i < count; ++i) tmp[i] = binGain[start + i];
        std::sort (tmp.begin(), tmp.begin() + count);
        const float median = tmp[count / 2];

        float sumPower = 0.0f, sumNoise = 0.0f;
        for (int i = 0; i < count; ++i)
        {
            sumPower += binSmoothPower[start + i];
            sumNoise += binNoisePower[start + i];
        }
        const float meanSnr = sumPower / (sumNoise + 1.0e-20f);

        float suggestion = median;
        if (meanSnr < 0.9f)
            suggestion *= 0.75f;
        else if (meanSnr > 8.0f)
            suggestion = std::max (suggestion, 0.95f);

        // FFT 建议本身用慢时间常数平滑（α=0.08，时间常数 ≈66ms @ 750Hz control rate）
        // 防止每 5.3ms runAnalysis 更新一次时给 targetGains 带来阶跃修正
        suggestedGains[band] = 0.08f * suggestion + 0.92f * lastSuggestedGains[band];
        lastSuggestedGains[band] = suggestedGains[band];
    }
}

// ============================================================
// 融合到主路径 targetGains
// ============================================================
void FftPathB::applySuggestion (std::array<float, maxNoiseBandCount>& targetGains,
                                float va) const noexcept
{
    if (!prepared) return;

    const float baseWeight = 0.38f;
    const float voiceReduction = std::clamp (va, 0.0f, 1.0f);
    const float blendWeight = baseWeight * (1.0f - 0.35f * voiceReduction);

    // va < 0.30：安静/轻微呼吸区间，FFT 激进压低完全禁用
    const bool fftSuppressBlocked = (va < 0.30f);

    // va 0.30-0.50：边缘人声区间，FFT 激进压低只给 40% 权重
    const bool edgeVoiceProtect = (va >= 0.30f && va <= 0.50f);

    // ── 非谐波人声检测 (气音/呼吸/清辅音) ──
    // f0Confidence 低 = 没有明显谐波结构（气音的本质）
    // va 高 = 确实有人声（不是纯背景噪声）
    const bool isAperiodicVoice = (lastF0Confidence < 0.20f) && (va > 0.30f);

    // 气音主要能量区: band ≥ 32 (≈5kHz+), 下限 0.50 ≈ 6dB 保留
    constexpr std::size_t aperiodicProtectBand = 32;
    constexpr float aperiodicGainFloor = 0.50f;

    // 最顶端高频（≈9kHz+）：始终禁激进压低
    constexpr std::size_t protectHighBand = 48;

    for (std::size_t band = 0; band < activeBandCount; ++band)
    {
        const float fft = suggestedGains[band];
        float current = targetGains[band];

        const float fftDb = -20.0f * std::log10 (fft + 1.0e-12f);
        const float curDb = -20.0f * std::log10 (current + 1.0e-12f);

        // 每次只改 targetGains 的 1/4（相当于 applySuggestion 自身也有 ~5ms 平滑）
        constexpr float perTickBlend = 0.25f;

        if (band >= protectHighBand || fftSuppressBlocked)
        {
            if (fftDb < curDb - 0.5f)
                current = current * (1.0f - blendWeight * 0.5f * perTickBlend) + fft * blendWeight * 0.5f * perTickBlend;
        }
        else if (edgeVoiceProtect)
        {
            if (fftDb > curDb)
                current = current * (1.0f - blendWeight * 0.4f * perTickBlend) + fft * blendWeight * 0.4f * perTickBlend;
            else if (fftDb < curDb - 0.5f)
                current = current * (1.0f - blendWeight * 0.5f * perTickBlend) + fft * blendWeight * 0.5f * perTickBlend;
        }
        else
        {
            if (fftDb > curDb)
                current = current * (1.0f - blendWeight * perTickBlend) + fft * blendWeight * perTickBlend;
            else if (fftDb < curDb - 0.5f)
                current = current * (1.0f - blendWeight * 0.3f * perTickBlend) + fft * blendWeight * 0.3f * perTickBlend;
        }

        targetGains[band] = std::clamp (current, 0.0f, 1.0f);

        // ── 气音保护：高频 band 提升下限 ──
        if (isAperiodicVoice && band >= aperiodicProtectBand)
            targetGains[band] = std::max (targetGains[band], aperiodicGainFloor);
    }
}

} // namespace vd
} // namespace minimixer
