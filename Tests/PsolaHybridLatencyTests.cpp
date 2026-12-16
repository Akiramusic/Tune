#include "../Source/PsolaHybridLatency.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>

namespace {
bool check(bool condition, const char* message) {
    if (!condition)
        std::cerr << "FAILED: " << message << '\n';
    return condition;
}

spirit::PsolaMarkQuality goodQuality() {
    spirit::PsolaMarkQuality quality;
    quality.accepted = true;
    quality.rejection = spirit::PsolaMarkRejectReason::none;
    quality.motion = spirit::PsolaMarkMotion::stable;
    quality.confidence = 0.95f;
    return quality;
}

void armPsola(spirit::PsolaHybridTransition& transition,
              std::uint32_t fadeSamples = 1u) {
    const auto quality = goodQuality();
    for (int i = 0; i < 4; ++i)
        transition.observe(quality, true, 0.0f, true, true, true);
    for (std::uint32_t i = 0; i < fadeSamples; ++i)
        transition.advanceSample();
}
}

int main() {
    bool ok = true;

    spirit::PsolaHybridLatencyPlan plan;
    ok &= check(plan.prepare(48000.0, 1024, 512, 384, 240),
                "creates a common latency plan from measured engine and PSOLA look-ahead");
    ok &= check(plan.psolaRequiredSamples == 512u + 2u * 384u + 240u,
                "PSOLA latency includes analysis look-ahead, both grain supports and future marks");
    ok &= check(plan.commonOutputLatencySamples == plan.psolaRequiredSamples,
                "the slower PSOLA path defines the common host latency in this fixture");
    ok &= check(plan.signalsmithCompensationSamples
                    == plan.commonOutputLatencySamples - 1024u
                    && plan.psolaCompensationSamples == 0u,
                "only the faster Signalsmith branch receives extra delay");
    ok &= check(plan.pathsAreAligned(),
                "both branch latency sums equal the common output latency");

    spirit::PsolaHybridLatencyPlan reversePlan;
    ok &= check(reversePlan.prepare(48000.0, 4096, 128, 64, 32),
                "supports the case where Signalsmith is the intrinsically slower engine");
    ok &= check(reversePlan.commonOutputLatencySamples == 4096u
                    && reversePlan.psolaCompensationSamples == 4096u - 288u
                    && reversePlan.signalsmithCompensationSamples == 0u,
                "only the faster PSOLA branch is delayed in the reverse-latency case");

    spirit::PsolaHybridLatencyPlan invalid;
    ok &= check(!invalid.prepare(0.0, 1024, 512, 384, 240),
                "rejects an invalid host sample rate");
    ok &= check(!invalid.prepare(48000.0, 1024, 0, 0, 0),
                "rejects a PSOLA latency plan without grain support");
    ok &= check(!invalid.prepare(384000.0, 1000, 32760, 13964, 7680),
                "refuses a worst-case configuration beyond the bounded delay budget");
    ok &= check(!invalid.prepare(48000.0, 1024, 512, 384, 240, 70000),
                "refuses compensation buffers beyond their fixed capacity");

    // Two equal impulses arrive from engines with different intrinsic latency.
    // The faster branch is delayed so both impulses reach this mixer together.
    spirit::PsolaHybridLatencyPlan shortPlan;
    ok &= check(shortPlan.prepare(48000.0, 100, 40, 20, 10),
                "prepares the impulse-alignment fixture");
    ok &= check(shortPlan.psolaRequiredSamples == 90u
                    && shortPlan.signalsmithCompensationSamples == 0u
                    && shortPlan.psolaCompensationSamples == 10u,
                "selects the exact ten-sample PSOLA compensation delay");

    // The mixer itself must refuse to advance a pending fade while one
    // compensation ring is still warming up, even if the controller was
    // already told that the renderer is ready.
    spirit::PsolaHybridTransition warmupTransition;
    ok &= check(warmupTransition.prepare(48000.0, 4, 2, 20.0f, 10.0f),
                "prepares mixer warm-up guard fixture");
    const auto warmupQuality = goodQuality();
    for (int i = 0; i < 4; ++i)
        warmupTransition.observe(
            warmupQuality, true, 0.0f, true, true, true);
    spirit::PsolaHybridAlignedMixer warmupMixer;
    spirit::PsolaHybridAlignedOutput warmupOutput;
    ok &= check(warmupMixer.prepare(shortPlan, 1),
                "prepares mixer warm-up guard delay plan");
    for (std::uint32_t sample = 0; sample <= 10u; ++sample)
    {
        ok &= check(warmupMixer.processSample(
                        0.25f, 0.0f, 0.25f, 0.0f,
                        warmupTransition, warmupOutput),
                    "processes the mixer warm-up guard sample");
        if (sample < 10u) {
            ok &= check(!warmupOutput.bothPathsPrimed
                            && warmupOutput.weights.signalsmith == 1.0f
                            && warmupOutput.weights.psola == 0.0f
                            && std::abs(warmupOutput.left - 0.25f) < 1.0e-7f
                            && warmupTransition.blendAmount() == 0.0f,
                        "unprimed PSOLA history cannot attenuate or advance the crossfade");
        } else {
            ok &= check(warmupOutput.bothPathsPrimed
                            && warmupOutput.weights.psola > 0.0f
                            && warmupTransition.blendAmount() > 0.0f,
                        "the crossfade starts only after both aligned paths are primed");
        }
    }

    spirit::PsolaHybridTransition transition;
    ok &= check(transition.prepare(48000.0, 4, 2, 250.0f, 12.0f),
                "prepares the sample mixer");
    armPsola(transition, 6000u);

    spirit::PsolaHybridAlignedMixer mixer;
    ok &= check(mixer.prepare(shortPlan, 2),
                "prepares a stereo aligned mixer from a validated plan");

    float before = 0.0f;
    float atSourceImpulse = 0.0f;
    float atAlignment = 0.0f;
    float rightAtAlignment = 0.0f;
    float expectedRightAtAlignment = 0.0f;
    float after = 0.0f;
    spirit::PsolaHybridAlignedOutput output;
    for (std::uint32_t sample = 0; sample <= 102; ++sample) {
        const float signalsmith = sample == 100u ? 1.0f : 0.0f;
        const float psola = sample == 90u ? 1.0f : 0.0f;
        ok &= check(mixer.processSample(
            signalsmith, signalsmith * 0.5f,
            psola, psola * 0.25f, transition, output),
            "processes the sample through the fixed-capacity aligner");
        if (sample == 90u)
            atSourceImpulse = output.left;
        if (sample == 99u)
            before = output.left;
        if (sample == 100u) {
            atAlignment = output.left;
            rightAtAlignment = output.right;
            expectedRightAtAlignment = 0.5f * output.weights.signalsmith
                                     + 0.25f * output.weights.psola;
            ok &= check(output.bothPathsPrimed,
                        "both branch delay histories are primed at the common output time");
        }
        if (sample == 101u)
            after = output.left;
    }
    ok &= check(std::abs(atSourceImpulse) < 1.0e-7f
                    && std::abs(before) < 1.0e-7f
                    && std::abs(atAlignment - 1.0f) < 1.0e-5f
                    && std::abs(after) < 1.0e-7f,
                "the two unequal-latency impulses overlap at one output sample with unity summed gain");
    ok &= check(std::abs(rightAtAlignment - expectedRightAtAlignment) < 1.0e-5f,
                "stereo channels retain their independent levels through aligned mixing");
    ok &= check(std::abs(output.right) < 1.0e-7f,
                "the final right-channel frame returns to silence");

    // Reverse compensation direction: delay Signalsmith, not PSOLA.
    spirit::PsolaHybridTransition reverseTransition;
    ok &= check(reverseTransition.prepare(48000.0, 4, 2, 250.0f, 12.0f),
                "prepares reverse-direction mixer");
    armPsola(reverseTransition, 6000u);
    spirit::PsolaHybridAlignedMixer reverseMixer;
    ok &= check(reverseMixer.prepare(reversePlan, 1),
                "prepares mono mixer for the reverse-latency case");
    float reverseBeforeAlignment = 0.0f;
    float reverseAtAlignment = 0.0f;
    for (std::uint32_t sample = 0; sample <= 4098; ++sample) {
        const float signalsmith = sample == 4096u ? 1.0f : 0.0f;
        const float psola = sample == 288u ? 1.0f : 0.0f;
        ok &= check(reverseMixer.processSample(
            signalsmith, 0.0f, psola, 0.0f,
            reverseTransition, output),
            "processes reverse compensation direction");
        if (sample == 4095u)
            reverseBeforeAlignment = output.left;
        if (sample == 4096u)
            reverseAtAlignment = output.left;
    }
    ok &= check(std::abs(reverseBeforeAlignment) < 1.0e-7f
                    && std::abs(reverseAtAlignment - 1.0f) < 1.0e-5f,
                "the faster PSOLA branch is delayed to the slower Signalsmith branch");

    // Waveform-level crossfade test. The two paths are the same 220 Hz
    // signal with their measured intrinsic delays represented in the fixture:
    // Signalsmith=100 samples, PSOLA=90 samples plus 10 samples of compensation.
    // A complementary fade must preserve the exact aligned waveform at both
    // entry and exit, with no gain bump, click-like step or polarity artefact.
    constexpr double transitionRate = 48000.0;
    constexpr double transitionFrequency = 220.0;
    constexpr double transitionAmplitude = 0.5;
    spirit::PsolaHybridTransition waveformTransition;
    ok &= check(waveformTransition.prepare(
                    transitionRate, 4, 2, 20.0f, 10.0f),
                "prepares waveform-level transition fixture");
    spirit::PsolaHybridAlignedMixer waveformMixer;
    ok &= check(waveformMixer.prepare(shortPlan, 1),
                "prepares mono mixer for waveform-level transition testing");

    // Prime the faster-branch delay history before requesting an entry. A
    // production controller must not begin a fade while either aligned path
    // still outputs its warm-up zeros.
    spirit::PsolaHybridAlignedSamples primingSamples;
    for (std::uint32_t sample = 0; sample < 10u; ++sample)
    {
        const double signalsmithPhase = 2.0 * 3.14159265358979323846
            * transitionFrequency * (static_cast<double>(sample) - 100.0)
            / transitionRate;
        const double psolaPhase = 2.0 * 3.14159265358979323846
            * transitionFrequency * (static_cast<double>(sample) - 90.0)
            / transitionRate;
        ok &= check(waveformMixer.processAlignedSample(
                        static_cast<float>(transitionAmplitude * std::sin(signalsmithPhase)),
                        0.0f,
                        static_cast<float>(transitionAmplitude * std::sin(psolaPhase)),
                        0.0f, primingSamples),
                    "primes latency compensation before the crossfade is armed");
    }

    const auto waveformQuality = goodQuality();
    for (int i = 0; i < 4; ++i)
        ok &= check(waveformTransition.observe(
                        waveformQuality, true, 0.0f, true, true, true),
                    "arms PSOLA only after four validated voiced frames");
    ok &= check(waveformTransition.targetBlendAmount() == 1.0f,
                "waveform fixture requests PSOLA after the quality dwell");

    auto weakWaveformQuality = waveformQuality;
    weakWaveformQuality.accepted = false;
    double maximumSampleError = 0.0;
    double maximumStepError = 0.0;
    double maximumOutputPeak = 0.0;
    float previousOutput = 0.0f;
    float previousReference = 0.0f;
    bool havePreviousPrimedSample = false;
    bool entryCompleted = false;
    bool exitCompleted = false;
    bool exitWasRequested = false;

    for (std::uint32_t sample = 10u; sample < 4000u; ++sample)
    {
        if (sample == 2500u)
        {
            waveformTransition.observe(
                weakWaveformQuality, true, 0.0f, true, true, true);
            waveformTransition.observe(
                weakWaveformQuality, true, 0.0f, true, true, true);
            exitWasRequested =
                waveformTransition.targetBlendAmount() == 0.0f;
        }

        const double signalsmithPhase = 2.0 * 3.14159265358979323846
            * transitionFrequency * (static_cast<double>(sample) - 100.0)
            / transitionRate;
        const double psolaPhase = 2.0 * 3.14159265358979323846
            * transitionFrequency * (static_cast<double>(sample) - 90.0)
            / transitionRate;
        const float signalsmithSample = static_cast<float>(
            transitionAmplitude * std::sin(signalsmithPhase));
        const float psolaSample = static_cast<float>(
            transitionAmplitude * std::sin(psolaPhase));
        const float expected = static_cast<float>(
            transitionAmplitude * std::sin(signalsmithPhase));

        ok &= check(waveformMixer.processSample(
                        signalsmithSample, 0.0f, psolaSample, 0.0f,
                        waveformTransition, output),
                    "mixes aligned waveform samples through the transition ramp");

        maximumOutputPeak = std::max(
            maximumOutputPeak, std::abs(static_cast<double>(output.left)));
        if (output.bothPathsPrimed)
        {
            maximumSampleError = std::max(
                maximumSampleError,
                std::abs(static_cast<double>(output.left) - expected));
            if (havePreviousPrimedSample)
            {
                const double outputStep =
                    static_cast<double>(output.left) - previousOutput;
                const double referenceStep =
                    static_cast<double>(expected) - previousReference;
                maximumStepError = std::max(
                    maximumStepError, std::abs(outputStep - referenceStep));
            }
            previousOutput = output.left;
            previousReference = expected;
            havePreviousPrimedSample = true;
        }

        if (sample == 2000u)
            entryCompleted = output.weights.psola >= 0.99999f;
        if (sample == 2980u)
            exitCompleted = output.weights.psola <= 1.0e-6f;
    }

    std::cout << "waveformTransition maxSampleError=" << maximumSampleError
              << " maxStepError=" << maximumStepError
              << " maxOutputPeak=" << maximumOutputPeak << std::endl;
    ok &= check(exitWasRequested,
                "two consecutive poor analysis frames request a controlled PSOLA exit");
    ok &= check(entryCompleted && exitCompleted,
                "entry and exit ramps complete at their configured sample counts");
    ok &= check(maximumSampleError < 2.0e-6,
                "aligned complementary crossfade preserves the expected waveform");
    ok &= check(maximumStepError < 5.0e-6,
                "crossfade introduces no extra sample-to-sample discontinuity");
    ok &= check(maximumOutputPeak <= transitionAmplitude + 2.0e-6,
                "crossfade does not create a peak or gain bump on aligned branches");
    ok &= check(waveformTransition.stats().enteredPsola == 1
                    && waveformTransition.stats().returnedToSignalsmith == 1,
                "waveform-level test records one clean entry and one clean exit");

    // Reset must invalidate old ring samples without a large memory clear.
    mixer.reset();
    spirit::PsolaHybridTransition resetTransition;
    ok &= check(resetTransition.prepare(48000.0, 4, 2, 1.0f, 1.0f),
                "prepares reset fixture");
    armPsola(resetTransition);
    ok &= check(mixer.processSample(0.0f, 0.0f, 0.0f, 0.0f,
                                    resetTransition, output),
                "processes after reset");
    ok &= check(std::abs(output.left) < 1.0e-7f,
                "reset prevents samples from the previous timeline leaking into output");
    ok &= check(mixer.stats().nonFiniteInputs == 0 && mixer.stats().resets >= 2,
                "mixer diagnostics report finite inputs and resets");

    spirit::PsolaHybridTransition finiteTransition;
    ok &= check(finiteTransition.prepare(48000.0), "prepares non-finite input fixture");
    spirit::PsolaHybridAlignedMixer finiteMixer;
    ok &= check(finiteMixer.prepare(shortPlan, 1), "prepares non-finite input mixer");
    ok &= check(finiteMixer.processSample(
                    std::numeric_limits<float>::quiet_NaN(), 0.0f,
                    std::numeric_limits<float>::infinity(), 0.0f,
                    finiteTransition, output),
                "accepts and sanitizes non-finite samples");
    ok &= check(finiteMixer.stats().nonFiniteInputs == 2
                    && std::isfinite(output.left),
                "non-finite path values are replaced with zero and counted");

    if (!ok)
        return 1;
    std::cout << "SPIRIT TUNE hybrid latency alignment tests passed\n";
    return 0;
}
