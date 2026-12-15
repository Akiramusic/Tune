#include "../Source/PsolaShadowEngine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>

namespace {
constexpr double pi = 3.1415926535897932384626433832795;

bool check(bool condition, const char* message) {
    if (!condition)
        std::cerr << "FAILED: " << message << '\n';
    return condition;
}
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

    if (!ok)
        return 1;
    std::cout << "SPIRIT TUNE PSOLA shadow engine tests passed\n";
    return 0;
}
