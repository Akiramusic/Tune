#define SPIRIT_VOCAL_CORPUS_EVAL_NO_MAIN
#include "vocal-corpus-eval.cpp"
#include "../Source/PitchMarkAnalyzer.h"
#include "../Source/PsolaMarkQualityGate.h"
#include "../Source/PsolaPitchMarkTracker.h"

#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

namespace
{
const char* rejectionName(spirit::PsolaMarkRejectReason reason) noexcept
{
    using R = spirit::PsolaMarkRejectReason;
    switch (reason) {
        case R::none: return "none";
        case R::notPrepared: return "not_prepared";
        case R::unvoiced: return "unvoiced";
        case R::invalidFrame: return "invalid_frame";
        case R::insufficientMarks: return "insufficient_marks";
        case R::weakCorrelation: return "weak_correlation";
        case R::invalidPeriod: return "invalid_period";
        case R::excessiveCycleStep: return "excessive_cycle_step";
        case R::excessivePeriodSpread: return "excessive_period_spread";
        case R::excessiveResidualJitter: return "excessive_residual_jitter";
        case R::detectorDisagreement: return "detector_disagreement";
        case R::timelineDiscontinuity: return "timeline_discontinuity";
        case R::polarityChange: return "polarity_change";
        case R::lowConfidence: return "low_confidence";
        case R::phaseDiscontinuity: return "phase_discontinuity";
    }
    return "unknown";
}

const char* motionName(spirit::PsolaMarkMotion motion) noexcept
{
    using M = spirit::PsolaMarkMotion;
    switch (motion) {
        case M::stable: return "stable";
        case M::vibratoLike: return "vibrato";
        case M::portamentoLike: return "portamento";
        case M::complex: return "complex";
    }
    return "unknown";
}

bool parseScale(const std::string& value, int& scale)
{
    if (value == "major") { scale = 0; return true; }
    if (value == "minor") { scale = 1; return true; }
    if (value == "chromatic") { scale = 2; return true; }
    return false;
}
}

int main(int argc, char** argv)
{
    using namespace spirit;
    using namespace spirit::vocal_corpus;

    if (argc < 2 || std::string(argv[1]) == "--help") {
        std::cout
            << "SPIRIT TUNE offline PSOLA mark-quality diagnostic\n"
            << "Usage: vocal-psola-diagnostic input.wav report.csv [key 0-11] "
               "[major|minor|chromatic] [tracking 0-100]\n"
            << "Mirrors the production 1024-sample YIN frame, 256-sample hop, "
               "63-tap anti-alias decimator and PSOLA quality gate.\n"
            << "It diagnoses pitch-mark eligibility only; it does not render or "
               "claim corrected audio quality.\n";
        return argc < 2 ? 2 : 0;
    }
    if (argc < 3 || argc > 6) {
        std::cerr << "Argument error: expected input.wav report.csv [key] [scale] [tracking]\n";
        return 2;
    }

    int key = 0;
    int scale = 2;
    float tracking = 50.0f;
    try {
        if (argc > 3) {
            key = std::stoi(argv[3]);
            if (key < 0 || key > 11) throw std::out_of_range("key must be 0..11");
        }
        if (argc > 4 && !parseScale(argv[4], scale))
            throw std::invalid_argument("scale must be major, minor or chromatic");
        if (argc > 5) {
            tracking = std::stof(argv[5]);
            if (!std::isfinite(tracking) || tracking < 0.0f || tracking > 100.0f)
                throw std::out_of_range("tracking must be 0..100");
        }
    } catch (const std::exception& exception) {
        std::cerr << "Argument error: " << exception.what() << '\n';
        return 2;
    }

    WavAudio audio;
    std::string error;
    if (!readWav(argv[1], audio, error)) {
        std::cerr << "WAV error: " << error << '\n';
        return 1;
    }

    double analysisRate = 0.0;
    const auto analysis = decimateForAnalysis(audio.mono, audio.sampleRate, analysisRate);
    constexpr std::size_t frameSize = PitchEngine::windowSize;
    constexpr std::size_t hopSize = 256;
    if (analysis.size() < frameSize) {
        std::cerr << "Analysis error: not enough audio after decimation\n";
        return 1;
    }

    const auto factor = static_cast<std::uint32_t>(std::max(
        1, static_cast<int>(std::ceil(audio.sampleRate / 24000.0))));
    constexpr std::uint32_t firGroupDelay = 31;
    const std::uint32_t effectiveGroupDelay = factor > 1 ? firGroupDelay : 0u;

    PitchEngine detector;
    PsolaMarkQualityGate gate;
    PsolaPitchMarkTracker tracker;
    if (!gate.prepare(analysisRate, factor, static_cast<std::uint32_t>(hopSize),
                      static_cast<std::uint32_t>(frameSize))
        || !tracker.prepare(analysisRate, factor, static_cast<std::uint32_t>(hopSize),
                            static_cast<std::uint32_t>(frameSize))) {
        std::cerr << "Analysis error: PSOLA quality gate preparation failed\n";
        return 1;
    }

    std::ofstream report(argv[2]);
    if (!report) {
        std::cerr << "Output error: cannot open report CSV\n";
        return 1;
    }
    report << "time_s,voiced,f0_hz,yin_confidence,mark_count,mark_correlation,"
              "mean_period_analysis_samples,quality_accepted,motion,rejection,"
              "quality_confidence,period_jitter_ratio,cycle_step_ratio,"
              "period_excursion_ratio,detector_disagreement_cents,"
              "overlap_candidates,overlap_match_ratio,overlap_rms_phase_error_ratio,"
              "overlap_peak_phase_error_ratio,mark_anchor_used\n";
    report << std::fixed << std::setprecision(6);

    std::size_t frameCount = 0;
    std::size_t voicedFrames = 0;
    std::size_t acceptedFrames = 0;
    std::size_t rejectedFrames = 0;
    std::size_t markValidFrames = 0;
    double confidenceSum = 0.0;

    for (std::size_t start = 0; start + frameSize <= analysis.size(); start += hopSize) {
        const float* frame = analysis.data() + start;
        const auto pitch = detector.analyse(frame, frameSize, analysisRate,
            key, scale, 0.0f, tracking, 55.0f, 1200.0f, -1.0f);

        if (pitch.voiced) {
            ++voicedFrames;
            confidenceSum += pitch.confidence;
        }

        const std::uint64_t rawHostSample =
            static_cast<std::uint64_t>(start + frameSize) * factor - 1u;
        const double effectiveHostSample = static_cast<double>(rawHostSample)
                                         - effectiveGroupDelay;
        const auto marks = tracker.analyse(
            frame, frameSize, pitch.frequencyHz, effectiveHostSample, pitch.voiced);
        const bool markAnchorUsed = tracker.lastFrameUsedAnchor();
        if (marks.valid)
            ++markValidFrames;

        const auto quality = gate.evaluate(
            marks, pitch.frequencyHz, effectiveHostSample, pitch.voiced);
        if (quality.accepted)
            tracker.commit(marks, effectiveHostSample);
        else
            tracker.invalidate();

        if (quality.accepted) ++acceptedFrames;
        else ++rejectedFrames;

        const double timeSeconds = std::max(0.0, effectiveHostSample / audio.sampleRate);
        report << timeSeconds << ',' << (pitch.voiced ? 1 : 0) << ','
               << pitch.frequencyHz << ',' << pitch.confidence << ','
               << marks.count << ',' << marks.averageCorrelation << ','
               << marks.averagePeriodSamples << ','
               << (quality.accepted ? 1 : 0) << ','
               << motionName(quality.motion) << ','
               << rejectionName(quality.rejection) << ','
               << quality.confidence << ',' << quality.residualJitterRatio << ','
               << quality.maximumCycleStepRatio << ','
               << quality.periodExcursionRatio << ','
               << quality.detectorDisagreementCents << ','
               << quality.overlapCandidateCount << ','
               << quality.overlapMatchRatio << ','
               << quality.overlapRmsPhaseErrorRatio << ','
               << quality.overlapPeakPhaseErrorRatio << ','
               << (markAnchorUsed ? 1 : 0) << '\n';
        ++frameCount;
    }

    const auto& stats = gate.stats();
    std::cout << std::fixed << std::setprecision(3)
              << "input=" << argv[1] << '\n'
              << "report=" << argv[2] << '\n'
              << "sample_rate_hz=" << audio.sampleRate << '\n'
              << "analysis_rate_hz=" << analysisRate << '\n'
              << "duration_seconds=" << static_cast<double>(audio.frames) / audio.sampleRate << '\n'
              << "analysis_frames=" << frameCount << '\n'
              << "yin_voiced_frames=" << voicedFrames << '\n'
              << "pitch_mark_valid_frames=" << markValidFrames << '\n'
              << "psola_quality_accepted_frames=" << acceptedFrames << '\n'
              << "psola_quality_rejected_frames=" << rejectedFrames << '\n'
              << "mean_yin_confidence_on_voiced_frames="
              << (voicedFrames > 0 ? confidenceSum / static_cast<double>(voicedFrames) : 0.0)
              << '\n'
              << "gate_accepted_frames=" << stats.acceptedFrames << '\n'
              << "gate_weak_correlation=" << stats.weakCorrelation << '\n'
              << "gate_phase_discontinuities=" << stats.phaseDiscontinuities << '\n'
              << "tracker_anchored_frames=" << tracker.stats().anchoredFrames << '\n'
              << "tracker_free_running_frames=" << tracker.stats().freeRunningFrames << '\n'
              << "tracker_committed_frames=" << tracker.stats().committedFrames << '\n'
              << "gate_timeline_discontinuities=" << stats.timelineDiscontinuities << '\n'
              << "render_scope=mark_quality_diagnostic_only\n";
    return report ? 0 : 1;
}
