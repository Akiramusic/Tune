#include "../Source/PsolaHybridPhaseProbe.h"
#include "../Source/PsolaHybridLatency.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>

namespace {
constexpr double pi = 3.1415926535897932384626433832795;

bool check(bool condition, const char* message) {
    if (!condition)
        std::cerr << "FAILED: " << message << '\n';
    return condition;
}
}

int main() {
    bool ok = true;
    constexpr double sampleRate = 48000.0;
    constexpr double frequency = 220.0;

    spirit::PsolaHybridPhaseProbe probe;
    ok &= check(!probe.prepare(0.0), "rejects an invalid probe sample rate");
    ok &= check(probe.prepare(sampleRate, 20.0f, 240, 2, 2,
                              0.65f, 0.01f, 0.75f, 1.33f),
                "prepares a 20 ms two-channel phase-coherence window");
    ok &= check(probe.windowSamples() == 960u,
                "converts the requested phase window to an exact sample count");

    for (std::uint32_t i = 0; i < 1800; ++i) {
        const double phase = 2.0 * pi * frequency * static_cast<double>(i) / sampleRate;
        const float left = static_cast<float>(0.5 * std::sin(phase));
        const float right = static_cast<float>(0.25 * std::sin(phase));
        probe.pushSample(left, right, left, right, 2);
    }
    ok &= check(probe.isLocked() && probe.latest().phaseCompatible,
                "identical latency-aligned stereo streams earn a phase-coherence lock");
    ok &= check(probe.latest().normalizedCorrelation > 0.99f
                    && std::abs(probe.latest().rmsLevelRatio - 1.0f) < 0.01f,
                "identical streams report near-unity correlation and level ratio");

    for (std::uint32_t i = 1800; i < 3600; ++i) {
        const double phase = 2.0 * pi * frequency * static_cast<double>(i) / sampleRate;
        const float signal = static_cast<float>(0.5 * std::sin(phase));
        const float shifted = static_cast<float>(0.5 * std::sin(phase + 0.5 * pi));
        probe.pushSample(signal, signal * 0.5f, shifted, shifted * 0.5f, 2);
    }
    ok &= check(!probe.isLocked() && !probe.latest().phaseCompatible,
                "a 90-degree phase mismatch releases the coherence lock");
    ok &= check(std::abs(probe.latest().normalizedCorrelation) < 0.25f,
                "quadrature streams do not masquerade as phase-compatible");

    probe.reset();
    for (std::uint32_t i = 0; i < 1800; ++i) {
        const double phase = 2.0 * pi * frequency * static_cast<double>(i) / sampleRate;
        const float signal = static_cast<float>(0.5 * std::sin(phase));
        probe.pushSample(signal, 0.0f, -signal, 0.0f, 1);
    }
    ok &= check(!probe.isLocked() && probe.latest().normalizedCorrelation < -0.99f,
                "polarity-inverted streams are rejected instead of crossfaded");

    probe.reset();
    for (std::uint32_t i = 0; i < 1800; ++i) {
        const double phase = 2.0 * pi * frequency * static_cast<double>(i) / sampleRate;
        const float signal = static_cast<float>(0.5 * std::sin(phase));
        probe.pushSample(signal, 0.0f, signal * 0.1f, 0.0f, 1);
    }
    ok &= check(!probe.isLocked() && !probe.latest().levelCompatible
                    && probe.latest().rmsLevelRatio < 0.2f,
                "large branch-level mismatch blocks phase permission even with a matching waveform");

    probe.reset();
    for (std::uint32_t i = 0; i < 1800; ++i)
        probe.pushSample(0.0f, 0.0f, 0.0f, 0.0f, 1);
    ok &= check(!probe.isLocked() && probe.latest().signalsmithRms == 0.0f
                    && probe.latest().psolaRms == 0.0f,
                "silence cannot produce a false coherence lock");

    probe.pushSample(std::numeric_limits<float>::quiet_NaN(), 0.0f,
                     std::numeric_limits<float>::infinity(), 0.0f, 1);
    ok &= check(probe.stats().nonFiniteSamples == 2,
                "non-finite branch samples are sanitized and counted");

    // End-to-end the probe after the actual integer compensation stage:
    // Signalsmith has 100 samples intrinsic latency, PSOLA has 60, so the
    // faster PSOLA stream receives 40 samples of extra delay before probing.
    spirit::PsolaHybridLatencyPlan plan;
    ok &= check(plan.prepare(sampleRate, 100, 20, 10, 20),
                "prepares the aligned-branch integration fixture");
    spirit::PsolaHybridAlignedMixer aligner;
    ok &= check(aligner.prepare(plan, 1),
                "prepares the integer-sample branch aligner");
    spirit::PsolaHybridPhaseProbe alignedProbe;
    ok &= check(alignedProbe.prepare(sampleRate, 20.0f, 240, 2, 2,
                                     0.65f, 0.01f, 0.75f, 1.33f),
                "prepares the probe for aligned mixer output");

    spirit::PsolaHybridAlignedSamples aligned;
    for (std::uint32_t i = 0; i < 1800; ++i) {
        const double signalPhase = 2.0 * pi * frequency
            * (static_cast<double>(i) - 100.0) / sampleRate;
        const double psolaPhase = 2.0 * pi * frequency
            * (static_cast<double>(i) - 60.0) / sampleRate;
        const float signal = static_cast<float>(0.5 * std::sin(signalPhase));
        const float psola = static_cast<float>(0.5 * std::sin(psolaPhase));
        ok &= check(aligner.processAlignedSample(
                        signal, 0.0f, psola, 0.0f, aligned),
                    "aligns branch samples before phase analysis");
        if (aligned.signalsmithPrimed && aligned.psolaPrimed)
            alignedProbe.pushSample(aligned.signalsmithLeft, 0.0f,
                                    aligned.psolaLeft, 0.0f, 1);
        else
            alignedProbe.reset();
    }
    ok &= check(alignedProbe.isLocked(),
                "equal intrinsic-plus-compensation timelines produce a verified phase lock");

    // Once a stable lock exists, a changed PSOLA phase must expire it after
    // the configured two failed measurement windows.
    for (std::uint32_t i = 1800; i < 3600; ++i) {
        const double signalPhase = 2.0 * pi * frequency
            * (static_cast<double>(i) - 100.0) / sampleRate;
        const double psolaPhase = 2.0 * pi * frequency
            * (static_cast<double>(i) - 60.0) / sampleRate + 0.5 * pi;
        const float signal = static_cast<float>(0.5 * std::sin(signalPhase));
        const float psola = static_cast<float>(0.5 * std::sin(psolaPhase));
        ok &= check(aligner.processAlignedSample(
                        signal, 0.0f, psola, 0.0f, aligned),
                    "continues phase probing on the aligned sample timeline");
        alignedProbe.pushSample(aligned.signalsmithLeft, 0.0f,
                                aligned.psolaLeft, 0.0f, 1);
    }
    ok &= check(!alignedProbe.isLocked(),
                "phase permission is revoked when the aligned PSOLA phase drifts away");

    // Default production gate is deliberately more conservative than the
    // explicit permissive thresholds used by the basic probe fixtures above.
    spirit::PsolaHybridPhaseProbe conservativeProbe;
    ok &= check(conservativeProbe.prepare(sampleRate),
                "prepares the conservative default phase gate");
    for (std::uint32_t i = 0; i < 1800; ++i) {
        const double phase = 2.0 * pi * frequency
            * static_cast<double>(i) / sampleRate;
        const float signal = static_cast<float>(0.5 * std::sin(phase));
        const float thirtyDegreesOutOfPhase = static_cast<float>(
            0.5 * std::sin(phase + pi / 6.0));
        conservativeProbe.pushSample(
            signal, 0.0f, thirtyDegreesOutOfPhase, 0.0f, 1);
    }
    ok &= check(!conservativeProbe.isLocked()
                    && conservativeProbe.latest().normalizedCorrelation < 0.90f,
                "default phase gate rejects a 30-degree mismatch that could cause a crossfade dip");

    conservativeProbe.reset();
    for (std::uint32_t i = 0; i < 1800; ++i) {
        const double phase = 2.0 * pi * frequency
            * static_cast<double>(i) / sampleRate;
        const float signal = static_cast<float>(0.5 * std::sin(phase));
        conservativeProbe.pushSample(signal, 0.0f, signal * 1.20f, 0.0f, 1);
    }
    ok &= check(!conservativeProbe.isLocked()
                    && !conservativeProbe.latest().levelCompatible
                    && conservativeProbe.latest().rmsLevelRatio > 1.10f,
                "default phase gate rejects a 20-percent branch-level mismatch");

    if (!ok)
        return 1;
    std::cout << "SPIRIT TUNE hybrid phase probe tests passed\n";
    return 0;
}
