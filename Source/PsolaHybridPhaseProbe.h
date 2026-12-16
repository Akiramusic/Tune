#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace spirit {

struct PsolaHybridPhaseProbeResult {
    bool windowReady = false;
    bool levelCompatible = false;
    bool phaseCompatible = false;
    float normalizedCorrelation = 0.0f;
    float rmsLevelRatio = 0.0f;
    float signalsmithRms = 0.0f;
    float psolaRms = 0.0f;
};

struct PsolaHybridPhaseProbeStats {
    std::uint64_t analysedWindows = 0;
    std::uint64_t compatibleWindows = 0;
    std::uint64_t incompatibleWindows = 0;
    std::uint64_t nonFiniteSamples = 0;
    std::uint64_t lockEvents = 0;
    std::uint64_t unlockEvents = 0;
};

// Measures zero-lag normalized correlation after the caller has compensated
// both engine latencies. It is a conservative permission gate, not a phase
// rotator or delay estimator: incompatible streams are rejected rather than
// mixed blindly. The 10 ms default window uses rolling sums and no allocation.
class PsolaHybridPhaseProbe final {
public:
    static constexpr std::size_t maximumWindowSamples = 4096;

    bool prepare(double sampleRate,
                 float windowMilliseconds = 10.0f,
                 std::uint32_t hopSamples = 128,
                 std::uint32_t goodWindowsToLock = 2,
                 std::uint32_t badWindowsToUnlock = 2,
                 // A 0.90 correlation threshold limits midpoint cancellation
                 // to about 0.22 dB for equal-level sinusoidal branches.
                 float minimumCorrelation = 0.90f,
                 float minimumRms = 1.0e-4f,
                 float minimumLevelRatio = 0.90f,
                 float maximumLevelRatio = 1.10f) noexcept {
        if (!std::isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0
            || !std::isfinite(windowMilliseconds)
            || windowMilliseconds < 1.0f || windowMilliseconds > 50.0f
            || hopSamples == 0 || goodWindowsToLock == 0 || badWindowsToUnlock == 0
            || !std::isfinite(minimumCorrelation)
            || minimumCorrelation < 0.0f || minimumCorrelation > 1.0f
            || !std::isfinite(minimumRms) || minimumRms <= 0.0f
            || !std::isfinite(minimumLevelRatio) || minimumLevelRatio <= 0.0f
            || !std::isfinite(maximumLevelRatio)
            || maximumLevelRatio < minimumLevelRatio)
            return false;

        sampleRate_ = sampleRate;
        windowSamples_ = std::clamp<std::size_t>(
            static_cast<std::size_t>(std::llround(
                sampleRate * static_cast<double>(windowMilliseconds) * 0.001)),
            64u, maximumWindowSamples);
        hopSamples_ = std::min<std::uint32_t>(
            hopSamples, static_cast<std::uint32_t>(windowSamples_));
        goodWindowsToLock_ = goodWindowsToLock;
        badWindowsToUnlock_ = badWindowsToUnlock;
        minimumCorrelation_ = minimumCorrelation;
        minimumRms_ = minimumRms;
        minimumLevelRatio_ = minimumLevelRatio;
        maximumLevelRatio_ = maximumLevelRatio;
        prepared_ = true;
        reset();
        return true;
    }

    void reset() noexcept {
        writePosition_ = 0;
        samplesInWindow_ = 0;
        samplesSinceEvaluation_ = 0;
        sumSignalsmithEnergy_ = 0.0;
        sumPsolaEnergy_ = 0.0;
        sumCrossEnergy_ = 0.0;
        sumSignalsmithLeft_ = sumSignalsmithRight_ = 0.0;
        sumPsolaLeft_ = sumPsolaRight_ = 0.0;
        consecutiveGoodWindows_ = 0;
        consecutiveBadWindows_ = 0;
        latest_ = {};
        stats_ = {};
        locked_ = false;
    }

    PsolaHybridPhaseProbeResult pushSample(float signalsmithLeft,
                                           float signalsmithRight,
                                           float psolaLeft,
                                           float psolaRight,
                                           int channels = 2) noexcept {
        if (!prepared_)
            return latest_;

        const int activeChannels = std::clamp(channels, 1, 2);
        const float sl = sanitize(signalsmithLeft);
        const float sr = activeChannels > 1 ? sanitize(signalsmithRight) : 0.0f;
        const float pl = sanitize(psolaLeft);
        const float pr = activeChannels > 1 ? sanitize(psolaRight) : 0.0f;

        auto& slot = ring_[writePosition_];
        const bool replacingValidSample = samplesInWindow_ == windowSamples_;
        if (replacingValidSample) {
            sumSignalsmithEnergy_ -= slot.signalsmithLeft * slot.signalsmithLeft
                                   + slot.signalsmithRight * slot.signalsmithRight;
            sumPsolaEnergy_ -= slot.psolaLeft * slot.psolaLeft
                             + slot.psolaRight * slot.psolaRight;
            sumCrossEnergy_ -= slot.signalsmithLeft * slot.psolaLeft
                             + slot.signalsmithRight * slot.psolaRight;
            sumSignalsmithLeft_ -= slot.signalsmithLeft;
            sumSignalsmithRight_ -= slot.signalsmithRight;
            sumPsolaLeft_ -= slot.psolaLeft;
            sumPsolaRight_ -= slot.psolaRight;
        }

        slot.signalsmithLeft = sl;
        slot.signalsmithRight = sr;
        slot.psolaLeft = pl;
        slot.psolaRight = pr;

        sumSignalsmithEnergy_ += sl * sl + sr * sr;
        sumPsolaEnergy_ += pl * pl + pr * pr;
        sumCrossEnergy_ += sl * pl + sr * pr;
        sumSignalsmithLeft_ += sl;
        sumSignalsmithRight_ += sr;
        sumPsolaLeft_ += pl;
        sumPsolaRight_ += pr;

        writePosition_ = (writePosition_ + 1u) % windowSamples_;
        if (samplesInWindow_ < windowSamples_)
            ++samplesInWindow_;

        if (samplesInWindow_ == windowSamples_) {
            if (samplesSinceEvaluation_ < hopSamples_)
                ++samplesSinceEvaluation_;
            if (samplesSinceEvaluation_ >= hopSamples_) {
                samplesSinceEvaluation_ = 0;
                evaluateWindow();
            }
        }
        return latest_;
    }

    bool isLocked() const noexcept { return locked_; }
    const PsolaHybridPhaseProbeResult& latest() const noexcept { return latest_; }
    const PsolaHybridPhaseProbeStats& stats() const noexcept { return stats_; }
    std::size_t windowSamples() const noexcept { return windowSamples_; }
    double sampleRate() const noexcept { return sampleRate_; }

private:
    struct SamplePair {
        float signalsmithLeft = 0.0f;
        float signalsmithRight = 0.0f;
        float psolaLeft = 0.0f;
        float psolaRight = 0.0f;
    };

    float sanitize(float value) noexcept {
        if (std::isfinite(value))
            return value;
        ++stats_.nonFiniteSamples;
        return 0.0f;
    }

    void evaluateWindow() noexcept {
        ++stats_.analysedWindows;
        const double divisor = static_cast<double>(windowSamples_);
        const double signalEnergy = std::max(0.0, sumSignalsmithEnergy_
            - (sumSignalsmithLeft_ * sumSignalsmithLeft_
               + sumSignalsmithRight_ * sumSignalsmithRight_) / divisor);
        const double psolaEnergy = std::max(0.0, sumPsolaEnergy_
            - (sumPsolaLeft_ * sumPsolaLeft_
               + sumPsolaRight_ * sumPsolaRight_) / divisor);
        const double crossEnergy = sumCrossEnergy_
            - (sumSignalsmithLeft_ * sumPsolaLeft_
               + sumSignalsmithRight_ * sumPsolaRight_) / divisor;
        const double signalMeanSquare = signalEnergy / divisor;
        const double psolaMeanSquare = psolaEnergy / divisor;
        const double signalRms = std::sqrt(signalMeanSquare);
        const double psolaRms = std::sqrt(psolaMeanSquare);
        const double levelRatio = signalRms > 1.0e-12
            ? psolaRms / signalRms : 0.0;
        const double denominator = std::sqrt(signalEnergy * psolaEnergy);
        const double correlation = denominator > 1.0e-18
            ? crossEnergy / denominator : 0.0;

        latest_.windowReady = true;
        latest_.signalsmithRms = static_cast<float>(signalRms);
        latest_.psolaRms = static_cast<float>(psolaRms);
        latest_.rmsLevelRatio = std::isfinite(levelRatio)
            ? static_cast<float>(levelRatio) : 0.0f;
        latest_.normalizedCorrelation = std::isfinite(correlation)
            ? static_cast<float>(std::clamp(correlation, -1.0, 1.0)) : 0.0f;
        latest_.levelCompatible =
            signalRms >= minimumRms_ && psolaRms >= minimumRms_
            && levelRatio >= minimumLevelRatio_
            && levelRatio <= maximumLevelRatio_;

        const bool compatible = latest_.levelCompatible
            && latest_.normalizedCorrelation >= minimumCorrelation_;
        if (compatible) {
            ++stats_.compatibleWindows;
            consecutiveBadWindows_ = 0;
            if (consecutiveGoodWindows_ < goodWindowsToLock_)
                ++consecutiveGoodWindows_;
            if (!locked_ && consecutiveGoodWindows_ >= goodWindowsToLock_) {
                locked_ = true;
                ++stats_.lockEvents;
            }
        } else {
            ++stats_.incompatibleWindows;
            consecutiveGoodWindows_ = 0;
            if (consecutiveBadWindows_ < badWindowsToUnlock_)
                ++consecutiveBadWindows_;
            if (locked_ && consecutiveBadWindows_ >= badWindowsToUnlock_) {
                locked_ = false;
                ++stats_.unlockEvents;
            }
        }
        latest_.phaseCompatible = locked_;
    }

    double sampleRate_ = 44100.0;
    std::size_t windowSamples_ = 441;
    std::uint32_t hopSamples_ = 128;
    std::uint32_t samplesInWindow_ = 0;
    std::uint32_t samplesSinceEvaluation_ = 0;
    std::uint32_t goodWindowsToLock_ = 2;
    std::uint32_t badWindowsToUnlock_ = 2;
    float minimumCorrelation_ = 0.55f;
    float minimumRms_ = 1.0e-4f;
    float minimumLevelRatio_ = 0.5f;
    float maximumLevelRatio_ = 2.0f;
    std::size_t writePosition_ = 0;
    std::array<SamplePair, maximumWindowSamples> ring_ {};
    double sumSignalsmithEnergy_ = 0.0;
    double sumPsolaEnergy_ = 0.0;
    double sumCrossEnergy_ = 0.0;
    double sumSignalsmithLeft_ = 0.0;
    double sumSignalsmithRight_ = 0.0;
    double sumPsolaLeft_ = 0.0;
    double sumPsolaRight_ = 0.0;
    std::uint32_t consecutiveGoodWindows_ = 0;
    std::uint32_t consecutiveBadWindows_ = 0;
    bool prepared_ = false;
    bool locked_ = false;
    PsolaHybridPhaseProbeResult latest_ {};
    PsolaHybridPhaseProbeStats stats_ {};
};

} // namespace spirit
