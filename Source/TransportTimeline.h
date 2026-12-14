#pragma once

#include <cmath>
#include <limits>

namespace spirit
{
// Converts a sample offset from the start of a host audio block into musical
// quarter-note position. Host PPQ is allowed to be negative during pre-roll.
// Invalid host tempo/position data is represented by NaN, never a fabricated
// fallback tempo.
inline constexpr double ppqBoundaryTolerance = 0.025;

inline bool ppqPositionsMatch(double a, double b) noexcept
{
    return std::isfinite(a) && std::isfinite(b)
        && std::abs(a - b) <= ppqBoundaryTolerance;
}

inline bool ppqRangeContains(double position, double start, double end) noexcept
{
    return std::isfinite(position) && std::isfinite(start) && std::isfinite(end)
        && end >= start
        && position >= start - ppqBoundaryTolerance
        && position <= end + ppqBoundaryTolerance;
}

inline double sampleOffsetToPpq(double blockStartPpq, double bpm,
                                double sampleOffset, double sampleRate) noexcept
{
    if (!std::isfinite(blockStartPpq) || !std::isfinite(bpm) || bpm <= 0.0
        || !std::isfinite(sampleOffset) || sampleOffset < 0.0
        || !std::isfinite(sampleRate) || sampleRate <= 0.0)
        return std::numeric_limits<double>::quiet_NaN();

    return blockStartPpq + sampleOffset * bpm / (60.0 * sampleRate);
}
}
