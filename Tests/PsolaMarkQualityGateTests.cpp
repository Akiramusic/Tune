#include "../Source/PsolaMarkQualityGate.h"
#include "../Source/PsolaPitchMarkTracker.h"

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

spirit::PitchMarkAnalysis makeFrame(const std::array<float, 24>& periods,
                                    std::size_t periodCount,
                                    float correlation = 0.96f,
                                    int polarity = 1,
                                    float seedPosition = 32.25f) {
    spirit::PitchMarkAnalysis frame;
    frame.count = periodCount + 1;
    frame.positions[0] = seedPosition;
    double total = 0.0;
    for (std::size_t i = 0; i < periodCount; ++i) {
        total += periods[i];
        frame.positions[i + 1] = frame.positions[i] + periods[i];
    }
    frame.averagePeriodSamples = static_cast<float>(total / static_cast<double>(periodCount));
    frame.averageCorrelation = correlation;
    frame.slopePolarity = polarity;
    frame.valid = periodCount >= 1;
    return frame;
}

std::array<float, 24> constantPeriods(float period) {
    std::array<float, 24> values {};
    values.fill(period);
    return values;
}

spirit::PitchMarkAnalysis slideFrameWindow(
    const spirit::PitchMarkAnalysis& previous, float hopSamples,
    float phaseOffsetSamples = 0.0f) {
    spirit::PitchMarkAnalysis next;
    next.averageCorrelation = previous.averageCorrelation;
    next.slopePolarity = previous.slopePolarity;
    for (std::size_t i = 0; i < previous.count; ++i) {
        const float shifted = previous.positions[i] - hopSamples + phaseOffsetSamples;
        if (shifted >= 0.0f && next.count < next.positions.size())
            next.positions[next.count++] = shifted;
    }
    if (next.count >= 2) {
        next.averagePeriodSamples =
            (next.positions[next.count - 1] - next.positions[0])
            / static_cast<float>(next.count - 1);
        next.valid = true;
    }
    return next;
}
}

int main() {
    bool ok = true;
    constexpr double analysisRate = 24000.0;
    constexpr double baseFrequency = 220.0;
    constexpr float basePeriod = static_cast<float>(analysisRate / baseFrequency);
    constexpr std::size_t periodCount = 20;

    // Exercise the quality gate with marks produced by the real analyzer,
    // not only hand-authored period fixtures.
    std::array<float, 2048> periodicVoice {};
    double voicePhase = 0.0;
    for (std::size_t i = 0; i < periodicVoice.size(); ++i) {
        periodicVoice[i] = static_cast<float>(
            0.55 * std::sin(voicePhase)
            + 0.18 * std::sin(2.0 * voicePhase + 0.23)
            + 0.07 * std::sin(3.0 * voicePhase + 0.41));
        voicePhase += 2.0 * pi * baseFrequency / analysisRate;
    }
    const auto analyzedVoice = spirit::PitchMarkAnalyzer::analyse(
        periodicVoice.data(), periodicVoice.size(), analysisRate,
        static_cast<float>(baseFrequency));
    spirit::PsolaMarkQualityGate analyzerGate;
    ok &= check(analyzerGate.prepare(analysisRate, 2, 256),
                "analyzer integration gate prepares");
    const auto analyzedVoiceQuality = analyzerGate.evaluate(
        analyzedVoice, static_cast<float>(baseFrequency), 10000.0, true);
    ok &= check(analyzedVoice.valid && analyzedVoice.count >= 3,
                "real pitch-mark analyzer returns a multi-cycle voiced frame");
    ok &= check(analyzedVoiceQuality.accepted,
                "quality gate accepts the analyzer's stable harmonic-rich pitch marks");

    // A second gate uses the real 2048-sample frame geometry. A 256-sample
    // analysis hop means the same physical pitch marks should recur at positions
    // shifted left by 256 samples inside each next overlapping frame.
    spirit::PsolaMarkQualityGate phaseGate;
    ok &= check(phaseGate.prepare(analysisRate, 2, 256, 2048),
                "phase continuity gate prepares with its analysis-frame length");
    const auto phaseFrameA = makeFrame(constantPeriods(basePeriod), 17);
    const auto phaseA = phaseGate.evaluate(phaseFrameA, 220.0f, 10000.0, true);
    ok &= check(phaseA.accepted,
                "first frame establishes a phase-continuity reference");
    const auto phaseFrameB = slideFrameWindow(phaseFrameA, 256.0f);
    const auto phaseB = phaseGate.evaluate(phaseFrameB, 220.0f, 10512.0, true);
    ok &= check(phaseB.accepted,
                "matching marks in the overlapping region maintain phase continuity");

    // Offset the next frame by almost half a cycle without changing its local
    // periods. Period-only checks would pass this; overlap comparison must reject it.
    const auto phaseFrameC = slideFrameWindow(
        phaseFrameB, 256.0f, basePeriod * 0.45f);
    const auto phaseC = phaseGate.evaluate(phaseFrameC, 220.0f, 11024.0, true);
    ok &= check(!phaseC.accepted
                    && phaseC.rejection == spirit::PsolaMarkRejectReason::phaseDiscontinuity,
                "a same-period frame with the wrong absolute pitch-mark phase is rejected");
    ok &= check(phaseC.overlapCandidateCount >= 3
                    && phaseC.overlapMatchRatio < 0.70f
                    && phaseC.overlapPeakPhaseErrorRatio > 0.14f,
                "phase rejection exposes overlap match and error measurements");
    const auto phaseFrameD = slideFrameWindow(phaseFrameC, 256.0f);
    const auto phaseD = phaseGate.evaluate(phaseFrameD, 220.0f, 11536.0, true);
    ok &= check(phaseD.accepted,
                "phase tracking re-anchors after one rejected frame and then resumes");
    ok &= check(phaseGate.stats().phaseDiscontinuities == 1,
                "phase-discontinuity diagnostics count the rejected splice");

    // A mark near the previous frame's right edge may be absent there because
    // the analyzer's correlation template lacks forward support. It becomes
    // valid in the next window and must not be misclassified as a phase jump.
    spirit::PsolaMarkQualityGate supportTailGate;
    ok &= check(supportTailGate.prepare(analysisRate, 2, 256, 2048),
                "supported-overlap gate prepares");
    const auto supportTailFrameA = makeFrame(
        constantPeriods(basePeriod), 17, 0.96f, 1, 73.0f);
    const auto supportTailA = supportTailGate.evaluate(
        supportTailFrameA, 220.0f, 12000.0, true);
    ok &= check(supportTailA.accepted,
                "support-tail fixture establishes a stable phase reference");
    auto supportTailFrameB = slideFrameWindow(supportTailFrameA, 256.0f);
    if (supportTailFrameB.count < supportTailFrameB.positions.size()) {
        const float nextPosition = supportTailFrameB.positions[supportTailFrameB.count - 1]
            + basePeriod;
        supportTailFrameB.positions[supportTailFrameB.count++] = nextPosition;
        supportTailFrameB.averagePeriodSamples =
            (supportTailFrameB.positions[supportTailFrameB.count - 1]
             - supportTailFrameB.positions[0])
            / static_cast<float>(supportTailFrameB.count - 1);
    }
    const auto supportTailB = supportTailGate.evaluate(
        supportTailFrameB, 220.0f, 12512.0, true);
    ok &= check(supportTailB.accepted,
                "a newly supported edge mark in the overlap is not a false phase jump");
    ok &= check(supportTailB.overlapCandidateCount >= 3
                    && supportTailB.overlapMatchRatio > 0.95f
                    && supportTailGate.stats().phaseDiscontinuities == 0,
                "only the mutually supportable overlap is used for phase continuity");

    // The streaming tracker reuses a certified mark from the shared part of
    // adjacent frames instead of re-seeding on a potentially different edge.
    std::array<float, 2304> evolvingVoice {};
    double evolvingPhase = 0.0;
    for (std::size_t i = 0; i < evolvingVoice.size(); ++i) {
        const double time = static_cast<double>(i) / analysisRate;
        const double frequency = 220.0 + 2.5 * std::sin(2.0 * pi * 4.3 * time);
        evolvingPhase += 2.0 * pi * frequency / analysisRate;
        const double secondHarmonic = 0.17 + 0.08 * std::sin(2.0 * pi * 1.9 * time);
        const double thirdHarmonic = 0.07 + 0.04 * std::cos(2.0 * pi * 1.3 * time);
        evolvingVoice[i] = static_cast<float>(
            0.55 * std::sin(evolvingPhase)
            + secondHarmonic * std::sin(2.0 * evolvingPhase + 0.23)
            + thirdHarmonic * std::sin(3.0 * evolvingPhase + 0.41));
    }

    spirit::PsolaPitchMarkTracker tracker;
    spirit::PsolaMarkQualityGate trackedGate;
    ok &= check(tracker.prepare(analysisRate, 2, 256, 2048),
                "streaming pitch-mark tracker prepares for overlapping frames");
    ok &= check(trackedGate.prepare(analysisRate, 2, 256, 2048),
                "tracked-frame quality gate prepares");
    const auto trackedA = tracker.analyse(
        evolvingVoice.data(), 2048, 220.0f, 10000.0, true);
    const auto trackedQualityA = trackedGate.evaluate(
        trackedA, 220.0f, 10000.0, true);
    ok &= check(trackedA.valid && trackedQualityA.accepted,
                "first evolving harmonic-rich frame establishes a valid mark chain");
    if (trackedQualityA.accepted)
        tracker.commit(trackedA, 10000.0);
    const auto trackedB = tracker.analyse(
        evolvingVoice.data() + 256, 2048, 220.0f, 10512.0, true);
    ok &= check(tracker.lastFrameUsedAnchor(),
                "next frame is seeded from a previously accepted overlap mark");
    bool inheritedExactMark = false;
    for (std::size_t i = 0; i + 1 < trackedA.count; ++i) {
        const float shifted = trackedA.positions[i] - 256.0f;
        if (shifted >= 0.0f
            && std::abs(trackedB.positions[0] - shifted) < 1.0e-4f)
            inheritedExactMark = true;
    }
    ok &= check(inheritedExactMark,
                "tracker preserves the exact fractional position of an overlapping mark");
    const auto trackedQualityB = trackedGate.evaluate(
        trackedB, 220.0f, 10512.0, true);
    ok &= check(trackedB.valid && trackedQualityB.accepted,
                "inherited phase keeps the next window continuous under slow pitch motion");
    if (trackedQualityB.accepted)
        tracker.commit(trackedB, 10512.0);
    const auto afterTrackerSeek = tracker.analyse(
        evolvingVoice.data() + 256, 2048, 220.0f, 12024.0, true);
    ok &= check(afterTrackerSeek.valid && !tracker.lastFrameUsedAnchor()
                    && tracker.stats().timelineDiscontinuities == 1,
                "a host timeline jump clears the inherited phase and safely reacquires");

    spirit::PsolaMarkQualityGate gate;
    ok &= check(!gate.prepare(0.0, 2, 256),
                "quality gate rejects an invalid analysis sample rate");
    ok &= check(gate.prepare(analysisRate, 2, 256),
                "quality gate prepares for the decimated analysis clock");

    auto stableFrame = makeFrame(constantPeriods(basePeriod), periodCount);
    const auto stable = gate.evaluate(stableFrame, 220.0f, 10000.0, true);
    ok &= check(stable.accepted && stable.rejection == spirit::PsolaMarkRejectReason::none,
                "stable periodic vowel marks pass the quality gate");
    ok &= check(stable.motion == spirit::PsolaMarkMotion::stable,
                "constant-period marks are classified as stable");
    ok &= check(stable.confidence > 0.80f,
                "clean correlated marks receive high confidence");
    ok &= check(std::abs(stable.medianPeriodSamples - basePeriod) < 0.01f,
                "quality statistics retain the median source period");

    // A frame containing cyclical period modulation should be allowed through.
    // The gate labels the motion but must not treat real vibrato as bad marks.
    std::array<float, 24> vibratoPeriods {};
    for (std::size_t i = 0; i < periodCount; ++i) {
        const double phase = 2.0 * pi * static_cast<double>(i) / 10.0;
        vibratoPeriods[i] = basePeriod
            * static_cast<float>(1.0 + 0.035 * std::sin(phase));
    }
    const auto vibratoFrame = makeFrame(vibratoPeriods, periodCount, 0.93f);
    const auto vibrato = gate.evaluate(vibratoFrame, 220.0f, 10512.0, true);
    ok &= check(vibrato.accepted,
                "periodic vibrato does not cause otherwise good marks to be rejected");
    ok &= check(vibrato.motion == spirit::PsolaMarkMotion::vibratoLike,
                "alternating period movement is labelled vibrato-like");

    // Smooth, monotonic period change is a portamento, not a cycle slip.
    std::array<float, 24> glidePeriods {};
    for (std::size_t i = 0; i < periodCount; ++i)
        glidePeriods[i] = 117.0f - 17.0f
            * static_cast<float>(i) / static_cast<float>(periodCount - 1);
    const auto glideFrame = makeFrame(glidePeriods, periodCount, 0.94f);
    const float glideDetectorHz = static_cast<float>(
        analysisRate / static_cast<double>(glideFrame.averagePeriodSamples));
    const auto glide = gate.evaluate(glideFrame, glideDetectorHz, 11024.0, true);
    ok &= check(glide.accepted,
                "smooth portamento is retained instead of being treated as jitter");
    ok &= check(glide.motion == spirit::PsolaMarkMotion::portamentoLike,
                "monotonic period trend is labelled portamento-like");

    auto lowCorrelationFrame = makeFrame(constantPeriods(basePeriod), periodCount, 0.35f);
    const auto lowCorrelation = gate.evaluate(lowCorrelationFrame, 220.0f, 11536.0, true);
    ok &= check(!lowCorrelation.accepted
                    && lowCorrelation.rejection == spirit::PsolaMarkRejectReason::weakCorrelation,
                "weak periodic correlation is rejected");

    auto brokenPeriods = constantPeriods(basePeriod);
    brokenPeriods[8] = basePeriod * 1.28f;
    const auto brokenFrame = makeFrame(brokenPeriods, periodCount);
    const auto broken = gate.evaluate(brokenFrame, 220.0f, 12048.0, true);
    ok &= check(!broken.accepted
                    && broken.rejection == spirit::PsolaMarkRejectReason::excessiveCycleStep,
                "an abrupt cycle slip is rejected before it reaches the scheduler");

    auto octaveMismatchFrame = makeFrame(constantPeriods(basePeriod), periodCount);
    const auto octaveMismatch = gate.evaluate(octaveMismatchFrame, 440.0f, 12560.0, true);
    ok &= check(!octaveMismatch.accepted
                    && octaveMismatch.rejection == spirit::PsolaMarkRejectReason::detectorDisagreement,
                "one-octave disagreement with the independent F0 estimate is rejected");

    auto polarityFrame = makeFrame(constantPeriods(basePeriod), periodCount, 0.96f, -1);
    const auto polarity = gate.evaluate(polarityFrame, 220.0f, 13072.0, true);
    ok &= check(!polarity.accepted
                    && polarity.rejection == spirit::PsolaMarkRejectReason::polarityChange,
                "phase-polarity flips cannot silently splice unrelated waveform edges");

    const auto polarityReanchored = gate.evaluate(
        polarityFrame, 220.0f, 13584.0, true);
    ok &= check(polarityReanchored.accepted,
                "a new stable phase polarity can resume after the flipped frame was flushed");

    const auto unvoiced = gate.evaluate(stableFrame, 220.0f, 14096.0, false);
    ok &= check(!unvoiced.accepted
                    && unvoiced.rejection == spirit::PsolaMarkRejectReason::unvoiced,
                "unvoiced frames are excluded from PSOLA without inventing pitch marks");

    const auto resumed = gate.evaluate(stableFrame, 220.0f, 14608.0, true);
    ok &= check(resumed.accepted,
                "the first stable voiced frame after an unvoiced interval can resume cleanly");

    const auto discontinuity = gate.evaluate(stableFrame, 220.0f, 16000.0, true);
    ok &= check(!discontinuity.accepted
                    && discontinuity.rejection == spirit::PsolaMarkRejectReason::timelineDiscontinuity,
                "unexpected analysis-frame timestamp jumps are rejected");
    const auto afterDiscontinuity = gate.evaluate(stableFrame, 220.0f, 16512.0, true);
    ok &= check(afterDiscontinuity.accepted,
                "quality gate re-anchors and resumes on the next contiguous host frame");

    auto tooFewMarks = stableFrame;
    tooFewMarks.count = 2;
    const auto insufficient = gate.evaluate(tooFewMarks, 220.0f, 17024.0, true);
    ok &= check(!insufficient.accepted
                    && insufficient.rejection == spirit::PsolaMarkRejectReason::insufficientMarks,
                "a one-period fragment cannot seed a PSOLA grain stream");

    auto nonFiniteFrame = stableFrame;
    nonFiniteFrame.positions[4] = std::numeric_limits<float>::quiet_NaN();
    const auto invalid = gate.evaluate(nonFiniteFrame, 220.0f, 17536.0, true);
    ok &= check(!invalid.accepted
                    && invalid.rejection == spirit::PsolaMarkRejectReason::invalidFrame,
                "non-finite marks are rejected before period calculations");

    auto inconsistentSummary = stableFrame;
    inconsistentSummary.averagePeriodSamples *= 0.70f;
    const auto inconsistent = gate.evaluate(
        inconsistentSummary, 220.0f, 18048.0, true);
    ok &= check(!inconsistent.accepted
                    && inconsistent.rejection == spirit::PsolaMarkRejectReason::invalidFrame,
                "frame summary metadata must agree with the actual cycle intervals");

    const auto& stats = gate.stats();
    ok &= check(stats.acceptedFrames >= 6,
                "quality gate diagnostics count accepted stable and moving frames");
    ok &= check(stats.weakCorrelation == 1 && stats.excessiveCycleSteps == 1
                    && stats.detectorDisagreements == 1 && stats.polarityChanges == 1,
                "quality gate diagnostics count distinct mark failure classes");
    ok &= check(stats.timelineDiscontinuities == 1 && stats.unvoicedFrames == 1,
                "quality gate diagnostics count transport gaps and unvoiced intervals");

    if (!ok)
        return 1;
    std::cout << "SPIRIT TUNE PSOLA mark quality tests passed\n";
    return 0;
}
