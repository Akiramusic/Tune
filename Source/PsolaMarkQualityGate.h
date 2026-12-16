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
    lowConfidence,
    phaseDiscontinuity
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
    std::uint64_t phaseDiscontinuities = 0;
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
    float overlapMatchRatio = 1.0f;
    float overlapRmsPhaseErrorRatio = 0.0f;
    float overlapPeakPhaseErrorRatio = 0.0f;
    std::uint32_t overlapCandidateCount = 0;
};

// Streaming frame-quality gate for the experimental PSOLA path. It preserves
// genuine periodic pitch motion (vibrato/portamento) but refuses broken cycle
// chains, octave disagreements, weak correlation and host-clock discontinuity.
// No allocations, locks or audio processing occur here.
class PsolaMarkQualityGate final {
public:
    static constexpr std::size_t maximumPeriods = PitchMarkAnalysis::capacity - 1;

    bool prepare(double analysisSampleRate, std::uint32_t decimationFactor,
                 std::uint32_t frameHopAnalysisSamples,
                 std::uint32_t frameLengthAnalysisSamples = 0) noexcept {
        if (!std::isfinite(analysisSampleRate) || analysisSampleRate < 8000.0
            || analysisSampleRate > 96000.0
            || decimationFactor == 0 || frameHopAnalysisSamples == 0
            || (frameLengthAnalysisSamples != 0 && frameLengthAnalysisSamples < 64))
            return false;
        analysisSampleRate_ = analysisSampleRate;
        decimationFactor_ = decimationFactor;
        frameHopAnalysisSamples_ = frameHopAnalysisSamples;
        frameLengthAnalysisSamples_ = frameLengthAnalysisSamples;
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
        lastTimelineFrameEndHostSample_ = 0.0;
        previousFrameStartHostSample_ = previousFrameEndHostSample_ = 0.0;
        expectedSlopePolarity_ = 0;
        previousFrameMarkCount_ = 0;
        hasPreviousFrameMarks_ = false;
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
            const double delta = frameEndHostSample - lastTimelineFrameEndHostSample_;
            if (delta <= 0.0
                || std::abs(delta - static_cast<double>(expectedFrameHopHostSamples_)) > 0.75) {
                lastTimelineFrameEndHostSample_ = frameEndHostSample;
                hasPreviousFrameMarks_ = false;
                previousFrameMarkCount_ = 0;
                ++stats_.timelineDiscontinuities;
                result.rejection = PsolaMarkRejectReason::timelineDiscontinuity;
                return result;
            }
        }
        lastTimelineFrameEndHostSample_ = frameEndHostSample;
        hasPreviousFrameTimestamp_ = true;

        if (!voiced) {
            expectedSlopePolarity_ = 0;
            hasPreviousFrameMarks_ = false;
            previousFrameMarkCount_ = 0;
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
            hasPreviousFrameMarks_ = false;
            previousFrameMarkCount_ = 0;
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
                || (frameLengthAnalysisSamples_ != 0
                    && position > static_cast<float>(frameLengthAnalysisSamples_ - 1))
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
        if (!result.accepted) {
            result.rejection = PsolaMarkRejectReason::lowConfidence;
            ++stats_.lowConfidenceFrames;
            return result;
        }

        if (!checkOverlapPhaseAndStore(analysis, frameEndHostSample, median, result)) {
            result.accepted = false;
            result.rejection = PsolaMarkRejectReason::phaseDiscontinuity;
            ++stats_.phaseDiscontinuities;
            return result;
        }

        result.rejection = PsolaMarkRejectReason::none;
        ++stats_.acceptedFrames;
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
    static constexpr double minimumOverlapMatchRatio = 0.70;
    static constexpr double maximumOverlapRmsPhaseError = 0.06;
    static constexpr double maximumOverlapPeakPhaseError = 0.14;

    void storeFrameMarks(const PitchMarkAnalysis& analysis,
                         double frameEndHostSample) noexcept {
        const double frameSpan = static_cast<double>(frameLengthAnalysisSamples_ - 1)
                               * static_cast<double>(decimationFactor_);
        previousFrameStartHostSample_ = frameEndHostSample - frameSpan;
        previousFrameEndHostSample_ = frameEndHostSample;
        previousFrameMarkCount_ = analysis.count;
        for (std::size_t i = 0; i < analysis.count; ++i)
            previousFrameMarksHost_[i] = previousFrameStartHostSample_
                + static_cast<double>(analysis.positions[i])
                    * static_cast<double>(decimationFactor_);
        hasPreviousFrameMarks_ = true;
    }

    bool checkOverlapPhaseAndStore(const PitchMarkAnalysis& analysis,
                                   double frameEndHostSample,
                                   double medianPeriodAnalysisSamples,
                                   PsolaMarkQuality& quality) noexcept {
        if (frameLengthAnalysisSamples_ == 0) {
            return true;
        }

        const double currentStart = frameEndHostSample
            - static_cast<double>(frameLengthAnalysisSamples_ - 1)
                * static_cast<double>(decimationFactor_);
        const double currentEnd = frameEndHostSample;
        if (!hasPreviousFrameMarks_ || previousFrameMarkCount_ < 3) {
            storeFrameMarks(analysis, frameEndHostSample);
            return true;
        }

        const double overlapStart = std::max(currentStart, previousFrameStartHostSample_);
        const double overlapEnd = std::min(currentEnd, previousFrameEndHostSample_);
        const double periodHostSamples = medianPeriodAnalysisSamples
                                       * static_cast<double>(decimationFactor_);
        // PitchMarkAnalyzer cannot validate a mark too close to the previous
        // frame's right edge: its correlation template needs forward support.
        // Exclude that known unsupported tail from the shared-phase comparison,
        // otherwise a legitimate mark newly visible with full support in this
        // frame looks like a one-cycle phase jump. The 0.10-period term mirrors
        // PitchMarkAnalyzer::templateForwardPeriods; two extra samples cover
        // the analyzer's count-2 interpolation/search boundary.
        const double previousFrameSupportedEnd = overlapEnd
            - (2.0 + std::ceil(0.10 * medianPeriodAnalysisSamples))
                * static_cast<double>(decimationFactor_);
        if (overlapEnd - overlapStart < 2.5 * periodHostSamples) {
            storeFrameMarks(analysis, frameEndHostSample);
            return true;
        }

        std::size_t candidates = 0;
        std::size_t matches = 0;
        double squaredPhaseError = 0.0;
        double maximumPhaseError = 0.0;
        const double matchTolerance = std::max(1.0, periodHostSamples * 0.12);
        for (std::size_t i = 0; i < analysis.count; ++i) {
            const double currentMark = currentStart
                + static_cast<double>(analysis.positions[i])
                    * static_cast<double>(decimationFactor_);
            if (currentMark < overlapStart || currentMark > previousFrameSupportedEnd)
                continue;

            double nearestError = std::numeric_limits<double>::infinity();
            for (std::size_t j = 0; j < previousFrameMarkCount_; ++j)
                nearestError = std::min(nearestError,
                    std::abs(currentMark - previousFrameMarksHost_[j]));

            ++candidates;
            squaredPhaseError += nearestError * nearestError;
            maximumPhaseError = std::max(maximumPhaseError, nearestError);
            if (nearestError <= matchTolerance)
                ++matches;
        }

        const double matchRatio = candidates > 0
            ? static_cast<double>(matches) / static_cast<double>(candidates) : 1.0;
        const double rmsPhaseErrorRatio = candidates > 0
            ? std::sqrt(squaredPhaseError / static_cast<double>(candidates))
                / periodHostSamples : 0.0;
        const double maximumPhaseErrorRatio = maximumPhaseError / periodHostSamples;
        quality.overlapCandidateCount = static_cast<std::uint32_t>(candidates);
        quality.overlapMatchRatio = static_cast<float>(matchRatio);
        quality.overlapRmsPhaseErrorRatio = static_cast<float>(rmsPhaseErrorRatio);
        quality.overlapPeakPhaseErrorRatio = static_cast<float>(maximumPhaseErrorRatio);
        const bool enoughOverlapMarks = candidates >= 3;
        const bool phaseContinuous = !enoughOverlapMarks
            || (matchRatio >= minimumOverlapMatchRatio
                && rmsPhaseErrorRatio <= maximumOverlapRmsPhaseError
                && maximumPhaseErrorRatio <= maximumOverlapPeakPhaseError);

        // Re-anchor even after a rejected phase jump. The caller flushes the
        // old scheduler queue; the following frame must now agree with this
        // newly observed phase before marks are accepted again.
        storeFrameMarks(analysis, frameEndHostSample);
        return phaseContinuous;
    }

    double analysisSampleRate_ = 24000.0;
    double minimumPeriodSamples_ = 8.0;
    double maximumPeriodSamples_ = 512.0;
    std::uint32_t decimationFactor_ = 1;
    std::uint32_t frameHopAnalysisSamples_ = 0;
    std::uint32_t frameLengthAnalysisSamples_ = 0;
    std::uint64_t expectedFrameHopHostSamples_ = 0;
    std::array<double, PitchMarkAnalysis::capacity> previousFrameMarksHost_ {};
    std::size_t previousFrameMarkCount_ = 0;
    bool hasPreviousFrameMarks_ = false;
    double previousFrameStartHostSample_ = 0.0;
    double previousFrameEndHostSample_ = 0.0;
    bool prepared_ = false;
    bool hasPreviousFrameTimestamp_ = false;
    double lastTimelineFrameEndHostSample_ = 0.0;
    int expectedSlopePolarity_ = 0;
    PsolaMarkQualityStats stats_ {};
};

} // namespace spirit
