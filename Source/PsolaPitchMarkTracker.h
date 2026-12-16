#pragma once

#include "PitchMarkAnalyzer.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace spirit {

struct PsolaPitchMarkTrackerStats {
    std::uint64_t anchoredFrames = 0;
    std::uint64_t freeRunningFrames = 0;
    std::uint64_t timelineDiscontinuities = 0;
    std::uint64_t invalidFrames = 0;
    std::uint64_t committedFrames = 0;
};

// Carries a validated fractional pitch mark from the shared audio region of
// one analysis frame into the next. It does not smooth or fabricate marks:
// the inherited mark is an exact coordinate in samples that occur in both
// windows, and the normal correlation analyser extends the chain from there.
class PsolaPitchMarkTracker final {
public:
    bool prepare(double analysisSampleRate,
                 std::uint32_t decimationFactor,
                 std::uint32_t frameHopAnalysisSamples,
                 std::uint32_t frameLengthAnalysisSamples) noexcept {
        if (!std::isfinite(analysisSampleRate) || analysisSampleRate < 8000.0
            || analysisSampleRate > 96000.0
            || decimationFactor == 0 || frameHopAnalysisSamples == 0
            || frameLengthAnalysisSamples < 64
            || frameHopAnalysisSamples >= frameLengthAnalysisSamples)
            return false;

        analysisSampleRate_ = analysisSampleRate;
        decimationFactor_ = decimationFactor;
        frameHopAnalysisSamples_ = frameHopAnalysisSamples;
        frameLengthAnalysisSamples_ = frameLengthAnalysisSamples;
        expectedFrameHopHostSamples_ =
            static_cast<std::uint64_t>(decimationFactor) * frameHopAnalysisSamples;
        prepared_ = true;
        reset();
        return true;
    }

    void reset() noexcept {
        invalidate();
        stats_ = {};
        lastFrameUsedAnchor_ = false;
    }

    // Clear only the phase reference. Diagnostics remain cumulative until reset.
    void invalidate() noexcept {
        hasPreviousFrame_ = false;
        previousFrameEndHostSample_ = 0.0;
        previousAnalysis_ = {};
        lastFrameUsedAnchor_ = false;
    }

    PitchMarkAnalysis analyse(const float* samples,
                             std::size_t sampleCount,
                             float frequencyHz,
                             double frameEndHostSample,
                             bool voiced) noexcept {
        lastFrameUsedAnchor_ = false;
        if (!prepared_ || samples == nullptr
            || sampleCount != frameLengthAnalysisSamples_
            || !std::isfinite(frameEndHostSample) || frameEndHostSample < 0.0) {
            ++stats_.invalidFrames;
            invalidate();
            return {};
        }

        if (!voiced) {
            invalidate();
            return {};
        }
        if (!std::isfinite(frequencyHz) || frequencyHz <= 0.0f) {
            ++stats_.invalidFrames;
            invalidate();
            return {};
        }

        const double currentStartHostSample = frameEndHostSample
            - static_cast<double>(sampleCount - 1)
                * static_cast<double>(decimationFactor_);

        if (hasPreviousFrame_) {
            const double frameDelta = frameEndHostSample - previousFrameEndHostSample_;
            if (frameDelta <= 0.0
                || std::abs(frameDelta
                    - static_cast<double>(expectedFrameHopHostSamples_)) > 0.75) {
                ++stats_.timelineDiscontinuities;
                invalidate();
            } else if (previousAnalysis_.valid
                       && previousAnalysis_.count >= 3
                       && previousAnalysis_.slopePolarity != 0) {
                const double previousStartHostSample = previousFrameEndHostSample_
                    - static_cast<double>(frameLengthAnalysisSamples_ - 1)
                        * static_cast<double>(decimationFactor_);
                const float expectedPeriod = static_cast<float>(
                    analysisSampleRate_ / static_cast<double>(frequencyHz));
                const double minimumAnchor = std::max(
                    2.0, std::ceil(static_cast<double>(expectedPeriod) * 0.65));
                const double maximumAnchor = static_cast<double>(sampleCount - 2)
                    - std::ceil(static_cast<double>(expectedPeriod) * 0.10);

                // The same physical mark has a different frame-relative
                // coordinate after the analysis window advances. Translate it
                // through the host-sample clock, then reuse it without moving
                // its fractional position.
                for (std::size_t i = 0; i + 1 < previousAnalysis_.count; ++i) {
                    const double previousMarkHostSample = previousStartHostSample
                        + static_cast<double>(previousAnalysis_.positions[i])
                            * static_cast<double>(decimationFactor_);
                    const double currentPosition =
                        (previousMarkHostSample - currentStartHostSample)
                        / static_cast<double>(decimationFactor_);
                    if (currentPosition < minimumAnchor
                        || currentPosition > maximumAnchor)
                        continue;

                    const auto anchored = PitchMarkAnalyzer::analyse(
                        samples, sampleCount, analysisSampleRate_, frequencyHz,
                        previousAnalysis_.slopePolarity,
                        static_cast<float>(currentPosition));
                    lastFrameUsedAnchor_ = true;
                    ++stats_.anchoredFrames;
                    return anchored;
                }
            }
        }

        ++stats_.freeRunningFrames;
        return PitchMarkAnalyzer::analyse(
            samples, sampleCount, analysisSampleRate_, frequencyHz);
    }

    void commit(const PitchMarkAnalysis& analysis,
                double frameEndHostSample) noexcept {
        if (!prepared_ || !analysis.valid || analysis.count < 3
            || analysis.count > PitchMarkAnalysis::capacity
            || !std::isfinite(frameEndHostSample) || frameEndHostSample < 0.0) {
            invalidate();
            return;
        }

        for (std::size_t i = 0; i < analysis.count; ++i) {
            if (!std::isfinite(analysis.positions[i])
                || analysis.positions[i] < 0.0f
                || analysis.positions[i]
                    > static_cast<float>(frameLengthAnalysisSamples_ - 1)
                || (i > 0 && analysis.positions[i] <= analysis.positions[i - 1])) {
                ++stats_.invalidFrames;
                invalidate();
                return;
            }
        }

        previousAnalysis_ = analysis;
        previousFrameEndHostSample_ = frameEndHostSample;
        hasPreviousFrame_ = true;
        ++stats_.committedFrames;
    }

    bool lastFrameUsedAnchor() const noexcept { return lastFrameUsedAnchor_; }
    const PsolaPitchMarkTrackerStats& stats() const noexcept { return stats_; }

private:
    double analysisSampleRate_ = 24000.0;
    std::uint32_t decimationFactor_ = 1;
    std::uint32_t frameHopAnalysisSamples_ = 0;
    std::uint32_t frameLengthAnalysisSamples_ = 0;
    std::uint64_t expectedFrameHopHostSamples_ = 0;
    bool prepared_ = false;
    bool hasPreviousFrame_ = false;
    double previousFrameEndHostSample_ = 0.0;
    PitchMarkAnalysis previousAnalysis_ {};
    bool lastFrameUsedAnchor_ = false;
    PsolaPitchMarkTrackerStats stats_ {};
};

} // namespace spirit
