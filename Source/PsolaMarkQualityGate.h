#pragma once

#include "PitchMarkAnalyzer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace spirit {

enum class PsolaMarkMotion : std::uint8_t {
    stable,
    vibratoLike,
    portamentoLike,
    complex
};

enum class PsolaMarkRejectReason : std::uint8_t {
    none,
    notPrepared,
    unvoiced,
    invalidFrame,
    insufficientMarks,
    weakCorrelation,
    invalidPeriod,
    excessiveCycleStep,
    excessivePeriodSpread,
    excessiveResidualJitter,
    detectorDisagreement,
    timelineDiscontinuity,
    polarityChange,
    lowConfidence
};

struct PsolaMarkQualityStats {
    std::uint64_t acceptedFrames = 0;
    std::uint64_t notPrepared = 0;
    std::uint64_t unvoicedFrames = 0;
    std::uint64_t invalidFrames = 0;
    std::uint64_t insufficientMarks = 0;
    std::uint64_t weakCorrelation = 0;
    std::uint64_t invalidPeriods = 0;
    std::uint64_t excessiveCycleSteps = 0;
    std::uint64_t excessivePeriodSpread = 0;
    std::uint64_t excessiveResidualJitter = 0;
    std::uint64_t detectorDisagreements = 0;
    std::uint64_t timelineDiscontinuities = 0;
    std::uint64_t polarityChanges = 0;
    std::uint64_t lowConfidenceFrames = 0;
};

struct PsolaMarkQuality {
    bool accepted = false;
    PsolaMarkRejectReason rejection = PsolaMarkRejectReason::notPrepared;
    PsolaMarkMotion motion = PsolaMarkMotion::stable;
    float confidence = 0.0f;
    float medianPeriodSamples = 0.0f;
    float meanPeriodSamples = 0.0f;
    float residualJitterRatio = 0.0f;
    float maximumCycleStepRatio = 0.0f;
    float periodExcursionRatio = 0.0f;
    float detectorDisagreementCents = 0.0f;
};

// Streaming frame-quality gate for the experimental PSOLA path. It preserves
// genuine periodic pitch motion (vibrato/portamento) but refuses broken cycle
// chains, octave disagreements, weak correlation and host-clock discontinuity.
// No allocations, locks or audio processing occur here.
class PsolaMarkQualityGate final {
public:
    static constexpr std::size_t maximumPeriods = PitchMarkAnalysis::capacity - 1;

    bool prepare(double analysisSampleRate, std::uint32_t decimationFactor,
                 std::uint32_t frameHopAnalysisSamples) noexcept {
        if (!std::isfinite(analysisSampleRate) || analysisSampleRate < 8000.0
            || analysisSampleRate > 96000.0
            || decimationFactor == 0 || frameHopAnalysisSamples == 0)
            return false;
        analysisSampleRate_ = analysisSampleRate;
        decimationFactor_ = decimationFactor;
        frameHopAnalysisSamples_ = frameHopAnalysisSamples;
        expectedFrameHopHostSamples_ =
            static_cast<std::uint64_t>(decimationFactor) * frameHopAnalysisSamples;
        minimumPeriodSamples_ = std::max(8.0, analysisSampleRate / 2400.0);
        maximumPeriodSamples_ = std::min(512.0, analysisSampleRate / 27.5);
        prepared_ = true;
        reset();
        return true;
    }

    void reset() noexcept {
        hasPreviousFrameTimestamp_ = false;
        previousFrameEndHostSample_ = 0.0;
        expectedSlopePolarity_ = 0;
        stats_ = {};
    }

    PsolaMarkQuality evaluate(const PitchMarkAnalysis& analysis,
                              float detectorFrequencyHz,
                              double frameEndHostSample,
                              bool voiced) noexcept {
        PsolaMarkQuality result;
        if (!prepared_) {
            result.rejection = PsolaMarkRejectReason::notPrepared;
            ++stats_.notPrepared;
            return result;
        }

        if (!std::isfinite(frameEndHostSample) || frameEndHostSample < 0.0) {
            result.rejection = PsolaMarkRejectReason::invalidFrame;
            ++stats_.invalidFrames;
            return result;
        }

        if (hasPreviousFrameTimestamp_) {
            const double delta = frameEndHostSample - previousFrameEndHostSample_;
            if (delta <= 0.0
                || std::abs(delta - static_cast<double>(expectedFrameHopHostSamples_)) > 0.75) {
                previousFrameEndHostSample_ = frameEndHostSample;
                ++stats_.timelineDiscontinuities;
                result.rejection = PsolaMarkRejectReason::timelineDiscontinuity;
                return result;
            }
        }
        previousFrameEndHostSample_ = frameEndHostSample;
        hasPreviousFrameTimestamp_ = true;

        if (!voiced) {
            expectedSlopePolarity_ = 0;
            result.rejection = PsolaMarkRejectReason::unvoiced;
            ++stats_.unvoicedFrames;
            return result;
        }

        if (!analysis.valid || analysis.count > PitchMarkAnalysis::capacity
            || !std::isfinite(analysis.averageCorrelation)
            || analysis.averageCorrelation < -1.0f || analysis.averageCorrelation > 1.0001f
            || !std::isfinite(analysis.averagePeriodSamples)
            || !std::isfinite(detectorFrequencyHz) || detectorFrequencyHz <= 0.0f
            || analysis.slopePolarity < -1 || analysis.slopePolarity > 1) {
            result.rejection = PsolaMarkRejectReason::invalidFrame;
            ++stats_.invalidFrames;
            return result;
        }
        if (analysis.count < 3) {
            result.rejection = PsolaMarkRejectReason::insufficientMarks;
            ++stats_.insufficientMarks;
            return result;
        }
        if (analysis.averageCorrelation < minimumAverageCorrelation) {
            result.rejection = PsolaMarkRejectReason::weakCorrelation;
            ++stats_.weakCorrelation;
            return result;
        }

        if (expectedSlopePolarity_ != 0
            && analysis.slopePolarity != 0
            && analysis.slopePolarity != expectedSlopePolarity_) {
            // Reject this frame, move the expected phase to the newly observed
            // polarity, and let the caller flush the old pending grain stream.
            expectedSlopePolarity_ = analysis.slopePolarity;
            result.rejection = PsolaMarkRejectReason::polarityChange;
            ++stats_.polarityChanges;
            return result;
        }
        if (expectedSlopePolarity_ == 0 && analysis.slopePolarity != 0)
            expectedSlopePolarity_ = analysis.slopePolarity;

        std::array<double, maximumPeriods> periods {};
        const std::size_t periodCount = analysis.count - 1;
        double periodSum = 0.0;
        for (std::size_t i = 0; i < analysis.count; ++i) {
            const float position = analysis.positions[i];
            if (!std::isfinite(position) || position < 0.0f
                || (i > 0 && position <= analysis.positions[i - 1])) {
                result.rejection = PsolaMarkRejectReason::invalidFrame;
                ++stats_.invalidFrames;
                return result;
            }
            if (i > 0) {
                const double period = static_cast<double>(position)
                                    - static_cast<double>(analysis.positions[i - 1]);
                if (!std::isfinite(period) || period < minimumPeriodSamples_
                    || period > maximumPeriodSamples_) {
                    result.rejection = PsolaMarkRejectReason::invalidPeriod;
                    ++stats_.invalidPeriods;
                    return result;
                }
                periods[i - 1] = period;
                periodSum += period;
            }
        }

        result.meanPeriodSamples = static_cast<float>(
            periodSum / static_cast<double>(periodCount));
        if (!std::isfinite(result.meanPeriodSamples)
            || result.meanPeriodSamples <= 0.0f) {
            result.rejection = PsolaMarkRejectReason::invalidPeriod;
            ++stats_.invalidPeriods;
            return result;
        }

        auto sorted = periods;
        std::sort(sorted.begin(), sorted.begin() + static_cast<std::ptrdiff_t>(periodCount));
        const double median = periodCount % 2 == 0
            ? 0.5 * (sorted[periodCount / 2 - 1] + sorted[periodCount / 2])
            : sorted[periodCount / 2];
        result.medianPeriodSamples = static_cast<float>(median);
        if (!std::isfinite(median) || median < minimumPeriodSamples_
            || median > maximumPeriodSamples_) {
            result.rejection = PsolaMarkRejectReason::invalidPeriod;
            ++stats_.invalidPeriods;
            return result;
        }

        double maximumStep = 0.0;
        double maximumSpread = 0.0;
        double minimumMeasuredPeriod = std::numeric_limits<double>::infinity();
        double maximumMeasuredPeriod = 0.0;
        std::size_t positiveSteps = 0;
        std::size_t negativeSteps = 0;
        std::size_t meaningfulSteps = 0;
        for (std::size_t i = 1; i < periodCount; ++i) {
            const double previous = periods[i - 1];
            const double current = periods[i];
            const double step = (current - previous) / median;
            maximumStep = std::max(maximumStep, std::abs(step));
            if (step > motionStepDeadband) {
                ++positiveSteps;
                ++meaningfulSteps;
            } else if (step < -motionStepDeadband) {
                ++negativeSteps;
                ++meaningfulSteps;
            }
        }
        for (std::size_t i = 0; i < periodCount; ++i) {
            maximumSpread = std::max(maximumSpread, std::abs(periods[i] - median) / median);
            minimumMeasuredPeriod = std::min(minimumMeasuredPeriod, periods[i]);
            maximumMeasuredPeriod = std::max(maximumMeasuredPeriod, periods[i]);
        }
        result.maximumCycleStepRatio = static_cast<float>(maximumStep);
        result.periodExcursionRatio = static_cast<float>(
            (maximumMeasuredPeriod - minimumMeasuredPeriod) / median);

        const double periodSummaryError = std::abs(
            static_cast<double>(analysis.averagePeriodSamples) - result.meanPeriodSamples)
            / median;
        if (!std::isfinite(periodSummaryError) || periodSummaryError > 0.05) {
            result.rejection = PsolaMarkRejectReason::invalidFrame;
            ++stats_.invalidFrames;
            return result;
        }

        if (maximumStep > maximumAllowedCycleStep) {
            result.rejection = PsolaMarkRejectReason::excessiveCycleStep;
            ++stats_.excessiveCycleSteps;
            return result;
        }
        if (maximumSpread > maximumAllowedPeriodSpread) {
            result.rejection = PsolaMarkRejectReason::excessivePeriodSpread;
            ++stats_.excessivePeriodSpread;
            return result;
        }

        // Fit and remove a linear period trend. That stops a real portamento
        // from being mistaken for random pitch-mark jitter.
        const double meanIndex = 0.5 * static_cast<double>(periodCount - 1);
        double covariance = 0.0;
        double indexEnergy = 0.0;
        for (std::size_t i = 0; i < periodCount; ++i) {
            const double x = static_cast<double>(i) - meanIndex;
            covariance += x * (periods[i] - result.meanPeriodSamples);
            indexEnergy += x * x;
        }
        const double slope = indexEnergy > 0.0 ? covariance / indexEnergy : 0.0;
        double residualEnergy = 0.0;
        for (std::size_t i = 0; i < periodCount; ++i) {
            const double predicted = static_cast<double>(result.meanPeriodSamples)
                + slope * (static_cast<double>(i) - meanIndex);
            const double residual = periods[i] - predicted;
            residualEnergy += residual * residual;
        }
        result.residualJitterRatio = static_cast<float>(
            std::sqrt(residualEnergy / static_cast<double>(periodCount)) / median);
        if (!std::isfinite(result.residualJitterRatio)
            || result.residualJitterRatio > maximumResidualJitter) {
            result.rejection = PsolaMarkRejectReason::excessiveResidualJitter;
            ++stats_.excessiveResidualJitter;
            return result;
        }

        const double markFrequency = analysisSampleRate_ / median;
        const double disagreement = std::abs(1200.0
            * std::log2(markFrequency / static_cast<double>(detectorFrequencyHz)));
        result.detectorDisagreementCents = static_cast<float>(disagreement);
        if (!std::isfinite(disagreement) || disagreement > maximumDetectorDisagreementCents) {
            result.rejection = PsolaMarkRejectReason::detectorDisagreement;
            ++stats_.detectorDisagreements;
            return result;
        }

        // Dynamic voice motion is classified for diagnostics, never rejected
        // merely because it is vibrato or a smooth portamento.
        const double totalTrend = (periods[periodCount - 1] - periods[0]) / median;
        const double trendConsistency = meaningfulSteps > 0
            ? static_cast<double>(std::max(positiveSteps, negativeSteps))
                / static_cast<double>(meaningfulSteps) : 1.0;
        const bool hasReversals = positiveSteps > 0 && negativeSteps > 0;
        if (hasReversals && result.periodExcursionRatio >= minimumVibratoExcursion
            && std::abs(totalTrend) < maximumVibratoNetTrend)
            result.motion = PsolaMarkMotion::vibratoLike;
        else if (!hasReversals && std::abs(totalTrend) >= minimumPortamentoTrend
                 && trendConsistency >= minimumTrendConsistency)
            result.motion = PsolaMarkMotion::portamentoLike;
        else if (hasReversals && result.periodExcursionRatio >= complexMotionExcursion)
            result.motion = PsolaMarkMotion::complex;

        const double correlationWeight = std::clamp(
            (static_cast<double>(analysis.averageCorrelation) - minimumAverageCorrelation)
                / (1.0 - minimumAverageCorrelation), 0.0, 1.0);
        const double jitterWeight = std::clamp(
            1.0 - static_cast<double>(result.residualJitterRatio) / maximumResidualJitter,
            0.0, 1.0);
        const double pitchWeight = std::clamp(
            1.0 - disagreement / maximumDetectorDisagreementCents, 0.0, 1.0);
        result.confidence = static_cast<float>(
            correlationWeight * jitterWeight * pitchWeight);
        result.accepted = result.confidence >= minimumAcceptedConfidence;
        result.rejection = result.accepted
            ? PsolaMarkRejectReason::none
            : PsolaMarkRejectReason::lowConfidence;
        if (result.accepted)
            ++stats_.acceptedFrames;
        else
            ++stats_.lowConfidenceFrames;
        return result;
    }

    const PsolaMarkQualityStats& stats() const noexcept { return stats_; }

private:
    static constexpr double minimumAverageCorrelation = 0.55;
    static constexpr double maximumAllowedCycleStep = 0.18;
    static constexpr double maximumAllowedPeriodSpread = 0.25;
    static constexpr double maximumResidualJitter = 0.18;
    static constexpr double maximumDetectorDisagreementCents = 100.0;
    static constexpr double minimumAcceptedConfidence = 0.08;
    static constexpr double motionStepDeadband = 0.0025;
    static constexpr double minimumVibratoExcursion = 0.015;
    static constexpr double maximumVibratoNetTrend = 0.08;
    static constexpr double minimumPortamentoTrend = 0.015;
    static constexpr double minimumTrendConsistency = 0.75;
    static constexpr double complexMotionExcursion = 0.04;

    double analysisSampleRate_ = 24000.0;
    double minimumPeriodSamples_ = 8.0;
    double maximumPeriodSamples_ = 512.0;
    std::uint32_t decimationFactor_ = 1;
    std::uint32_t frameHopAnalysisSamples_ = 0;
    std::uint64_t expectedFrameHopHostSamples_ = 0;
    bool prepared_ = false;
    bool hasPreviousFrameTimestamp_ = false;
    double previousFrameEndHostSample_ = 0.0;
    int expectedSlopePolarity_ = 0;
    PsolaMarkQualityStats stats_ {};
};

} // namespace spirit
