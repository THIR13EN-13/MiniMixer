#pragma once

#include <array>
#include <cstdint>

namespace minimixer {
namespace fet1176 {

// 公开 Rev D 原理图/BOM 的标称值；不是某台真机的实测值。
// 来源：UA 1176LN manual pp.11-15、Mnats Rev D V2 BOM、Hairball Revisions。
struct RevDConstants
{
    static constexpr double r5 = 27000.0;
    static constexpr double r21 = 56000.0;
    static constexpr double r28 = 27000.0;
    static constexpr double r54 = 470.0;
    static constexpr double attackPot = 25000.0;
    static constexpr double releasePot = 5000000.0;
    static constexpr double r57 = 270000.0;
    static constexpr double c27 = 0.022e-6;
    static constexpr double c22 = 0.22e-6;
    static constexpr double c21 = 80.0e-6;
    static constexpr double r52 = 47000.0;
    static constexpr double r53 = 47000.0;
    static constexpr double sidechain56a = 56000.0; // R20/R21 网络
    static constexpr double r19 = 68000.0;
    static constexpr double r22 = 47000.0;
    static constexpr double r78 = 56000.0;
    static constexpr double r58 = 150.0;
    static constexpr double r61 = 470.0;
    static constexpr double r62 = 560.0;
    static constexpr double r63 = 1500.0;
    static constexpr double r64 = 1500.0;
};

struct RatioNetworkPoint
{
    double sidechainOhms = 56000.0;
    double biasOhms = 1500.0;
    double injection = 1.0;
    double thresholdDb = -20.0;
    double slope = 0.75;
    double kneeDb = 8.0;
    double allButtons = false;
};

class RevDNetwork
{
public:
    RevDNetwork();

    const RatioNetworkPoint& point (unsigned buttonMask) const noexcept;
    const std::array<RatioNetworkPoint, 16>& allPoints() const noexcept { return points; }

    // position 0..1；Attack 最左端最慢，顺时针更快。
    static double attackSeconds (double position) noexcept;
    static double releaseSeconds (double position) noexcept;
    static double attackResistance (double position) noexcept;
    static double releaseResistance (double position) noexcept;

private:
    std::array<RatioNetworkPoint, 16> points;
};

} // namespace fet1176
} // namespace minimixer
