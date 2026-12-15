#include "../Source/PsolaGrainRenderer.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>

namespace {
constexpr double pi = 3.1415926535897932384626433832795;
bool check(bool condition, const char* message) {
    if (!condition) std::cerr << "FAILED: " << message << '\n';
    return condition;
}

double measureToneAmplitude(const float* samples, std::size_t start,
                            std::size_t count, double sampleRate,
                            double frequencyHz) {
    if (samples == nullptr || count < 4 || !std::isfinite(frequencyHz)
        || frequencyHz <= 0.0 || start > 16384 || count > 16384 - start)
        return 0.0;
    double mean = 0.0;
    for (std::size_t i = 0; i < count; ++i)
        mean += samples[start + i];
    mean /= static_cast<double>(count);

    double real = 0.0;
    double imaginary = 0.0;
    for (std::size_t i = 0; i < count; ++i) {
        const double phase = 2.0 * pi * frequencyHz
            * static_cast<double>(i) / sampleRate;
        const double value = static_cast<double>(samples[start + i]) - mean;
        real += value * std::cos(phase);
        imaginary -= value * std::sin(phase);
    }
    return 2.0 * std::hypot(real, imaginary) / static_cast<double>(count);
}
}

int main() {
    bool ok = true;
    constexpr double sampleRate = 48000.0;
    constexpr double fundamental = 220.0;
    constexpr double inputPeriod = sampleRate / fundamental;
    constexpr std::uint64_t latency = 1024;
    constexpr int inputLength = 16384;

    static spirit::PsolaGrainRenderer unityRenderer;
    ok &= check(!unityRenderer.prepare(sampleRate, 2, 3.0f),
                "renderer rejects a grain window too short for a stable overlap");
    ok &= check(unityRenderer.prepare(sampleRate, 2, 512.0f),
                "renderer prepares fixed stereo buffers");
    ok &= check(unityRenderer.channels() == 2
                    && unityRenderer.sampleRate() == sampleRate,
                "renderer retains its prepared format");

    std::array<float, inputLength> left {};
    std::array<float, inputLength> right {};
    for (int i = 0; i < inputLength; ++i) {
        const double phase = 2.0 * pi * fundamental * static_cast<double>(i) / sampleRate;
        left[static_cast<std::size_t>(i)] = static_cast<float>(0.65 * std::sin(phase));
        right[static_cast<std::size_t>(i)] = static_cast<float>(0.32 * std::cos(phase));
    }
    const float* inputPointers[2] { left.data(), right.data() };
    ok &= check(unityRenderer.pushInputBlock(inputPointers, 2, 0, inputLength),
                "renderer copies the input block into its fixed history ring");

    std::array<spirit::PsolaGrainEvent, 64> unityEvents {};
    std::size_t unityCount = 0;
    const double firstSourceMark = 600.25;
    for (int mark = 0; mark < 22; ++mark) {
        auto& event = unityEvents[unityCount++];
        event.sourceMarkSample = firstSourceMark + static_cast<double>(mark) * inputPeriod;
        event.outputMarkSample = event.sourceMarkSample + static_cast<double>(latency);
        event.sourcePeriodSamples = static_cast<float>(inputPeriod);
        event.synthesisPeriodSamples = static_cast<float>(inputPeriod);
        event.pitchRatio = 1.0f;
        event.sequence = static_cast<std::uint64_t>(mark);
    }
    ok &= check(unityRenderer.renderGrains(unityEvents.data(), unityCount),
                "unity-pitch grain sequence renders completely");

    std::array<float, 8192> unityOutLeft {};
    std::array<float, 8192> unityOutRight {};
    std::array<float, 8192> unityCoverage {};
    float* unityOutputPointers[2] { unityOutLeft.data(), unityOutRight.data() };
    ok &= check(unityRenderer.renderOutputBlock(0, static_cast<int>(unityOutLeft.size()),
                                                unityOutputPointers, 2, unityCoverage.data()),
                "renderer emits a block from its overlap-add ring");
    double unityError = 0.0;
    std::size_t unityCompared = 0;
    double stereoEnergyRatio = 0.0;
    for (std::size_t i = 2500; i < 6500; ++i) {
        if (unityCoverage[i] < 0.98f)
            continue;
        const auto sourceIndex = static_cast<std::size_t>(
            static_cast<std::uint64_t>(i) - latency);
        const double difference = static_cast<double>(unityOutLeft[i])
                                - left[sourceIndex];
        unityError += difference * difference;
        stereoEnergyRatio += static_cast<double>(unityOutRight[i]) * unityOutRight[i];
        ++unityCompared;
    }
    const double unityRmsError = unityCompared > 0
        ? std::sqrt(unityError / static_cast<double>(unityCompared)) : 1.0;
    ok &= check(unityCompared > 3000 && unityRmsError < 0.002,
                "unity PSOLA preserves the source waveform at its declared delay");
    ok &= check(stereoEnergyRatio > 1.0,
                "stereo channels are rendered independently without channel collapse");

    // A second instance exercises a 2x pitch rise. Each source cycle can be
    // reused for two adjacent synthesis marks, producing twice the frequency.
    static spirit::PsolaGrainRenderer octaveRenderer;
    ok &= check(octaveRenderer.prepare(sampleRate, 1, 512.0f),
                "octave renderer prepares a mono path");
    const float* monoInput[1] { left.data() };
    ok &= check(octaveRenderer.pushInputBlock(monoInput, 1, 0, inputLength),
                "octave renderer receives the same clean source");

    std::array<spirit::PsolaGrainEvent, 100> octaveEvents {};
    const double firstOutputMark = firstSourceMark + static_cast<double>(latency);
    const double synthesisPeriod = inputPeriod * 0.5;
    std::size_t octaveCount = 0;
    for (int i = 0; i < 90; ++i) {
        auto& event = octaveEvents[octaveCount++];
        event.outputMarkSample = firstOutputMark + static_cast<double>(i) * synthesisPeriod;
        const double sourceTime = event.outputMarkSample - static_cast<double>(latency);
        const double nearestCycle = std::round((sourceTime - firstSourceMark) / inputPeriod);
        event.sourceMarkSample = firstSourceMark + nearestCycle * inputPeriod;
        event.sourcePeriodSamples = static_cast<float>(inputPeriod);
        event.synthesisPeriodSamples = static_cast<float>(synthesisPeriod);
        event.pitchRatio = 2.0f;
        event.sequence = static_cast<std::uint64_t>(i);
    }
    ok &= check(octaveRenderer.renderGrains(octaveEvents.data(), octaveCount),
                "upward PSOLA sequence reuses cycles and renders without missing source support");

    std::array<float, 12000> octaveOutput {};
    std::array<float, 12000> octaveCoverage {};
    float* octaveOutputPointers[1] { octaveOutput.data() };
    ok &= check(octaveRenderer.renderOutputBlock(0, static_cast<int>(octaveOutput.size()),
                                                 octaveOutputPointers, 1, octaveCoverage.data()),
                "octave renderer emits its output timeline");
    const double octaveComponent = measureToneAmplitude(
        octaveOutput.data(), 3000, 6000, sampleRate, 440.0);
    const double sourceComponent = measureToneAmplitude(
        octaveOutput.data(), 3000, 6000, sampleRate, 220.0);
    ok &= check(octaveComponent > sourceComponent * 3.0
                    && octaveComponent > 0.05,
                "reusing source cycles produces a dominant octave component");
    std::size_t octaveCovered = 0;
    for (std::size_t i = 3000; i < 9000; ++i)
        octaveCovered += octaveCoverage[i] > 0.95f ? 1u : 0u;
    ok &= check(octaveCovered > 5000,
                "overlap-add maintains continuous coverage through the shifted region");

    // A lower synthesis-mark rate forces source-cycle skipping. This checks
    // grain transport and output coverage only: a pure sine has no glottal pulse
    // shape, so it is not a valid fixture for claiming natural octave-down quality.
    octaveRenderer.reset();
    ok &= check(octaveRenderer.pushInputBlock(monoInput, 1, 0, inputLength),
                "downward renderer receives a fresh source timeline");
    std::array<spirit::PsolaGrainEvent, 32> downwardEvents {};
    const double lowerSynthesisPeriod = inputPeriod * 2.0;
    for (int i = 0; i < 24; ++i) {
        auto& event = downwardEvents[static_cast<std::size_t>(i)];
        event.outputMarkSample = firstOutputMark
            + static_cast<double>(i) * lowerSynthesisPeriod;
        const double sourceTime = event.outputMarkSample - static_cast<double>(latency);
        const double nearestCycle = std::round((sourceTime - firstSourceMark) / inputPeriod);
        event.sourceMarkSample = firstSourceMark + nearestCycle * inputPeriod;
        event.sourcePeriodSamples = static_cast<float>(inputPeriod);
        event.synthesisPeriodSamples = static_cast<float>(lowerSynthesisPeriod);
        event.pitchRatio = 0.5f;
        event.sequence = static_cast<std::uint64_t>(i);
    }
    ok &= check(octaveRenderer.renderGrains(downwardEvents.data(), 24),
                "downward PSOLA sequence skips source cycles and renders");
    std::array<float, 12000> downwardOutput {};
    std::array<float, 12000> downwardCoverage {};
    float* downwardOutputPointers[1] { downwardOutput.data() };
    ok &= check(octaveRenderer.renderOutputBlock(0, static_cast<int>(downwardOutput.size()),
                                                 downwardOutputPointers, 1,
                                                 downwardCoverage.data()),
                "downward renderer emits its delayed output");
    double downwardEnergy = 0.0;
    std::size_t downwardCovered = 0;
    for (std::size_t i = 3000; i < 9000; ++i) {
        downwardEnergy += static_cast<double>(downwardOutput[i]) * downwardOutput[i];
        downwardCovered += downwardCoverage[i] > 0.95f ? 1u : 0u;
    }
    ok &= check(std::isfinite(downwardEnergy) && downwardEnergy > 1.0
                    && downwardCovered > 5000,
                "downward-cycle skipping produces finite, continuously covered overlap-add");

    // Invalid and late events must be rejected without writing into emitted audio.
    auto invalidEvent = octaveEvents[0];
    invalidEvent.sourceMarkSample = std::numeric_limits<double>::quiet_NaN();
    ok &= check(!octaveRenderer.renderGrain(invalidEvent),
                "non-finite grain marks are rejected");
    auto lateEvent = octaveEvents[0];
    lateEvent.outputMarkSample = 10.0;
    ok &= check(!octaveRenderer.renderGrain(lateEvent),
                "grain windows that begin before the output cursor are rejected");
    ok &= check(octaveRenderer.stats().lateGrains > 0
                    && octaveRenderer.stats().rejectedGrains > 0,
                "renderer diagnostics count rejected and late grains");

    // A discontinuous input timeline invalidates history rather than using
    // stale samples from before a host seek or loop jump.
    octaveRenderer.reset();
    std::array<float, 256> discontinuityBlock {};
    const float* discontinuityInput[1] { discontinuityBlock.data() };
    ok &= check(octaveRenderer.pushInputBlock(discontinuityInput, 1, 50000, 256),
                "renderer restarts on a new host sample range after reset");
    ok &= check(octaveRenderer.stats().timelineDiscontinuities == 0,
                "explicit reset does not masquerade as a discontinuity");
    ok &= check(octaveRenderer.pushInputBlock(discontinuityInput, 1, 51000, 256),
                "renderer accepts a new block after a host timeline jump");
    ok &= check(octaveRenderer.stats().timelineDiscontinuities == 1,
                "renderer detects and invalidates history across a host timeline jump");

    if (!ok)
        return 1;
    std::cout << "SPIRIT TUNE PSOLA grain renderer tests passed\n";
    return 0;
}
