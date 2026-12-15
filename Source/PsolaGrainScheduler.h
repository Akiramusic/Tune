#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace spirit {
struct PsolaGrainEvent {
    double sourceMarkSample = 0.0;
    double outputMarkSample = 0.0;
    float sourcePeriodSamples = 0.0f;
    float sourcePeriodBeforeSamples = 0.0f;
    float sourcePeriodAfterSamples = 0.0f;
    float synthesisPeriodSamples = 0.0f;
    float synthesisPeriodBeforeSamples = 0.0f;
    float synthesisPeriodAfterSamples = 0.0f;
    float pitchRatio = 1.0f;
    std::uint64_t sequence = 0;
};

struct PsolaGrainSchedulerStats {
    std::uint64_t acceptedInputMarks = 0, rejectedInputMarks = 0;
    std::uint64_t duplicateInputMarks = 0, scheduledGrains = 0;
    std::uint64_t lateSynthesisMarks = 0, queueOverflows = 0;
    std::uint64_t timelineDiscontinuities = 0;
};

// Allocation-free scheduling layer for the experimental monophonic PSOLA path.
// It only schedules grain centres; it does not process audio and is not wired
// into the active Signalsmith engine.
class PsolaGrainScheduler final {
public:
    static constexpr std::size_t markCapacity = 512;
    static constexpr float maximumSupportedFundamentalHz = 2400.0f;
    static constexpr float minimumSupportedFundamentalHz = 27.5f;

    bool prepare(double sampleRate, std::uint32_t latencySamples) noexcept {
        if (!std::isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0
            || latencySamples == 0 || static_cast<double>(latencySamples) > sampleRate * 2.0)
            return false;
        sampleRate_ = sampleRate;
        minimumPeriodSamples_ = static_cast<float>(sampleRate / maximumSupportedFundamentalHz);
        maximumPeriodSamples_ = static_cast<float>(sampleRate / minimumSupportedFundamentalHz);
        latencySamples_ = latencySamples;
        prepared_ = true;
        reset();
        return true;
    }

    void reset() noexcept {
        head_ = count_ = 0;
        anchored_ = hasBlockClock_ = false;
        nextOutput_ = 0.0;
        synthesisPeriod_ = lastScheduledSynthesisPeriod_ = inputPeriod_ = 0.0f;
        lastInput_ = lastSelected_ = invalidPosition;
        expectedBlockStart_ = sequence_ = 0;
        stats_ = {};
    }

    // Absolute input-sample positions. Overlapping-frame duplicates are ignored.
    bool pushInputMark(double position) noexcept {
        if (!prepared_ || !std::isfinite(position) || position < 0.0) {
            ++stats_.rejectedInputMarks;
            return false;
        }
        if (lastInput_ != invalidPosition) {
            const double delta = position - lastInput_;
            if (std::abs(delta) <= duplicateTolerance || isQueuedDuplicate(position)) {
                ++stats_.duplicateInputMarks;
                return false;
            }
            if (delta <= 0.0 || delta < minimumPeriodSamples_ * 0.5f
                || delta > maximumPeriodSamples_ * 2.0f) {
                ++stats_.rejectedInputMarks;
                return false;
            }
            inputPeriod_ = inputPeriod_ <= 0.0f ? static_cast<float>(delta)
                : inputPeriod_ + 0.20f * (static_cast<float>(delta) - inputPeriod_);
        }
        if (count_ == markCapacity) {
            popFront();
            ++stats_.queueOverflows;
        }
        marks_[(head_ + count_) % markCapacity] = position;
        ++count_;
        lastInput_ = position;
        ++stats_.acceptedInputMarks;
        if (!anchored_) {
            nextOutput_ = position + static_cast<double>(latencySamples_);
            anchored_ = true;
        }
        return true;
    }

    // Emits centres in [blockStart + outputLookAheadSamples,
    //                   blockStart + outputLookAheadSamples + blockSamples).
    // Callback continuity is still checked against the unshifted blockStart.
    // Use recommendedEventCapacity() to size the caller's fixed output array.
    std::size_t scheduleBlock(std::uint64_t blockStart, std::size_t blockSamples,
                              float targetPeriod, PsolaGrainEvent* events,
                              std::size_t capacity,
                              std::uint32_t outputLookAheadSamples = 0) noexcept {
        if (!prepared_ || !events || capacity == 0 || blockSamples == 0
            || !std::isfinite(targetPeriod) || targetPeriod < minimumPeriodSamples_
            || targetPeriod > maximumPeriodSamples_
            || blockSamples > static_cast<std::size_t>(
                std::numeric_limits<std::uint64_t>::max() - blockStart)
            || static_cast<std::uint64_t>(outputLookAheadSamples)
                > std::numeric_limits<std::uint64_t>::max() - blockStart
                    - static_cast<std::uint64_t>(blockSamples))
            return 0;
        const auto eventBlockStart = blockStart
            + static_cast<std::uint64_t>(outputLookAheadSamples);
        const auto eventBlockEnd = eventBlockStart + static_cast<std::uint64_t>(blockSamples);
        const auto expectedBlockEnd = blockStart + static_cast<std::uint64_t>(blockSamples);
        if (hasBlockClock_ && blockStart != expectedBlockStart_) {
            ++stats_.timelineDiscontinuities;
            nextOutput_ = static_cast<double>(eventBlockStart) + latencySamples_;
            anchored_ = count_ > 0;
            synthesisPeriod_ = lastScheduledSynthesisPeriod_ = 0.0f;
            lastSelected_ = invalidPosition;
        }
        expectedBlockStart_ = expectedBlockEnd;
        hasBlockClock_ = true;
        if (!anchored_ || count_ < 2)
            return 0;
        if (synthesisPeriod_ <= 0.0f)
            synthesisPeriod_ = targetPeriod;

        prune(static_cast<double>(blockStart) - latencySamples_);
        std::size_t late = 0;
        while (nextOutput_ < static_cast<double>(eventBlockStart) && late < 4096) {
            nextOutput_ += synthesisPeriod_;
            ++stats_.lateSynthesisMarks;
            ++late;
        }
        if (nextOutput_ < static_cast<double>(eventBlockStart)) {
            nextOutput_ = static_cast<double>(eventBlockStart) + latencySamples_;
            lastSelected_ = invalidPosition;
            lastScheduledSynthesisPeriod_ = 0.0f;
        }

        std::size_t written = 0;
        while (written < capacity && nextOutput_ < static_cast<double>(eventBlockEnd)) {
            const double sourceTime = nextOutput_ - latencySamples_;
            const double lookAhead = std::max(2.0, static_cast<double>(inputPeriod_) * 0.55);
            if (at(count_ - 1) < sourceTime + lookAhead)
                break; // Wait until both sides of the nearest-mark decision are known.
            double nearestSourceMark = 0.0;
            float localSourcePeriod = inputPeriod_;
            float sourcePeriodBefore = inputPeriod_;
            float sourcePeriodAfter = inputPeriod_;
            if (!nearestNonDecreasing(sourceTime, nearestSourceMark, localSourcePeriod,
                                      sourcePeriodBefore, sourcePeriodAfter))
                break;

            // At exact unity, nearest-cycle snapping is unnecessary and damages
            // waveform transparency: the selected pitch mark can be up to half
            // a period away from the source time represented by this output
            // sample. Keep the source/output timelines related by the declared
            // fixed latency instead. The adjacent real mark intervals are still
            // retained above for safe, locally bounded grain support.
            const float unityTolerance = std::max(1.0e-4f, inputPeriod_ * 1.0e-6f);
            const bool preserveUnityTimeline =
                std::abs(targetPeriod - inputPeriod_) <= unityTolerance;
            const double sourceMark = preserveUnityTimeline
                ? sourceTime : nearestSourceMark;

            const float maxStep = std::max(0.20f, synthesisPeriod_ * 0.15f);
            synthesisPeriod_ += std::clamp(targetPeriod - synthesisPeriod_, -maxStep, maxStep);
            synthesisPeriod_ = std::clamp(synthesisPeriod_, minimumPeriodSamples_, maximumPeriodSamples_);
            auto& event = events[written++];
            event.sourceMarkSample = sourceMark;
            event.outputMarkSample = nextOutput_;
            event.sourcePeriodSamples = localSourcePeriod > 0.0f
                ? localSourcePeriod : synthesisPeriod_;
            event.sourcePeriodBeforeSamples = sourcePeriodBefore;
            event.sourcePeriodAfterSamples = sourcePeriodAfter;
            event.synthesisPeriodSamples = synthesisPeriod_;
            event.synthesisPeriodBeforeSamples = lastScheduledSynthesisPeriod_ > 0.0f
                ? lastScheduledSynthesisPeriod_ : synthesisPeriod_;
            event.synthesisPeriodAfterSamples = synthesisPeriod_;
            event.pitchRatio = preserveUnityTimeline
                ? 1.0f : event.sourcePeriodSamples / synthesisPeriod_;
            event.sequence = sequence_++;
            lastSelected_ = sourceMark;
            lastScheduledSynthesisPeriod_ = synthesisPeriod_;
            ++stats_.scheduledGrains;
            nextOutput_ += synthesisPeriod_;
            prune(sourceTime);
        }
        return written;
    }

    std::uint32_t latencySamples() const noexcept { return latencySamples_; }
    double sampleRate() const noexcept { return sampleRate_; }
    float minimumPeriodSamples() const noexcept { return minimumPeriodSamples_; }
    float maximumPeriodSamples() const noexcept { return maximumPeriodSamples_; }
    std::size_t recommendedEventCapacity(std::size_t blockSamples) const noexcept {
        if (!prepared_ || blockSamples == 0 || minimumPeriodSamples_ <= 0.0f)
            return 0;
        return static_cast<std::size_t>(std::ceil(
            static_cast<double>(blockSamples) / minimumPeriodSamples_)) + 1;
    }
    std::uint32_t futureMarkSupportSamples() const noexcept {
        return prepared_ ? static_cast<std::uint32_t>(std::ceil(maximumPeriodSamples_ * 0.55f)) : 0;
    }
    bool hasSufficientLatency(std::uint32_t analysisLookAhead,
                               std::uint32_t grainHalfWindow) const noexcept {
        return latencySamples_ >= requiredLatencySamples(
            analysisLookAhead, grainHalfWindow, futureMarkSupportSamples());
    }
    double nextOutputMarkSample() const noexcept { return nextOutput_; }
    float estimatedInputPeriodSamples() const noexcept { return inputPeriod_; }
    const PsolaGrainSchedulerStats& stats() const noexcept { return stats_; }
    static std::uint32_t requiredLatencySamples(std::uint32_t analysisLookAhead,
                                                std::uint32_t grainHalfWindow,
                                                std::uint32_t futureMarkSupport = 0) noexcept {
        const auto total = static_cast<std::uint64_t>(analysisLookAhead)
                         + 2u * static_cast<std::uint64_t>(grainHalfWindow)
                         + futureMarkSupport;
        return static_cast<std::uint32_t>(std::min<std::uint64_t>(
            total, std::numeric_limits<std::uint32_t>::max()));
    }

private:
    static constexpr double invalidPosition = -1.0;
    static constexpr double duplicateTolerance = 0.05;
    double at(std::size_t i) const noexcept { return marks_[(head_ + i) % markCapacity]; }
    std::size_t lowerBoundIndex(double position) const noexcept {
        std::size_t first = 0;
        std::size_t last = count_;
        while (first < last) {
            const std::size_t middle = first + (last - first) / 2;
            if (at(middle) < position)
                first = middle + 1;
            else
                last = middle;
        }
        return first;
    }
    bool isQueuedDuplicate(double position) const noexcept {
        const std::size_t next = lowerBoundIndex(position);
        return (next < count_ && std::abs(at(next) - position) <= duplicateTolerance)
            || (next > 0 && std::abs(at(next - 1) - position) <= duplicateTolerance);
    }
    void popFront() noexcept { if (count_) { head_ = (head_ + 1) % markCapacity; --count_; } }
    void prune(double sourceTime) noexcept {
        // Keep one predecessor for nearest-cycle selection and all future marks.
        while (count_ > 2 && at(1) <= sourceTime) popFront();
    }
    bool nearestNonDecreasing(double sourceTime, double& selected,
                              float& localPeriod, float& periodBefore,
                              float& periodAfter) const noexcept {
        if (!count_ || !std::isfinite(sourceTime)) return false;
        const std::size_t minimumIndex = lastSelected_ == invalidPosition
            ? 0 : lowerBoundIndex(lastSelected_ - duplicateTolerance);
        std::size_t rightIndex = lowerBoundIndex(sourceTime);
        if (rightIndex < minimumIndex)
            rightIndex = minimumIndex;

        double bestDistance = std::numeric_limits<double>::infinity();
        std::size_t bestIndex = 0;
        bool found = false;
        const auto consider = [&](std::size_t index) noexcept {
            if (index >= count_ || index < minimumIndex)
                return;
            const double distance = std::abs(at(index) - sourceTime);
            if (distance < bestDistance) {
                bestDistance = distance;
                bestIndex = index;
                found = true;
            }
        };
        consider(rightIndex);
        if (rightIndex > minimumIndex)
            consider(rightIndex - 1);
        if (!found)
            return false;
        selected = at(bestIndex);
        if (bestIndex > 0)
            periodBefore = static_cast<float>(at(bestIndex) - at(bestIndex - 1));
        if (bestIndex + 1 < count_)
            periodAfter = static_cast<float>(at(bestIndex + 1) - at(bestIndex));
        if (bestIndex > 0 && bestIndex + 1 < count_)
            localPeriod = 0.5f * (periodBefore + periodAfter);
        else if (bestIndex > 0)
            localPeriod = periodBefore;
        else if (bestIndex + 1 < count_)
            localPeriod = periodAfter;
        return true;
    }

    double sampleRate_ = 44100.0;
    std::uint32_t latencySamples_ = 0;
    float minimumPeriodSamples_ = 0.0f, maximumPeriodSamples_ = 0.0f;
    bool prepared_ = false;
    std::array<double, markCapacity> marks_ {};
    std::size_t head_ = 0, count_ = 0;
    bool anchored_ = false, hasBlockClock_ = false;
    double nextOutput_ = 0.0;
    float synthesisPeriod_ = 0.0f;
    float lastScheduledSynthesisPeriod_ = 0.0f;
    float inputPeriod_ = 0.0f;
    double lastInput_ = invalidPosition, lastSelected_ = invalidPosition;
    std::uint64_t expectedBlockStart_ = 0, sequence_ = 0;
    PsolaGrainSchedulerStats stats_ {};
};
} // namespace spirit
