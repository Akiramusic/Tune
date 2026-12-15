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

        const float elapsedSeconds = static_cast<float>(count_ - 1) * hopSeconds;
        const float excursion = std::abs(netDelta);
        const float speed = elapsedSeconds > 0.0f ? excursion / elapsedSeconds : 0.0f;
        const float monotonicity = totalTravel > 1.0e-6f
            ? std::clamp(excursion / totalTravel, 0.0f, 1.0f) : 0.0f;

        result.semitonesPerSecond = speed;
        result.monotonicity = monotonicity;
        result.excursionSemitones = excursion;

        const bool sustainedDirectionalMotion = movingSegments >= minimumMovingSegments
            && excursion >= minimumExcursionSemitones
            && monotonicity >= minimumMonotonicity
            && speed >= minimumSpeedSemitonesPerSecond
            && speed <= maximumSpeedSemitonesPerSecond;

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
    static constexpr std::size_t minimumFrames = 14;
    static constexpr int minimumMovingSegments = 7;
    static constexpr float minimumStepSemitones = 0.025f;
    static constexpr float minimumExcursionSemitones = 0.60f;
    static constexpr float minimumMonotonicity = 0.80f;
    static constexpr float minimumSpeedSemitonesPerSecond = 1.5f;
    static constexpr float maximumSpeedSemitonesPerSecond = 36.0f;
    static constexpr float protectionFullSpeedRange = 10.5f;
    static constexpr float maximumCorrectionProtection = 0.65f;

    std::array<float, historySize> notes_ {};
    std::size_t writePosition_ = 0;
    std::size_t count_ = 0;
};
}
