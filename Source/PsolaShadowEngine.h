#pragma once

#include "PsolaGrainRenderer.h"
#include "PsolaGrainScheduler.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace spirit {

struct PsolaShadowStats {
    std::uint64_t processedBlocks = 0;
    std::uint64_t failedBlocks = 0;
    std::uint64_t timelineDiscontinuities = 0;
    std::uint64_t explicitResets = 0;
    std::uint64_t acceptedMarks = 0;
    std::uint64_t rejectedMarks = 0;
    std::uint64_t scheduledGrains = 0;
    std::uint64_t renderedGrains = 0;
    std::uint64_t rejectedGrains = 0;
    std::uint64_t unavailableSourceGrains = 0;
    std::uint64_t lateGrains = 0;
    std::uint64_t uncoveredOutputSamples = 0;
    std::uint64_t coveredOutputSamples = 0;
    std::uint64_t nonFiniteInputSamples = 0;
    std::uint64_t nonFiniteOutputSamples = 0;
    std::uint64_t measuredProcessingNanoseconds = 0;
    std::uint64_t maximumBlockProcessingNanoseconds = 0;
    double maximumBlockCpuPercent = 0.0;
};

struct PsolaShadowBlockReport {
    bool success = false;
    bool timelineReset = false;
    bool allScheduledGrainsRendered = true;
    std::size_t acceptedMarks = 0;
    std::size_t rejectedMarks = 0;
    std::size_t scheduledGrains = 0;
    std::size_t renderedGrains = 0;
    std::size_t rejectedGrains = 0;
    float coverageFraction = 0.0f;
    float meanCoverage = 0.0f;
    float outputRms = 0.0f;
    float outputPeak = 0.0f;
    double processingMicroseconds = 0.0;
    double blockCpuPercent = 0.0;
    std::uint64_t outputStartSample = 0;
    int outputSamples = 0;
};

// A non-audible PSOLA evaluation path. It receives a copy of the same input
// block and absolute pitch marks, renders into private scratch buffers, and
// exposes diagnostics/output only to its caller. It never writes to the host's
// audio buffer and never mixes with Signalsmith.
//
// All buffers are fixed-capacity and prepared off the audio thread. The caller
// must keep this class opt-in: its CPU cost is deliberately profiled, not
// silently added to the production callback.
class PsolaShadowEngine final {
public:
    static constexpr int maximumBlockSamples = 4096;
    static constexpr std::size_t maximumEventsPerBlock = 2048;
    static constexpr std::size_t maximumChannels = 2;

    bool prepare(double sampleRate,
                 int channels,
                 std::uint32_t rendererLatencySamples,
                 std::uint32_t analysisLookAheadSamples,
                 float maximumGrainHalfWindowSamples) noexcept {
        prepared_ = false;
        if (!std::isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0
            || channels < 1 || channels > static_cast<int>(maximumChannels)
            || rendererLatencySamples == 0
            || !std::isfinite(maximumGrainHalfWindowSamples)
            || maximumGrainHalfWindowSamples < 4.0f
            || maximumGrainHalfWindowSamples
                > PsolaGrainRenderer::maximumSupportedHalfWindowSamples)
            return false;

        const auto halfWindowCeil = static_cast<std::uint32_t>(
            std::ceil(maximumGrainHalfWindowSamples));
        if (!scheduler_.prepare(sampleRate, rendererLatencySamples)
            || !scheduler_.hasSufficientLatency(
                analysisLookAheadSamples, halfWindowCeil)
            || !renderer_.prepare(sampleRate, channels, maximumGrainHalfWindowSamples))
            return false;

        sampleRate_ = sampleRate;
        channelCount_ = channels;
        rendererLatencySamples_ = rendererLatencySamples;
        outputLookAheadSamples_ = halfWindowCeil;
        expectedInputSample_ = 0;
        hasTimeline_ = false;
        prepared_ = true;
        stats_ = {};
        return true;
    }

    void reset() noexcept {
        scheduler_.reset();
        renderer_.reset();
        expectedInputSample_ = 0;
        hasTimeline_ = false;
        ++stats_.explicitResets;
    }

    // inputMarks are absolute host-sample positions from the accepted,
    // quality-gated pitch-mark adapter. Output goes into this object's private
    // buffers; it is never copied into the caller's input audio.
    PsolaShadowBlockReport processBlock(
        const float* const* input,
        int channels,
        std::uint64_t blockStart,
        int blockSamples,
        const double* inputMarks,
        std::size_t inputMarkCount,
        float targetSynthesisPeriodSamples) noexcept {
        PsolaShadowBlockReport report;
        report.outputStartSample = blockStart;
        report.outputSamples = blockSamples;

        if (!prepared_ || input == nullptr || channels < 1
            || blockSamples <= 0 || blockSamples > maximumBlockSamples
            || static_cast<std::uint64_t>(blockSamples)
                > std::numeric_limits<std::uint64_t>::max() - blockStart
            || inputMarkCount > maximumInputMarksPerBlock
            || (inputMarkCount > 0 && inputMarks == nullptr)
            || !std::isfinite(targetSynthesisPeriodSamples)
            || targetSynthesisPeriodSamples < scheduler_.minimumPeriodSamples()
            || targetSynthesisPeriodSamples > scheduler_.maximumPeriodSamples()) {
            ++stats_.failedBlocks;
            return report;
        }

        const int suppliedChannels = std::min(channels, channelCount_);
        for (int channel = 0; channel < suppliedChannels; ++channel) {
            if (input[channel] == nullptr) {
                ++stats_.failedBlocks;
                return report;
            }
        }

        const auto blockEnd = blockStart + static_cast<std::uint64_t>(blockSamples);
        if (hasTimeline_ && blockStart != expectedInputSample_) {
            // Do not let marks/grains from the old transport position survive a
            // host seek, loop or callback gap.
            scheduler_.reset();
            renderer_.reset();
            report.timelineReset = true;
            ++stats_.timelineDiscontinuities;
        }

        const auto startTime = std::chrono::steady_clock::now();
        const auto rendererBefore = renderer_.stats();
        if (!renderer_.pushInputBlock(input, suppliedChannels, blockStart, blockSamples)) {
            ++stats_.failedBlocks;
            return report;
        }

        for (std::size_t i = 0; i < inputMarkCount; ++i) {
            if (scheduler_.pushInputMark(inputMarks[i])) {
                ++report.acceptedMarks;
                ++stats_.acceptedMarks;
            } else {
                ++report.rejectedMarks;
                ++stats_.rejectedMarks;
            }
        }

        const std::size_t scheduledCount = scheduler_.scheduleBlock(
            blockStart, static_cast<std::size_t>(blockSamples),
            targetSynthesisPeriodSamples, events_.data(), events_.size(),
            outputLookAheadSamples_);
        report.scheduledGrains = scheduledCount;
        stats_.scheduledGrains += scheduledCount;

        report.allScheduledGrainsRendered =
            renderer_.renderGrains(events_.data(), scheduledCount);
        const auto rendererAfter = renderer_.stats();
        report.renderedGrains = static_cast<std::size_t>(
            rendererAfter.renderedGrains - rendererBefore.renderedGrains);
        report.rejectedGrains = static_cast<std::size_t>(
            rendererAfter.rejectedGrains - rendererBefore.rejectedGrains)
            + static_cast<std::size_t>(
                rendererAfter.unavailableSourceGrains
                - rendererBefore.unavailableSourceGrains)
            + static_cast<std::size_t>(
                rendererAfter.lateGrains - rendererBefore.lateGrains)
            + static_cast<std::size_t>(
                rendererAfter.futureOverflowGrains - rendererBefore.futureOverflowGrains);

        float* outputPointers[2] {
            shadowOutput_[0].data(),
            shadowOutput_[1].data()
        };
        if (!renderer_.renderOutputBlock(blockStart, blockSamples,
                                         outputPointers, channelCount_,
                                         coverage_.data())) {
            // Recover as a fresh shadow timeline. The audible plugin path is
            // untouched; this only prevents a broken diagnostic cursor from
            // poisoning all following shadow blocks.
            scheduler_.reset();
            renderer_.reset();
            hasTimeline_ = false;
            ++stats_.failedBlocks;
            return report;
        }

        double coverageSum = 0.0;
        double outputEnergy = 0.0;
        float outputPeak = 0.0f;
        for (int i = 0; i < blockSamples; ++i) {
            const float coverage = std::clamp(coverage_[static_cast<std::size_t>(i)], 0.0f, 1.0f);
            coverageSum += coverage;
            if (coverage >= minimumReportedCoverage)
                ++stats_.coveredOutputSamples;
            else
                ++stats_.uncoveredOutputSamples;

            for (int channel = 0; channel < channelCount_; ++channel) {
                const float sample = shadowOutput_[static_cast<std::size_t>(channel)]
                                                  [static_cast<std::size_t>(i)];
                if (!std::isfinite(sample)) {
                    ++stats_.nonFiniteOutputSamples;
                    continue;
                }
                outputEnergy += static_cast<double>(sample) * sample;
                outputPeak = std::max(outputPeak, std::abs(sample));
            }
        }

        const double sampleCount = static_cast<double>(blockSamples * channelCount_);
        report.coverageFraction = static_cast<float>(
            static_cast<double>(std::count_if(
                coverage_.begin(), coverage_.begin() + blockSamples,
                [](float value) { return value >= minimumReportedCoverage; }))
            / static_cast<double>(blockSamples));
        report.meanCoverage = static_cast<float>(
            coverageSum / static_cast<double>(blockSamples));
        report.outputRms = sampleCount > 0.0
            ? static_cast<float>(std::sqrt(outputEnergy / sampleCount)) : 0.0f;
        report.outputPeak = outputPeak;

        const auto elapsed = std::chrono::steady_clock::now() - startTime;
        const auto elapsedNs = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(elapsed).count());
        const auto blockDurationNs = static_cast<double>(blockSamples)
            / sampleRate_ * 1.0e9;
        report.processingMicroseconds = static_cast<double>(elapsedNs) * 0.001;
        report.blockCpuPercent = blockDurationNs > 0.0
            ? static_cast<double>(elapsedNs) / blockDurationNs * 100.0 : 0.0;

        expectedInputSample_ = blockEnd;
        hasTimeline_ = true;
        ++stats_.processedBlocks;
        stats_.renderedGrains += report.renderedGrains;
        stats_.rejectedGrains += report.rejectedGrains;
        stats_.measuredProcessingNanoseconds += elapsedNs;
        stats_.maximumBlockProcessingNanoseconds = std::max(
            stats_.maximumBlockProcessingNanoseconds, elapsedNs);
        stats_.maximumBlockCpuPercent = std::max(
            stats_.maximumBlockCpuPercent, report.blockCpuPercent);
        stats_.nonFiniteInputSamples += rendererAfter.nonFiniteInputSamples
            - rendererBefore.nonFiniteInputSamples;
        report.success = true;
        return report;
    }

    const float* outputChannel(int channel) const noexcept {
        if (!prepared_ || channel < 0 || channel >= channelCount_)
            return nullptr;
        return shadowOutput_[static_cast<std::size_t>(channel)].data();
    }

    const float* coverage() const noexcept {
        return prepared_ ? coverage_.data() : nullptr;
    }

    const PsolaShadowStats& stats() const noexcept { return stats_; }
    const PsolaGrainSchedulerStats& schedulerStats() const noexcept {
        return scheduler_.stats();
    }
    const PsolaGrainRendererStats& rendererStats() const noexcept {
        return renderer_.stats();
    }
    bool isPrepared() const noexcept { return prepared_; }
    std::uint32_t reportedShadowLatencySamples() const noexcept {
        return prepared_ ? rendererLatencySamples_ : 0u;
    }
    std::uint32_t outputLookAheadSamples() const noexcept {
        return outputLookAheadSamples_;
    }

private:
    static constexpr float minimumReportedCoverage = 0.50f;
    static constexpr std::size_t maximumInputMarksPerBlock = 64;

    double sampleRate_ = 44100.0;
    int channelCount_ = 1;
    std::uint32_t rendererLatencySamples_ = 0;
    std::uint32_t outputLookAheadSamples_ = 0;
    std::uint64_t expectedInputSample_ = 0;
    bool prepared_ = false;
    bool hasTimeline_ = false;
    PsolaGrainScheduler scheduler_;
    PsolaGrainRenderer renderer_;
    std::array<PsolaGrainEvent, maximumEventsPerBlock> events_ {};
    std::array<std::array<float, maximumBlockSamples>, maximumChannels> shadowOutput_ {};
    std::array<float, maximumBlockSamples> coverage_ {};
    PsolaShadowStats stats_ {};
};

} // namespace spirit
