#pragma once

#include "PsolaMarkQualityGate.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace spirit {

enum class PsolaHybridMode : std::uint8_t {
    signalsmithOnly,
    transitioningToPsola,
    psolaActive,
    transitioningToSignalsmith
};

struct PsolaHybridWeights {
    float signalsmith = 1.0f;
    float psola = 0.0f;
    PsolaHybridMode mode = PsolaHybridMode::signalsmithOnly;
};

struct PsolaHybridStats {
    std::uint64_t acceptedEntryFrames = 0;
    std::uint64_t rejectedEntryFrames = 0;
    std::uint64_t enteredPsola = 0;
    std::uint64_t returnedToSignalsmith = 0;
    std::uint64_t unvoicedFrames = 0;
    std::uint64_t transientExits = 0;
    std::uint64_t unavailableRenderer = 0;
    std::uint64_t latencyMisaligned = 0;
    std::uint64_t phaseIncompatible = 0;
    std::uint64_t timelineDiscontinuities = 0;
    std::uint64_t emergencyFallbacks = 0;
};

// Controls eligibility and the sample-accurate blend between the existing
// Signalsmith path and an experimental PSOLA path.
//
// Safety contract:
// - PSOLA may only be entered when its output is ready and both paths have
//   already been verified as latency-aligned and phase-compatible.
// - The caller must keep supplying valid PSOLA tail samples for the duration
//   of a normal fade-out.
// - If the PSOLA buffer disappears unexpectedly or the transport timeline
//   jumps, an immediate fallback is used; no crossfader can make missing or
//   unrelated samples click-free.
// - This class does not render either path and is not connected to the active
//   audio output until the renderer/latency bridge has passed its own tests.
//
// Fixed state, no allocation, no locks, and no transcendental work per sample.
class PsolaHybridTransition final {
public:
    bool prepare(double sampleRate,
                 std::uint32_t consecutiveGoodFramesToEnter = 4,
                 std::uint32_t consecutiveBadFramesToExit = 2,
                 float fadeInMilliseconds = 24.0f,
                 float fadeOutMilliseconds = 12.0f) noexcept {
        if (!std::isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0
            || consecutiveGoodFramesToEnter == 0
            || consecutiveBadFramesToExit == 0
            || !std::isfinite(fadeInMilliseconds) || fadeInMilliseconds < 1.0f
            || fadeInMilliseconds > 250.0f
            || !std::isfinite(fadeOutMilliseconds) || fadeOutMilliseconds < 1.0f
            || fadeOutMilliseconds > 250.0f)
            return false;

        sampleRate_ = sampleRate;
        goodFramesToEnter_ = consecutiveGoodFramesToEnter;
        badFramesToExit_ = consecutiveBadFramesToExit;
        fadeInSamples_ = std::max<std::uint32_t>(
            1u, static_cast<std::uint32_t>(
                std::llround(sampleRate_ * static_cast<double>(fadeInMilliseconds) * 0.001)));
        fadeOutSamples_ = std::max<std::uint32_t>(
            1u, static_cast<std::uint32_t>(
                std::llround(sampleRate_ * static_cast<double>(fadeOutMilliseconds) * 0.001)));
        prepared_ = true;
        reset();
        return true;
    }

    void reset() noexcept {
        blend_ = 0.0f;
        targetBlend_ = 0.0f;
        rampStep_ = 0.0f;
        consecutiveGoodFrames_ = 0;
        consecutiveBadFrames_ = 0;
        stats_ = {};
    }

    // Call once for each completed pitch-mark analysis frame. phaseCompatible
    // means the two already latency-aligned streams have a safe phase
    // relationship over the overlap used for the transition.
    bool observe(const PsolaMarkQuality& quality,
                 bool voiced,
                 float transientProtection,
                 bool psolaOutputReady,
                 bool latencyAligned,
                 bool phaseCompatible,
                 bool timelineContinuous = true) noexcept {
        if (!prepared_)
            return false;

        const float transient = std::isfinite(transientProtection)
            ? std::clamp(transientProtection, 0.0f, 1.0f) : 1.0f;

        if (!timelineContinuous) {
            ++stats_.timelineDiscontinuities;
            ++stats_.emergencyFallbacks;
            blend_ = 0.0f;
            targetBlend_ = 0.0f;
            rampStep_ = 0.0f;
            consecutiveGoodFrames_ = 0;
            consecutiveBadFrames_ = 0;
            return true;
        }

        if (!psolaOutputReady) {
            ++stats_.unavailableRenderer;
            consecutiveGoodFrames_ = 0;
            consecutiveBadFrames_ = 0;
            if (blend_ > 0.0f || targetBlend_ > 0.0f) {
                // There is no valid PSOLA tail left to crossfade. Fail closed.
                ++stats_.emergencyFallbacks;
                blend_ = 0.0f;
                targetBlend_ = 0.0f;
                rampStep_ = 0.0f;
            }
            return true;
        }

        if (!latencyAligned) {
            ++stats_.latencyMisaligned;
            consecutiveGoodFrames_ = 0;
            requestSignalsmith();
            return true;
        }

        if (!phaseCompatible) {
            ++stats_.phaseIncompatible;
            consecutiveGoodFrames_ = 0;
            requestSignalsmith();
            return true;
        }

        const bool validConfidence = std::isfinite(quality.confidence);
        const float confidence = validConfidence
            ? std::clamp(quality.confidence, 0.0f, 1.0f) : 0.0f;
        const bool nonComplexMotion = quality.motion != PsolaMarkMotion::complex;
        const bool entryQuality = voiced && quality.accepted && validConfidence
            && confidence >= minimumEntryConfidence && nonComplexMotion
            && transient <= maximumEntryTransient;
        const bool holdQuality = voiced && quality.accepted && validConfidence
            && confidence >= minimumHoldConfidence && nonComplexMotion
            && transient <= maximumHoldTransient;

        if (!voiced)
            ++stats_.unvoicedFrames;

        if (targetBlend_ > 0.0f) {
            if (transient >= immediateTransientExit) {
                ++stats_.transientExits;
                consecutiveBadFrames_ = 0;
                requestSignalsmith();
            } else if (holdQuality) {
                consecutiveBadFrames_ = 0;
                // Once PSOLA has earned entry, small confidence fluctuations
                // do not restart the entry dwell or cause blend pumping.
                consecutiveGoodFrames_ = goodFramesToEnter_;
            } else {
                consecutiveGoodFrames_ = 0;
                if (consecutiveBadFrames_ < badFramesToExit_)
                    ++consecutiveBadFrames_;
                if (consecutiveBadFrames_ >= badFramesToExit_)
                    requestSignalsmith();
            }
            return true;
        }

        if (blend_ > 0.0f) {
            // An exit is monotonic: do not reverse a fade because one later
            // frame briefly looks healthy. Re-entry must earn a fresh dwell
            // after the path has fully returned to Signalsmith.
            consecutiveGoodFrames_ = 0;
            return true;
        }

        consecutiveBadFrames_ = 0;
        if (entryQuality) {
            if (consecutiveGoodFrames_ < goodFramesToEnter_)
                ++consecutiveGoodFrames_;
            ++stats_.acceptedEntryFrames;
            if (consecutiveGoodFrames_ >= goodFramesToEnter_)
                requestPsola();
        } else {
            consecutiveGoodFrames_ = 0;
            ++stats_.rejectedEntryFrames;
        }
        return true;
    }

    // Advance exactly once per output sample. Gains are complementary and
    // linear, so fully correlated paths do not create an equal-power gain bump.
    PsolaHybridWeights advanceSample() noexcept {
        if (!prepared_)
            return {};

        const float remaining = targetBlend_ - blend_;
        if (std::abs(remaining) <= rampStep_ + 1.0e-7f) {
            blend_ = targetBlend_;
            rampStep_ = 0.0f;
        } else if (remaining > 0.0f) {
            blend_ += rampStep_;
        } else if (remaining < 0.0f) {
            blend_ -= rampStep_;
        }

        // Float accumulation can leave a few millionths after the nominal
        // duration. Snap only inside a tiny bounded endpoint tolerance.
        if (std::abs(blend_ - targetBlend_) <= 1.0e-5f) {
            blend_ = targetBlend_;
            rampStep_ = 0.0f;
        }

        return { 1.0f - blend_, blend_, currentMode() };
    }

    PsolaHybridWeights currentWeights() const noexcept {
        return { 1.0f - blend_, blend_, currentMode() };
    }

    float blendAmount() const noexcept { return blend_; }
    float targetBlendAmount() const noexcept { return targetBlend_; }
    bool isPrepared() const noexcept { return prepared_; }
    const PsolaHybridStats& stats() const noexcept { return stats_; }

    static float mixSample(float signalsmithSample,
                           float psolaSample,
                           const PsolaHybridWeights& weights) noexcept {
        const float signalsmith = std::isfinite(signalsmithSample)
            ? signalsmithSample : 0.0f;
        const float psola = std::isfinite(psolaSample) ? psolaSample : 0.0f;
        return signalsmith * weights.signalsmith + psola * weights.psola;
    }

private:
    static constexpr float minimumEntryConfidence = 0.62f;
    static constexpr float minimumHoldConfidence = 0.38f;
    static constexpr float maximumEntryTransient = 0.20f;
    static constexpr float maximumHoldTransient = 0.45f;
    static constexpr float immediateTransientExit = 0.75f;

    void requestPsola() noexcept {
        if (targetBlend_ >= 1.0f)
            return;
        targetBlend_ = 1.0f;
        rampStep_ = std::max(1.0e-6f,
            (targetBlend_ - blend_) / static_cast<float>(fadeInSamples_));
        ++stats_.enteredPsola;
    }

    void requestSignalsmith() noexcept {
        if (targetBlend_ <= 0.0f)
            return;
        targetBlend_ = 0.0f;
        rampStep_ = std::max(1.0e-6f,
            (blend_ - targetBlend_) / static_cast<float>(fadeOutSamples_));
        ++stats_.returnedToSignalsmith;
        consecutiveGoodFrames_ = 0;
    }

    PsolaHybridMode currentMode() const noexcept {
        if (targetBlend_ > 0.0f) {
            return blend_ >= 1.0f - 1.0e-6f
                ? PsolaHybridMode::psolaActive
                : PsolaHybridMode::transitioningToPsola;
        }
        return blend_ <= 1.0e-6f
            ? PsolaHybridMode::signalsmithOnly
            : PsolaHybridMode::transitioningToSignalsmith;
    }

    double sampleRate_ = 44100.0;
    std::uint32_t goodFramesToEnter_ = 4;
    std::uint32_t badFramesToExit_ = 2;
    std::uint32_t fadeInSamples_ = 1058;
    std::uint32_t fadeOutSamples_ = 529;
    float blend_ = 0.0f;
    float targetBlend_ = 0.0f;
    float rampStep_ = 0.0f;
    std::uint32_t consecutiveGoodFrames_ = 0;
    std::uint32_t consecutiveBadFrames_ = 0;
    bool prepared_ = false;
    PsolaHybridStats stats_ {};
};

} // namespace spirit
