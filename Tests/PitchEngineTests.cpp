#include "../Source/PitchEngine.h"
#include "../Source/PitchMotion.h"
#include "../Source/VocalTransientGuard.h"
#include "../Source/TransportTimeline.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>

namespace
{
bool check(bool condition, const char* message)
{
    if (!condition)
        std::cerr << "FAILED: " << message << '\n';
    return condition;
}
}

int main()
{
    constexpr double pi = 3.14159265358979323846;
    constexpr double sampleRate = 44100.0;
    std::array<float, spirit::PitchEngine::windowSize * 2 + 2> tone {};
    for (std::size_t i = 0; i < tone.size(); ++i)
        tone[i] = 0.5f * std::sin(2.0 * pi * 440.0 * static_cast<double>(i) / sampleRate);

    spirit::PitchEngine engine;
    const auto a4 = engine.analyse(tone.data(), tone.size(), sampleRate, 9, 1, 0.0f);
    bool ok = true;
    ok &= check(a4.voiced, "A4 should be detected as voiced");
    ok &= check(std::abs(a4.frequencyHz - 440.0f) < 3.0f, "A4 frequency estimate");
    ok &= check(std::abs(a4.midiNote - 69.0f) < 0.15f, "A4 MIDI estimate");
    ok &= check(std::abs(a4.targetMidiNote - 69.0f) < 0.15f, "A4 should remain in A minor");
    ok &= check(a4.quantizedMidiNote == 69, "A4 quantized note identity");

    // Deterministic noisy A3: frame-wise YIN can prefer the octave-down
    // interpretation when the two period candidates are almost equally likely.
    // The previous pitch may resolve only that near-tie; it must not lock real
    // notes when the octave alternative has a clearly worse periodicity score.
    std::array<float, spirit::PitchEngine::windowSize> noisyA3 {};
    std::array<float, spirit::PitchEngine::windowSize> deterministicNoise {};
    std::uint32_t noiseState = 0x12345678u;
    for (std::size_t i = 0; i < noisyA3.size(); ++i)
    {
        noiseState = 1664525u * noiseState + 1013904223u;
        const float noise = 2.0f * static_cast<float>(
            static_cast<double>(noiseState) / 4294967296.0) - 1.0f;
        deterministicNoise[i] = 0.37f * noise;
        const double time = static_cast<double>(i) / 24000.0;
        noisyA3[i] = static_cast<float>(
            0.5 * std::sin(2.0 * pi * 220.0 * time)) + deterministicNoise[i];
    }
    const auto noisyA3WithoutPrior = engine.analyse(
        noisyA3.data(), noisyA3.size(), 24000.0, 0, 2, 0.0f, 50.0f,
        90.0f, 800.0f);
    ok &= check(noisyA3WithoutPrior.voiced,
                "global-minimum fallback retains a periodic but threshold-missed frame");

    const auto trackedNoisyA3 = engine.analyse(
        noisyA3.data(), noisyA3.size(), 24000.0, 0, 2, 0.0f, 50.0f,
        90.0f, 800.0f, 57.0f);
    ok &= check(trackedNoisyA3.voiced && std::abs(trackedNoisyA3.frequencyHz - 220.0f) < 4.0f,
                "temporal prior resolves a near-equal octave candidate in noisy A3");

    const auto noiseOnly = engine.analyse(
        deterministicNoise.data(), deterministicNoise.size(), 24000.0, 0, 2, 0.0f, 100.0f,
        55.0f, 450.0f);
    ok &= check(!noiseOnly.voiced, "global-minimum fallback must still reject aperiodic noise");

    std::array<float, spirit::PitchEngine::windowSize * 2 + 2> harmonicBass {};
    for (std::size_t i = 0; i < harmonicBass.size(); ++i)
    {
        const double time = static_cast<double>(i) / sampleRate;
        harmonicBass[i] = static_cast<float>(
            0.04 * std::sin(2.0 * pi * 110.0 * time)
          + 0.50 * std::sin(2.0 * pi * 220.0 * time)
          + 0.25 * std::sin(2.0 * pi * 330.0 * time)
          + 0.20 * std::sin(2.0 * pi * 440.0 * time));
    }
    const auto harmonicBassResult = engine.analyse(
        harmonicBass.data(), harmonicBass.size(), sampleRate, 9, 1, 0.0f, 50.0f,
        55.0f, 450.0f, 57.0f);
    ok &= check(harmonicBassResult.voiced && std::abs(harmonicBassResult.frequencyHz - 110.0f) < 2.5f,
                "strong upper harmonics must not pull a true A2 up to A3");

    // A previous-frame octave prior is fundamentally ambiguous for a periodic
    // upper-register tone: the same waveform is also periodic at half its F0.
    // Keep this behaviour explicit so the real-time path does not accidentally
    // re-enable a self-reinforcing one-frame octave prior.
    std::array<float, spirit::PitchEngine::windowSize> clearF3 {};
    for (std::size_t i = 0; i < clearF3.size(); ++i)
    {
        const double time = static_cast<double>(i) / 22050.0;
        clearF3[i] = static_cast<float>(0.8 * std::sin(2.0 * pi * 185.0 * time)
                                      + 0.3 * std::sin(2.0 * pi * 370.0 * time)
                                      + 0.2 * std::sin(2.0 * pi * 555.0 * time));
    }
    const auto clearF3WithoutPrior = engine.analyse(
        clearF3.data(), clearF3.size(), 22050.0, 9, 2, 0.0f, 50.0f,
        55.0f, 1200.0f, -1.0f);
    const auto staleOctaveDownPrior = engine.analyse(
        clearF3.data(), clearF3.size(), 22050.0, 9, 2, 0.0f, 50.0f,
        55.0f, 1200.0f, 42.0f);
    ok &= check(clearF3WithoutPrior.voiced
                    && std::abs(clearF3WithoutPrior.frequencyHz - 185.0f) < 2.0f,
                "frame-local YIN detects the 185 Hz tone at its upper fundamental");
    ok &= check(staleOctaveDownPrior.voiced
                    && std::abs(staleOctaveDownPrior.frequencyHz - 92.5f) < 2.0f,
                "a stale one-octave prior can force the same tone to its subharmonic");

    ok &= check(spirit::PitchEngine::frequencyToMidi(440.0f) == 69, "440 Hz to MIDI");
    ok &= check(spirit::PitchEngine::frequencyToMidi(0.0f) == -1, "invalid frequency guard");
    ok &= check(std::abs(spirit::PitchEngine::midiToFrequency(69.0f) - 440.0f) < 0.01f,
                "MIDI to frequency");
    ok &= check(spirit::PitchEngine::quantizeMidi(70, 9, 1) == 69,
                "A# should quantize to A in A minor");
    ok &= check(spirit::PitchEngine::quantizeMidi(70, 9, 2) == 70,
                "Chromatic scale should preserve the note");

    // Scale-note hysteresis must ignore small vibrato excursions around a
    // boundary, but commit a real transition once the measured pitch crosses it.
    ok &= check(spirit::PitchEngine::stabilizeTargetNote(60.0f, 61, 60.52f) == 60.0f,
                "upward boundary jitter must retain the active note");
    ok &= check(spirit::PitchEngine::stabilizeTargetNote(60.0f, 61, 60.63f) == 61.0f,
                "upward transition commits beyond the hysteresis band");
    ok &= check(spirit::PitchEngine::stabilizeTargetNote(61.0f, 60, 60.48f) == 61.0f,
                "downward boundary jitter must retain the active note");
    ok &= check(spirit::PitchEngine::stabilizeTargetNote(61.0f, 60, 60.37f) == 60.0f,
                "downward transition commits beyond the hysteresis band");
    ok &= check(spirit::PitchEngine::stabilizeTargetNote(-1.0f, 64, 63.8f) == 64.0f,
                "first voiced note initializes target immediately");
    ok &= check(spirit::PitchEngine::stabilizeTargetNote(60.0f, -1, 60.0f) == -1.0f,
                "invalid candidate target is rejected");

    // Portamento analysis should recognize a gradual one-directional glide,
    // reject oscillating vibrato and abrupt octave-like attacks, and reset on
    // invalid/unvoiced gaps.
    constexpr float analysisHopSeconds = 256.0f / 24000.0f;
    spirit::PitchMotionTracker risingGlide;
    spirit::PitchMotionAnalysis risingResult;
    for (int frame = 0; frame < 16; ++frame)
        risingResult = risingGlide.push(60.0f + 0.10f * static_cast<float>(frame),
                                        analysisHopSeconds);
    ok &= check(risingResult.portamento && risingResult.semitonesPerSecond > 8.0f,
                "gradual ascending pitch movement is recognized as portamento");
    ok &= check(risingResult.correctionProtection > 0.20f
                    && risingResult.correctionProtection <= 0.65f,
                "portamento protection is bounded");

    spirit::PitchMotionTracker reversingPitch;
    spirit::PitchMotionAnalysis reversalResult;
    for (int frame = 0; frame < 12; ++frame)
        reversalResult = reversingPitch.push(60.0f + 0.10f * static_cast<float>(frame),
                                             analysisHopSeconds);
    for (int frame = 0; frame < 4; ++frame)
        reversalResult = reversingPitch.push(61.1f - 0.10f * static_cast<float>(frame),
                                             analysisHopSeconds);
    ok &= check(!reversalResult.portamento,
                "a recent reversal cannot inherit the previous glide direction");

    spirit::PitchMotionTracker fallingGlide;
    spirit::PitchMotionAnalysis fallingResult;
    for (int frame = 0; frame < 16; ++frame)
        fallingResult = fallingGlide.push(64.0f - 0.10f * static_cast<float>(frame),
                                          analysisHopSeconds);
    ok &= check(fallingResult.portamento,
                "gradual descending pitch movement is recognized as portamento");

    bool vibratoMisclassified = false;
    constexpr std::array<float, 5> vibratoRates { 4.0f, 5.0f, 6.0f, 7.0f, 8.0f };
    for (const float vibratoRate : vibratoRates)
    {
        for (int phaseStep = 0; phaseStep < 12; ++phaseStep)
        {
            spirit::PitchMotionTracker vibratoMotion;
            spirit::PitchMotionAnalysis vibratoResult;
            const float initialPhase = 2.0f * static_cast<float>(pi)
                                     * static_cast<float>(phaseStep) / 12.0f;
            for (int frame = 0; frame < 16; ++frame)
            {
                const float phase = initialPhase + static_cast<float>(frame)
                    * 2.0f * static_cast<float>(pi) * vibratoRate * analysisHopSeconds;
                vibratoResult = vibratoMotion.push(60.0f + 0.30f * std::sin(phase),
                                                   analysisHopSeconds);
                vibratoMisclassified = vibratoMisclassified || vibratoResult.portamento;
            }
        }
    }
    ok &= check(!vibratoMisclassified,
                "common 4-8 Hz vocal vibrato is rejected across different phases");

    spirit::PitchMotionTracker abruptAttack;
    spirit::PitchMotionAnalysis abruptResult;
    for (int frame = 0; frame < 16; ++frame)
        abruptResult = abruptAttack.push(frame < 8 ? 60.0f : 64.0f,
                                         analysisHopSeconds);
    ok &= check(!abruptResult.portamento,
                "an abrupt note change is not mistaken for a continuous glide");

    // Protection must stop when the singer lands, rather than lingering for
    // the entire long analysis window.
    for (int frame = 0; frame < 3; ++frame)
        risingResult = risingGlide.push(61.5f, analysisHopSeconds);
    ok &= check(!risingResult.portamento && risingResult.correctionProtection == 0.0f,
                "portamento protection releases promptly once pitch motion stops");

    spirit::PitchMotionTracker resetMotion;
    spirit::PitchMotionAnalysis resetResult;
    for (int frame = 0; frame < 16; ++frame)
        resetResult = resetMotion.push(60.0f + 0.10f * static_cast<float>(frame),
                                       analysisHopSeconds);
    ok &= check(resetResult.portamento, "reset fixture first establishes an active glide");
    resetMotion.push(std::numeric_limits<float>::quiet_NaN(), analysisHopSeconds);
    for (int frame = 0; frame < 13; ++frame)
        resetResult = resetMotion.push(61.0f + 0.10f * static_cast<float>(frame),
                                       analysisHopSeconds);
    ok &= check(!resetResult.portamento,
                "invalid pitch frames clear the previous glide history");

    // Voicing protection is confidence-guided. Fully periodic frames keep
    // full correction; weakly periodic and unvoiced frames taper the correction
    // without using confidence as a calibrated probability.
    ok &= check(spirit::vocalVoicingCorrectionWeight(0.0f, 50.0f, false) == 0.0f,
                "aperiodic consonant/noise frame receives no pitch correction");
    ok &= check(spirit::vocalVoicingCorrectionWeight(0.0f, 50.0f, true) == 1.0f,
                "accepted voiced frame keeps full correction");
    const float partialVoicing = spirit::vocalVoicingCorrectionWeight(0.65f, 50.0f, false);
    ok &= check(partialVoicing > 0.45f && partialVoicing < 0.55f,
                "borderline periodic frame gets a smooth intermediate correction weight");
    const float lowTrackingWeight = spirit::vocalVoicingCorrectionWeight(0.58f, 0.0f, false);
    const float relaxedTrackingWeight = spirit::vocalVoicingCorrectionWeight(0.58f, 100.0f, false);
    ok &= check(relaxedTrackingWeight > lowTrackingWeight,
                "relaxed tracking retains more correction on breathy periodic frames");
    ok &= check(spirit::vocalVoicingCorrectionWeight(
                    std::numeric_limits<float>::quiet_NaN(), 50.0f, false) == 0.0f,
                "non-finite confidence never enables correction");

    // Broadband attacks and high-frequency unvoiced material should be
    // detected independently of YIN, while a settled mid-band vowel should
    // stop requesting transient protection.
    constexpr double transientTestRate = 48000.0;
    spirit::VocalTransientGuard transientGuard;
    transientGuard.prepare(transientTestRate);
    float settledVowelProtection = 0.0f;
    for (int i = 0; i < static_cast<int>(transientTestRate * 0.15); ++i)
    {
        const float sample = 0.2f * std::sin(
            2.0 * pi * 440.0 * static_cast<double>(i) / transientTestRate);
        settledVowelProtection = transientGuard.process(sample);
    }
    ok &= check(settledVowelProtection < 0.01f,
                "settled 440 Hz vowel does not remain classified as a transient");

    constexpr std::array<float, 5> sustainedVowelFrequencies { 110.0f, 220.0f, 440.0f,
                                                                880.0f, 1200.0f };
    for (const float frequency : sustainedVowelFrequencies)
    {
        transientGuard.reset();
        float steadyProtection = 0.0f;
        for (int i = 0; i < static_cast<int>(transientTestRate * 0.15); ++i)
        {
            const float sample = 0.2f * std::sin(
                2.0 * pi * frequency * static_cast<double>(i) / transientTestRate);
            steadyProtection = transientGuard.process(sample);
        }
        ok &= check(steadyProtection < 0.06f,
                    "sustained vowel fundamentals across the configured vocal range are not held");
    }

    transientGuard.reset();
    float fricativeProtection = 0.0f;
    for (int i = 0; i < static_cast<int>(transientTestRate * 0.12); ++i)
    {
        const float sample = 0.2f * std::sin(
            2.0 * pi * 6000.0 * static_cast<double>(i) / transientTestRate);
        fricativeProtection = transientGuard.process(sample);
    }
    ok &= check(fricativeProtection > 0.80f,
                "sustained high-frequency fricative energy activates articulation protection");

    transientGuard.reset();
    float plosivePeak = 0.0f;
    float plosiveTailProtection = 0.0f;
    const int burstStart = static_cast<int>(transientTestRate * 0.03);
    const int burstLength = static_cast<int>(transientTestRate * 0.003);
    for (int i = 0; i < static_cast<int>(transientTestRate * 0.10); ++i)
    {
        float sample = 0.0f;
        if (i >= burstStart && i < burstStart + burstLength)
        {
            const double burstTime = static_cast<double>(i - burstStart) / transientTestRate;
            sample = 0.8f * std::sin(2.0 * pi * 5000.0 * burstTime);
        }
        const float protection = transientGuard.process(sample);
        plosivePeak = std::max(plosivePeak, protection);
        plosiveTailProtection = protection;
    }
    ok &= check(plosivePeak > 0.90f,
                "short broadband/high-frequency vocal burst is detected");
    ok &= check(plosiveTailProtection < 0.01f,
                "transient protection releases after the burst has passed");

    // The guard's attack/release is defined in milliseconds, so equivalent
    // short bursts at different host rates should produce similar protection.
    std::array<double, 4> transientRates { 44100.0, 48000.0, 96000.0, 192000.0 };
    std::array<float, 4> transientRatePeaks {};
    std::array<float, 4> transientRateTails {};
    for (std::size_t rateIndex = 0; rateIndex < transientRates.size(); ++rateIndex)
    {
        const double rate = transientRates[rateIndex];
        spirit::VocalTransientGuard rateGuard;
        rateGuard.prepare(rate);
        const int start = static_cast<int>(rate * 0.03);
        const int length = static_cast<int>(rate * 0.003);
        for (int i = 0; i < static_cast<int>(rate * 0.10); ++i)
        {
            float sample = 0.0f;
            if (i >= start && i < start + length)
            {
                const double burstTime = static_cast<double>(i - start) / rate;
                sample = 0.8f * std::sin(2.0 * pi * 5000.0 * burstTime);
            }
            const float protection = rateGuard.process(sample);
            transientRatePeaks[rateIndex] = std::max(
                transientRatePeaks[rateIndex], protection);
            transientRateTails[rateIndex] = protection;
        }
    }
    for (std::size_t rateIndex = 0; rateIndex < transientRates.size(); ++rateIndex)
    {
        ok &= check(transientRatePeaks[rateIndex] > 0.90f,
                    "transient guard detects equivalent short bursts at all host rates");
        ok &= check(transientRateTails[rateIndex] < 0.01f,
                    "transient guard releases short bursts at all host rates");
    }

    transientGuard.reset();
    ok &= check(transientGuard.process(std::numeric_limits<float>::quiet_NaN()) == 0.0f,
                "non-finite audio resets transient state safely");

    // One-pole smoothing uses elapsed time, not a fixed per-block coefficient:
    // equivalent durations at different host rates must produce the same value.
    const float smoothAt44100 = spirit::smoothOnePole(0.0f, 1.0f, 4410,
                                                       44100.0, 100.0f);
    const float smoothAt96000 = spirit::smoothOnePole(0.0f, 1.0f, 9600,
                                                       96000.0, 100.0f);
    ok &= check(std::abs(smoothAt44100 - smoothAt96000) < 1.0e-6f,
                "smoothing time constant is invariant across sample rates");
    ok &= check(smoothAt44100 > 0.60f && smoothAt44100 < 0.66f,
                "100 ms one-pole response reaches the expected value");
    const float smoothRelease = spirit::smoothOnePole(1.0f, 0.0f, 4410,
                                                       44100.0, 100.0f);
    ok &= check(smoothRelease > 0.34f && smoothRelease < 0.40f,
                "one-pole smoothing releases without overshoot");
    ok &= check(spirit::smoothOnePole(0.25f, 1.0f, 256, 0.0, 20.0f) == 1.0f,
                "invalid smoothing sample rate safely reaches the target");

    // Bass-range check at 55 Hz.
    for (std::size_t i = 0; i < tone.size(); ++i)
        tone[i] = 0.5f * std::sin(2.0 * pi * 55.0 * static_cast<double>(i) / sampleRate);
    const auto bass = engine.analyse(tone.data(), tone.size(), sampleRate, 0, 1, 0.0f);
    ok &= check(bass.voiced && std::abs(bass.frequencyHz - 55.0f) < 2.0f,
                "55 Hz bass vocal detection");

    // A 96 kHz host stream is analysed after safe decimation to the 24 kHz range.
    std::array<float, 8192> highRateTone {};
    for (std::size_t i = 0; i < highRateTone.size(); ++i)
        highRateTone[i] = 0.5f * std::sin(2.0 * pi * 220.0
                                          * static_cast<double>(i) / 96000.0);
    const auto highRate = engine.analyse(highRateTone.data(), highRateTone.size(),
                                         96000.0, 9, 1, 0.0f, 50.0f);
    ok &= check(highRate.voiced && std::abs(highRate.frequencyHz - 220.0f) < 3.0f,
                "A3 detection at 96 kHz");

    // Verify pitch tracking remains consistent across common and high host
    // rates. The analysis window is fixed after decimation, so each case
    // exercises the rate conversion and lag mapping without heap allocation.
    constexpr std::array<double, 4> additionalRates { 48000.0, 88200.0, 176400.0, 192000.0 };
    std::array<float, 8192> rateTestTone {};
    for (const double rate : additionalRates)
    {
        for (std::size_t i = 0; i < rateTestTone.size(); ++i)
            rateTestTone[i] = 0.45f * std::sin(2.0 * pi * 220.0
                                               * static_cast<double>(i) / rate);
        const auto rateResult = engine.analyse(rateTestTone.data(), rateTestTone.size(),
                                               rate, 9, 1, 0.0f, 50.0f);
        ok &= check(rateResult.voiced && std::abs(rateResult.frequencyHz - 220.0f) < 3.0f,
                    "A3 detection remains accurate across host sample rates");
    }


    // Mid-range male voice, with a little deterministic noise.
    for (std::size_t i = 0; i < tone.size(); ++i)
    {
        const float fundamental = 0.42f * std::sin(2.0 * pi * 110.0
                                                   * static_cast<double>(i) / sampleRate);
        const float harmonic = 0.08f * std::sin(2.0 * pi * 220.0
                                                * static_cast<double>(i) / sampleRate);
        const float noise = 0.006f * std::sin(2.0 * pi * 1733.0
                                              * static_cast<double>(i) / sampleRate);
        tone[i] = fundamental + harmonic + noise;
    }
    const auto a2 = engine.analyse(tone.data(), tone.size(), sampleRate, 9, 1, 0.0f);
    ok &= check(a2.voiced && std::abs(a2.frequencyHz - 110.0f) < 2.5f,
                "A2 detection with harmonic and noise content");

    tone.fill(0.0f);
    tone[17] = std::numeric_limits<float>::quiet_NaN();
    const auto invalidFrame = engine.analyse(tone.data(), tone.size(), sampleRate, 9, 1);
    ok &= check(!invalidFrame.voiced, "non-finite input must be rejected");

    // Restore a valid voiced frame so the following guards are testing their
    // parameters rather than being masked by the invalid sample above.
    for (std::size_t i = 0; i < tone.size(); ++i)
        tone[i] = 0.5f * std::sin(2.0 * pi * 440.0
                                 * static_cast<double>(i) / sampleRate);

    const auto invalidPitchRange = engine.analyse(
        tone.data(), tone.size(), sampleRate, 9, 1, 0.0f, 50.0f,
        std::numeric_limits<float>::quiet_NaN(), 1200.0f);
    ok &= check(!invalidPitchRange.voiced, "non-finite pitch range must be rejected safely");
    const auto invalidTracking = engine.analyse(
        tone.data(), tone.size(), sampleRate, 9, 1, 0.0f,
        std::numeric_limits<float>::infinity(), 55.0f, 1200.0f);
    ok &= check(!invalidTracking.voiced, "non-finite tracking parameter must be rejected safely");

    tone.fill(0.0f);
    const auto silence = engine.analyse(tone.data(), tone.size(), sampleRate, 9, 1);
    ok &= check(!silence.voiced, "silence must not be classified as voiced");

    const double beatAtStart = spirit::sampleOffsetToPpq(12.0, 120.0, 0.0, 48000.0);
    const double beatAfterOneSecond = spirit::sampleOffsetToPpq(12.0, 120.0, 48000.0, 48000.0);
    const double negativePreRoll = spirit::sampleOffsetToPpq(-0.5, 90.0, 24000.0, 48000.0);
    ok &= check(std::abs(beatAtStart - 12.0) < 1.0e-12, "PPQ block start");
    ok &= check(std::abs(beatAfterOneSecond - 14.0) < 1.0e-12,
                "PPQ advances by tempo over sample time");
    const double beatAfterTempoChange = spirit::sampleOffsetToPpq(14.0, 60.0, 24000.0, 48000.0);
    ok &= check(std::abs(beatAfterTempoChange - 14.5) < 1.0e-12,
                "PPQ re-anchors cleanly when host tempo changes between blocks");
    ok &= check(std::abs(negativePreRoll - 0.25) < 1.0e-12,
                "negative PPQ pre-roll remains valid");
    ok &= check(std::isnan(spirit::sampleOffsetToPpq(0.0, 0.0, 10.0, 48000.0)),
                "invalid tempo must not fabricate PPQ");
    ok &= check(std::isnan(spirit::sampleOffsetToPpq(0.0, 120.0, 10.0, 0.0)),
                "invalid sample rate must reject PPQ");
    ok &= check(spirit::ppqPositionsMatch(2.000, 2.018),
                "PPQ boundaries tolerate analysis-frame jitter");
    ok &= check(!spirit::ppqPositionsMatch(2.000, 2.056),
                "PPQ boundary identity rejects unrelated notes");

    ok &= check(spirit::phraseEditRangeContains(true, 6.0, 500, 4.0, 8.0, 100, 200),
                "PPQ-anchored phrase follows musical position, not stale samples");
    ok &= check(!spirit::phraseEditRangeContains(true,
                    std::numeric_limits<double>::quiet_NaN(), 150, 4.0, 8.0, 100, 200),
                "PPQ-anchored phrase stays inactive when host musical time is unavailable");
    ok &= check(!spirit::phraseEditRangeContains(true, 9.0, 150, 4.0, 8.0, 100, 200),
                "PPQ-anchored phrase ignores an in-range stale sample position");
    ok &= check(spirit::phraseEditRangeContains(false,
                    std::numeric_limits<double>::quiet_NaN(), 150, 4.0, 8.0, 100, 200),
                "legacy sample-anchored phrase remains usable without host PPQ");
    ok &= check(!spirit::phraseEditRangeContains(false, 6.0, 201, 4.0, 8.0, 100, 200),
                "legacy sample-anchored phrase respects its sample end");

    ok &= check(spirit::ppqPhraseContains(4.0, 4.0, 8.0),
                "musical phrase includes its start boundary");
    ok &= check(!spirit::ppqPhraseContains(8.0, 4.0, 8.0),
                "musical phrase excludes its end boundary");
    ok &= check(spirit::ppqPhraseContains(8.0, 8.0, 12.0),
                "next adjacent phrase owns the shared boundary");
    ok &= check(!spirit::ppqPhraseContains(8.0, 8.0, 8.0),
                "zero-length musical phrase is never active");
    ok &= check(std::abs(spirit::midpointPpq(4.0, 4.2) - 4.1) < 1.0e-12,
                "adjacent note PPQ boundary is the exact midpoint");
    ok &= check(std::isnan(spirit::midpointPpq(4.0,
                    std::numeric_limits<double>::quiet_NaN())),
                "invalid PPQ timestamp cannot create a musical boundary");
    ok &= check(spirit::midpointSample(100, 200) == 150,
                "adjacent note sample boundary uses midpoint");

    ok &= check(!spirit::phraseEditRangeContains(true, 8.0, 150, 4.0, 8.0, 100, 200),
                "previous phrase cannot claim a shared note boundary");
    ok &= check(spirit::phraseEditRangeContains(true, 8.0, 150, 8.0, 12.0, 100, 200),
                "following phrase exclusively claims a shared note boundary");

    ok &= check(spirit::ppqPositionsMatch(2.000, 2.018),
                "musical edit identity tolerates small frame jitter");
    ok &= check(!spirit::ppqPositionsMatch(2.000, 2.026),
                "musical edit identity does not merge nearby distinct notes");

    ok &= check(!spirit::phraseEditRangeContains(false,
                    std::numeric_limits<double>::quiet_NaN(), 200, 4.0, 8.0, 100, 200),
                "sample-anchored phrase excludes its end boundary");
    ok &= check(spirit::phraseEditRangeContains(false,
                    std::numeric_limits<double>::quiet_NaN(), 200, 8.0, 12.0, 200, 300),
                "next sample-anchored phrase owns the shared boundary");

    ok &= check(!spirit::phraseEditRangeContains(false,
                    std::numeric_limits<double>::quiet_NaN(), 200, 4.0, 8.0, 100, 200),
                "sample phrase excludes its end boundary");
    ok &= check(spirit::phraseEditRangeContains(false,
                    std::numeric_limits<double>::quiet_NaN(), 200, 8.0, 12.0, 200, 300),
                "next sample phrase exclusively owns the shared boundary");

    if (!ok)
        return 1;

    std::cout << "SPIRIT TUNE pitch engine tests passed\n";
    return 0;
}
