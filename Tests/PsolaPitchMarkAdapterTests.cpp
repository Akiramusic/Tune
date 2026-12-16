#include "../Source/PsolaPitchMarkAdapter.h"

#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>

namespace {
bool check(bool condition, const char* message) {
    if (!condition) std::cerr << "FAILED: " << message << '\n';
    return condition;
}

spirit::PitchMarkAnalysis makeFrame(float first, float second, float third) {
    spirit::PitchMarkAnalysis frame;
    frame.positions[0] = first;
    frame.positions[1] = second;
    frame.positions[2] = third;
    frame.count = 3;
    frame.averagePeriodSamples = (third - first) * 0.5f;
    frame.averageCorrelation = 0.98f;
    frame.slopePolarity = 1;
    frame.valid = true;
    return frame;
}
}

int main() {
    bool ok = true;
    spirit::PsolaGrainScheduler scheduler;
    ok &= check(scheduler.prepare(48000.0, 5000),
                "48 kHz scheduler prepares for adapted pitch marks");
    spirit::PsolaPitchMarkAdapter adapter;

    // Reproduce RealtimeTuner's factor-two decimation clock over a long,
    // contiguous host timeline. The 63-tap symmetric FIR represents its output
    // 31 host samples before the causal sample that completed the filter.
    spirit::PsolaAnalysisClock analysisClock;
    spirit::PsolaPitchMarkAdapter clockAdapter;
    ok &= check(analysisClock.prepare(2, 31),
                "analysis clock prepares for 2x decimation and 63-tap FIR delay");
    std::uint32_t decimationCounter = 0;
    for (std::uint64_t hostSample = 1000; hostSample < 5000; ++hostSample) {
        ++decimationCounter;
        if (decimationCounter >= 2) {
            ok &= check(analysisClock.recordDecimatedSample(hostSample),
                        "decimated output records its absolute host-sample endpoint");
            decimationCounter = 0;
        }
    }
    ok &= check(analysisClock.hasTimestamp()
                    && analysisClock.latestRawHostSamplePosition() == 4999,
                "analysis clock tracks the last raw sample in the FIR timeline");
    ok &= check(std::abs(analysisClock.latestEffectiveHostSamplePosition() - 4968.0) < 1.0e-9,
                "analysis clock subtracts the exact 31-sample FIR group delay");
    ok &= check(std::abs(analysisClock.frameStartHostSamplePosition(1024) - 2922.0) < 1.0e-9,
                "analysis clock accounts for every decimated frame interval");

    spirit::PsolaAnalysisClock directClock;
    ok &= check(directClock.prepare(1, 0)
                    && directClock.recordDecimatedSample(8191),
                "non-decimated analysis clock prepares without FIR group delay");
    ok &= check(std::abs(directClock.latestEffectiveHostSamplePosition() - 8191.0) < 1.0e-9
                    && std::abs(directClock.frameStartHostSamplePosition(1024) - 7168.0) < 1.0e-9,
                "factor-one clock preserves the exact host-sample timeline");


    spirit::PsolaGrainScheduler emptyClockScheduler;
    spirit::PsolaPitchMarkAdapter emptyClockAdapter;
    ok &= check(emptyClockScheduler.prepare(48000.0, 5000),
                "empty-clock scheduler prepares");
    spirit::PsolaAnalysisClock emptyClock;
    ok &= check(emptyClock.prepare(2, 31),
                "empty clock prepares before its first decimated sample");
    ok &= check(!emptyClockAdapter.pushFrame(
                    makeFrame(200.25f, 420.25f, 640.25f), 1024, emptyClock,
                    emptyClockScheduler),
                "adapter rejects a frame until the decimator has produced a timestamp");

    spirit::PsolaGrainScheduler clockScheduler;
    ok &= check(clockScheduler.prepare(48000.0, 5000),
                "scheduler prepares for clock-mapped marks");
    const auto clockFrame = makeFrame(200.25f, 420.25f, 640.25f);
    ok &= check(clockAdapter.pushFrame(clockFrame, 1024, analysisClock, clockScheduler),
                "adapter accepts marks using RealtimeTuner's effective analysis clock");
    ok &= check(std::abs(clockScheduler.estimatedInputPeriodSamples() - 440.0f) < 0.02f,
                "clock-based adapter includes decimation factor in source periods");
    ok &= check(std::abs(clockAdapter.lastPublishedHostSample() - 4202.5) < 1.0e-6,
                "clock-based frame mapping preserves the exact fractional host position");

    spirit::PsolaAnalysisClock discontinuityClock;
    ok &= check(discontinuityClock.prepare(4, 31),
                "analysis clock prepares for 4x decimation");
    ok &= check(discontinuityClock.recordDecimatedSample(1000)
                    && discontinuityClock.recordDecimatedSample(1004),
                "normal 4x-spaced analysis timestamps are contiguous");
    ok &= check(discontinuityClock.recordDecimatedSample(1020)
                    && discontinuityClock.stats().discontinuities == 1,
                "a host seek or decimator phase jump is explicitly detected");
    discontinuityClock.reset();
    ok &= check(!discontinuityClock.hasTimestamp(),
                "reset clears the old host timestamp before a new transport range");

    auto firstFrame = makeFrame(200.25f, 420.25f, 640.25f);
    ok &= check(adapter.pushFrame(firstFrame, 1024, 20000.0, 2, scheduler),
                "valid decimated frame is mapped into absolute host positions");
    ok &= check(adapter.stats().acceptedMarks == 3,
                "first frame publishes all three valid marks");
    ok &= check(std::abs(scheduler.estimatedInputPeriodSamples() - 440.0f) < 0.02f,
                "host-rate period includes the decimation factor");

    // The next 1024-sample analysis window advances by 256 analysis samples,
    // so its first two marks overlap the previous frame and only the newest
    // source mark should be added to the scheduler.
    auto overlappingFrame = makeFrame(164.25f, 384.25f, 604.25f);
    ok &= check(adapter.pushFrame(overlappingFrame, 1024, 20512.0, 2, scheduler),
                "overlapping frame maps successfully");
    ok &= check(adapter.stats().acceptedMarks == 4
                    && adapter.stats().duplicateMarks == 2,
                "overlapping analysis marks are deduplicated in host coordinates");
    ok &= check(std::abs(adapter.lastPublishedHostSample() - 19674.5) < 1.0e-6,
                "fractional mark timing survives the sample-rate conversion");

    auto invalidFrame = makeFrame(100.0f, 90.0f, 200.0f);
    ok &= check(!adapter.pushFrame(invalidFrame, 1024, 21024.0, 2, scheduler),
                "non-monotonic pitch-mark frames are rejected atomically");
    ok &= check(adapter.stats().rejectedFrames == 1,
                "invalid frame is counted without partial publication");

    auto outOfRangeFrame = makeFrame(200.0f, 420.0f, 1024.0f);
    ok &= check(!adapter.pushFrame(outOfRangeFrame, 1024, 21536.0, 2, scheduler),
                "mark exactly outside the frame sample range is rejected");

    auto nonFiniteFrame = makeFrame(200.0f, 420.0f,
                                    std::numeric_limits<float>::quiet_NaN());
    ok &= check(!adapter.pushFrame(nonFiniteFrame, 1024, 22048.0, 2, scheduler),
                "non-finite analysis marks reject the complete frame");

    spirit::PsolaGrainScheduler highRateScheduler;
    spirit::PsolaPitchMarkAdapter highRateAdapter;
    constexpr double highRate = 192000.0;
    ok &= check(highRateScheduler.prepare(highRate, 12000),
                "192 kHz scheduler prepares");
    spirit::PsolaAnalysisClock highRateClock;
    ok &= check(highRateClock.prepare(8, 31),
                "192 kHz analysis clock prepares with the FIR group delay");
    ok &= check(highRateClock.recordDecimatedSample(300023)
                    && highRateClock.recordDecimatedSample(300031),
                "192 kHz clock records two consecutive factor-eight outputs");
    auto highRateFrame = makeFrame(200.5f, 418.68f, 636.86f);
    ok &= check(highRateAdapter.pushFrame(highRateFrame, 1024, highRateClock,
                                          highRateScheduler),
                "192 kHz analysis marks are mapped through the eight-times decimator");
    ok &= check(std::abs(highRateScheduler.estimatedInputPeriodSamples()
                        - (418.68f - 200.5f) * 8.0f) < 0.02f,
                "192 kHz host positions retain the expected input cycle period");

    spirit::PsolaGrainScheduler startupScheduler;
    spirit::PsolaPitchMarkAdapter startupAdapter;
    ok &= check(startupScheduler.prepare(48000.0, 5000),
                "startup scheduler prepares");
    auto startupFrame = makeFrame(2.25f, 222.25f, 442.25f);
    spirit::PsolaAnalysisClock startupClock;
    ok &= check(startupClock.prepare(2, 31)
                    && startupClock.recordDecimatedSample(1531),
                "startup analysis clock represents FIR group delay before sample zero");
    ok &= check(startupAdapter.pushFrame(startupFrame, 1024, startupClock,
                                         startupScheduler),
                "negative pre-roll frame origin is accepted when marks map to non-negative host time");
    ok &= check(startupAdapter.stats().acceptedMarks == 1
                    && startupAdapter.stats().invalidMarks == 2,
                "negative absolute marks are skipped while later valid marks are retained");

    if (!ok)
        return 1;
    std::cout << "SPIRIT TUNE PSOLA mark-adapter tests passed\n";
    return 0;
}
