#pragma once

#include <algorithm>
#include <cmath>

namespace spirit
{
// Detects broadband vocal attacks and high-frequency unvoiced articulation.
// The detector is deliberately independent of YIN: periodicity confidence can
// take a full analysis window to change, while plosive/fricative energy can be
// recognized sample-by-sample. It is fixed-state and allocation-free.
class VocalTransientGuard final
{
public:
    void prepare(double sampleRate) noexcept
    {
        if (!std::isfinite(sampleRate) || sampleRate < 8000.0)
            sampleRate = 44100.0;

        sampleRate_ = sampleRate;
        highPassLowpassCoefficient_ = static_cast<float>(
            std::exp(-twoPi * highPassCutoffHz / sampleRate_));
        highBandAttackCoefficient_ = coefficientForMilliseconds(highBandAttackMs);
        highBandReleaseCoefficient_ = coefficientForMilliseconds(highBandReleaseMs);
        fullBandAttackCoefficient_ = coefficientForMilliseconds(fullBandAttackMs);
        fullBandReleaseCoefficient_ = coefficientForMilliseconds(fullBandReleaseMs);
        reset();
    }

    // Returns an articulation-protection amount in [0, 1]. This is not a
    // phoneme classifier: it measures high-frequency energy relative to the
    // broadband envelope and is intended to complement periodicity tracking.
    float process(float input) noexcept
    {
        if (!std::isfinite(input))
        {
            reset();
            return 0.0f;
        }

        lowPassState_ = highPassLowpassCoefficient_ * lowPassState_
                      + (1.0f - highPassLowpassCoefficient_) * input;
        const float highBandSample = input - lowPassState_;

        const float highBandMagnitude = std::abs(highBandSample);
        const float fullBandMagnitude = std::abs(input);

        const float highCoefficient = highBandMagnitude > highBandEnvelope_
            ? highBandAttackCoefficient_ : highBandReleaseCoefficient_;
        highBandEnvelope_ = highBandMagnitude
            + highCoefficient * (highBandEnvelope_ - highBandMagnitude);

        const float fullCoefficient = fullBandMagnitude > fullBandEnvelope_
            ? fullBandAttackCoefficient_ : fullBandReleaseCoefficient_;
        fullBandEnvelope_ = fullBandMagnitude
            + fullCoefficient * (fullBandEnvelope_ - fullBandMagnitude);

        const float highBandShare = highBandEnvelope_
            / std::max(fullBandEnvelope_, minimumEnvelope);
        const float spectralWeight = smoothStep(
            minimumHighBandShare, fullHighBandShare, highBandShare);
        const float levelWeight = smoothStep(
            minimumHighBandLevel, fullHighBandLevel, highBandEnvelope_);

        return std::clamp(spectralWeight * levelWeight, 0.0f, 1.0f);
    }

    void reset() noexcept
    {
        lowPassState_ = 0.0f;
        highBandEnvelope_ = 0.0f;
        fullBandEnvelope_ = 0.0f;
    }

private:
    static constexpr float twoPi = 6.2831853071795864769f;
    static constexpr float highPassCutoffHz = 3000.0f;
    static constexpr float highBandAttackMs = 0.8f;
    static constexpr float highBandReleaseMs = 22.0f;
    // Track short broadband bursts promptly so the high-band share does not
    // remain artificially elevated long after a plosive has ended.
    static constexpr float fullBandAttackMs = 3.0f;
    static constexpr float fullBandReleaseMs = 50.0f;
    static constexpr float minimumEnvelope = 1.0e-5f;
    static constexpr float minimumHighBandShare = 0.28f;
    static constexpr float fullHighBandShare = 0.68f;
    static constexpr float minimumHighBandLevel = 0.001f;
    static constexpr float fullHighBandLevel = 0.008f;

    float coefficientForMilliseconds(float milliseconds) const noexcept
    {
        return static_cast<float>(std::exp(
            -1.0 / (sampleRate_ * static_cast<double>(milliseconds) * 0.001)));
    }

    static float smoothStep(float edge0, float edge1, float value) noexcept
    {
        const float position = std::clamp((value - edge0) / (edge1 - edge0), 0.0f, 1.0f);
        return position * position * (3.0f - 2.0f * position);
    }

    double sampleRate_ = 44100.0;
    float highPassLowpassCoefficient_ = 0.0f;
    float highBandAttackCoefficient_ = 0.0f;
    float highBandReleaseCoefficient_ = 0.0f;
    float fullBandAttackCoefficient_ = 0.0f;
    float fullBandReleaseCoefficient_ = 0.0f;
    float lowPassState_ = 0.0f;
    float highBandEnvelope_ = 0.0f;
    float fullBandEnvelope_ = 0.0f;
};
}
