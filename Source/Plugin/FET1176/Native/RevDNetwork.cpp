#include "RevDNetwork.h"

#include <cmath>

namespace minimixer {
namespace fet1176 {
namespace {
constexpr double pi = 3.14159265358979323846;

double clamp01 (double value) noexcept
{
    if (! (value >= 0.0)) return 0.0;
    if (! (value <= 1.0)) return 1.0;
    return value;
}
}

RevDNetwork::RevDNetwork()
{
    // 四个面板按键对应的 Rev D 侧链/偏置支路。多键同时按下时，
    // 等效并联电导和偏置负载共同改变控制系数，而不是选择第五个 Ratio。
    // branchRatio 是面板标称比；由电导加权得到的 slope/threshold/knee
    // 是实时降阶估计，不是对原机开关网络的完整 MNA 求解。
    constexpr double branchSidechain[4] { 56000.0, 68000.0, 47000.0, 56000.0 };
    constexpr double branchBias[4] { 150.0, 470.0, 560.0, 1500.0 };
    constexpr double branchRatio[4] { 4.0, 8.0, 12.0, 20.0 };

    for (unsigned mask = 0; mask < 16; ++mask)
    {
        auto& point = points[mask];
        auto selected = 0;
        auto conductance = 0.0;
        auto weightedRatio = 0.0;
        auto biasConductance = 0.0;

        for (int bit = 0; bit < 4; ++bit)
        {
            if ((mask & (1u << bit)) == 0)
                continue;
            ++selected;
            conductance += 1.0 / branchSidechain[bit];
            weightedRatio += branchRatio[bit] / branchSidechain[bit];
            biasConductance += 1.0 / branchBias[bit];
        }

        if (selected == 0)
        {
            // 没有按键时仍保留 4:1 附近的默认控制，但宿主默认会按下 4。
            point.sidechainOhms = RevDConstants::r21;
            point.biasOhms = RevDConstants::r64;
            point.injection = 1.0;
            point.thresholdDb = -18.0;
            point.slope = 0.75;
            point.kneeDb = 8.0;
            continue;
        }

        point.sidechainOhms = 1.0 / conductance;
        point.biasOhms = 1.0 / (biasConductance + 1.0 / RevDConstants::r64);
        const auto ratio = weightedRatio / conductance;

        // 多键并联负载的额外偏置/拐点是估计项（uncalibrated）；ALL 的
        // 等效比率和阈值来自各支路电导加权，而非单独的 ALL 常量分支。
        const auto loading = static_cast<double> (selected - 1);
        point.slope = 1.0 - 1.0 / ratio;
        point.injection = 1.0;
        point.thresholdDb = -18.0 - 1.0 * clamp01 ((ratio - 4.0) / 16.0)
                            - 0.75 * loading;
        point.kneeDb = 10.0 - 1.2 * static_cast<double> (selected - 1);
        point.allButtons = mask == 15;
    }
}

const RatioNetworkPoint& RevDNetwork::point (unsigned mask) const noexcept
{
    return points[mask & 15u];
}

double RevDNetwork::attackResistance (double position) noexcept
{
    const auto p = clamp01 (position);
    // 顺时针减小接入电阻；R54 与 R55 串联，C27 为加速网络的一部分。
    return RevDConstants::r54 + RevDConstants::attackPot * (1.0 - p);
}

double RevDNetwork::attackSeconds (double position) noexcept
{
    const auto p = clamp01 (position);
    // 连续位置映射：约 800 µs（最慢）至 20 µs（最快）。
    // 检波级固定滤波会令阶跃响应的实测 63% 时间略长，需在验收中区分。
    return 0.0008 * std::pow (0.000020 / 0.0008, p);
}

double RevDNetwork::releaseResistance (double position) noexcept
{
    const auto p = clamp01 (position);
    return RevDConstants::r57 + RevDConstants::releasePot * (1.0 - p);
}

double RevDNetwork::releaseSeconds (double position) noexcept
{
    const auto p = clamp01 (position);
    // UADx 1.0.3 阶跃响应校准的控制级 RC 锚点。实际 t50 还受检波、
    // 节目相关释放和增益级影响；这些锚点不表示面板上的离散档位。
    // 这些是本降阶模型的有效控制常数；中间值由同输入深度的恢复曲线反推，
    // 不把官方硬件的 50..1100 ms 标称范围误当作本模型的实测 t50。
    static constexpr double positions[5] { 0.0, 0.25, 0.5, 0.75, 1.0 };
    static constexpr double seconds[5] { 0.800, 0.670, 0.400, 0.145, 0.045 };
    auto segment = 0;
    while (segment < 3 && p > positions[segment + 1]) ++segment;
    const auto fraction = (p - positions[segment])
                          / (positions[segment + 1] - positions[segment]);
    const auto mapped = seconds[segment]
                        + (seconds[segment + 1] - seconds[segment]) * fraction;
    return mapped;
}

} // namespace fet1176
} // namespace minimixer
