#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace spirit {

struct PsolaAnalysisClockStats {
    std::uint64_t recordedAnalysisSamples = 0;
    std::uint64_t discontinuities = 0;
};

// Tracks the absolute host-sample position represented by the latest output
// of RealtimeTuner's causal, linear-phase decimator. The FIR group delay must
// be supplied in host-rate samples; it is zero when the FIR is bypassed.
class PsolaAnalysisClock final {
public:
    bool prepare(std::uint32_t decimationFactor,
                 std::uint32_t firGroupDelayHostSamples) noexcept {
        if (decimationFactor == 0
            || firGroupDelayHostSamples > 4096u)
            return false;
        decimationFactor_ = decimationFactor;
        groupDelayHostSamples_ = firGroupDelayHostSamples;
        reset();
        prepared_ = true;
        return true;
    }

    void reset() noexcept {
        hasTimestamp_ = false;
        latestRawHostSample_ = 0;
        stats_ = {};
    }

    bool recordDecimatedSample(std::uint64_t rawHostSamplePosition) noexcept {
        if (!prepared_)
            return false;

        if (hasTimestamp_) {
            if (rawHostSamplePosition <= latestRawHostSample_
                || rawHostSamplePosition - latestRawHostSample_ != decimationFactor_)
                ++stats_.discontinuities;
        }

        latestRawHostSample_ = rawHostSamplePosition;
        hasTimestamp_ = true;
        ++stats_.recordedAnalysisSamples;
        return true;
    }

    bool hasTimestamp() const noexcept { return hasTimestamp_; }
    std::uint32_t decimationFactor() const noexcept { return decimationFactor_; }
    std::uint32_t groupDelayHostSamples() const noexcept { return groupDelayHostSamples_; }

    // May be negative during startup because a causal FIR's effective centre
    // precedes the first host sample. Consumers must preserve that sign.
    double latestEffectiveHostSamplePosition() const noexcept {
        if (!hasTimestamp_)
            return std::numeric_limits<double>::quiet_NaN();
        return static_cast<double>(latestRawHostSample_)
             - static_cast<double>(groupDelayHostSamples_);
    }

    double frameStartHostSamplePosition(std::size_t frameLength) const noexcept {
        if (!hasTimestamp_ || frameLength == 0)
            return std::numeric_limits<double>::quiet_NaN();
        return latestEffectiveHostSamplePosition()
             - static_cast<double>(frameLength - 1)
                 * static_cast<double>(decimationFactor_);
    }

    std::uint64_t latestRawHostSamplePosition() const noexcept {
        return latestRawHostSample_;
    }

    const PsolaAnalysisClockStats& stats() const noexcept { return stats_; }

private:
    std::uint32_t decimationFactor_ = 1;
    std::uint32_t groupDelayHostSamples_ = 0;
    bool prepared_ = false;
    bool hasTimestamp_ = false;
    std::uint64_t latestRawHostSample_ = 0;
    PsolaAnalysisClockStats stats_ {};
};

} // namespace spirit
