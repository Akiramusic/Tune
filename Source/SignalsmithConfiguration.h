#pragma once

#include <cmath>

namespace spirit
{
struct SignalsmithConfiguration
{
    static constexpr int referenceWindowSamples = 2048;
    static constexpr int referenceIntervalSamples = 256;
    static constexpr double referenceSampleRateHz = 48000.0;
    static constexpr int maximumTimeScale = 8;

    int timeScale = 1;
    int windowSamples = referenceWindowSamples;
    int intervalSamples = referenceIntervalSamples;
};

// Keep Signalsmith's analysis window and update cadence approximately constant
// in milliseconds across host sample rates. The scale is bounded so unusual
// host rates cannot request unbounded internal buffers during prepare().
inline SignalsmithConfiguration makeSignalsmithConfiguration(
    double sampleRateHz) noexcept
{
    int scale = 1;
    if (std::isfinite(sampleRateHz) && sampleRateHz > 0.0)
    {
        const double requestedScale =
            std::ceil(sampleRateHz / SignalsmithConfiguration::referenceSampleRateHz);
        if (requestedScale >= SignalsmithConfiguration::maximumTimeScale)
            scale = SignalsmithConfiguration::maximumTimeScale;
        else if (requestedScale > 1.0)
            scale = static_cast<int>(requestedScale);
    }

    return {
        scale,
        SignalsmithConfiguration::referenceWindowSamples * scale,
        SignalsmithConfiguration::referenceIntervalSamples * scale
    };
}
}
