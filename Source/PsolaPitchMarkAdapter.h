#pragma once

#include "PitchMarkAnalyzer.h"
#include "PsolaAnalysisClock.h"
#include "PsolaGrainScheduler.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace spirit {

struct PsolaPitchMarkAdapterStats {
    std::uint64_t validFrames = 0;
    std::uint64_t rejectedFrames = 0;
    std::uint64_t acceptedMarks = 0;
    std::uint64_t duplicateMarks = 0;
    std::uint64_t invalidMarks = 0;
    std::uint64_t schedulerRejectedMarks = 0;
};

// Converts frame-relative marks from the decimated analysis domain into
// fractional absolute host-sample positions. The caller must provide the host
// timestamp corresponding to the final sample in the analysis frame, after
// accounting for any FIR group delay.
class PsolaPitchMarkAdapter final {
public:
    static constexpr double duplicateToleranceSamples = 0.05;

    void reset() noexcept {
        lastPublishedHostSample_ = invalidPosition;
        stats_ = {};
    }

    bool pushFrame(const PitchMarkAnalysis& analysis,
                   std::size_t frameLength,
                   const PsolaAnalysisClock& analysisClock,
                   PsolaGrainScheduler& scheduler) noexcept {
        if (!analysisClock.hasTimestamp()) {
            ++stats_.rejectedFrames;
            return false;
        }
        return pushFrame(analysis, frameLength,
                         analysisClock.latestEffectiveHostSamplePosition(),
                         analysisClock.decimationFactor(), scheduler);
    }

    bool pushFrame(const PitchMarkAnalysis& analysis,
                   std::size_t frameLength,
                   double latestAnalysisSampleHostPosition,
                   std::uint32_t decimationFactor,
                   PsolaGrainScheduler& scheduler) noexcept {
        if (!analysis.valid || analysis.count < 2
            || analysis.count > PitchMarkAnalysis::capacity
            || frameLength < 64
            || !std::isfinite(latestAnalysisSampleHostPosition)
            || latestAnalysisSampleHostPosition < 0.0
            || decimationFactor == 0
            || frameLength - 1 > static_cast<std::size_t>(
                std::numeric_limits<std::uint64_t>::max() / decimationFactor)) {
            ++stats_.rejectedFrames;
            return false;
        }

        const double frameSpanHostSamples =
            static_cast<double>(frameLength - 1)
            * static_cast<double>(decimationFactor);
        const double frameStartHostSample =
            latestAnalysisSampleHostPosition - frameSpanHostSamples;
        if (!std::isfinite(frameStartHostSample)) {
            ++stats_.rejectedFrames;
            return false;
        }

        float previousFramePosition = -1.0f;
        for (std::size_t i = 0; i < analysis.count; ++i) {
            const float position = analysis.positions[i];
            if (!std::isfinite(position) || position < 0.0f
                || position > static_cast<float>(frameLength - 1)
                || (i > 0 && position <= previousFramePosition)) {
                ++stats_.rejectedFrames;
                return false;
            }
            previousFramePosition = position;
        }

        ++stats_.validFrames;
        for (std::size_t i = 0; i < analysis.count; ++i) {
            const double hostPosition = frameStartHostSample
                + static_cast<double>(analysis.positions[i])
                    * static_cast<double>(decimationFactor);
            if (!std::isfinite(hostPosition) || hostPosition < 0.0) {
                ++stats_.invalidMarks;
                continue;
            }

            if (lastPublishedHostSample_ != invalidPosition
                && hostPosition <= lastPublishedHostSample_ + duplicateToleranceSamples) {
                ++stats_.duplicateMarks;
                continue;
            }

            if (scheduler.pushInputMark(hostPosition)) {
                lastPublishedHostSample_ = hostPosition;
                ++stats_.acceptedMarks;
            } else {
                ++stats_.schedulerRejectedMarks;
            }
        }
        return true;
    }

    double lastPublishedHostSample() const noexcept {
        return lastPublishedHostSample_;
    }

    const PsolaPitchMarkAdapterStats& stats() const noexcept {
        return stats_;
    }

private:
    static constexpr double invalidPosition = -1.0;
    double lastPublishedHostSample_ = invalidPosition;
    PsolaPitchMarkAdapterStats stats_ {};
};

} // namespace spirit
