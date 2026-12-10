#pragma once

#include "VoiceDenoiseState.h"

#include <array>
#include <complex>

namespace minimixer
{
namespace vd
{

// FFT 路径 B：bin 级降噪分析，叠加 PSE 风格 cepstrum f0 谐波掩码。
// 不做音频重建（无 IFFT，无 overlap-add），只输出 band 级 gain 建议。
// 延迟：256pt @48kHz ≈ 5.3ms（只影响建议更新，不影响主输出）。
//
// 谐波掩码逻辑（PSE 风格）：
//   - cepstrum f0 估计 → 谐波位置 ±Δbin
//   - 谐波区 Wiener gain × protect（少压，保基频/共振峰）
//   - 非谐波区 Wiener gain × suppress（多压，清噪声）
//   - f0 confidence 低（静音/气音/呼吸）→ 掩码自动弱化（保护气音呼吸）
class FftPathB
{
public:
    static constexpr int kFftSize = 256;
    static constexpr int kHalfBins = kFftSize / 2;

    void prepare (double sampleRate, std::size_t activeBandCount) noexcept;
    void reset() noexcept;

    // 每 sample 调一次；buffer 满时自动跑 FFT + Wiener + cepstrum + 谐波掩码
    void processSample (float input) noexcept;

    // 主路径融合 targetGains 时调
    void applySuggestion (std::array<float, maxNoiseBandCount>& targetGains,
                          float voiceActivity) const noexcept;

    void setVoiceActivity (float va) noexcept { voiceActivity = va; }

private:
    static void fft (std::array<float, kFftSize>& real,
                     std::array<float, kFftSize>& imag) noexcept;

    // cepstrum f0 估计：在 kHalfBins 功率谱上找基频的倒谱周期
    // 返回 f0 (Hz, 0=不可靠) 和 confidence (0-1)
    void estimateF0Cepstrum (const std::array<float, kHalfBins>& power,
                             float& f0Hz, float& confidence) const noexcept;

    // 根据 f0 生成 bin 级谐波保护掩码（值 ≈1，>1 保护，<1 抑制）
    void buildHarmonicMask (float f0Hz, float confidence,
                            std::array<float, kHalfBins>& mask) const noexcept;

    struct BandBinRange { int start; int end; };
    std::array<BandBinRange, maxNoiseBandCount> bandBins {};

    std::array<float, kFftSize> inputBuffer {};
    std::array<float, kFftSize> hannWindow {};
    std::array<float, kHalfBins> binNoisePower {};
    std::array<float, kHalfBins> binSmoothPower {};
    std::array<float, kHalfBins> harmonicMask {};   // 谐波保护系数（每 bin）
    std::array<float, maxNoiseBandCount> suggestedGains {};
    std::array<float, maxNoiseBandCount> lastSuggestedGains {};

    std::size_t activeBandCount = defaultNoiseBandCount;
    std::size_t bufferIndex = 0;
    double sampleRate = 48000.0;
    double binHz = 187.5;           // sampleRate / kFftSize
    float voiceActivity = 0.0f;
    float lastF0Hz = 0.0f;
    float lastF0Confidence = 0.0f;
    bool prepared = false;

    void runAnalysis() noexcept;
};

} // namespace vd
} // namespace minimixer
