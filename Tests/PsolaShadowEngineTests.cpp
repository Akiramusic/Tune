#include "../Source/PsolaShadowEngine.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <new>

namespace {
constexpr double pi = 3.1415926535897932384626433832795;
std::atomic<bool> trackHeapAllocations { false };
std::atomic<std::size_t> trackedHeapAllocationCount { 0 };

bool check(bool condition, const char* message) {
    if (!condition)
        std::cerr << "FAILED: " << message << '\n';
    return condition;
}
}

void* operator new(std::size_t size) {
    if (trackHeapAllocations.load(std::memory_order_relaxed))
        trackedHeapAllocationCount.fetch_add(1, std::memory_order_relaxed);
    if (void* memory = std::malloc(size == 0 ? 1 : size))
        return memory;
    throw std::bad_alloc();
}

void* operator new[](std::size_t size) {
    return ::operator new(size);
}

void operator delete(void* memory) noexcept {
    std::free(memory);
}

void operator delete(void* memory, std::size_t) noexcept {
    std::free(memory);
}

void operator delete[](void* memory) noexcept {
    ::operator delete(memory);
}

void operator delete[](void* memory, std::size_t) noexcept {
    ::operator delete(memory);
}

int main() {
    bool ok = true;
    constexpr double sampleRate = 48000.0;
    constexpr double fundamental = 220.0;
    constexpr double period = sampleRate / fundamental;
    constexpr int blockSize = 256;

    static spirit::PsolaShadowEngine shadow;
    ok &= check(!shadow.prepare(0.0, 1, 4096, 512, 256.0f),
                "rejects an invalid host sample rate");
    ok &= check(!shadow.prepare(sampleRate, 1, 1000, 512, 256.0f),
                "rejects a latency budget below analysis, grain and future-mark support");
    ok &= check(shadow.prepare(sampleRate, 2, 4096, 512, 256.0f),
                "prepares a stereo shadow engine with sufficient look-ahead");

    std::array<float, blockSize> left {};
    std::array<float, blockSize> right {};
    const float* inputPointers[2] { left.data(), right.data() };
    std::array<double, 8> marks {};
    std::size_t totalScheduled = 0;
    std::size_t totalRendered = 0;
    double maximumCoverage = 0.0;
    double totalCpuPercent = 0.0;
    std::uint64_t nextMarkIndex = 0;

    constexpr double firstMark = 600.25;
    for (std::uint64_t block = 0; block < 128; ++block) {
        const std::uint64_t blockStart = block * blockSize;
        const std::uint64_t blockEnd = blockStart + blockSize;

        for (int i = 0; i < blockSize; ++i) {
            const double absoluteSample = static_cast<double>(blockStart + i);
            const double phase = 2.0 * pi * fundamental * absoluteSample / sampleRate;
            left[static_cast<std::size_t>(i)] =
                static_cast<float>(0.55 * std::sin(phase) + 0.12 * std::sin(2.0 * phase));
            right[static_cast<std::size_t>(i)] =
                static_cast<float>(0.28 * std::sin(phase + 0.18));
        }

        std::size_t markCount = 0;
        while (firstMark + static_cast<double>(nextMarkIndex) * period
                   < static_cast<double>(blockEnd)
               && markCount < marks.size()) {
            const double mark = firstMark + static_cast<double>(nextMarkIndex) * period;
            if (mark >= static_cast<double>(blockStart))
                marks[markCount++] = mark;
            ++nextMarkIndex;
        }

        const auto report = shadow.processBlock(
            inputPointers, 2, blockStart, blockSize,
            marks.data(), markCount, static_cast<float>(period));
        ok &= check(report.success,
                    "processes an input block into isolated shadow output");
        ok &= check(report.outputStartSample == blockStart
                        && report.outputSamples == blockSize,
                    "reports the exact output block timeline");
        ok &= check(report.processingMicroseconds >= 0.0
                        && report.blockCpuPercent >= 0.0,
                    "records bounded block timing and CPU percentage");
        totalScheduled += report.scheduledGrains;
        totalRendered += report.renderedGrains;
        maximumCoverage = std::max(maximumCoverage,
                                    static_cast<double>(report.coverageFraction));
        totalCpuPercent += report.blockCpuPercent;

        const float* shadowLeft = shadow.outputChannel(0);
        const float* shadowRight = shadow.outputChannel(1);
        const float* coverage = shadow.coverage();
        ok &= check(shadowLeft != nullptr && shadowRight != nullptr && coverage != nullptr,
                    "exposes only its own prepared shadow buffers");
        for (int i = 0; i < blockSize; ++i) {
            ok &= check(std::isfinite(shadowLeft[i]) && std::isfinite(shadowRight[i])
                            && std::isfinite(coverage[i]),
                        "shadow output and coverage stay finite");
        }
    }

    ok &= check(totalScheduled > 0 && totalRendered > 0,
                "real-time block scheduling renders voiced PSOLA grains");
    ok &= check(maximumCoverage > 0.25,
                "shadow renderer obtains meaningful coverage after its startup latency");
    ok &= check(shadow.stats().processedBlocks == 128,
                "counts every completed shadow block");
    ok &= check(shadow.stats().scheduledGrains == totalScheduled
                    && shadow.stats().renderedGrains == totalRendered,
                "aggregates scheduled and rendered grain diagnostics");
    ok &= check(shadow.stats().coveredOutputSamples > 0
                    && shadow.stats().uncoveredOutputSamples > 0,
                "distinguishes covered vocal samples from startup/unvoiced gaps");
    ok &= check(shadow.stats().maximumBlockProcessingNanoseconds > 0
                    && shadow.stats().maximumBlockCpuPercent >= 0.0
                    && totalCpuPercent > 0.0,
                "reports worst-block time and average observed CPU load");
    ok &= check(shadow.isPrepared() && shadow.reportedShadowLatencySamples() == 4096,
                "reports its experimental internal latency without changing host latency");

    // A host seek must drop old pitch marks, renderer history and overlap tails.
    const std::uint64_t discontinuousStart = 40000;
    for (int i = 0; i < blockSize; ++i) {
        left[static_cast<std::size_t>(i)] = 0.0f;
        right[static_cast<std::size_t>(i)] = 0.0f;
    }
    const auto seekReport = shadow.processBlock(
        inputPointers, 2, discontinuousStart, blockSize,
        nullptr, 0, static_cast<float>(period));
    ok &= check(seekReport.success && seekReport.timelineReset,
                "transport discontinuity invalidates the previous shadow timeline");
    ok &= check(shadow.stats().timelineDiscontinuities == 1,
                "counts host timeline discontinuities");

    // Invalid calls fail without accessing the audio buffer or allocating.
    ok &= check(!shadow.processBlock(inputPointers, 2, discontinuousStart + blockSize,
                                     blockSize, nullptr, 1,
                                     static_cast<float>(period)).success,
                "rejects a nonzero mark count with a null mark pointer");
    ok &= check(!shadow.processBlock(inputPointers, 2, discontinuousStart + blockSize,
                                     shadow.maximumBlockSamples + 1, nullptr, 0,
                                     static_cast<float>(period)).success,
                "rejects blocks larger than its prepared fixed capacity");
    ok &= check(shadow.stats().failedBlocks == 2,
                "counts malformed or out-of-capacity blocks");


    // Reuse the private shadow engine for a stronger callback/rate stress pass.
    // Marks come from a deterministic, harmonic-rich 220 Hz signal with gentle
    // 5 Hz vibrato. Callback sizes intentionally vary to expose hidden
    // assumptions about fixed DAW block sizes.
    constexpr std::array<double, 4> stressSampleRates {
        44100.0, 48000.0, 96000.0, 192000.0
    };
    constexpr std::array<int, 5> callbackSizes { 64, 127, 256, 511, 1024 };
    constexpr std::array<float, 2> stressHarmonics { 0.14f, 0.09f };
    std::array<float, 1024> stressLeft {};
    std::array<float, 1024> stressRight {};
    const float* stressInputs[2] { stressLeft.data(), stressRight.data() };
    std::array<double, 64> stressMarks {};
    std::size_t stressRatesWithCoverage = 0;
    std::size_t stressTotalBlocks = 0;
    std::size_t stressTotalRenderedGrains = 0;
    std::size_t stressHeapAllocations = 0;

    for (const double rate : stressSampleRates) {
        constexpr std::uint32_t analysisLookAhead = 512;
        constexpr std::uint32_t grainHalfWindow = 1024;
        const auto futureMarkSupport = static_cast<std::uint32_t>(
            std::ceil((rate / spirit::PsolaGrainScheduler::minimumSupportedFundamentalHz)
                      * 0.55));
        const auto minimumLatency = spirit::PsolaGrainScheduler::requiredLatencySamples(
            analysisLookAhead, grainHalfWindow, futureMarkSupport);
        const auto latency = minimumLatency + 256u;

        ok &= check(shadow.prepare(rate, 2, latency, analysisLookAhead,
                                   static_cast<float>(grainHalfWindow)),
                    "prepares PSOLA shadow at each supported host sample rate");
        if (!shadow.isPrepared())
            continue;

        const auto totalSamples = static_cast<std::uint64_t>(rate * 0.45);
        std::uint64_t blockStart = 0;
        std::size_t blockOrdinal = 0;
        std::uint64_t blockCount = 0;
        std::size_t renderedGrains = 0;
        double phaseCycles = 0.37;
        double nextCycle = 1.0;
        double maximumBlockCoverage = 0.0;

        while (blockStart < totalSamples) {
            const int requestedBlock = callbackSizes[blockOrdinal % callbackSizes.size()];
            const int samples = static_cast<int>(std::min<std::uint64_t>(
                static_cast<std::uint64_t>(requestedBlock), totalSamples - blockStart));
            std::size_t markCount = 0;

            for (int i = 0; i < samples; ++i) {
                const auto absoluteSample = blockStart + static_cast<std::uint64_t>(i);
                const double timeSeconds = static_cast<double>(absoluteSample) / rate;
                const double vibratoSemitones =
                    0.18 * std::sin(2.0 * pi * 5.0 * timeSeconds);
                const double instantaneousHz =
                    220.0 * std::pow(2.0, vibratoSemitones / 12.0);
                const double phase = 2.0 * pi * phaseCycles;

                stressLeft[static_cast<std::size_t>(i)] = static_cast<float>(
                    0.48 * std::sin(phase)
                    + stressHarmonics[0] * std::sin(2.0 * phase)
                    + stressHarmonics[1] * std::sin(3.0 * phase));
                stressRight[static_cast<std::size_t>(i)] = static_cast<float>(
                    0.31 * std::sin(phase + 0.19)
                    + 0.08 * std::sin(2.0 * phase + 0.38));

                const double phaseIncrement = instantaneousHz / rate;
                if (phaseCycles < nextCycle
                    && phaseCycles + phaseIncrement >= nextCycle) {
                    if (markCount < stressMarks.size()) {
                        stressMarks[markCount++] = static_cast<double>(absoluteSample)
                            + (nextCycle - phaseCycles) / phaseIncrement;
                    } else {
                        ok &= check(false, "stress mark buffer remains within its fixed capacity");
                    }
                    nextCycle += 1.0;
                }
                phaseCycles += phaseIncrement;
            }

            trackedHeapAllocationCount.store(0, std::memory_order_relaxed);
            trackHeapAllocations.store(true, std::memory_order_relaxed);
            const auto report = shadow.processBlock(
                stressInputs, 2, blockStart, samples,
                stressMarks.data(), markCount, static_cast<float>(rate / 220.0));
            trackHeapAllocations.store(false, std::memory_order_relaxed);
            stressHeapAllocations += trackedHeapAllocationCount.load(
                std::memory_order_relaxed);
            ok &= check(report.success,
                        "variable-size callback is accepted at every host rate");
            ok &= check(report.outputStartSample == blockStart
                            && report.outputSamples == samples,
                        "variable callback preserves the absolute output timeline");
            ok &= check(std::isfinite(report.coverageFraction)
                            && std::isfinite(report.meanCoverage)
                            && std::isfinite(report.outputRms)
                            && std::isfinite(report.outputPeak),
                        "stress metrics remain finite across callback sizes");

            const float* outLeft = shadow.outputChannel(0);
            const float* outRight = shadow.outputChannel(1);
            const float* outCoverage = shadow.coverage();
            ok &= check(outLeft != nullptr && outRight != nullptr && outCoverage != nullptr,
                        "stress pass exposes prepared stereo output and coverage");
            if (outLeft != nullptr && outRight != nullptr && outCoverage != nullptr) {
                for (int i = 0; i < samples; ++i) {
                    ok &= check(std::isfinite(outLeft[i]) && std::isfinite(outRight[i])
                                    && std::isfinite(outCoverage[i]),
                                "stress output remains finite sample by sample");
                }
            }

            maximumBlockCoverage = std::max(
                maximumBlockCoverage, static_cast<double>(report.coverageFraction));
            renderedGrains += report.renderedGrains;
            ++blockCount;
            ++stressTotalBlocks;
            blockStart += static_cast<std::uint64_t>(samples);
            ++blockOrdinal;
        }

        ok &= check(shadow.stats().processedBlocks == blockCount
                        && shadow.stats().failedBlocks == 0,
                    "all variable-size blocks complete without engine failures");
        ok &= check(shadow.stats().timelineDiscontinuities == 0,
                    "ordinary callback-size changes do not reset the sample timeline");
        ok &= check(renderedGrains > 0 && shadow.stats().coveredOutputSamples > 0,
                    "voiced stress signal produces rendered grains and delayed coverage");
        ok &= check(maximumBlockCoverage > 0.25,
                    "stress render reaches meaningful overlap coverage");
        ok &= check(shadow.stats().nonFiniteInputSamples == 0
                        && shadow.stats().nonFiniteOutputSamples == 0,
                    "finite stress input stays finite through the renderer");
        ok &= check(shadow.reportedShadowLatencySamples() == latency
                        && shadow.outputLookAheadSamples() == grainHalfWindow,
                    "reported shadow latency matches its prepared host-rate budget");

        if (shadow.stats().coveredOutputSamples > 0)
            ++stressRatesWithCoverage;
        stressTotalRenderedGrains += renderedGrains;
    }

    ok &= check(stressRatesWithCoverage == stressSampleRates.size(),
                "all four host sample rates produce valid PSOLA coverage");
    ok &= check(stressTotalBlocks > 300 && stressTotalRenderedGrains > 100,
                "stress pass exercises hundreds of variable callbacks and grains");
    ok &= check(stressHeapAllocations == 0,
                "PSOLA shadow processBlock performs no C++ heap allocations");

    if (!ok)
        return 1;
    std::cout << "SPIRIT TUNE PSOLA shadow engine tests passed\n";
    return 0;
}
