#pragma once

#include <array>

namespace minimixer
{
namespace faderGeometry
{

inline constexpr int thumbHeight = 34;
inline constexpr float trackWidth = 12.0f;
inline constexpr float thumbWidth = 22.0f;
inline constexpr float horizontalInset = 4.0f;
inline constexpr float verticalInset = 2.0f;
inline constexpr float trackWidthFactor = 0.45f;
inline constexpr float thumbWidthFactor = 0.75f;
inline constexpr float thumbCornerRadius = 2.0f;
inline constexpr float thumbCentreLineInset = 4.0f;
inline constexpr float trackToTickGap = 6.0f;
inline constexpr float majorTickLength = 6.0f;
inline constexpr float minorTickLength = 3.0f;
inline constexpr float tickLabelGap = 2.0f;
inline constexpr float tickLabelFontSize = 9.0f;

struct Tick
{
    double db;
    bool major;
};

inline constexpr std::array<Tick, 17> ticks {{
    { -60.0, false }, { -54.0, false },
    { -48.0, true  }, { -42.0, false },
    { -36.0, true  }, { -30.0, false },
    { -24.0, true  }, { -18.0, false },
    { -12.0, true  }, {  -6.0, false },
    {   0.0, true  }, {   3.0, false },
    {   6.0, true  }, {   9.0, false },
    {  12.0, true  }, {  15.0, false },
    {  18.0, true  }
}};

} // namespace faderGeometry
} // namespace minimixer
