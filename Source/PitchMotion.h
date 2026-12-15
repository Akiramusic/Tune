#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

namespace spirit
{
inline float smoothOnePole(float current, float target, int sampleCount,
                              double sampleRate, float timeConstantMs) noexcept
{
    if (!std::isfinite(target))
        return std::isfinite(current) ? current : 0.0f;
    if (!std::isfinite(current))
        current = target;
    if (sampleCount <= 0)
        return current;
    if (!std::isfinite(sampleRate) || sampleRate <= 0.0
        || !std::isfinite(timeConstantMs) || timeConstantMs <= 0.0f)
        return target;

    const float coefficient = std::exp(
        -static_cast<float>(sampleCount)
        / (static_cast<float>(sampleRate) * timeConstantMs * 0.001f));
    return target + coefficient * (current - target);
}

struct PitchMotionAnalysis
{
    bool portamento = false;
    float semitonesPerSecond = 0.0f;
    float monotonicity = 0.0f;
    float excursionSemitones = 0.0f;
    float correctionProtection = 0.0f;
};

// Detects sustained, predominantly one-directional pitch movement. It is
// intentionally conservative: vibrato and abrupt note attacks should not be
// classified as portamento. This helper is fixed-size and allocation-free.
class PitchMotionTracker final
{
public:
    static constexpr std::size_t historySize = 16;

    PitchMotionAnalysis push(float midiNote, float hopSeconds) noexcept
    {
        if (!std::isfinite(midiNote) || midiNote < 0.0f || midiNote > 127.0f
            || !std::isfinite(hopSeconds) || hopSeconds <= 0.0f)
        {
            reset();
            return {};
        }

        notes_[writePosition_] = midiNote;
        writePosition_ = (writePosition_ + 1) % historySize;
        count_ = std::min(count_ + 1, historySize);

        PitchMotionAnalysis result;
        if (count_ < minimumFrames)
            return result;

        const std::size_t oldest = (writePosition_ + historySize - count_) % historySize;
        const float first = notes_[oldest];
        const float last = notes_[(writePosition_ + historySize - 1) % historySize];
        const float netDelta = last - first;
        float totalTravel = 0.0f;
        int movingSegments = 0;
        for (std::size_t i = 1; i < count_; ++i)
        {
            const auto previousIndex = (oldest + i - 1) % historySize;
            const auto currentIndex = (oldest + i) % historySize;
            const float delta = notes_[currentIndex] - notes_[previousIndex];
            const float magnitude = std::abs(delta);
            if (magnitude > minimumStepSemitones)
            {
                totalTravel += magnitude;
                ++movingSegments;
            }
        }

        // The long window rejects a half-cycle of vibrato; the short window
        // confirms that movement is still happening now. This releases
        // protection quickly after the glide reaches its destination.
        float recentTravel = 0.0f;
        int recentMovingSegments = 0;
        const std::size_t recentStart = count_ - recentIntervalCount;
        const float recentFirst = notes_[(oldest + recentStart) % historySize];
        for (std::size_t i = recentStart + 1; i < count_; ++i)
        {
            const auto previousIndex = (oldest + i - 1) % historySize;
            const auto currentIndex = (oldest + i) % historySize;
            const float magnitude = std::abs(notes_[currentIndex] - notes_[previousIndex]);
            recentTravel += magnitude;
            if (magnitude > minimumStepSemitones)
                ++recentMovingSegments;
        }
        const float recentDelta = last - recentFirst;
        const float recentExcursion = std::abs(recentDelta);
        const bool recentMatchesGlideDirection = recentDelta * netDelta > 0.0f;
        const float recentMonotonicity = recentTravel > 1.0e-6f
            ? std::clamp(recentExcursion / recentTravel, 0.0f, 1.0f) : 0.0f;
        const float recentElapsedSeconds = static_cast<float>(recentIntervalCount) * hopSeconds;
        const float recentSpeed = recentElapsedSeconds > 0.0f
            ? recentExcursion / recentElapsedSeconds : 0.0f;

        const float elapsedSeconds = static_cast<float>(count_ - 1) * hopSeconds;
        const float excursion = std::abs(netDelta);
        const float speed = elapsedSeconds > 0.0f ? excursion / elapsedSeconds : 0.0f;
        const float monotonicity = totalTravel > 1.0e-6f
            ? std::clamp(excursion / totalTravel, 0.0f, 1.0f) : 0.0f;

        result.semitonesPerSecond = speed;
        result.monotonicity = monotonicity;
        result.excursionSemitones = excursion;

        const bool recentDirectionalMotion = recentMatchesGlideDirection
            && recentMovingSegments >= minimumRecentMovingSegments
            && recentExcursion >= minimumRecentExcursionSemitones
            && recentMonotonicity >= minimumRecentMonotonicity
            && recentSpeed >= minimumRecentSpeedSemitonesPerSecond
            && recentSpeed <= maximumSpeedSemitonesPerSecond;
        const bool sustainedDirectionalMotion = movingSegments >= minimumMovingSegments
            && excursion >= minimumExcursionSemitones
            && monotonicity >= minimumMonotonicity
            && speed >= minimumSpeedSemitonesPerSecond
            && speed <= maximumSpeedSemitonesPerSecond
            && recentDirectionalMotion;

        if (sustainedDirectionalMotion)
        {
            result.portamento = true;
            const float speedStrength = std::clamp(
                (speed - minimumSpeedSemitonesPerSecond) / protectionFullSpeedRange,
                0.0f, 1.0f);
            const float pathStrength = std::clamp(
                (monotonicity - minimumMonotonicity) / (1.0f - minimumMonotonicity),
                0.0f, 1.0f);
            result.correctionProtection = maximumCorrectionProtection
                * speedStrength * pathStrength;
        }

        return result;
    }

    void reset() noexcept
    {
        notes_.fill(0.0f);
        writePosition_ = 0;
        count_ = 0;
    }

private:
    // At a 256-sample hop near 24 kHz this spans about 139 ms, enough to
    // observe most of a vocal-vibrato half-cycle before claiming a glide.
    static constexpr std::size_t minimumFrames = 14;
    static constexpr std::size_t recentIntervalCount = 4;
    static constexpr int minimumMovingSegments = 7;
    static constexpr int minimumRecentMovingSegments = 3;
    static constexpr float minimumStepSemitones = 0.025f;
    static constexpr float minimumExcursionSemitones = 0.60f;
    static constexpr float minimumMonotonicity = 0.80f;
    static constexpr float minimumRecentExcursionSemitones = 0.12f;
    static constexpr float minimumRecentMonotonicity = 0.70f;
    static constexpr float minimumRecentSpeedSemitonesPerSecond = 0.75f;
    static constexpr float minimumSpeedSemitonesPerSecond = 1.5f;
    static constexpr float maximumSpeedSemitonesPerSecond = 36.0f;
    static constexpr float protectionFullSpeedRange = 10.5f;
    static constexpr float maximumCorrectionProtection = 0.65f;

    std::array<float, historySize> notes_ {};
    std::size_t writePosition_ = 0;
    std::size_t count_ = 0;
};
}

namespace spirit
{
inline float vocalVoicingCorrectionWeight(float confidence, float tracking,
                                          bool voiced) noexcept
{
    if (voiced)
        return 1.0f;
    if (!std::isfinite(confidence) || !std::isfinite(tracking))
        return 0.0f;

    // PitchEngine uses this same confidence threshold to accept voiced frames.
    // The lower knee allows a gradual transition for breathy/partially periodic
    // frames; this is a correction weight, not a probability estimate.
    const float trackingAmount = std::clamp(tracking, 0.0f, 100.0f) / 100.0f;
    const float voicedThreshold = 0.88f - 0.28f * trackingAmount;
    const float unvoicedFloor = std::max(0.0f, voicedThreshold - 0.18f);
    const float position = std::clamp(
        (confidence - unvoicedFloor) / std::max(1.0e-6f, voicedThreshold - unvoicedFloor),
        0.0f, 1.0f);
    return position * position * (3.0f - 2.0f * position);
}

} // namespace spirit
