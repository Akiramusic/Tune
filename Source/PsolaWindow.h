#pragma once

#include <algorithm>
#include <cmath>

namespace spirit
{
struct PsolaWindowWeights
{
    float outgoing = 1.0f;
    float incoming = 0.0f;
};

// Complementary half-Hann crossfade for adjacent pitch-synchronous grains.
// Both windows are defined on the same normalized boundary interval and sum
// to one, preventing deterministic gain dips/bumps when unity-pitch grains
// contain the same waveform at the boundary.
inline PsolaWindowWeights psolaComplementaryHann(float progress) noexcept
{
    if (!std::isfinite(progress))
        return {};

    const float position = std::clamp(progress, 0.0f, 1.0f);
    const float incoming = 0.5f - 0.5f * std::cos(
        3.14159265358979323846f * position);
    return { 1.0f - incoming, incoming };
}
}
