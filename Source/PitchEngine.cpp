#include "PitchEngine.h"

#include <algorithm>

namespace spirit
{
PitchResult PitchEngine::analyse(const float* samples, std::size_t count, double sampleRate,
                                 int key, int scale, float flexTune) noexcept
{
    PitchResult result;
    if (samples == nullptr || count < windowSize || sampleRate < 8000.0)
        return result;

    // Remove DC and reject near-silence before running the YIN difference function.
    double mean = 0.0;
    for (std::size_t i = 0; i < windowSize; ++i)
        mean += samples[i];
    mean /= static_cast<double>(windowSize);

    double energy = 0.0;
    for (std::size_t i = 0; i < windowSize; ++i)
    {
        const double value = static_cast<double>(samples[i]) - mean;
        energy += value * value;
    }
    if (energy / static_cast<double>(windowSize) < 1.0e-7)
        return result;

    const int minPeriod = juce_unused; // placeholder removed below
    (void) minPeriod;
    const int lowerLag = std::max(2, static_cast<int>(sampleRate / 1000.0));
    const int upperLag = std::min(maxLag, static_cast<int>(sampleRate / 65.0));
    if (upperLag <= lowerLag || upperLag >= static_cast<int>(windowSize / 2))
        return result;

    difference.fill(0.0f);
    normalizedDifference.fill(1.0f);

    for (int tau = 1; tau <= upperLag; ++tau)
    {
        double sum = 0.0;
        const std::size_t limit = windowSize - static_cast<std::size_t>(tau);
        for (std::size_t i = 0; i < limit; ++i)
        {
            const double a = static_cast<double>(samples[i]) - mean;
            const double b = static_cast<double>(samples[i + static_cast<std::size_t>(tau)]) - mean;
            const double delta = a - b;
            sum += delta * delta;
        }
        difference[static_cast<std::size_t>(tau)] = static_cast<float>(sum);
    }

    double runningSum = 0.0;
    for (int tau = 1; tau <= upperLag; ++tau)
    {
        runningSum += difference[static_cast<std::size_t>(tau)];
        normalizedDifference[static_cast<std::size_t>(tau)] =
            runningSum > 0.0
                ? static_cast<float>(difference[static_cast<std::size_t>(tau)] * tau / runningSum)
                : 1.0f;
    }

    constexpr float yinThreshold = 0.15f;
    int bestLag = -1;
    for (int tau = lowerLag; tau <= upperLag; ++tau)
    {
        if (normalizedDifference[static_cast<std::size_t>(tau)] < yinThreshold)
        {
            while (tau + 1 <= upperLag
                   && normalizedDifference[static_cast<std::size_t>(tau + 1)]
                          < normalizedDifference[static_cast<std::size_t>(tau)])
                ++tau;
            bestLag = tau;
            break;
        }
    }

    if (bestLag < 0)
    {
        float bestValue = yinThreshold;
        for (int tau = lowerLag; tau <= upperLag; ++tau)
        {
            const float value = normalizedDifference[static_cast<std::size_t>(tau)];
            if (value < bestValue)
            {
                bestValue = value;
                bestLag = tau;
            }
        }
    }

    if (bestLag < 0)
        return result;

    // Parabolic interpolation reduces period quantisation and pitch flutter.
    float refinedLag = static_cast<float>(bestLag);
    if (bestLag > lowerLag && bestLag < upperLag)
    {
        const float left = normalizedDifference[static_cast<std::size_t>(bestLag - 1)];
        const float centre = normalizedDifference[static_cast<std::size_t>(bestLag)];
        const float right = normalizedDifference[static_cast<std::size_t>(bestLag + 1)];
        const float denominator = left - 2.0f * centre + right;
        if (std::abs(denominator) > 1.0e-9f)
            refinedLag += 0.5f * (left - right) / denominator;
    }

    const float periodicity = normalizedDifference[static_cast<std::size_t>(bestLag)];
    result.confidence = juce_unused;
    result.confidence = std::clamp(1.0f - periodicity, 0.0f, 1.0f);
    result.voiced = result.confidence >= 0.70f && refinedLag > 0.0f;
    if (!result.voiced)
        return result;

    result.frequencyHz = static_cast<float>(sampleRate) / refinedLag;
    result.midiNote = 69.0f + 12.0f * std::log2(result.frequencyHz / 440.0f);
    const int nearestMidi = static_cast<int>(std::lround(result.midiNote));
    const int target = quantizeMidi(nearestMidi, key, scale);

    // Flex-Tune leaves notes inside the selected tolerance untouched.
    const float distance = static_cast<float>(target) - result.midiNote;
    const float deadZone = std::clamp(flexTune, 0.0f, 100.0f) * 0.005f;
    if (std::abs(distance) > deadZone)
        result.targetMidiNote = result.midiNote + distance;
    else
        result.targetMidiNote = result.midiNote;

    result.correctionSemitones = result.targetMidiNote - result.midiNote;
    return result;
}

int PitchEngine::frequencyToMidi(float frequencyHz) noexcept
{
    if (!(frequencyHz > 0.0f) || !std::isfinite(frequencyHz))
        return -1;
    return static_cast<int>(std::lround(69.0f + 12.0f * std::log2(frequencyHz / 440.0f)));
}

float PitchEngine::midiToFrequency(float midiNote) noexcept
{
    return 440.0f * std::pow(2.0f, (midiNote - 69.0f) / 12.0f);
}

int PitchEngine::quantizeMidi(int midiNote, int key, int scale) noexcept
{
    static constexpr bool major[12] = { true, false, true, false, true, true,
                                         false, true, false, true, false, true };
    static constexpr bool minor[12] = { true, false, true, true, false, true,
                                         false, true, false, true, true, false };
    key = ((key % 12) + 12) % 12;
    if (scale == 2) // Chromatic
        return midiNote;

    const bool* mask = scale == 0 ? major : minor;
    for (int distance = 0; distance <= 6; ++distance)
    {
        const int lower = midiNote - distance;
        const int upper = midiNote + distance;
        if (mask[((lower % 12) + 12 - key) % 12])
            return lower;
        if (distance != 0 && mask[((upper % 12) + 12 - key) % 12])
            return upper;
    }
    return midiNote;
}
}
