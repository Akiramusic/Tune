#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace spirit
{
struct PitchMarkAnalysis
{
    static constexpr std::size_t capacity = 64;
    std::array<float, capacity> positions {};
    std::size_t count = 0;
    float averagePeriodSamples = 0.0f;
    float averageCorrelation = 0.0f;
    int slopePolarity = 0;
    float periodJitterRmsSamples = 0.0f;
    float maximumPeriodDeviationSamples = 0.0f;
    bool valid = false;
};

// Frame-level pitch-mark analysis for the experimental monophonic PSOLA path.
// It seeds on a strong waveform edge, then chains same-phase marks with
// normalized cross-correlation. Fractional positions are retained for later
// windowed overlap-add; this helper does not alter the active audio path.
class PitchMarkAnalyzer final
{
public:
    static PitchMarkAnalysis analyse(const float* samples, std::size_t count,
                                     double sampleRate, float frequencyHz,
                                     int preferredSlopePolarity = 1,
                                     float preferredSeedPosition = -1.0f) noexcept
    {
        PitchMarkAnalysis result;
        if (samples == nullptr || count < 64
            || !std::isfinite(sampleRate) || sampleRate < 8000.0
            || !std::isfinite(frequencyHz) || frequencyHz <= 0.0f
            || preferredSlopePolarity < -1 || preferredSlopePolarity > 1)
            return result;

        for (std::size_t i = 0; i < count; ++i)
            if (!std::isfinite(samples[i]))
                return result;

        const float initialPeriod = static_cast<float>(sampleRate / frequencyHz);
        if (!std::isfinite(initialPeriod)
            || initialPeriod < minimumPeriodSamples
            || initialPeriod > maximumPeriodSamples)
            return result;

        int slopePolarity = preferredSlopePolarity;
        float seedPosition = preferredSeedPosition;
        if (seedPosition >= 0.0f)
        {
            // Reuse a previously validated mark in the shared audio of two
            // overlapping frames. This avoids selecting a different strongest
            // edge solely because the analysis window moved.
            if (!std::isfinite(seedPosition) || seedPosition < 2.0f
                || seedPosition > static_cast<float>(count - 2)
                || slopePolarity == 0)
                return result;
        }
        else
        {
            const int seedMinimum = std::max(
                2, static_cast<int>(std::floor(initialPeriod * 0.65f)));
            const int seedMaximum = std::min(
                static_cast<int>(count) - 2,
                static_cast<int>(std::ceil(initialPeriod * 1.65f)));
            if (seedMaximum <= seedMinimum)
                return result;

            if (slopePolarity == 0)
            {
                double positiveSlopeEnergy = 0.0;
                double negativeSlopeEnergy = 0.0;
                for (int i = seedMinimum; i <= seedMaximum; ++i)
                {
                    const float slope = samples[static_cast<std::size_t>(i + 1)]
                                      - samples[static_cast<std::size_t>(i - 1)];
                    positiveSlopeEnergy += static_cast<double>(std::max(0.0f, slope))
                                         * std::max(0.0f, slope);
                    negativeSlopeEnergy += static_cast<double>(std::max(0.0f, -slope))
                                         * std::max(0.0f, -slope);
                }
                slopePolarity = positiveSlopeEnergy >= negativeSlopeEnergy ? 1 : -1;
            }

            const auto slopeAt = [samples, slopePolarity](int index) noexcept
            {
                return static_cast<float>(slopePolarity)
                    * (samples[static_cast<std::size_t>(index + 1)]
                     - samples[static_cast<std::size_t>(index - 1)]);
            };

            int seedIndex = -1;
            float strongestSlope = 0.0f;
            for (int i = seedMinimum; i <= seedMaximum; ++i)
            {
                const float slope = slopeAt(i);
                if (slope > strongestSlope)
                {
                    strongestSlope = slope;
                    seedIndex = i;
                }
            }
            if (seedIndex < 0 || strongestSlope < minimumSeedSlope)
                return result;

            seedPosition = static_cast<float>(seedIndex);
            if (seedIndex > seedMinimum && seedIndex < seedMaximum)
            {
                const float left = slopeAt(seedIndex - 1);
                const float centre = slopeAt(seedIndex);
                const float right = slopeAt(seedIndex + 1);
                const float denominator = left - 2.0f * centre + right;
                if (std::abs(denominator) > 1.0e-8f)
                    seedPosition += std::clamp(
                        0.5f * (left - right) / denominator, -0.5f, 0.5f);
            }
        }

        result.slopePolarity = slopePolarity;
        result.positions[0] = seedPosition;
        result.count = 1;
        float periodEstimate = initialPeriod;
        float previousPeriodDelta = 0.0f;
        float lastPeriodDelta = 0.0f;
        double correlationSum = 0.0;

        while (result.count < PitchMarkAnalysis::capacity)
        {
            const float trend = previousPeriodDelta * lastPeriodDelta > 0.0f
                ? std::clamp(lastPeriodDelta, -0.04f * periodEstimate,
                             0.04f * periodEstimate)
                : 0.0f;
            const float predictedPeriod = std::clamp(
                periodEstimate + trend, minimumPeriodSamples, maximumPeriodSamples);
            const int lagMinimum = std::max(2, static_cast<int>(
                std::floor(predictedPeriod * searchLowerRatio)));
            const int lagMaximum = std::min(maximumLagSamples, static_cast<int>(
                std::ceil(predictedPeriod * searchUpperRatio)));

            const float previousMark = result.positions[result.count - 1];
            const int templateStart = -static_cast<int>(std::ceil(predictedPeriod * templateBackPeriods));
            const int templateEnd = static_cast<int>(std::floor(predictedPeriod * templateForwardPeriods));
            const int templateLength = templateEnd - templateStart + 1;
            if (templateLength < minimumTemplateLength || templateLength > maximumTemplateLength)
                break;

            const int maximumLagWithSupport = static_cast<int>(
                std::floor(static_cast<float>(count - 2) - previousMark
                           - static_cast<float>(templateEnd)));
            const int searchEnd = std::min(lagMaximum, maximumLagWithSupport);
            if (searchEnd < lagMinimum)
                break;

            std::array<float, maximumLagSamples + 1> correlations {};
            correlations.fill(-1.0f);
            float bestCorrelation = -1.0f;
            int bestLag = -1;
            for (int lag = lagMinimum; lag <= searchEnd; ++lag)
            {
                const float candidate = normalisedCorrelation(
                    samples, count, previousMark, previousMark + static_cast<float>(lag),
                    templateStart, templateEnd);
                correlations[static_cast<std::size_t>(lag)] = candidate;
                if (candidate > bestCorrelation)
                {
                    bestCorrelation = candidate;
                    bestLag = lag;
                }
            }

            if (bestLag < 0 || bestCorrelation < minimumCorrelation)
                break;

            // If the analysis window truncated the expected lag search and the
            // best peak sits at that artificial edge, do not create a false mark.
            // A later overlapping frame will have the full correlation support.
            if (searchEnd < lagMaximum && bestLag >= searchEnd - 1)
                break;

            float refinedLag = static_cast<float>(bestLag);
            if (bestLag > lagMinimum && bestLag < searchEnd)
            {
                const float left = correlations[static_cast<std::size_t>(bestLag - 1)];
                const float centre = correlations[static_cast<std::size_t>(bestLag)];
                const float right = correlations[static_cast<std::size_t>(bestLag + 1)];
                const float denominator = left - 2.0f * centre + right;
                if (std::abs(denominator) > 1.0e-7f)
                    refinedLag += std::clamp(
                        0.5f * (left - right) / denominator, -0.5f, 0.5f);
            }

            const float measuredPeriod = refinedLag;
            result.positions[result.count++] = previousMark + measuredPeriod;
            correlationSum += bestCorrelation;
            previousPeriodDelta = lastPeriodDelta;
            lastPeriodDelta = measuredPeriod - periodEstimate;
            periodEstimate = measuredPeriod;
        }

        if (result.count < 2)
            return result;

        const std::size_t periodCount = result.count - 1;
        result.averagePeriodSamples =
            (result.positions[result.count - 1] - result.positions[0])
            / static_cast<float>(periodCount);
        result.averageCorrelation = static_cast<float>(
            correlationSum / static_cast<double>(periodCount));

        double squaredPeriodError = 0.0;
        for (std::size_t i = 1; i < result.count; ++i)
        {
            const float measuredPeriod = result.positions[i] - result.positions[i - 1];
            const float deviation = measuredPeriod - result.averagePeriodSamples;
            squaredPeriodError += static_cast<double>(deviation) * deviation;
            result.maximumPeriodDeviationSamples = std::max(
                result.maximumPeriodDeviationSamples, std::abs(deviation));
        }
        result.periodJitterRmsSamples = static_cast<float>(
            std::sqrt(squaredPeriodError / static_cast<double>(periodCount)));
        result.valid = std::isfinite(result.averagePeriodSamples)
            && std::isfinite(result.averageCorrelation)
            && std::isfinite(result.periodJitterRmsSamples)
            && std::isfinite(result.maximumPeriodDeviationSamples)
            && result.averageCorrelation >= minimumCorrelation;
        return result;
    }

private:
    static float sampleAt(const float* samples, std::size_t count, float position) noexcept
    {
        if (!std::isfinite(position) || position < 0.0f
            || position >= static_cast<float>(count - 1))
            return 0.0f;

        const auto index = static_cast<std::size_t>(position);
        const float fraction = position - static_cast<float>(index);
        return samples[index] + fraction * (samples[index + 1] - samples[index]);
    }

    static float normalisedCorrelation(const float* samples, std::size_t count,
                                       float referenceMark, float candidateMark,
                                       int firstOffset, int lastOffset) noexcept
    {
        const int length = lastOffset - firstOffset + 1;
        if (length <= 1)
            return -1.0f;

        double referenceSum = 0.0;
        double candidateSum = 0.0;
        for (int i = firstOffset; i <= lastOffset; ++i)
        {
            const float reference = sampleAt(samples, count, referenceMark + static_cast<float>(i));
            const float candidate = sampleAt(samples, count, candidateMark + static_cast<float>(i));
            referenceSum += reference;
            candidateSum += candidate;
        }

        const double referenceMean = referenceSum / static_cast<double>(length);
        const double candidateMean = candidateSum / static_cast<double>(length);
        double covariance = 0.0;
        double referenceEnergy = 0.0;
        double candidateEnergy = 0.0;
        for (int i = firstOffset; i <= lastOffset; ++i)
        {
            const double reference = sampleAt(
                samples, count, referenceMark + static_cast<float>(i)) - referenceMean;
            const double candidate = sampleAt(
                samples, count, candidateMark + static_cast<float>(i)) - candidateMean;
            covariance += reference * candidate;
            referenceEnergy += reference * reference;
            candidateEnergy += candidate * candidate;
        }

        const double denominator = std::sqrt(referenceEnergy * candidateEnergy);
        if (denominator < minimumCorrelationEnergy)
            return -1.0f;
        return static_cast<float>(std::clamp(covariance / denominator, -1.0, 1.0));
    }

    static constexpr float minimumPeriodSamples = 8.0f;
    static constexpr float maximumPeriodSamples = 512.0f;
    static constexpr float minimumSeedSlope = 1.0e-5f;
    static constexpr float searchLowerRatio = 0.90f;
    static constexpr float searchUpperRatio = 1.10f;
    static constexpr float templateBackPeriods = 0.60f;
    static constexpr float templateForwardPeriods = 0.10f;
    static constexpr float minimumCorrelation = 0.50f;
    static constexpr float minimumCorrelationEnergy = 1.0e-12;
    static constexpr int minimumTemplateLength = 8;
    static constexpr int maximumTemplateLength = 400;
    static constexpr int maximumLagSamples = 640;
    
};
}
