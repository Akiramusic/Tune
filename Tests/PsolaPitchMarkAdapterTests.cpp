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
    auto highRateFrame = makeFrame(200.5f, 418.68f, 636.86f);
    ok &= check(highRateAdapter.pushFrame(highRateFrame, 1024, 300000.0, 8,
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
    ok &= check(startupAdapter.pushFrame(startupFrame, 1024, 1500.0, 2,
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
