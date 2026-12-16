#include "../Source/PsolaGrainScheduler.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>

namespace {
bool check(bool condition, const char* message) {
    if (!condition) std::cerr << "FAILED: " << message << '\n';
    return condition;
}
}

int main() {
    bool ok = true;
    spirit::PsolaGrainScheduler scheduler;
    ok &= check(!scheduler.prepare(48000.0, 0), "zero latency is rejected");
    ok &= check(scheduler.prepare(48000.0, 1200), "valid scheduler configuration is accepted");
    ok &= check(scheduler.latencySamples() == 1200, "latency is retained exactly");
    ok &= check(spirit::PsolaGrainScheduler::requiredLatencySamples(1024, 256) == 1536,
                "required latency includes analysis look-ahead and grain support");
    ok &= check(spirit::PsolaGrainScheduler::requiredLatencySamples(1024, 256, 120) == 1656,
                "required latency also accounts for nearest-mark future support");
    ok &= check(!scheduler.hasSufficientLatency(1024, 256),
                "scheduler flags latency that cannot cover all configured look-ahead");
    ok &= check(scheduler.hasSufficientLatency(64, 64),
                "scheduler accepts latency when analysis, grain and mark support fit");

    constexpr double sourcePeriod = 48000.0 / 220.0;
    constexpr std::uint64_t markCount = 300;
    for (std::uint64_t i = 0; i < markCount; ++i)
        ok &= check(scheduler.pushInputMark(100.25 + static_cast<double>(i) * sourcePeriod),
                    "monotonic input marks are accepted");
    const double lastMark = 100.25 + static_cast<double>(markCount - 1) * sourcePeriod;
    ok &= check(!scheduler.pushInputMark(lastMark + 0.01), "latest overlapping-frame duplicate is ignored");
    ok &= check(!scheduler.pushInputMark(100.25 + 20.0 * sourcePeriod),
                "older duplicate from an overlapping analysis frame is ignored");
    ok &= check(!scheduler.pushInputMark(100.0), "backwards mark is rejected");
    ok &= check(!scheduler.pushInputMark(std::numeric_limits<double>::quiet_NaN()),
                "non-finite mark is rejected");
    ok &= check(std::abs(scheduler.estimatedInputPeriodSamples() - sourcePeriod) < 0.02,
                "input cycle period is tracked from marks");

    std::array<spirit::PsolaGrainEvent, 40> events {};
    std::uint64_t blockStart = 0;
    std::size_t totalEvents = 0;
    double previousOutput = -1.0, previousSource = -1.0;
    bool reusedInputCycleForUpShift = false;
    for (int block = 0; block < 80; ++block) {
        const auto written = scheduler.scheduleBlock(blockStart, 256,
            static_cast<float>(sourcePeriod * 0.5), events.data(), events.size());
        for (std::size_t i = 0; i < written; ++i) {
            const auto& event = events[i];
            ok &= check(event.outputMarkSample >= static_cast<double>(blockStart)
                            && event.outputMarkSample < static_cast<double>(blockStart + 256),
                        "synthesis event is contained in its host block");
            ok &= check(event.outputMarkSample > previousOutput,
                        "synthesis phase remains continuous and increasing across blocks");
            ok &= check(event.sourceMarkSample + 1.0e-6 >= previousSource,
                        "selected input cycles never move backwards");
            reusedInputCycleForUpShift = reusedInputCycleForUpShift
                || std::abs(event.sourceMarkSample - previousSource) < 0.01;
            ok &= check(std::abs((event.outputMarkSample - event.sourceMarkSample) - 1200.0)
                            <= sourcePeriod * 0.55 + 0.1,
                        "source-to-output alignment remains within latency plus nearest-cycle error");
            ok &= check(event.pitchRatio > 1.5f && event.pitchRatio < 2.5f,
                        "denser synthesis marks raise the resulting pitch ratio");
            ok &= check(std::abs(event.sourcePeriodBeforeSamples - sourcePeriod) < 0.02
                            && std::abs(event.sourcePeriodAfterSamples - sourcePeriod) < 0.02,
                        "scheduler reports the original adjacent source-mark intervals");
            ok &= check(event.synthesisPeriodBeforeSamples > 0.0f
                            && event.synthesisPeriodAfterSamples > 0.0f,
                        "scheduler reports both adjacent synthesis intervals");
            previousOutput = event.outputMarkSample;
            previousSource = event.sourceMarkSample;
            ++totalEvents;
        }
        blockStart += 256;
    }
    ok &= check(totalEvents > 100, "scheduler sustains events through many host blocks");
    ok &= check(reusedInputCycleForUpShift,
                "upward pitch shift reuses a source cycle when synthesis marks are denser");
    ok &= check(scheduler.stats().scheduledGrains == totalEvents,
                "scheduled-grain counter matches emitted events");
    ok &= check(scheduler.stats().duplicateInputMarks == 2,
                "both recent and older overlapping-frame duplicates are counted");
    ok &= check(scheduler.stats().rejectedInputMarks == 2,
                "invalid and genuinely out-of-order mark diagnostics are counted");

    // A target change slews the pulse spacing without resetting absolute phase.
    const double phaseBeforeChange = scheduler.nextOutputMarkSample();
    const auto changed = scheduler.scheduleBlock(blockStart, 256,
        static_cast<float>(sourcePeriod * 1.5), events.data(), events.size());
    ok &= check(changed > 0, "scheduler continues after target period changes");
    if (changed > 0) {
        ok &= check(events[0].outputMarkSample >= phaseBeforeChange - 1.0e-6,
                    "target change preserves synthesis timeline");
        ok &= check(events[0].synthesisPeriodSamples < sourcePeriod * 1.5f,
                    "target period is slew-limited instead of stepped");
    }

    // Host seek: reset scheduler state, feed marks on the new absolute timeline,
    // and verify that the first output pulse is delayed by the configured amount.
    scheduler.reset();
    for (int i = 0; i < 40; ++i)
        scheduler.pushInputMark(50000.25 + static_cast<double>(i) * sourcePeriod);
    const auto afterReset = scheduler.scheduleBlock(51200, 256,
        static_cast<float>(sourcePeriod), events.data(), events.size());
    ok &= check(afterReset > 0, "scheduler can restart on a new timeline");
    if (afterReset > 0)
        ok &= check(events[0].outputMarkSample - events[0].sourceMarkSample >= 1199.0
                        && events[0].outputMarkSample - events[0].sourceMarkSample <= 1321.0,
                    "post-reset events retain their fixed latency alignment");

    // Callback discontinuity is detected and re-anchored; callers should reset
    // the input mark tracker as well when a host seek invalidates its history.
    for (int i = 40; i < 80; ++i)
        scheduler.pushInputMark(50000.25 + static_cast<double>(i) * sourcePeriod);
    const auto beforeDiscontinuity = scheduler.stats().timelineDiscontinuities;
    scheduler.scheduleBlock(70000, 256, static_cast<float>(sourcePeriod), events.data(), events.size());
    ok &= check(scheduler.stats().timelineDiscontinuities == beforeDiscontinuity + 1,
                "non-contiguous host blocks are detected");

    // Lower output pitch: synthesis pulses become farther apart and the
    // selected input-cycle cursor advances without ever reversing.
    scheduler.reset();
    for (int i = 0; i < 120; ++i)
        scheduler.pushInputMark(120000.25 + static_cast<double>(i) * sourcePeriod);
    std::uint64_t downBlock = 121200;
    bool foundDownwardRatio = false;
    bool skippedInputCycleForDownShift = false;
    double previousDownSource = -1.0;
    for (int block = 0; block < 12; ++block) {
        const auto written = scheduler.scheduleBlock(downBlock, 256,
            static_cast<float>(sourcePeriod * 1.5), events.data(), events.size());
        for (std::size_t i = 0; i < written; ++i) {
            ok &= check(events[i].sourceMarkSample >= previousDownSource,
                        "downward shift source marks remain monotonic");
            skippedInputCycleForDownShift = skippedInputCycleForDownShift
                || (previousDownSource >= 0.0
                    && events[i].sourceMarkSample - previousDownSource > sourcePeriod * 1.2);
            previousDownSource = events[i].sourceMarkSample;
            foundDownwardRatio = foundDownwardRatio
                || (events[i].pitchRatio > 0.5f && events[i].pitchRatio < 0.8f);
        }
        downBlock += 256;
    }
    ok &= check(foundDownwardRatio, "sparser synthesis marks lower the pitch ratio");
    ok &= check(skippedInputCycleForDownShift,
                "downward pitch shift skips source cycles when synthesis marks are sparser");

    // Absolute marks are expressed in host-rate samples, so supported periods
    // must scale with sample rate rather than assuming a 24 kHz analysis clock.
    spirit::PsolaGrainScheduler highRateScheduler;
    constexpr double highRate = 192000.0;
    constexpr double highRatePeriod = highRate / 110.0;
    ok &= check(highRateScheduler.prepare(highRate, 6000),
                "scheduler prepares at 192 kHz");
    ok &= check(highRateScheduler.maximumPeriodSamples() > 3000.0f,
                "maximum period scales with host sample rate");
    ok &= check(highRateScheduler.futureMarkSupportSamples() > 1800,
                "nearest-mark look-ahead is calculated in host-rate samples");
    ok &= check(highRateScheduler.recommendedEventCapacity(256) >= 1,
                "event-array capacity is derived from the sample-rate-specific minimum period");
    for (int i = 0; i < 80; ++i)
        highRateScheduler.pushInputMark(100.5 + static_cast<double>(i) * highRatePeriod);
    std::array<spirit::PsolaGrainEvent, 40> highRateEvents {};
    bool highRateEventFound = false;
    for (std::uint64_t start = 0; start < 6400; start += 256) {
        const auto written = highRateScheduler.scheduleBlock(start, 256,
            static_cast<float>(highRatePeriod * 0.5), highRateEvents.data(), highRateEvents.size());
        highRateEventFound = highRateEventFound || written > 0;
    }
    ok &= check(highRateEventFound,
                "host-sample-domain marks schedule correctly at 192 kHz");

    // At unity, the scheduler must not snap source time to the nearest
    // detected pitch mark. With natural period motion, that snap creates
    // sample-level phase modulation even though no pitch change was requested.
    spirit::PsolaGrainScheduler unityTimelineScheduler;
    ok &= check(unityTimelineScheduler.prepare(48000.0, 1200),
                "unity timeline scheduler prepares");
    constexpr double variablePeriodBase = 48000.0 / 220.0;
    double variableMark = 100.25;
    for (int i = 0; i < 160; ++i) {
        const double modulation = 1.0
            + 0.035 * std::sin(static_cast<double>(i) * 0.31)
            + 0.012 * std::sin(static_cast<double>(i) * 0.071);
        variableMark += variablePeriodBase * modulation;
        ok &= check(unityTimelineScheduler.pushInputMark(variableMark),
                    "unity fixture accepts smooth natural pitch movement");
    }
    const float unityInputPeriod = unityTimelineScheduler.estimatedInputPeriodSamples();
    std::uint64_t unityBlockStart = 0;
    std::size_t unityTimelineEvents = 0;
    std::array<spirit::PsolaGrainEvent, 40> unityTimelineEventsBuffer {};
    for (int block = 0; block < 140; ++block) {
        const auto written = unityTimelineScheduler.scheduleBlock(
            unityBlockStart, 256, unityInputPeriod,
            unityTimelineEventsBuffer.data(), unityTimelineEventsBuffer.size());
        for (std::size_t i = 0; i < written; ++i) {
            const auto& event = unityTimelineEventsBuffer[i];
            ok &= check(std::abs((event.outputMarkSample - event.sourceMarkSample)
                                    - 1200.0) < 1.0e-6,
                        "unity events preserve exact fixed-latency source alignment");
            ok &= check(std::abs(event.pitchRatio - 1.0f) < 1.0e-6f,
                        "unity timeline mapping reports an exact unity ratio");
            ++unityTimelineEvents;
        }
        unityBlockStart += 256;
    }
    ok &= check(unityTimelineEvents > 50,
                "unity timeline regression exercises many variable-period events");

    // Event centres are emitted ahead of the current callback so each grain's
    // leading half-window can be rendered before its destination samples are read.
    spirit::PsolaGrainScheduler lookAheadScheduler;
    ok &= check(lookAheadScheduler.prepare(48000.0, 4096),
                "look-ahead scheduler prepares with its fixed delay");
    for (int i = 0; i < 100; ++i)
        lookAheadScheduler.pushInputMark(600.25 + static_cast<double>(i) * sourcePeriod);
    std::uint64_t lookAheadBlock = 0;
    double lastLookAheadCentre = -1.0;
    std::size_t lookAheadEvents = 0;
    for (int block = 0; block < 60; ++block) {
        const auto written = lookAheadScheduler.scheduleBlock(
            lookAheadBlock, 256, static_cast<float>(sourcePeriod),
            events.data(), events.size(), 512);
        for (std::size_t i = 0; i < written; ++i) {
            ok &= check(events[i].outputMarkSample >= static_cast<double>(lookAheadBlock + 512)
                            && events[i].outputMarkSample
                                < static_cast<double>(lookAheadBlock + 768),
                        "look-ahead grain centres fall in the future output interval");
            ok &= check(events[i].outputMarkSample > lastLookAheadCentre,
                        "look-ahead centres remain phase-continuous across host blocks");
            lastLookAheadCentre = events[i].outputMarkSample;
            ++lookAheadEvents;
        }
        lookAheadBlock += 256;
    }
    ok &= check(lookAheadEvents > 40,
                "look-ahead scheduling continues emitting grains over adjacent callbacks");
    ok &= check(lookAheadScheduler.stats().timelineDiscontinuities == 0,
                "future event scheduling preserves the current callback timeline");

    scheduler.reset();
    for (std::size_t i = 0; i < spirit::PsolaGrainScheduler::markCapacity + 20; ++i)
        scheduler.pushInputMark(100000.0 + static_cast<double>(i) * sourcePeriod);
    ok &= check(scheduler.stats().queueOverflows == 20,
                "fixed-capacity mark queue remains bounded and reports overflow");

    if (!ok) return 1;
    std::cout << "SPIRIT TUNE PSOLA grain scheduler tests passed\n";
    return 0;
}
