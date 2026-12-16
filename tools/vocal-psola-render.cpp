#define SPIRIT_VOCAL_CORPUS_EVAL_NO_MAIN
#include "vocal-corpus-eval.cpp"
#include "../Source/PsolaGrainRenderer.h"
#include "../Source/PsolaGrainScheduler.h"
#include "../Source/PsolaMarkQualityGate.h"
#include "../Source/PsolaPitchMarkTracker.h"
#include "../Source/HarmonicSpectralEnvelopeMetrics.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <limits>
#include <string>
#include <vector>

namespace spirit::vocal_corpus
{
namespace
{
constexpr int renderBlockSize = 256;
constexpr std::size_t maximumChannels = 2;

struct MarkSegment
{
    std::vector<double> marks;
    std::vector<float> correctionSemitones;
};

struct PsolaCoverageRegion
{
    double firstSupportStart = 0.0;
    double firstCentre = 0.0;
    double lastCentre = 0.0;
    double lastSupportEnd = 0.0;
};

bool parseScale(const std::string& value, int& scale)
{
    if (value == "major") { scale = 0; return true; }
    if (value == "minor") { scale = 1; return true; }
    if (value == "chromatic") { scale = 2; return true; }
    return false;
}

struct PsolaRenderStats
{
    std::size_t detectedVoicedFrames = 0;
    std::size_t acceptedFrames = 0;
    std::size_t markCount = 0;
    std::size_t segmentCount = 0;
    std::size_t scheduledEvents = 0;
    std::size_t eventsNotRendered = 0;
    std::size_t boundaryEventsSkipped = 0;
    std::size_t segmentsWithSchedulerLateness = 0;
    std::uint64_t maximumLateSynthesisMarksPerSegment = 0;
    double acceptedFrameRatio = 0.0;
    double coverageRatio = 0.0;
    double peak = 0.0;
    double rms = 0.0;
    double unityNrmse = std::numeric_limits<double>::quiet_NaN();
    double unityMaximumError = 0.0;
    std::uint32_t latencySamples = 0;
    PsolaGrainSchedulerStats scheduler {};
    PsolaGrainRendererStats renderer {};
};

bool collectPitchMarkSegments(const WavAudio& audio, int key, int scale,
                              float tracking, std::vector<MarkSegment>& segments,
                              PsolaMarkQualityStats& gateStats,
                              PsolaPitchMarkTrackerStats& trackerStats,
                              std::size_t& detectedVoicedFrames,
                              std::size_t& acceptedFrames,
                              std::string& error)
{
    double analysisRate = 0.0;
    const auto analysis = decimateForAnalysis(audio.mono, audio.sampleRate, analysisRate);
    constexpr std::size_t frameSize = PitchEngine::windowSize;
    constexpr std::size_t hopSize = 256;
    if (analysis.size() < frameSize)
    {
        error = "not enough audio for a pitch analysis frame";
        return false;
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
                            static_cast<std::uint32_t>(frameSize)))
    {
        error = "failed to prepare pitch-mark analysis";
        return false;
    }

    MarkSegment active;
    bool hasActiveSegment = false;
    float activeTargetNote = -1.0f;
    const auto closeSegment = [&]()
    {
        if (hasActiveSegment && active.marks.size() >= 3)
            segments.push_back(std::move(active));
        active = {};
        hasActiveSegment = false;
    };

    for (std::size_t start = 0; start + frameSize <= analysis.size(); start += hopSize)
    {
        const float* frame = analysis.data() + start;
        const auto pitch = detector.analyse(frame, frameSize, analysisRate,
            key, scale, 0.0f, tracking, 55.0f, 1200.0f, -1.0f);

        const std::uint64_t rawHostSample =
            static_cast<std::uint64_t>(start + frameSize) * factor - 1u;
        const double frameEndHostSample =
            static_cast<double>(rawHostSample) - effectiveGroupDelay;

        if (pitch.voiced)
            ++detectedVoicedFrames;

        const auto marks = tracker.analyse(
            frame, frameSize, pitch.frequencyHz, frameEndHostSample, pitch.voiced);
        const auto quality = gate.evaluate(
            marks, pitch.frequencyHz, frameEndHostSample, pitch.voiced);

        if (!quality.accepted)
        {
            tracker.invalidate();
            activeTargetNote = -1.0f;
            closeSegment();
            continue;
        }

        ++acceptedFrames;
        tracker.commit(marks, frameEndHostSample);

        if (!hasActiveSegment)
        {
            active = {};
            hasActiveSegment = true;
        }

        const float stableTargetNote = PitchEngine::stabilizeTargetNote(
            activeTargetNote, pitch.quantizedMidiNote, pitch.midiNote);
        activeTargetNote = stableTargetNote;
        const float frameCorrection = std::clamp(
            stableTargetNote - pitch.midiNote, -12.0f, 12.0f);
        const double frameStartHostSample = frameEndHostSample
            - static_cast<double>(frameSize - 1) * factor;
        for (std::size_t i = 0; i < marks.count; ++i)
        {
            const double hostPosition = frameStartHostSample
                + static_cast<double>(marks.positions[i]) * factor;
            if (!std::isfinite(hostPosition) || hostPosition < 2.0
                || hostPosition >= static_cast<double>(audio.frames - 2))
                continue;
            if (active.marks.empty()
                || hostPosition > active.marks.back() + 0.05)
            {
                active.marks.push_back(hostPosition);
                active.correctionSemitones.push_back(frameCorrection);
            }
        }
    }

    closeSegment();
    gateStats = gate.stats();
    trackerStats = tracker.stats();
    if (segments.empty())
    {
        error = "no continuous voiced region passed the PSOLA pitch-mark quality gate";
        return false;
    }
    return true;
}

// Counts and metrics are kept outside the audio callback: this renderer is an
// offline experiment and may allocate. The grain renderer itself remains fixed
// memory and uses the same event and interpolation path as the DSP prototype.
bool renderPsolaOffline(const std::vector<float>& input, std::size_t frames,
                        int channels, double sampleRate,
                        const std::vector<MarkSegment>& segments,
                        float transposeSemitones, bool autoTune,
                        std::vector<float>& output,
                        PsolaRenderStats& stats,
                        std::string& error)
{
    if (channels < 1 || channels > static_cast<int>(maximumChannels)
        || input.size() != frames * static_cast<std::size_t>(channels)
        || frames < 64 || !std::isfinite(sampleRate)
        || sampleRate < 8000.0 || sampleRate > 384000.0
        || !std::isfinite(transposeSemitones)
        || transposeSemitones < -12.0f || transposeSemitones > 12.0f)
    {
        error = "unsupported offline PSOLA input or transposition";
        return false;
    }

    double maximumSourcePeriod = 0.0;
    std::size_t totalMarks = 0;
    for (const auto& segment : segments)
    {
        if (segment.marks.size() < 3)
            continue;
        if (autoTune && segment.correctionSemitones.size() != segment.marks.size())
        {
            error = "auto-tune correction metadata does not match pitch marks";
            return false;
        }
        totalMarks += segment.marks.size();
        for (std::size_t i = 1; i < segment.marks.size(); ++i)
        {
            const double period = segment.marks[i] - segment.marks[i - 1];
            if (!std::isfinite(period) || period <= 0.0)
                continue;
            maximumSourcePeriod = std::max(maximumSourcePeriod, period);
        }
    }
    if (maximumSourcePeriod < sampleRate / 1200.0
        || maximumSourcePeriod > sampleRate / 27.5)
    {
        error = "pitch marks do not describe a supported monophonic F0 range";
        return false;
    }

    const double maximumHalfWindow = std::ceil(maximumSourcePeriod + 2.0);
    const double outputLookAhead = maximumHalfWindow + renderBlockSize;
    const double latencyValue = std::ceil(
        2.0 * maximumHalfWindow + 2.0 * renderBlockSize + 8.0);
    if (!std::isfinite(latencyValue) || latencyValue <= 0.0
        || latencyValue > sampleRate * 2.0
        || latencyValue > static_cast<double>(std::numeric_limits<std::uint32_t>::max())
        || outputLookAhead > static_cast<double>(std::numeric_limits<std::uint32_t>::max()))
    {
        error = "offline PSOLA latency exceeds supported bounds";
        return false;
    }

    const auto latency = static_cast<std::uint32_t>(latencyValue);
    const auto lookAhead = static_cast<std::uint32_t>(std::ceil(outputLookAhead));
    PsolaGrainScheduler scheduler;
    if (!scheduler.prepare(sampleRate, latency))
    {
        error = "failed to prepare PSOLA grain scheduler";
        return false;
    }

    std::vector<PsolaGrainEvent> events;
    events.reserve(totalMarks * 2u);
    std::vector<PsolaCoverageRegion> coverageRegions;
    coverageRegions.reserve(segments.size());
    std::array<PsolaGrainEvent, 32> blockEvents {};
    PsolaGrainSchedulerStats aggregateSchedulerStats {};

    for (const auto& segment : segments)
    {
        if (segment.marks.size() < 3)
            continue;

        const std::size_t firstSegmentEventIndex = events.size();
        double segmentMaximumPeriod = 0.0;
        for (std::size_t i = 1; i < segment.marks.size(); ++i)
            segmentMaximumPeriod = std::max(
                segmentMaximumPeriod, segment.marks[i] - segment.marks[i - 1]);
        if (!std::isfinite(segmentMaximumPeriod) || segmentMaximumPeriod <= 0.0)
            continue;
        const double latestSupportedOutputCentre = segment.marks.back() + latency
            - 0.55 * segmentMaximumPeriod;

        scheduler.reset();
        std::size_t nextMark = 0;
        std::size_t targetMarkIndex = 0;
        const double firstEventCentre = segment.marks.front() + latency;
        const double requestedStart = std::max(
            0.0, firstEventCentre - static_cast<double>(lookAhead) - renderBlockSize);
        std::uint64_t blockStart = static_cast<std::uint64_t>(
            std::floor(requestedStart / renderBlockSize) * renderBlockSize);
        // Stop once the next output interval reaches the last source centre
        // for which the scheduler can still see its required future mark.
        // Continuing past this point cannot add valid grains: it only lets the
        // output clock run ahead while the final source mark is unavailable,
        // inflating lateSynthesisMarks with end-of-segment catch-up skips.
        while (static_cast<double>(blockStart) + static_cast<double>(lookAhead)
               < latestSupportedOutputCentre)
        {
            const std::uint64_t blockEnd = blockStart + renderBlockSize;
            while (nextMark < segment.marks.size()
                   && segment.marks[nextMark] <= static_cast<double>(blockEnd))
            {
                scheduler.pushInputMark(segment.marks[nextMark]);
                ++nextMark;
            }

            float inputPeriod = scheduler.estimatedInputPeriodSamples();
            if (!std::isfinite(inputPeriod) || inputPeriod <= 0.0f)
                inputPeriod = static_cast<float>(segment.marks[1] - segment.marks[0]);
            double correction = static_cast<double>(transposeSemitones);
            if (autoTune)
            {
                const double sourceCursor = scheduler.nextOutputMarkSample() - latency;
                while (targetMarkIndex + 1 < segment.marks.size()
                       && segment.marks[targetMarkIndex + 1] <= sourceCursor)
                    ++targetMarkIndex;
                correction = std::clamp(
                    static_cast<double>(segment.correctionSemitones[targetMarkIndex]),
                    -12.0, 12.0);
            }
            const double localPitchRatio = std::pow(2.0, correction / 12.0);
            const float targetPeriod = static_cast<float>(
                std::clamp(static_cast<double>(inputPeriod) / localPitchRatio,
                           sampleRate / 2400.0, sampleRate / 27.5));

            const auto written = scheduler.scheduleBlock(
                blockStart, renderBlockSize, targetPeriod,
                blockEvents.data(), blockEvents.size(), lookAhead);
            for (std::size_t i = 0; i < written; ++i)
            {
                const auto& event = blockEvents[i];
                const double sourceBefore = event.sourcePeriodBeforeSamples > 0.0f
                    ? event.sourcePeriodBeforeSamples : event.sourcePeriodSamples;
                const double synthesisBefore = event.synthesisPeriodBeforeSamples > 0.0f
                    ? event.synthesisPeriodBeforeSamples : event.synthesisPeriodSamples;
                const double leftWindow = std::min(sourceBefore, synthesisBefore);
                // There is no real pre-roll before sample zero. Omit only grains
                // whose required source support would cross that file boundary;
                // the output mixer naturally retains the dry edge there.
                if (event.sourceMarkSample - leftWindow < 2.0)
                {
                    ++stats.boundaryEventsSkipped;
                    continue;
                }
                events.push_back(event);
            }

            blockStart += renderBlockSize;
        }

        if (events.size() > firstSegmentEventIndex)
        {
            const auto& firstEvent = events[firstSegmentEventIndex];
            const auto& lastEvent = events.back();
            const double firstSourceBefore = firstEvent.sourcePeriodBeforeSamples > 0.0f
                ? firstEvent.sourcePeriodBeforeSamples : firstEvent.sourcePeriodSamples;
            const double firstSynthesisBefore = firstEvent.synthesisPeriodBeforeSamples > 0.0f
                ? firstEvent.synthesisPeriodBeforeSamples : firstEvent.synthesisPeriodSamples;
            const double lastSourceAfter = lastEvent.sourcePeriodAfterSamples > 0.0f
                ? lastEvent.sourcePeriodAfterSamples : lastEvent.sourcePeriodSamples;
            const double lastSynthesisAfter = lastEvent.synthesisPeriodAfterSamples > 0.0f
                ? lastEvent.synthesisPeriodAfterSamples : lastEvent.synthesisPeriodSamples;
            const double firstHalfWindow = std::min(firstSourceBefore, firstSynthesisBefore);
            const double lastHalfWindow = std::min(lastSourceAfter, lastSynthesisAfter);
            if (firstHalfWindow > 0.0 && lastHalfWindow > 0.0)
            {
                coverageRegions.push_back({
                    firstEvent.outputMarkSample - firstHalfWindow,
                    firstEvent.outputMarkSample,
                    lastEvent.outputMarkSample,
                    lastEvent.outputMarkSample + lastHalfWindow
                });
            }
        }

        // The scheduler is reset for every voiced segment. Preserve its
        // diagnostics before the next reset so the final report describes the
        // entire file rather than only the last accepted phrase.
        const auto& segmentStats = scheduler.stats();
        aggregateSchedulerStats.acceptedInputMarks += segmentStats.acceptedInputMarks;
        aggregateSchedulerStats.rejectedInputMarks += segmentStats.rejectedInputMarks;
        aggregateSchedulerStats.duplicateInputMarks += segmentStats.duplicateInputMarks;
        aggregateSchedulerStats.scheduledGrains += segmentStats.scheduledGrains;
        aggregateSchedulerStats.lateSynthesisMarks += segmentStats.lateSynthesisMarks;
        aggregateSchedulerStats.queueOverflows += segmentStats.queueOverflows;
        aggregateSchedulerStats.timelineDiscontinuities += segmentStats.timelineDiscontinuities;
        if (segmentStats.lateSynthesisMarks > 0)
            ++stats.segmentsWithSchedulerLateness;
        stats.maximumLateSynthesisMarksPerSegment = std::max(
            stats.maximumLateSynthesisMarksPerSegment,
            segmentStats.lateSynthesisMarks);
    }

    std::sort(events.begin(), events.end(),
        [](const PsolaGrainEvent& a, const PsolaGrainEvent& b)
        {
            return a.outputMarkSample < b.outputMarkSample;
        });
    if (events.empty())
    {
        error = "the scheduler could not produce any PSOLA grain events";
        return false;
    }

    PsolaGrainRenderer renderer;
    if (!renderer.prepare(sampleRate, channels,
                          static_cast<float>(maximumHalfWindow)))
    {
        error = "failed to prepare PSOLA grain renderer";
        return false;
    }

    const std::uint64_t internalLength = static_cast<std::uint64_t>(frames) + latency;
    const std::uint64_t paddedLength =
        ((internalLength + renderBlockSize - 1u) / renderBlockSize) * renderBlockSize;
    if (paddedLength > std::numeric_limits<std::size_t>::max()
        / static_cast<std::size_t>(channels))
    {
        error = "offline PSOLA output exceeds addressable memory";
        return false;
    }

    std::vector<float> shifted(static_cast<std::size_t>(paddedLength)
                                   * static_cast<std::size_t>(channels), 0.0f);
    std::vector<float> coverage(static_cast<std::size_t>(paddedLength), 0.0f);

    // The renderer's accumulated Hann weight is an overlap-add normalization
    // denominator, not a dry/wet confidence value. With downward shifts the
    // synthesis marks spread farther apart than source marks, so that raw sum
    // naturally dips between grains even when every expected grain is present.
    // Build the expected overlap sum from the scheduled events. The ratio of
    // actual to expected weight then measures missing/unrendered support rather
    // than pitch-ratio-dependent Hann geometry.
    std::vector<float> expectedCoverage(static_cast<std::size_t>(paddedLength), 0.0f);
    constexpr double coveragePi = 3.1415926535897932384626433832795;
    for (const auto& event : events)
    {
        const double sourceBefore = event.sourcePeriodBeforeSamples > 0.0f
            ? event.sourcePeriodBeforeSamples : event.sourcePeriodSamples;
        const double sourceAfter = event.sourcePeriodAfterSamples > 0.0f
            ? event.sourcePeriodAfterSamples : event.sourcePeriodSamples;
        const double synthesisBefore = event.synthesisPeriodBeforeSamples > 0.0f
            ? event.synthesisPeriodBeforeSamples : event.synthesisPeriodSamples;
        const double synthesisAfter = event.synthesisPeriodAfterSamples > 0.0f
            ? event.synthesisPeriodAfterSamples : event.synthesisPeriodSamples;
        const double leftHalfWindow = std::min(sourceBefore, synthesisBefore);
        const double rightHalfWindow = std::min(sourceAfter, synthesisAfter);
        if (!std::isfinite(leftHalfWindow) || !std::isfinite(rightHalfWindow)
            || leftHalfWindow <= 0.0 || rightHalfWindow <= 0.0)
            continue;

        const double first = std::ceil(event.outputMarkSample - leftHalfWindow);
        const double last = std::floor(event.outputMarkSample + rightHalfWindow);
        if (last < 0.0 || first >= static_cast<double>(paddedLength))
            continue;
        const auto firstSample = static_cast<std::uint64_t>(std::max(0.0, first));
        const auto lastSample = static_cast<std::uint64_t>(
            std::min(last, static_cast<double>(paddedLength - 1u)));
        for (std::uint64_t destination = firstSample;
             destination <= lastSample; ++destination)
        {
            const double offset = static_cast<double>(destination) - event.outputMarkSample;
            const double halfWindow = offset < 0.0 ? leftHalfWindow : rightHalfWindow;
            const double normalized = offset / halfWindow;
            if (std::abs(normalized) >= 1.0)
                continue;
            const float weight = static_cast<float>(
                0.5 * (1.0 + std::cos(coveragePi * normalized)));
            if (weight > 1.0e-7f)
                expectedCoverage[static_cast<std::size_t>(destination)] += weight;
        }
    }
    std::array<std::array<float, renderBlockSize>, maximumChannels> inputBlock {};
    std::array<std::array<float, renderBlockSize>, maximumChannels> outputBlock {};
    std::array<float*, maximumChannels> outputPointers {};
    std::array<const float*, maximumChannels> inputPointers {};
    std::array<float, renderBlockSize> blockCoverage {};
    for (int channel = 0; channel < channels; ++channel)
    {
        inputPointers[static_cast<std::size_t>(channel)] =
            inputBlock[static_cast<std::size_t>(channel)].data();
        outputPointers[static_cast<std::size_t>(channel)] =
            outputBlock[static_cast<std::size_t>(channel)].data();
    }

    std::size_t nextEvent = 0;
    std::size_t missedEvents = 0;
    for (std::uint64_t blockStart = 0; blockStart < paddedLength;
         blockStart += renderBlockSize)
    {
        for (int i = 0; i < renderBlockSize; ++i)
        {
            const std::uint64_t sourceFrame = blockStart + static_cast<std::uint64_t>(i);
            for (int channel = 0; channel < channels; ++channel)
            {
                float sample = 0.0f;
                if (sourceFrame < frames)
                {
                    sample = input[static_cast<std::size_t>(sourceFrame)
                                     * static_cast<std::size_t>(channels)
                                   + static_cast<std::size_t>(channel)];
                }
                else
                {
                    const std::uint64_t reflectionOffset = sourceFrame - frames;
                    if (reflectionOffset < static_cast<std::uint64_t>(maximumHalfWindow)
                        && frames > 0)
                    {
                        const auto reflectedFrame = frames - 1u
                            - std::min<std::uint64_t>(reflectionOffset, frames - 1u);
                        sample = input[static_cast<std::size_t>(reflectedFrame)
                                         * static_cast<std::size_t>(channels)
                                       + static_cast<std::size_t>(channel)];
                    }
                }
                inputBlock[static_cast<std::size_t>(channel)][static_cast<std::size_t>(i)] =
                    std::isfinite(sample) ? sample : 0.0f;
            }
        }

        if (!renderer.pushInputBlock(inputPointers.data(), channels,
                                     blockStart, renderBlockSize))
        {
            error = "PSOLA renderer rejected a contiguous source block";
            return false;
        }

        const double inputWriteEnd = static_cast<double>(
            renderer.inputWriteEnd());
        while (nextEvent < events.size())
        {
            const auto& event = events[nextEvent];
            const double sourceBefore = event.sourcePeriodBeforeSamples > 0.0f
                ? event.sourcePeriodBeforeSamples : event.sourcePeriodSamples;
            const double sourceAfter = event.sourcePeriodAfterSamples > 0.0f
                ? event.sourcePeriodAfterSamples : event.sourcePeriodSamples;
            const double synthesisBefore = event.synthesisPeriodBeforeSamples > 0.0f
                ? event.synthesisPeriodBeforeSamples : event.synthesisPeriodSamples;
            const double synthesisAfter = event.synthesisPeriodAfterSamples > 0.0f
                ? event.synthesisPeriodAfterSamples : event.synthesisPeriodSamples;
            const double leftWindow = std::min(sourceBefore, synthesisBefore);
            const double rightWindow = std::min(sourceAfter, synthesisAfter);
            const double firstDestination = std::ceil(
                event.outputMarkSample - leftWindow);
            const double lastSource = event.sourceMarkSample + rightWindow;

            if (firstDestination < static_cast<double>(blockStart))
            {
                ++missedEvents;
                ++nextEvent;
                continue;
            }
            if (lastSource + 2.0 >= inputWriteEnd)
                break;

            renderer.renderGrain(event);
            ++nextEvent;
        }

        float* blockOutputPointers[maximumChannels] {};
        for (int channel = 0; channel < channels; ++channel)
            blockOutputPointers[channel] =
                outputBlock[static_cast<std::size_t>(channel)].data();
        if (!renderer.renderOutputBlock(
                blockStart, renderBlockSize, blockOutputPointers,
                channels, blockCoverage.data()))
        {
            error = "PSOLA renderer could not advance its output timeline";
            return false;
        }

        for (int i = 0; i < renderBlockSize; ++i)
        {
            const auto destination = static_cast<std::size_t>(
                blockStart + static_cast<std::uint64_t>(i));
            coverage[destination] = blockCoverage[static_cast<std::size_t>(i)];
            for (int channel = 0; channel < channels; ++channel)
                shifted[destination * static_cast<std::size_t>(channels)
                        + static_cast<std::size_t>(channel)] =
                    outputBlock[static_cast<std::size_t>(channel)][static_cast<std::size_t>(i)];
        }
    }

    output.assign(frames * static_cast<std::size_t>(channels), 0.0f);
    double squaredEnergy = 0.0;
    std::size_t coveredSamples = 0;
    const bool measureUnity = !autoTune && std::abs(transposeSemitones) <= 1.0e-6f;
    double unityErrorEnergy = 0.0;
    double unityReferenceEnergy = 0.0;
    double unityMaximumError = 0.0;
    for (std::size_t frame = 0; frame < frames; ++frame)
    {
        const std::size_t delayedFrame = frame + latency;
        const double outputSample = static_cast<double>(delayedFrame);
        const float expectedWeight = expectedCoverage[delayedFrame];
        const float availableWeight = coverage[delayedFrame];
        const float availability = expectedWeight > 1.0e-6f
            ? std::clamp(availableWeight / expectedWeight, 0.0f, 1.0f) : 0.0f;

        const auto smoothStep = [](double value) noexcept
        {
            const double x = std::clamp(value, 0.0, 1.0);
            return x * x * (3.0 - 2.0 * x);
        };
        float boundaryEnvelope = 0.0f;
        for (const auto& region : coverageRegions)
        {
            if (outputSample < region.firstSupportStart
                || outputSample > region.lastSupportEnd)
                continue;
            const double fadeInLength = region.firstCentre - region.firstSupportStart;
            const double fadeOutLength = region.lastSupportEnd - region.lastCentre;
            const double fadeIn = fadeInLength > 1.0e-9
                ? smoothStep((outputSample - region.firstSupportStart) / fadeInLength)
                : 1.0;
            const double fadeOut = fadeOutLength > 1.0e-9
                ? smoothStep((region.lastSupportEnd - outputSample) / fadeOutLength)
                : 1.0;
            boundaryEnvelope = std::max(
                boundaryEnvelope, static_cast<float>(std::min(fadeIn, fadeOut)));
        }
        const float wetWeight = availability * boundaryEnvelope;
        coveredSamples += wetWeight >= 0.95f ? 1u : 0u;
        for (int channel = 0; channel < channels; ++channel)
        {
            const std::size_t index = frame * static_cast<std::size_t>(channels)
                                    + static_cast<std::size_t>(channel);
            const float dry = input[index];
            const float wet = shifted[delayedFrame * static_cast<std::size_t>(channels)
                                      + static_cast<std::size_t>(channel)];
            const float sample = dry * (1.0f - wetWeight) + wet * wetWeight;
            output[index] = std::isfinite(sample) ? sample : 0.0f;
            if (measureUnity) {
                const double difference = static_cast<double>(output[index]) - dry;
                unityErrorEnergy += difference * difference;
                unityReferenceEnergy += static_cast<double>(dry) * dry;
                unityMaximumError = std::max(unityMaximumError, std::abs(difference));
            }
            stats.peak = std::max(stats.peak,
                                  std::abs(static_cast<double>(output[index])));
            squaredEnergy += static_cast<double>(output[index]) * output[index];
        }
    }

    stats.segmentCount = segments.size();
    stats.markCount = totalMarks;
    stats.scheduledEvents = events.size();
    stats.eventsNotRendered = missedEvents + (events.size() - nextEvent);
    stats.coverageRatio = frames > 0
        ? static_cast<double>(coveredSamples) / static_cast<double>(frames) : 0.0;
    stats.rms = output.empty() ? 0.0
        : std::sqrt(squaredEnergy / static_cast<double>(output.size()));
    if (measureUnity) {
        stats.unityNrmse = unityReferenceEnergy > 1.0e-12
            ? std::sqrt(unityErrorEnergy / unityReferenceEnergy)
            : (unityErrorEnergy <= 1.0e-24 ? 0.0 : std::sqrt(unityErrorEnergy));
        stats.unityMaximumError = unityMaximumError;
    }
    stats.latencySamples = latency;
    stats.scheduler = aggregateSchedulerStats;
    stats.renderer = renderer.stats();
    return true;
}

void writeU16(std::ostream& stream, std::uint16_t value)
{
    const unsigned char bytes[2] {
        static_cast<unsigned char>(value & 0xffu),
        static_cast<unsigned char>((value >> 8) & 0xffu)
    };
    stream.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
}

void writeU32(std::ostream& stream, std::uint32_t value)
{
    const unsigned char bytes[4] {
        static_cast<unsigned char>(value & 0xffu),
        static_cast<unsigned char>((value >> 8) & 0xffu),
        static_cast<unsigned char>((value >> 16) & 0xffu),
        static_cast<unsigned char>((value >> 24) & 0xffu)
    };
    stream.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
}

bool writeFloatWav(const std::string& path, double sampleRate,
                   std::uint16_t channels, const std::vector<float>& interleaved,
                   std::string& error)
{
    if (!std::isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0
        || channels < 1 || channels > maximumChannels
        || interleaved.empty() || interleaved.size() % channels != 0)
    {
        error = "invalid output WAV properties";
        return false;
    }
    const double roundedRate = std::round(sampleRate);
    if (std::abs(roundedRate - sampleRate) > 1.0e-6)
    {
        error = "WAV output requires an integer sample rate";
        return false;
    }
    const std::uint64_t dataBytes64 =
        static_cast<std::uint64_t>(interleaved.size()) * sizeof(float);
    if (dataBytes64 > std::numeric_limits<std::uint32_t>::max() - 36u)
    {
        error = "output WAV exceeds the RIFF 32-bit size limit";
        return false;
    }

    std::ofstream file(path, std::ios::binary);
    if (!file)
    {
        error = "cannot open output WAV path";
        return false;
    }

    const auto dataBytes = static_cast<std::uint32_t>(dataBytes64);
    const auto rate = static_cast<std::uint32_t>(roundedRate);
    const auto blockAlign = static_cast<std::uint16_t>(channels * sizeof(float));
    file.write("RIFF", 4);
    writeU32(file, 36u + dataBytes);
    file.write("WAVEfmt ", 8);
    writeU32(file, 16u);
    writeU16(file, 3u); // IEEE float32
    writeU16(file, channels);
    writeU32(file, rate);
    writeU32(file, rate * blockAlign);
    writeU16(file, blockAlign);
    writeU16(file, 32u);
    file.write("data", 4);
    writeU32(file, dataBytes);
    for (float sample : interleaved)
    {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &sample, sizeof(bits));
        writeU32(file, bits);
    }
    if (!file)
    {
        error = "failed while writing output WAV";
        return false;
    }
    return true;
}

double estimatePeriodByAutocorrelation(const std::vector<float>& signal,
                                       std::size_t first, std::size_t last,
                                       int minimumPeriod, int maximumPeriod)
{
    if (last <= first + static_cast<std::size_t>(maximumPeriod + 8))
        return 0.0;
    double bestScore = -std::numeric_limits<double>::infinity();
    int bestPeriod = 0;
    for (int period = minimumPeriod; period <= maximumPeriod; ++period)
    {
        double score = 0.0;
        double energyA = 0.0;
        double energyB = 0.0;
        for (std::size_t i = first; i + static_cast<std::size_t>(period) < last; i += 2)
        {
            const double a = signal[i];
            const double b = signal[i + static_cast<std::size_t>(period)];
            score += a * b;
            energyA += a * a;
            energyB += b * b;
        }
        const double denominator = std::sqrt(energyA * energyB);
        if (denominator > 1.0e-12)
        {
            const double normalized = score / denominator;
            if (normalized > bestScore)
            {
                bestScore = normalized;
                bestPeriod = period;
            }
        }
    }
    return bestPeriod;
}

std::vector<float> makeSyntheticVowel(std::size_t frames, double sampleRate,
                                             float fundamentalHz,
                                             double f1Hz = 720.0,
                                             double f2Hz = 1280.0,
                                             double f3Hz = 2750.0,
                                             double f1WidthHz = 145.0,
                                             double f2WidthHz = 210.0,
                                             double f3WidthHz = 430.0)
{
    std::vector<float> result(frames, 0.0f);
    for (std::size_t i = 0; i < frames; ++i) {
        const double time = static_cast<double>(i) / sampleRate;
        double sample = 0.0;
        for (int harmonic = 1; harmonic <= 80; ++harmonic) {
            const double frequency = static_cast<double>(fundamentalHz) * harmonic;
            if (frequency >= sampleRate * 0.45)
                break;
            const auto gaussian = [](double f, double centre, double width) {
                const double distance = (f - centre) / width;
                return std::exp(-0.5 * distance * distance);
            };
            const double envelope = 0.012
                + 0.75 * gaussian(frequency, f1Hz, f1WidthHz)
                + 0.56 * gaussian(frequency, f2Hz, f2WidthHz)
                + 0.30 * gaussian(frequency, f3Hz, f3WidthHz);
            sample += envelope * std::sin(
                2.0 * 3.14159265358979323846 * frequency * time + 0.17 * harmonic);
        }
        result[i] = static_cast<float>(0.12 * sample);
    }
    return result;
}

double harmonicBandEnergy(const std::vector<float>& audio, double sampleRate,
                          std::size_t start, std::size_t count, double fundamentalHz,
                          double lowerHz, double upperHz)
{
    if (start >= audio.size() || count == 0 || count > audio.size() - start
        || !std::isfinite(fundamentalHz) || fundamentalHz <= 0.0)
        return 0.0;

    double energy = 0.0;
    const int firstHarmonic = std::max(
        1, static_cast<int>(std::ceil(lowerHz / fundamentalHz)));
    const int lastHarmonic = static_cast<int>(std::floor(upperHz / fundamentalHz));
    for (int harmonic = firstHarmonic; harmonic <= lastHarmonic; ++harmonic) {
        const double frequency = fundamentalHz * harmonic;
        double real = 0.0;
        double imaginary = 0.0;
        for (std::size_t i = 0; i < count; ++i) {
            const double phase = 2.0 * 3.14159265358979323846
                * frequency * static_cast<double>(i) / sampleRate;
            const double value = audio[start + i];
            real += value * std::cos(phase);
            imaginary -= value * std::sin(phase);
        }
        const double amplitude = 2.0 * std::hypot(real, imaginary)
            / static_cast<double>(count);
        energy += amplitude * amplitude;
    }
    return energy;
}

bool runSelfTest(std::string& error)
{
    constexpr double sampleRate = 44100.0;
    constexpr std::size_t frames = 44100;
    constexpr double sourceFrequency = 220.0;
    constexpr double sourcePeriod = sampleRate / sourceFrequency;
    std::vector<float> source(frames, 0.0f);

    // A pulse-like harmonic-rich glottal source gives the integrated shifter a
    // measurable cycle train without relying on a pure-sine carrier.
    for (std::size_t i = 0; i < frames; ++i)
    {
        const double cycle = std::fmod(static_cast<double>(i), sourcePeriod);
        const double distance = cycle - 12.0;
        source[i] = static_cast<float>(
            0.90 * std::exp(-0.5 * distance * distance / (3.0 * 3.0))
            - 0.12 * std::exp(-0.5 * (cycle - 70.0) * (cycle - 70.0) / (18.0 * 18.0)));
    }

    MarkSegment segment;
    for (double mark = 12.0; mark < static_cast<double>(frames) - sourcePeriod; mark += sourcePeriod) {
        segment.marks.push_back(mark);
        segment.correctionSemitones.push_back(12.0f);
    }

    // Unity must preserve the original waveform in the fully periodic region.
    // This is a stricter baseline than merely checking that the estimated F0 is
    // unchanged: it catches phase slips, overlap weighting errors and grain holes.
    std::vector<float> unityOutput;
    PsolaRenderStats unityStats;
    if (!renderPsolaOffline(source, frames, 1, sampleRate, { segment },
                            0.0f, false, unityOutput, unityStats, error))
        return false;

    double unityErrorEnergy = 0.0;
    double unityReferenceEnergy = 0.0;
    for (std::size_t i = 5000; i < 40000; ++i)
    {
        const double difference = static_cast<double>(unityOutput[i]) - source[i];
        unityErrorEnergy += difference * difference;
        unityReferenceEnergy += static_cast<double>(source[i]) * source[i];
    }
    const double unityNrmse = unityReferenceEnergy > 1.0e-12
        ? std::sqrt(unityErrorEnergy / unityReferenceEnergy) : 1.0e9;
    const auto unityPeriod = estimatePeriodByAutocorrelation(
        unityOutput, 6000, 38000, 160, 240);
    const double unityFrequency = unityPeriod > 0.0
        ? sampleRate / unityPeriod : 0.0;
    const double unityCentsError = unityFrequency > 0.0
        ? std::abs(1200.0 * std::log2(unityFrequency / 220.0)) : 1.0e9;

    // End-to-end stereo regression: render both channels from the same marks
    // while preserving their independent gain relationship and channel count.
    std::vector<float> stereoSource(frames * 2u, 0.0f);
    for (std::size_t i = 0; i < frames; ++i)
    {
        stereoSource[i * 2u] = 0.25f * source[i];
        stereoSource[i * 2u + 1u] = 0.65f * source[i];
    }
    std::vector<float> stereoOutput;
    PsolaRenderStats stereoStats;
    if (!renderPsolaOffline(stereoSource, frames, 2, sampleRate, { segment },
                            5.0f, false, stereoOutput, stereoStats, error))
        return false;

    std::vector<float> stereoRight(frames, 0.0f);
    double stereoLeftEnergy = 0.0;
    double stereoRightEnergy = 0.0;
    for (std::size_t i = 5000u; i < 40000u; ++i)
    {
        const double left = stereoOutput[i * 2u];
        const double right = stereoOutput[i * 2u + 1u];
        stereoRight[i] = static_cast<float>(right);
        stereoLeftEnergy += left * left;
        stereoRightEnergy += right * right;
    }
    const double stereoLevelRatio = stereoLeftEnergy > 1.0e-12
        ? std::sqrt(stereoRightEnergy / stereoLeftEnergy) : 0.0;
    const double stereoLevelRatioError = std::abs(stereoLevelRatio / 2.6 - 1.0);
    const auto stereoPeriod = estimatePeriodByAutocorrelation(
        stereoRight, 6000u, 38000u, 120, 190);
    const double stereoFrequency = stereoPeriod > 0.0
        ? sampleRate / stereoPeriod : 0.0;
    const double stereoExpectedFrequency = 220.0 * std::pow(2.0, 5.0 / 12.0);
    const double stereoCentsError = stereoFrequency > 0.0
        ? std::abs(1200.0 * std::log2(stereoFrequency / stereoExpectedFrequency))
        : 1.0e9;

    std::vector<float> output;
    PsolaRenderStats fixedStats;
    if (!renderPsolaOffline(source, frames, 1, sampleRate, { segment },
                            12.0f, false, output, fixedStats, error))
        return false;

    const auto fixedPeriod = estimatePeriodByAutocorrelation(
        output, 6000, 38000, 70, 130);
    const double fixedFrequency = fixedPeriod > 0.0
        ? sampleRate / fixedPeriod : 0.0;
    const double fixedCentsError = fixedFrequency > 0.0
        ? std::abs(1200.0 * std::log2(fixedFrequency / 440.0)) : 1.0e9;

    std::vector<float> autoOutput;
    PsolaRenderStats autoStats;
    if (!renderPsolaOffline(source, frames, 1, sampleRate, { segment },
                            0.0f, true, autoOutput, autoStats, error))
        return false;

    const auto autoPeriod = estimatePeriodByAutocorrelation(
        autoOutput, 6000, 38000, 70, 130);
    const double autoFrequency = autoPeriod > 0.0
        ? sampleRate / autoPeriod : 0.0;
    const double autoCentsError = autoFrequency > 0.0
        ? std::abs(1200.0 * std::log2(autoFrequency / 440.0)) : 1.0e9;

    // Exercise a target change inside the phrase: +12 semitones first, then
    // unity. This catches implementations that only pass a constant-ratio test.
    MarkSegment transitionSegment = segment;
    for (std::size_t i = 0; i < transitionSegment.marks.size(); ++i)
        transitionSegment.correctionSemitones[i] =
            transitionSegment.marks[i] < static_cast<double>(frames) * 0.5
                ? 12.0f : 0.0f;

    std::vector<float> transitionOutput;
    PsolaRenderStats transitionStats;
    if (!renderPsolaOffline(source, frames, 1, sampleRate, { transitionSegment },
                            0.0f, true, transitionOutput, transitionStats, error))
        return false;

    const auto earlyPeriod = estimatePeriodByAutocorrelation(
        transitionOutput, 5000, 18000, 70, 130);
    const auto latePeriod = estimatePeriodByAutocorrelation(
        transitionOutput, 27000, 40000, 160, 240);
    const double earlyFrequency = earlyPeriod > 0.0
        ? sampleRate / earlyPeriod : 0.0;
    const double lateFrequency = latePeriod > 0.0
        ? sampleRate / latePeriod : 0.0;
    const double earlyCentsError = earlyFrequency > 0.0
        ? std::abs(1200.0 * std::log2(earlyFrequency / 440.0)) : 1.0e9;
    const double lateCentsError = lateFrequency > 0.0
        ? std::abs(1200.0 * std::log2(lateFrequency / 220.0)) : 1.0e9;

    // Dynamic voiced material: a rising portamento with 5 Hz vibrato. The
    // phase-integrated source gives the scheduler fractional, non-uniform
    // source marks rather than an ideal constant-period pulse train.
    std::vector<double> dynamicPhase(frames + 1u, 0.0);
    std::vector<float> dynamicSource(frames, 0.0f);
    const auto sourceFrequencyAt = [](double time) noexcept
    {
        constexpr double twoPi = 6.28318530717958647692;
        return 178.0 + 42.0 * time + 4.5 * std::sin(twoPi * 5.0 * time);
    };
    for (std::size_t i = 0; i < frames; ++i)
    {
        const double time = static_cast<double>(i) / sampleRate;
        dynamicPhase[i + 1u] = dynamicPhase[i] + sourceFrequencyAt(time) / sampleRate;
        const double cycle = dynamicPhase[i] - std::floor(dynamicPhase[i]);
        const double distance = std::min(cycle, 1.0 - cycle);
        const double glottalPulse = std::exp(
            -0.5 * distance * distance / (0.038 * 0.038));
        const double returnWave = std::exp(
            -0.5 * (cycle - 0.48) * (cycle - 0.48) / (0.17 * 0.17));
        dynamicSource[i] = static_cast<float>(0.82 * glottalPulse - 0.11 * returnWave);
    }

    MarkSegment dynamicSegment;
    for (std::uint64_t cycle = 1;
         static_cast<double>(cycle) < dynamicPhase.back(); ++cycle)
    {
        const auto upper = std::lower_bound(
            dynamicPhase.begin(), dynamicPhase.end(), static_cast<double>(cycle));
        if (upper == dynamicPhase.end() || upper == dynamicPhase.begin())
            continue;
        const auto upperIndex = static_cast<std::size_t>(
            std::distance(dynamicPhase.begin(), upper));
        const double phaseBefore = dynamicPhase[upperIndex - 1u];
        const double phaseAfter = dynamicPhase[upperIndex];
        const double phaseSpan = phaseAfter - phaseBefore;
        if (!std::isfinite(phaseSpan) || phaseSpan <= 0.0)
            continue;
        const double mark = static_cast<double>(upperIndex - 1u)
            + (static_cast<double>(cycle) - phaseBefore) / phaseSpan;
        dynamicSegment.marks.push_back(mark);
        dynamicSegment.correctionSemitones.push_back(7.0f);
    }

    std::vector<float> dynamicUnityOutput;
    PsolaRenderStats dynamicUnityStats;
    if (!renderPsolaOffline(dynamicSource, frames, 1, sampleRate,
                            { dynamicSegment }, 0.0f, false,
                            dynamicUnityOutput, dynamicUnityStats, error))
        return false;

    double dynamicUnityErrorEnergy = 0.0;
    double dynamicUnityReferenceEnergy = 0.0;
    for (std::size_t i = 5000u; i < 40000u; ++i) {
        const double difference = static_cast<double>(dynamicUnityOutput[i])
            - dynamicSource[i];
        dynamicUnityErrorEnergy += difference * difference;
        dynamicUnityReferenceEnergy += static_cast<double>(dynamicSource[i])
            * dynamicSource[i];
    }
    const double dynamicUnityNrmse = dynamicUnityReferenceEnergy > 1.0e-12
        ? std::sqrt(dynamicUnityErrorEnergy / dynamicUnityReferenceEnergy) : 1.0e9;

    // Compare PSOLA's formant-band balance against a synthetic reference
    // with the same vowel envelope at the requested output F0. This is a
    // diagnostic, not yet a pass/fail quality threshold.
    constexpr double formantRate = 48000.0;
    constexpr float formantF0 = 220.0f;
    constexpr float formantShiftSemitones = 5.0f;
    const float shiftedFormantF0 = formantF0
        * std::pow(2.0f, formantShiftSemitones / 12.0f);
    const auto formantInput = makeSyntheticVowel(frames, formantRate, formantF0);
    MarkSegment formantSegment;
    constexpr double formantPeriod = formantRate / formantF0;
    for (double mark = 12.0;
         mark < static_cast<double>(frames) - formantPeriod; mark += formantPeriod) {
        formantSegment.marks.push_back(mark);
        formantSegment.correctionSemitones.push_back(formantShiftSemitones);
    }

    std::vector<float> formantPsolaOutput;
    PsolaRenderStats formantPsolaStats;
    if (!renderPsolaOffline(formantInput, frames, 1, formantRate,
                            { formantSegment }, formantShiftSemitones, false,
                            formantPsolaOutput, formantPsolaStats, error))
        return false;
    const auto formantReference = makeSyntheticVowel(
        frames, formantRate, shiftedFormantF0);
    const std::size_t formantMetricStart =
        static_cast<std::size_t>(formantRate * 0.45);
    constexpr std::size_t formantMetricLength = 8192;
    const double formantInputF1 = harmonicBandEnergy(
        formantInput, formantRate, formantMetricStart, formantMetricLength,
        formantF0, 550.0, 900.0);
    const double formantInputF2 = harmonicBandEnergy(
        formantInput, formantRate, formantMetricStart, formantMetricLength,
        formantF0, 1000.0, 1550.0);
    const double formantReferenceF1 = harmonicBandEnergy(
        formantReference, formantRate, formantMetricStart, formantMetricLength,
        shiftedFormantF0, 550.0, 900.0);
    const double formantReferenceF2 = harmonicBandEnergy(
        formantReference, formantRate, formantMetricStart, formantMetricLength,
        shiftedFormantF0, 1000.0, 1550.0);
    const double formantPsolaF1 = harmonicBandEnergy(
        formantPsolaOutput, formantRate, formantMetricStart, formantMetricLength,
        shiftedFormantF0, 550.0, 900.0);
    const double formantPsolaF2 = harmonicBandEnergy(
        formantPsolaOutput, formantRate, formantMetricStart, formantMetricLength,
        shiftedFormantF0, 1000.0, 1550.0);
    const double formantInputRatio = formantInputF1 / std::max(formantInputF2, 1.0e-20);
    const double formantReferenceRatio =
        formantReferenceF1 / std::max(formantReferenceF2, 1.0e-20);
    const double formantPsolaRatio =
        formantPsolaF1 / std::max(formantPsolaF2, 1.0e-20);
    const double formantRatioError = std::abs(
        formantPsolaRatio / std::max(formantReferenceRatio, 1.0e-20) - 1.0);

    std::vector<double> formantReferenceEnvelope;
    std::vector<double> formantPsolaEnvelope;
    const bool formantReferenceEnvelopeValid = spirit::measureHarmonicLogEnvelope(
        formantReference, formantRate, formantMetricStart, formantMetricLength,
        shiftedFormantF0, 250.0, 4500.0, 100.0, 180.0,
        formantReferenceEnvelope);
    const bool formantPsolaEnvelopeValid = spirit::measureHarmonicLogEnvelope(
        formantPsolaOutput, formantRate, formantMetricStart, formantMetricLength,
        shiftedFormantF0, 250.0, 4500.0, 100.0, 180.0,
        formantPsolaEnvelope);
    const double formantEnvelopeRmseDb = spirit::harmonicLogEnvelopeRmseDb(
        formantReferenceEnvelope, formantPsolaEnvelope);
    std::cout << std::fixed << std::setprecision(6)
              << "PSOLA formant probe input_F1_F2=" << formantInputRatio
              << " reference_output_F1_F2=" << formantReferenceRatio
              << " psola_output_F1_F2=" << formantPsolaRatio
              << " relative_ratio_error=" << formantRatioError
              << " harmonic_envelope_rmse_db=" << formantEnvelopeRmseDb
              << " envelope_valid=" << (formantReferenceEnvelopeValid
                    && formantPsolaEnvelopeValid) << '\n';

    // A single vowel can make a spectral-envelope result look deceptively
    // convincing. Exercise several separated F1/F2/F3 configurations and
    // both transposition directions before treating the 1-vowel probe as
    // representative. These values remain diagnostics until calibrated
    // against annotated, isolated human-vocal recordings.
    struct FormantBankCase
    {
        const char* name;
        double f1;
        double f2;
        double f3;
        double f1Width;
        double f2Width;
        double f3Width;
        float inputF0;
        float shiftSemitones;
    };
    constexpr std::array<FormantBankCase, 6> formantBank {{
        { "open-low-up", 820.0, 1450.0, 2850.0, 160.0, 230.0, 460.0, 110.0f, 5.0f },
        { "front-mid-up", 350.0, 2200.0, 3200.0, 100.0, 260.0, 500.0, 220.0f, 5.0f },
        { "rounded-high-up", 430.0, 950.0, 2450.0, 120.0, 180.0, 420.0, 330.0f, 5.0f },
        { "open-mid-down", 820.0, 1450.0, 2850.0, 160.0, 230.0, 460.0, 220.0f, -5.0f },
        { "front-low-down", 350.0, 2200.0, 3200.0, 100.0, 260.0, 500.0, 110.0f, -5.0f },
        { "rounded-mid-down", 430.0, 950.0, 2450.0, 120.0, 180.0, 420.0, 220.0f, -5.0f }
    }};
    std::size_t formantBankValidCount = 0;
    double formantBankErrorSumDb = 0.0;
    double formantBankMaximumErrorDb = 0.0;
    for (const auto& testCase : formantBank)
    {
        const auto input = makeSyntheticVowel(
            frames, formantRate, testCase.inputF0,
            testCase.f1, testCase.f2, testCase.f3,
            testCase.f1Width, testCase.f2Width, testCase.f3Width);
        const double period = formantRate / testCase.inputF0;
        MarkSegment marks;
        for (double mark = 12.0;
             mark < static_cast<double>(frames) - period; mark += period)
        {
            marks.marks.push_back(mark);
            marks.correctionSemitones.push_back(testCase.shiftSemitones);
        }

        std::vector<float> rendered;
        PsolaRenderStats renderStats;
        if (!renderPsolaOffline(input, frames, 1, formantRate, { marks },
                                testCase.shiftSemitones, false,
                                rendered, renderStats, error))
            return false;

        const float outputF0 = testCase.inputF0
            * std::pow(2.0f, testCase.shiftSemitones / 12.0f);
        const auto reference = makeSyntheticVowel(
            frames, formantRate, outputF0,
            testCase.f1, testCase.f2, testCase.f3,
            testCase.f1Width, testCase.f2Width, testCase.f3Width);
        std::vector<double> referenceEnvelope;
        std::vector<double> renderedEnvelope;
        const bool referenceValid = spirit::measureHarmonicLogEnvelope(
            reference, formantRate, formantMetricStart, formantMetricLength,
            outputF0, 250.0, 4500.0, 100.0, 180.0, referenceEnvelope);
        const bool renderedValid = spirit::measureHarmonicLogEnvelope(
            rendered, formantRate, formantMetricStart, formantMetricLength,
            outputF0, 250.0, 4500.0, 100.0, 180.0, renderedEnvelope);
        const double errorDb = spirit::harmonicLogEnvelopeRmseDb(
            referenceEnvelope, renderedEnvelope);
        const bool valid = referenceValid && renderedValid
            && renderStats.renderer.renderedGrains >= 20
            && renderStats.coverageRatio >= 0.75
            && std::isfinite(errorDb);
        std::cout << "PSOLA formantBank case=" << testCase.name
                  << " inputF0=" << testCase.inputF0
                  << " shiftSemitones=" << testCase.shiftSemitones
                  << " outputF0=" << outputF0
                  << " grains=" << renderStats.renderer.renderedGrains
                  << " coverage=" << renderStats.coverageRatio
                  << " envelopeRmseDb=" << errorDb
                  << " valid=" << valid << '\n';
        if (valid)
        {
            ++formantBankValidCount;
            formantBankErrorSumDb += errorDb;
            formantBankMaximumErrorDb = std::max(formantBankMaximumErrorDb, errorDb);
        }
    }
    const double formantBankMeanErrorDb = formantBankValidCount > 0
        ? formantBankErrorSumDb / static_cast<double>(formantBankValidCount)
        : std::numeric_limits<double>::quiet_NaN();
    std::cout << "PSOLA formantBankSummary validCases=" << formantBankValidCount
              << " totalCases=" << formantBank.size()
              << " meanEnvelopeRmseDb=" << formantBankMeanErrorDb
              << " maxEnvelopeRmseDb=" << formantBankMaximumErrorDb << '\n';
    if (formantBankValidCount != formantBank.size())
    {
        error = "PSOLA multi-vowel formant diagnostic did not produce every valid case";
        return false;
    }

    std::vector<float> dynamicOutput;
    PsolaRenderStats dynamicStats;
    if (!renderPsolaOffline(dynamicSource, frames, 1, sampleRate,
                            { dynamicSegment }, 7.0f, false,
                            dynamicOutput, dynamicStats, error))
        return false;

    double dynamicMaximumCentsError = 0.0;
    constexpr std::array<std::size_t, 5> dynamicProbeCentres {
        6500u, 14000u, 22000u, 30000u, 37500u
    };
    for (const auto centre : dynamicProbeCentres)
    {
        constexpr std::size_t halfWindow = 2200u;
        const auto measuredPeriod = estimatePeriodByAutocorrelation(
            dynamicOutput, centre - halfWindow, centre + halfWindow, 100, 210);
        const double measuredFrequency = measuredPeriod > 0.0
            ? sampleRate / measuredPeriod : 0.0;
        const double time = static_cast<double>(centre) / sampleRate;
        const double expectedFrequency = sourceFrequencyAt(time) * std::pow(2.0, 7.0 / 12.0);
        const double centsError = measuredFrequency > 0.0
            ? std::abs(1200.0 * std::log2(measuredFrequency / expectedFrequency))
            : 1.0e9;
        dynamicMaximumCentsError = std::max(dynamicMaximumCentsError, centsError);
    }

    // A voiced island surrounded by consonant-like high-frequency material
    // must leave those unsupported regions sample-identical to the dry input.
    MarkSegment voicedIsland;
    for (std::size_t i = 0; i < dynamicSegment.marks.size(); ++i)
    {
        const double mark = dynamicSegment.marks[i];
        if (mark >= 0.30 * sampleRate && mark <= 0.70 * sampleRate)
        {
            voicedIsland.marks.push_back(mark);
            voicedIsland.correctionSemitones.push_back(7.0f);
        }
    }
    std::vector<float> consonantInput = dynamicSource;
    constexpr double twoPi = 6.28318530717958647692;
    for (std::size_t i = 0; i < frames; ++i)
    {
        const double time = static_cast<double>(i) / sampleRate;
        if (time < 0.20 || time > 0.80)
            consonantInput[i] += static_cast<float>(
                0.12 * std::sin(twoPi * 6900.0 * time)
                + 0.06 * std::sin(twoPi * 9100.0 * time));
    }

    std::vector<float> consonantOutput;
    PsolaRenderStats consonantStats;
    if (!renderPsolaOffline(consonantInput, frames, 1, sampleRate,
                            { voicedIsland }, 7.0f, false,
                            consonantOutput, consonantStats, error))
        return false;

    double dryRegionErrorEnergy = 0.0;
    double dryRegionReferenceEnergy = 0.0;
    for (std::size_t i = 1800u; i < 7800u; ++i)
    {
        const double difference = static_cast<double>(consonantOutput[i])
            - consonantInput[i];
        dryRegionErrorEnergy += difference * difference;
        dryRegionReferenceEnergy += static_cast<double>(consonantInput[i])
            * consonantInput[i];
    }
    for (std::size_t i = 36300u; i < 42300u; ++i)
    {
        const double difference = static_cast<double>(consonantOutput[i])
            - consonantInput[i];
        dryRegionErrorEnergy += difference * difference;
        dryRegionReferenceEnergy += static_cast<double>(consonantInput[i])
            * consonantInput[i];
    }
    const double dryRegionNrmse = dryRegionReferenceEnergy > 1.0e-12
        ? std::sqrt(dryRegionErrorEnergy / dryRegionReferenceEnergy) : 1.0e9;

    const auto passesQualityChecks = [](const PsolaRenderStats& stats,
                                        double centsError) noexcept
    {
        return stats.renderer.renderedGrains >= 100
            && stats.coverageRatio >= 0.75
            && stats.eventsNotRendered <= 4
            && stats.scheduler.lateSynthesisMarks <= 1
            && stats.renderer.lateGrains == 0
            && stats.renderer.unavailableSourceGrains == 0
            && centsError <= 35.0;
    };

    if (!passesQualityChecks(unityStats, unityCentsError)
        || unityNrmse > 0.03
        || stereoOutput.size() != stereoSource.size()
        || !passesQualityChecks(stereoStats, stereoCentsError)
        || stereoLevelRatioError > 0.02
        || !passesQualityChecks(fixedStats, fixedCentsError)
        || !passesQualityChecks(autoStats, autoCentsError)
        || !passesQualityChecks(transitionStats, std::max(earlyCentsError, lateCentsError))
        || dynamicSegment.marks.size() < 100
        || dynamicUnityStats.renderer.renderedGrains < 100
        || dynamicUnityNrmse > 1.0e-5
        || !passesQualityChecks(dynamicStats, dynamicMaximumCentsError)
        || voicedIsland.marks.size() < 30
        || consonantStats.renderer.renderedGrains < 20
        || consonantStats.renderer.lateGrains != 0
        || consonantStats.renderer.unavailableSourceGrains != 0
        || dryRegionNrmse > 1.0e-7)
    {
        std::ostringstream message;
        message << "PSOLA offline self-test failed: unity_hz=" << unityFrequency
                << " unity_cents_error=" << unityCentsError
                << " unity_nrmse=" << unityNrmse
                << " stereo_hz=" << stereoFrequency
                << " stereo_cents_error=" << stereoCentsError
                << " stereo_level_ratio=" << stereoLevelRatio
                << " stereo_level_ratio_error=" << stereoLevelRatioError
                << " fixed_hz=" << fixedFrequency
                << " fixed_cents_error=" << fixedCentsError
                << " auto_hz=" << autoFrequency
                << " auto_cents_error=" << autoCentsError
                << " transition_early_hz=" << earlyFrequency
                << " transition_early_cents_error=" << earlyCentsError
                << " transition_late_hz=" << lateFrequency
                << " transition_late_cents_error=" << lateCentsError
                << " dynamic_max_cents_error=" << dynamicMaximumCentsError
                << " dynamic_unity_nrmse=" << dynamicUnityNrmse
                << " dynamic_marks=" << dynamicSegment.marks.size()
                << " dry_region_nrmse=" << dryRegionNrmse
                << " consonant_grains=" << consonantStats.renderer.renderedGrains
                << " fixed_grains=" << fixedStats.renderer.renderedGrains
                << " auto_grains=" << autoStats.renderer.renderedGrains
                << " transition_grains=" << transitionStats.renderer.renderedGrains
                << " fixed_coverage=" << fixedStats.coverageRatio
                << " auto_coverage=" << autoStats.coverageRatio
                << " transition_coverage=" << transitionStats.coverageRatio
                << " fixed_late=" << fixedStats.renderer.lateGrains
                << " auto_late=" << autoStats.renderer.lateGrains
                << " transition_late=" << transitionStats.renderer.lateGrains
                << " fixed_unavailable=" << fixedStats.renderer.unavailableSourceGrains
                << " auto_unavailable=" << autoStats.renderer.unavailableSourceGrains
                << " transition_unavailable=" << transitionStats.renderer.unavailableSourceGrains;
        error = message.str();
        return false;
    }
    return true;
}

} // namespace
} // namespace spirit::vocal_corpus

#ifndef SPIRIT_VOCAL_PSOLA_RENDER_NO_MAIN
int main(int argc, char** argv)
{
    using namespace spirit::vocal_corpus;

    if (argc == 2 && std::string(argv[1]) == "--self-test")
    {
        std::string error;
        if (!runSelfTest(error))
        {
            std::cerr << error << '\n';
            return 1;
        }
        std::cout << "SPIRIT TUNE offline PSOLA render self-test passed\n";
        return 0;
    }
    if (argc < 2 || std::string(argv[1]) == "--help")
    {
        std::cout
            << "SPIRIT TUNE offline TD-PSOLA renderer (experimental)\n"
            << "Usage: vocal-psola-render input.wav output.wav auto|semitones "
               "[key 0-11] [major|minor|chromatic] [tracking 0-100]\n"
            << "Input: RIFF/WAVE PCM16/24/32 or IEEE float32/64, mono or stereo, 8–384 kHz.\n"
            << "Output: latency-trimmed IEEE float32 WAV, original duration and channel count.\n"
            << "Unvoiced/unsupported regions fall back to the original signal using PSOLA coverage.\n"
            << "Experimental offline render only; the live plugin continues to use Signalsmith.\n";
        return argc < 2 ? 2 : 0;
    }
    if (argc < 4 || argc > 7)
    {
        std::cerr << "Argument error: expected input.wav output.wav auto|semitones [key] [scale] [tracking]\n";
        return 2;
    }

    float semitones = 0.0f;
    bool autoTune = std::string(argv[3]) == "auto";
    int key = 0;
    int scale = 2;
    float tracking = 50.0f;
    try
    {
        if (!autoTune)
            semitones = std::stof(argv[3]);
        if (argc > 4)
        {
            key = std::stoi(argv[4]);
            if (key < 0 || key > 11)
                throw std::out_of_range("key must be 0..11");
        }
        if (argc > 5 && !parseScale(argv[5], scale))
            throw std::invalid_argument("scale must be major, minor or chromatic");
        if (argc > 6)
        {
            tracking = std::stof(argv[6]);
            if (!std::isfinite(tracking) || tracking < 0.0f || tracking > 100.0f)
                throw std::out_of_range("tracking must be 0..100");
        }
    }
    catch (const std::exception& exception)
    {
        std::cerr << "Argument error: " << exception.what() << '\n';
        return 2;
    }

    WavAudio audio;
    std::string error;
    if (!readWav(argv[1], audio, error, true))
    {
        std::cerr << "Input WAV error: " << error << '\n';
        return 1;
    }
    if (audio.channels < 1 || audio.channels > maximumChannels)
    {
        std::cerr << "Input WAV error: offline PSOLA supports mono or stereo input\n";
        return 1;
    }

    std::size_t detectedVoicedFrames = 0;
    std::size_t acceptedFrames = 0;
    std::vector<float> rendered;
    PsolaRenderStats stats;
    std::vector<MarkSegment> segments;
    spirit::PsolaMarkQualityStats gateStats;
    spirit::PsolaPitchMarkTrackerStats trackerStats;

    // Mark analysis uses the mono analysis channel selected by the corpus
    // evaluator. Rendering preserves the original stereo samples and image.
    if (!collectPitchMarkSegments(audio, key, scale, tracking, segments,
                                  gateStats, trackerStats, detectedVoicedFrames,
                                  acceptedFrames, error))
    {
        std::cerr << "PSOLA analysis error: " << error << '\n';
        return 1;
    }

    stats.detectedVoicedFrames = detectedVoicedFrames;
    stats.acceptedFrames = acceptedFrames;
    stats.acceptedFrameRatio = stats.detectedVoicedFrames > 0
        ? static_cast<double>(stats.acceptedFrames)
            / static_cast<double>(stats.detectedVoicedFrames) : 0.0;

    if (!renderPsolaOffline(audio.interleaved, audio.frames, audio.channels,
                            audio.sampleRate, segments, semitones, autoTune,
                            rendered, stats, error))
    {
        std::cerr << "PSOLA render error: " << error << '\n';
        return 1;
    }
    if (!writeFloatWav(argv[2], audio.sampleRate, audio.channels, rendered, error))
    {
        std::cerr << "Output WAV error: " << error << '\n';
        return 1;
    }

    std::cout << std::fixed << std::setprecision(3)
              << "input=" << argv[1] << '\n'
              << "output=" << argv[2] << '\n'
              << "sample_rate_hz=" << audio.sampleRate << '\n'
              << "channels=" << audio.channels << '\n'
              << "duration_seconds=" << static_cast<double>(audio.frames) / audio.sampleRate << '\n'
              << "transpose_mode=" << (autoTune ? "key_scale_autotune" : "fixed_semitones") << '\n'
              << "transpose_semitones=" << semitones << '\n'
              << "segments=" << stats.segmentCount << '\n'
              << "mark_count=" << stats.markCount << '\n'
              << "yin_voiced_frames=" << stats.detectedVoicedFrames << '\n'
              << "quality_accepted_frames=" << stats.acceptedFrames << '\n'
              << "accepted_voiced_frame_ratio=" << stats.acceptedFrameRatio << '\n'
              << "scheduled_grains=" << stats.scheduledEvents << '\n'
              << "rendered_grains=" << stats.renderer.renderedGrains << '\n'
              << "scheduler_input_marks_accepted=" << stats.scheduler.acceptedInputMarks << '\n'
              << "scheduler_input_marks_rejected=" << stats.scheduler.rejectedInputMarks << '\n'
              << "scheduler_duplicate_marks=" << stats.scheduler.duplicateInputMarks << '\n'
              << "scheduler_scheduled_grains=" << stats.scheduler.scheduledGrains << '\n'
              << "scheduler_late_marks=" << stats.scheduler.lateSynthesisMarks << '\n'
              << "segments_with_scheduler_lateness=" << stats.segmentsWithSchedulerLateness << '\n'
              << "maximum_late_synthesis_marks_per_segment=" << stats.maximumLateSynthesisMarksPerSegment << '\n'
              << "scheduler_queue_overflows=" << stats.scheduler.queueOverflows << '\n'
              << "scheduler_timeline_discontinuities=" << stats.scheduler.timelineDiscontinuities << '\n'
              << "unrendered_events=" << stats.eventsNotRendered << '\n'
              << "boundary_events_skipped=" << stats.boundaryEventsSkipped << '\n'
              << "late_grains=" << stats.renderer.lateGrains << '\n'
              << "unavailable_source_grains=" << stats.renderer.unavailableSourceGrains << '\n'
              << "rejected_grains=" << stats.renderer.rejectedGrains << '\n'
              << "full_coverage_sample_ratio=" << stats.coverageRatio << '\n'
              << "internal_latency_samples=" << stats.latencySamples << '\n'
              << "output_peak_linear=" << stats.peak << '\n'
              << "output_rms=" << stats.rms << '\n'
              << "analysis_gate_phase_rejections=" << gateStats.phaseDiscontinuities << '\n'
              << "tracker_anchored_frames=" << trackerStats.anchoredFrames << '\n'
              << "tracker_free_running_frames=" << trackerStats.freeRunningFrames << '\n'
              << "render_scope=experimental_offline_TD_PSOLA_global_transposition\n";
    if (std::isfinite(stats.unityNrmse)) {
        std::cout << std::setprecision(9) << "unity_nrmse=" << stats.unityNrmse << '\n'
                  << "unity_max_abs_error=" << stats.unityMaximumError << '\n';
    }
    return 0;
}
#endif
