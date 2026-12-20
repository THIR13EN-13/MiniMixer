#pragma once

// External black-box anchor measurements from UADx 1176 v1.0.3, 48 kHz,
// 1 kHz sine, 256-sample blocks. These are NOT hardware measurements and do
// not reproduce vendor code. Values are total control gains in dB; input
// anchors are normalized by the measured Output=0.75 contribution.
// The reduced model remains UNCALIBRATED relative to a real UREI 1176.

#include <algorithm>
#include <array>
#include <cmath>

namespace minimixer {
namespace fet1176 {

constexpr int panelCurvePoints = 17;

inline const std::array<double, panelCurvePoints>& inputGainAnchors()
{
    // normalized panel position 0, 1/16, ..., 1.
    static constexpr std::array<double, panelCurvePoints> values {
        0.000,  1.600,  4.030,  6.750, 14.370, 16.430, 18.740, 24.790,
       28.560, 32.430, 33.930, 35.520, 37.400, 41.530, 41.860, 41.920,
       41.950
    };
    return values;
}

inline const std::array<double, panelCurvePoints>& outputGainAnchors()
{
    static constexpr std::array<double, panelCurvePoints> values {
       -97.740, -89.690, -63.820, -54.530, -45.740, -37.670, -30.920,
       -24.950, -19.560, -14.610, -10.650,  -6.990,  -3.810,  -1.250,
         0.719,   2.099,   2.249
    };
    return values;
}

inline double interpolatePanelCurve (double position,
                                     const std::array<double, panelCurvePoints>& curve)
{
    const auto p = (std::max) (0.0, (std::min) (1.0, position)) * (panelCurvePoints - 1);
    const auto index = (std::min) (panelCurvePoints - 2, static_cast<int> (p));
    const auto fraction = p - index;
    return curve[static_cast<std::size_t> (index)]
           + (curve[static_cast<std::size_t> (index + 1)]
              - curve[static_cast<std::size_t> (index)]) * fraction;
}

inline double panelInputGainDb (double position)
{
    return interpolatePanelCurve (position, inputGainAnchors());
}

inline double panelOutputGainDb (double position)
{
    return interpolatePanelCurve (position, outputGainAnchors());
}

inline double calibratedAttackScale (double position, unsigned ratioMask) noexcept
{
    // UADx 1.0.3 的启动时间随 Ratio/控制负载变化。以下是黑盒阶跃
    // t63 的局部初值，只作用于控制检波，不改变面板毫秒标注。
    static constexpr double positions[5] { 0.0, 0.25, 0.5, 0.75, 1.0 };
    static constexpr double ratio4[5] { 0.48, 0.88, 1.48, 1.77, 1.0 };
    static constexpr double ratio12[5] { 0.155, 0.34, 0.60, 0.89, 0.30 };
    const auto& values = ratioMask == 1u ? ratio4 : ratio12;
    const auto p = (std::max) (0.0, (std::min) (1.0, position));
    auto segment = 0;
    while (segment < 3 && p > positions[segment + 1]) ++segment;
    const auto fraction = (p - positions[segment])
                        / (positions[segment + 1] - positions[segment]);
    // 在两个实测锚点之间使用几何插值。Attack 基准本身是指数曲线，若对
    // scale 做线性插值，Ratio 12 在起点附近会出现有效 RC 反向增加。
    const auto ratio = values[segment + 1] / values[segment];
    return values[segment] * std::pow (ratio, fraction);
}

// 1 kHz steady-sine UADx fit; detectorDb is raw linked peak times measured
// Input gain. Index order: 4, 8, 12, 20. These are empirical calibration
// offsets for the reduced feed-forward detector, not Rev D resistor values.
struct StaticFit
{
    double thresholdDb;
    double slope;
    double kneeDb;
    double makeupDb;
    double grScale = 0.98;
};

inline StaticFit calibratedStaticFit (unsigned ratioMask, const StaticFit& fallback)
{
    // 2026-12 UADx 1.0.3 extended 1 kHz steady-sine fit. Each row is fitted
    // independently over nine Input positions and four input amplitudes.
    // ALL's +1.2 dB is fixed ratio makeup, not detector threshold behavior.
    switch (ratioMask)
    {
        case 1u: return { -4.7702, 0.8047, 9.9844, 0.0, 1.048 };
        case 2u: return { -2.8921, 0.8822, 7.1223, 0.0, 1.040 };
        case 4u: return { -1.7324, 0.9190, 2.9242, 0.0, 1.034 };
        case 8u: return { -0.2081, 0.9549, 4.0895, 0.0, 1.027 };
        case 15u: return { -0.7032, 0.9512, 3.2984, 1.2, 1.036 };
        default: return fallback;
    }
}

struct HarmonicFit
{
    double h2 = 0.0;
    double h3 = 0.0;
    double h4 = 0.0;
    double h5 = 0.0;
    double h6 = 0.0;
    double h3Quadrature = 0.0;
    double h5Quadrature = 0.0;
};

inline HarmonicFit calibratedHarmonics (unsigned ratioMask, double reductionDb)
{
    // Ratios are harmonic peak / fundamental peak at matched GR and output
    // level. UADx 1.0.3, 1 kHz, corrected Hann projection, GR ~1 and ~6 dB.
    const auto all = ratioMask == 15u;
    const auto ratio12 = ratioMask == 4u;
    const auto ratio8 = ratioMask == 2u;
    const auto ratio20 = ratioMask == 8u;
    const auto morph = (std::max) (0.0, (std::min) (1.0, (reductionDb - 1.0) / 5.0));
    const auto blend = [morph] (double light, double heavy)
    {
        return light + (heavy - light) * morph;
    };
    if (all)
    {
        return {
            blend (0.01235, 0.02778), blend (0.00720, 0.01672),
            blend (0.00449, 0.00883), blend (0.00316, 0.00641),
            blend (0.00228, 0.00373)
        };
    }
    if (ratio12)
    {
        return {
            blend (0.000770, 0.002938), blend (0.000323, 0.001100),
            blend (0.000169, 0.001130), blend (0.0, 0.000360),
            blend (0.000129, 0.000671), 0.0, blend (-0.000150, 0.0)
        };
    }
    return {
        blend (ratio20 ? 0.001100 : 0.000642, 0.002448),
        blend (0.000235, 0.0),
        blend (0.000141, 0.000942),
        blend (ratio20 ? -0.0000706 : -0.000100, 0.000360),
        blend (0.000148, 0.000559), blend (0.0, 0.001800),
        ratio8 ? blend (-0.000030, -0.000400)
               : ratio20 ? blend (-0.00014235, -0.000400)
                         : blend (0.000030, -0.000400)
    };
}

inline double outputPositionFromGainDb (double gainDb)
{
    const auto& curve = outputGainAnchors();
    if (! std::isfinite (gainDb) || gainDb <= curve.front()) return 0.0;
    if (gainDb >= curve.back()) return 1.0;
    for (int i = 0; i < panelCurvePoints - 1; ++i)
    {
        if (gainDb > curve[static_cast<std::size_t> (i + 1)]) continue;
        const auto span = curve[static_cast<std::size_t> (i + 1)]
                          - curve[static_cast<std::size_t> (i)];
        const auto fraction = span > 1.0e-9
            ? (gainDb - curve[static_cast<std::size_t> (i)]) / span : 0.0;
        return (i + (std::max) (0.0, (std::min) (1.0, fraction)))
               / (panelCurvePoints - 1);
    }
    return 1.0;
}

} // namespace fet1176
} // namespace minimixer
