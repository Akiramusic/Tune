#pragma once

#include <cmath>
#include <cstdint>
#include <limits>

namespace spirit
{
// Converts a sample offset from the start of a host audio block into musical
// quarter-note position. Host PPQ is allowed to be negative during pre-roll.
// Invalid host tempo/position data is represented by NaN, never a fabricated
// fallback tempo.
inline constexpr double ppqBoundaryTolerance = 0.055;
inline constexpr double ppqIdentityTolerance = 0.025;

inline bool ppqPositionsMatch(double a, double b) noexcept
{
    return std::isfinite(a) && std::isfinite(b)
        && std::abs(a - b) <= ppqIdentityTolerance;
}

inline bool ppqRangeContains(double position, double start, double end) noexcept
{
    return std::isfinite(position) && std::isfinite(start) && std::isfinite(end)
        && end >= start
        && position >= start - ppqBoundaryTolerance
        && position <= end + ppqBoundaryTolerance;
}

// Musical phrase edits use half-open intervals [start, end). This gives
// adjacent notes one shared boundary without both edits claiming that beat.
inline bool ppqPhraseContains(double position, double start, double end) noexcept
{
    return std::isfinite(position) && std::isfinite(start) && std::isfinite(end)
        && end > start && position >= start && position < end;
}

inline double midpointPpq(double a, double b) noexcept
{
    return std::isfinite(a) && std::isfinite(b) && b >= a
        ? a + (b - a) * 0.5 : std::numeric_limits<double>::quiet_NaN();
}

inline std::uint64_t midpointSample(std::uint64_t a, std::uint64_t b) noexcept
{
    return a <= b ? a + (b - a) / 2 : a;
}


inline bool phraseEditRangeContains(bool ppqAnchored,
                                    double positionPpq,
                                    std::uint64_t positionSample,
                                    double startPpq, double endPpq,
                                    std::uint64_t startSample,
                                    std::uint64_t endSample) noexcept
{
    // Never degrade a musical edit to its stale sample snapshot when the host
    // temporarily withholds PPQ/BPM. Legacy edits remain sample anchored.
    if (ppqAnchored)
        return ppqPhraseContains(positionPpq, startPpq, endPpq);

    return endSample >= startSample
        && positionSample >= startSample && positionSample <= endSample;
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
