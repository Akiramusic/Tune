#pragma once

// Offline-only harmonic spectral-envelope metrics for vocal quality evaluation.
// This header is deliberately separate from the realtime DSP path.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace spirit
{
inline bool measureHarmonicLogEnvelope(
    const std::vector<float>& audio,
    double sampleRate,
    std::size_t start,
    std::size_t count,
    double fundamentalHz,
    double minimumHz,
    double maximumHz,
    double frequencyStepHz,
    double smoothingWidthHz,
    std::vector<double>& normalizedEnvelopeDb)
{
    normalizedEnvelopeDb.clear();
    if (start >= audio.size() || count < 256 || count > audio.size() - start
        || !std::isfinite(sampleRate) || sampleRate <= 0.0
        || !std::isfinite(fundamentalHz) || fundamentalHz <= 0.0
        || !std::isfinite(minimumHz) || !std::isfinite(maximumHz)
        || minimumHz <= 0.0 || maximumHz <= minimumHz
        || maximumHz >= sampleRate * 0.5
        || !std::isfinite(frequencyStepHz) || frequencyStepHz <= 0.0
        || !std::isfinite(smoothingWidthHz) || smoothingWidthHz <= 0.0)
        return false;

    struct HarmonicLevel
    {
        double frequencyHz = 0.0;
        double levelDb = 0.0;
    };

    const int firstHarmonic = std::max(
        1, static_cast<int>(std::ceil(minimumHz / fundamentalHz)));
    const int lastHarmonic = static_cast<int>(
        std::floor(maximumHz / fundamentalHz));
    if (lastHarmonic - firstHarmonic < 2)
        return false;

    double windowSum = 0.0;
    for (std::size_t i = 0; i < count; ++i)
        windowSum += 0.5 - 0.5 * std::cos(
            2.0 * 3.14159265358979323846 * static_cast<double>(i)
            / static_cast<double>(count - 1u));
    if (!std::isfinite(windowSum) || windowSum <= 1.0e-12)
        return false;

    std::vector<HarmonicLevel> harmonics;
    harmonics.reserve(static_cast<std::size_t>(lastHarmonic - firstHarmonic + 1));
    double totalAmplitude = 0.0;
    for (int harmonic = firstHarmonic; harmonic <= lastHarmonic; ++harmonic)
    {
        const double frequency = fundamentalHz * static_cast<double>(harmonic);
        double real = 0.0;
        double imaginary = 0.0;
        for (std::size_t i = 0; i < count; ++i)
        {
            const double window = 0.5 - 0.5 * std::cos(
                2.0 * 3.14159265358979323846 * static_cast<double>(i)
                / static_cast<double>(count - 1u));
            const double sample = static_cast<double>(audio[start + i]);
            if (!std::isfinite(sample))
                return false;
            const double phase = 2.0 * 3.14159265358979323846
                * frequency * static_cast<double>(i) / sampleRate;
            const double value = sample * window;
            real += value * std::cos(phase);
            imaginary -= value * std::sin(phase);
        }
        const double amplitude = 2.0 * std::hypot(real, imaginary) / windowSum;
        if (!std::isfinite(amplitude))
            return false;
        totalAmplitude += amplitude;
        harmonics.push_back({
            frequency,
            20.0 * std::log10(std::max(amplitude, 1.0e-12))
        });
    }
    if (!std::isfinite(totalAmplitude) || totalAmplitude <= 1.0e-10)
        return false;

    const auto gridCount = static_cast<std::size_t>(
        std::floor((maximumHz - minimumHz) / frequencyStepHz)) + 1u;
    if (gridCount < 3 || gridCount > 4096)
        return false;

    normalizedEnvelopeDb.reserve(gridCount);
    const double inverseWidthSquared =
        1.0 / (smoothingWidthHz * smoothingWidthHz);
    for (std::size_t bin = 0; bin < gridCount; ++bin)
    {
        const double centreHz = minimumHz
            + static_cast<double>(bin) * frequencyStepHz;
        double weightedLevel = 0.0;
        double weightSum = 0.0;
        for (const auto& harmonic : harmonics)
        {
            const double distance = harmonic.frequencyHz - centreHz;
            const double weight = std::exp(
                -0.5 * distance * distance * inverseWidthSquared);
            weightedLevel += weight * harmonic.levelDb;
            weightSum += weight;
        }
        if (!std::isfinite(weightSum) || weightSum <= 1.0e-12)
        {
            normalizedEnvelopeDb.clear();
            return false;
        }
        normalizedEnvelopeDb.push_back(weightedLevel / weightSum);
    }

    double mean = 0.0;
    for (const double level : normalizedEnvelopeDb)
        mean += level;
    mean /= static_cast<double>(normalizedEnvelopeDb.size());
    for (double& level : normalizedEnvelopeDb)
        level -= mean;
    return true;
}

inline double harmonicLogEnvelopeRmseDb(
    const std::vector<double>& reference,
    const std::vector<double>& measured)
{
    if (reference.empty() || reference.size() != measured.size())
        return std::numeric_limits<double>::quiet_NaN();

    double errorEnergy = 0.0;
    for (std::size_t i = 0; i < reference.size(); ++i)
    {
        if (!std::isfinite(reference[i]) || !std::isfinite(measured[i]))
            return std::numeric_limits<double>::quiet_NaN();
        const double error = measured[i] - reference[i];
        errorEnergy += error * error;
    }
    return std::sqrt(errorEnergy / static_cast<double>(reference.size()));
}
} // namespace spirit
