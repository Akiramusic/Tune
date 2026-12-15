#pragma once

#include "PsolaGrainScheduler.h"
#include "PsolaHybridTransition.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace spirit {

struct PsolaHybridLatencyPlan {
    static constexpr std::uint32_t maximumDelayAlignerSamples = 65535u;

    double sampleRate = 0.0;
    std::uint32_t signalsmithIntrinsicSamples = 0;
    std::uint32_t psolaRequiredSamples = 0;
    std::uint32_t signalsmithCompensationSamples = 0;
    std::uint32_t psolaCompensationSamples = 0;
    std::uint32_t commonOutputLatencySamples = 0;
    bool valid = false;

    bool prepare(double hostSampleRate,
                 std::uint32_t measuredSignalsmithLatency,
                 std::uint32_t analysisLookAheadSamples,
                 std::uint32_t maximumGrainHalfWindowSamples,
                 std::uint32_t futureMarkSupportSamples,
                 std::uint32_t maximumAllowedOutputLatency =
                     maximumDelayAlignerSamples) noexcept {
        valid = false;
        if (!std::isfinite(hostSampleRate) || hostSampleRate < 8000.0
            || hostSampleRate > 384000.0
            || maximumGrainHalfWindowSamples == 0
            || maximumAllowedOutputLatency == 0
            || maximumAllowedOutputLatency > maximumDelayAlignerSamples)
            return false;

        const std::uint64_t psolaLatency =
            static_cast<std::uint64_t>(analysisLookAheadSamples)
            + 2u * static_cast<std::uint64_t>(maximumGrainHalfWindowSamples)
            + static_cast<std::uint64_t>(futureMarkSupportSamples);
        if (psolaLatency == 0
            || psolaLatency > std::numeric_limits<std::uint32_t>::max())
            return false;

        const auto psola = static_cast<std::uint32_t>(psolaLatency);
        const auto common = std::max(measuredSignalsmithLatency, psola);
        if (common == 0 || common > maximumAllowedOutputLatency)
            return false;

        sampleRate = hostSampleRate;
        signalsmithIntrinsicSamples = measuredSignalsmithLatency;
        psolaRequiredSamples = psola;
        commonOutputLatencySamples = common;
        signalsmithCompensationSamples = common - measuredSignalsmithLatency;
        psolaCompensationSamples = common - psola;
        valid = true;
        return true;
    }

    bool pathsAreAligned() const noexcept {
        return valid
            && signalsmithIntrinsicSamples + signalsmithCompensationSamples
                == commonOutputLatencySamples
            && psolaRequiredSamples + psolaCompensationSamples
                == commonOutputLatencySamples;
    }

};

struct PsolaHybridAlignedSamples {
    float signalsmithLeft = 0.0f;
    float signalsmithRight = 0.0f;
    float psolaLeft = 0.0f;
    float psolaRight = 0.0f;
    bool signalsmithPrimed = false;
    bool psolaPrimed = false;
};

struct PsolaHybridAlignedOutput {
    float left = 0.0f;
    float right = 0.0f;
    PsolaHybridWeights weights {};
    bool bothPathsPrimed = false;
};

struct PsolaHybridLatencyStats {
    std::uint64_t processedSamples = 0;
    std::uint64_t nonFiniteInputs = 0;
    std::uint64_t resets = 0;
};

// Fixed-capacity, allocation-free compensation for the difference between
// measured Signalsmith latency and the calculated PSOLA latency. The caller
// passes the two branch outputs at the same host processing instant; this
// class delays only the faster branch so both are expressed at one common time.
// The host's reported plugin latency must be commonOutputLatencySamples.
class PsolaHybridAlignedMixer final {
public:
    static constexpr std::uint32_t maximumDelaySamples =
        PsolaHybridLatencyPlan::maximumDelayAlignerSamples;
    static constexpr std::size_t ringCapacity = maximumDelaySamples + 1u;

    bool prepare(const PsolaHybridLatencyPlan& plan, int channels) noexcept {
        if (!plan.pathsAreAligned() || channels < 1 || channels > 2
            || plan.signalsmithCompensationSamples > maximumDelaySamples
            || plan.psolaCompensationSamples > maximumDelaySamples)
            return false;

        plan_ = plan;
        channelCount_ = channels;
        prepared_ = true;
        reset();
        return true;
    }

    void reset() noexcept {
        writePosition_ = 0;
        samplesSinceReset_ = 0;
        stats_.processedSamples = 0;
        stats_.nonFiniteInputs = 0;
        ++stats_.resets;
        // The warm-up counter prevents reads until the requested delay has
        // been populated by this timeline. No ring clear is needed on reset.
    }

    bool processAlignedSample(float signalsmithLeft, float signalsmithRight,
                              float psolaLeft, float psolaRight,
                              PsolaHybridAlignedSamples& aligned) noexcept {
        if (!prepared_)
            return false;

        DelaySlot& slot = ring_[writePosition_];
        slot.signalsmithLeft = sanitize(signalsmithLeft);
        slot.signalsmithRight = channelCount_ > 1 ? sanitize(signalsmithRight) : 0.0f;
        slot.psolaLeft = sanitize(psolaLeft);
        slot.psolaRight = channelCount_ > 1 ? sanitize(psolaRight) : 0.0f;

        aligned = readDelayed();
        if (samplesSinceReset_ < static_cast<std::uint32_t>(ringCapacity))
            ++samplesSinceReset_;
        ++stats_.processedSamples;
        writePosition_ = (writePosition_ + 1u) % ringCapacity;
        return true;
    }

    bool processSample(float signalsmithLeft, float signalsmithRight,
                       float psolaLeft, float psolaRight,
                       PsolaHybridTransition& transition,
                       PsolaHybridAlignedOutput& output) noexcept {
        PsolaHybridAlignedSamples aligned;
        if (!processAlignedSample(signalsmithLeft, signalsmithRight,
                                  psolaLeft, psolaRight, aligned))
            return false;

        output.bothPathsPrimed = aligned.signalsmithPrimed && aligned.psolaPrimed;
        if (!output.bothPathsPrimed) {
            // Never advance a transition while either delay history still
            // contains warm-up zeros. Keep the existing path selected until
            // both branches represent the same valid host-time sample.
            output.weights = {
                1.0f, 0.0f, PsolaHybridMode::signalsmithOnly
            };
            output.left = aligned.signalsmithLeft;
            output.right = channelCount_ > 1 ? aligned.signalsmithRight : 0.0f;
            return true;
        }

        output.weights = transition.advanceSample();
        output.left = PsolaHybridTransition::mixSample(
            aligned.signalsmithLeft, aligned.psolaLeft, output.weights);
        output.right = channelCount_ > 1
            ? PsolaHybridTransition::mixSample(
                aligned.signalsmithRight, aligned.psolaRight, output.weights)
            : 0.0f;
        return true;
    }

    bool isPrepared() const noexcept { return prepared_; }
    const PsolaHybridLatencyPlan& plan() const noexcept { return plan_; }
    const PsolaHybridLatencyStats& stats() const noexcept { return stats_; }

private:
    struct DelaySlot {
        float signalsmithLeft = 0.0f;
        float signalsmithRight = 0.0f;
        float psolaLeft = 0.0f;
        float psolaRight = 0.0f;
    };

    float sanitize(float value) noexcept {
        if (std::isfinite(value))
            return value;
        ++stats_.nonFiniteInputs;
        return 0.0f;
    }

    PsolaHybridAlignedSamples readDelayed() const noexcept {
        PsolaHybridAlignedSamples result;
        result.signalsmithPrimed =
            samplesSinceReset_ >= plan_.signalsmithCompensationSamples;
        result.psolaPrimed =
            samplesSinceReset_ >= plan_.psolaCompensationSamples;

        const auto read = [&](std::uint32_t delay) noexcept -> const DelaySlot* {
            if (samplesSinceReset_ < delay)
                return nullptr;
            const std::uint32_t index = static_cast<std::uint32_t>(
                (static_cast<std::uint64_t>(writePosition_) + ringCapacity - delay)
                % ringCapacity);
            return &ring_[index];
        };

        const DelaySlot* signalsmith =
            read(plan_.signalsmithCompensationSamples);
        const DelaySlot* psola = read(plan_.psolaCompensationSamples);
        if (signalsmith != nullptr) {
            result.signalsmithLeft = signalsmith->signalsmithLeft;
            result.signalsmithRight = signalsmith->signalsmithRight;
        }
        if (psola != nullptr) {
            result.psolaLeft = psola->psolaLeft;
            result.psolaRight = psola->psolaRight;
        }
        return result;
    }

    PsolaHybridLatencyPlan plan_ {};
    int channelCount_ = 1;
    bool prepared_ = false;
    std::uint32_t writePosition_ = 0;
    std::uint32_t samplesSinceReset_ = 0;
    std::array<DelaySlot, ringCapacity> ring_ {};
    PsolaHybridLatencyStats stats_ {};
};

} // namespace spirit
