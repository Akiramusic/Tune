#include "PitchEngine.h"

#include <algorithm>
#include <limits>

namespace spirit
{
PitchResult PitchEngine::analyse(const float* samples, std::size_t count, double sampleRate,
                                 int key, int scale, float flexTune, float tracking,
                                 float minimumHz, float maximumHz,
                                 float preferredMidiNote) noexcept
{
    PitchResult result;
    if (samples == nullptr || sampleRate < 8000.0 || !std::isfinite(sampleRate)
        || !std::isfinite(flexTune) || !std::isfinite(tracking)
        || !std::isfinite(minimumHz) || !std::isfinite(maximumHz))
        return result;

    // Analyse at <=24 kHz so the same fixed window covers bass vocals at common
    // host rates (44.1–192 kHz) without growing buffers or allocating in RT.
    const int decimation = std::max(1, static_cast<int>(std::ceil(sampleRate / 24000.0)));
    const std::size_t required = (windowSize - 1) * static_cast<std::size_t>(decimation) + 1;
    if (count < required)
        return result;
    const double analysisRate = sampleRate / static_cast<double>(decimation);

    double mean = 0.0;
    for (std::size_t i = 0; i < windowSize; ++i)
    {
        const float sample = samples[i * static_cast<std::size_t>(decimation)];
        if (!std::isfinite(sample))
            return result;
        mean += sample;
    }
    mean /= static_cast<double>(windowSize);

    double energy = 0.0;
    for (std::size_t i = 0; i < windowSize; ++i)
    {
        const double value = static_cast<double>(samples[i * static_cast<std::size_t>(decimation)]) - mean;
        energy += value * value;
    }
    if (energy / static_cast<double>(windowSize) < 1.0e-7)
        return result;

    minimumHz = std::clamp(minimumHz, 40.0f, 1000.0f);
    maximumHz = std::clamp(maximumHz, minimumHz + 1.0f, 2000.0f);
    const int lowerLag = std::max(2, static_cast<int>(analysisRate / maximumHz));
    const int upperLag = std::min(maxLag, static_cast<int>(analysisRate / minimumHz));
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
            const std::size_t stride = static_cast<std::size_t>(decimation);
            const double a = static_cast<double>(samples[i * stride]) - mean;
            const double b = static_cast<double>(samples[(i + static_cast<std::size_t>(tau)) * stride]) - mean;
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

    const float trackingAmount = std::clamp(tracking, 0.0f, 100.0f) / 100.0f;
    const float yinThreshold = 0.10f + 0.12f * trackingAmount;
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
        // Keep the best available period candidate when no trough crosses the
        // adaptive YIN threshold. The independent confidence gate below still
        // rejects aperiodic noise, while this fallback avoids dropping usable
        // breathy or moderately noisy voiced frames solely due to one threshold.
        float bestValue = std::numeric_limits<float>::infinity();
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

    // YIN can return an octave error when a strong partial creates a nearly
    // equivalent period candidate. If the previous frame strongly supports the
    // octave alternative, prefer that candidate only when its periodicity is
    // close to the current best. This is a bounded continuity prior, not a
    // note lock: clear transitions and poor alternatives remain untouched.
    if (std::isfinite(preferredMidiNote) && preferredMidiNote >= 0.0f
        && preferredMidiNote <= 127.0f)
    {
        const float bestMidi = 69.0f + 12.0f * std::log2(
            static_cast<float>(analysisRate) / static_cast<float>(bestLag) / 440.0f);
        if (std::abs(std::abs(preferredMidiNote - bestMidi) - 12.0f) <= 1.0f)
        {
            const int expectedLag = static_cast<int>(std::lround(
                analysisRate / static_cast<double>(midiToFrequency(preferredMidiNote))));
            const int searchRadius = std::max(2, static_cast<int>(std::ceil(expectedLag * 0.025)));
            const int candidateStart = std::max(lowerLag, expectedLag - searchRadius);
            const int candidateEnd = std::min(upperLag, expectedLag + searchRadius);
            int candidateLag = -1;
            float candidatePeriodicity = std::numeric_limits<float>::infinity();

            for (int tau = candidateStart; tau <= candidateEnd; ++tau)
            {
                const float value = normalizedDifference[static_cast<std::size_t>(tau)];
                if (value < candidatePeriodicity)
                {
                    candidatePeriodicity = value;
                    candidateLag = tau;
                }
            }

            const float bestPeriodicity = normalizedDifference[static_cast<std::size_t>(bestLag)];
            constexpr float octaveCandidateSlack = 0.035f;
            constexpr float maximumOctaveCandidatePeriodicity = 0.40f;
            if (candidateLag >= 0
                && candidatePeriodicity <= bestPeriodicity + octaveCandidateSlack
                && candidatePeriodicity < maximumOctaveCandidatePeriodicity)
                bestLag = candidateLag;
        }
    }

    // Parabolic interpolation reduces period quantisation and pitch flutter.
    float refinedLag = static_cast<float>(bestLag);
    if (bestLag > lowerLag && bestLag < upperLag)
    {
        const float left = normalizedDifference[static_cast<std::size_t>(bestLag - 1)];
        const float centre = normalizedDifference[static_cast<std::size_t>(bestLag)];
        const float right = normalizedDifference[static_cast<std::size_t>(bestLag + 1)];
        const float denominator = left - 2.0f * centre + right;
        if (std::abs(denominator) > 1.0e-9f)
            refinedLag += std::clamp(0.5f * (left - right) / denominator, -0.5f, 0.5f);
    }

    const float periodicity = normalizedDifference[static_cast<std::size_t>(bestLag)];
    result.confidence = std::clamp(1.0f - periodicity, 0.0f, 1.0f);
    result.voiced = result.confidence >= (0.88f - 0.28f * trackingAmount) && refinedLag > 0.0f;
    if (!result.voiced)
        return result;

    result.frequencyHz = static_cast<float>(analysisRate) / refinedLag;
    if (!std::isfinite(result.frequencyHz)
        || result.frequencyHz < minimumHz * 0.98f
        || result.frequencyHz > maximumHz * 1.02f)
        return PitchResult {};
    result.midiNote = 69.0f + 12.0f * std::log2(result.frequencyHz / 440.0f);
    const int nearestMidi = static_cast<int>(std::lround(result.midiNote));
    const int target = quantizeMidi(nearestMidi, key, scale);
    result.quantizedMidiNote = target;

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


float PitchEngine::stabilizeTargetNote(float activeTargetNote, int candidateTargetNote,
                                       float measuredMidiNote, float hysteresisSemitones) noexcept
{
    if (candidateTargetNote < 0 || candidateTargetNote > 127
        || !std::isfinite(measuredMidiNote))
        return -1.0f;

    if (!std::isfinite(activeTargetNote) || activeTargetNote < 0.0f)
        return static_cast<float>(candidateTargetNote);

    hysteresisSemitones = std::clamp(hysteresisSemitones, 0.0f, 0.49f);
    const float candidate = static_cast<float>(candidateTargetNote);
    if (std::abs(candidate - activeTargetNote) < 0.35f)
        return activeTargetNote;

    const float boundary = 0.5f * (candidate + activeTargetNote);
    const bool movingUp = candidate > activeTargetNote;
    const bool crossedBoundary = movingUp
        ? measuredMidiNote > boundary + hysteresisSemitones
        : measuredMidiNote < boundary - hysteresisSemitones;

    return crossedBoundary ? candidate : activeTargetNote;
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
