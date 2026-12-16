#pragma once

#include "PsolaGrainScheduler.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace spirit {

struct PsolaGrainRendererStats {
    std::uint64_t inputBlocks = 0;
    std::uint64_t outputBlocks = 0;
    std::uint64_t renderedGrains = 0;
    std::uint64_t rejectedGrains = 0;
    std::uint64_t unavailableSourceGrains = 0;
    std::uint64_t lateGrains = 0;
    std::uint64_t futureOverflowGrains = 0;
    std::uint64_t nonFiniteInputSamples = 0;
    std::uint64_t timelineDiscontinuities = 0;
};

// Fixed-memory, allocation-free TD-PSOLA grain renderer.
// The caller pushes each input block, schedules grain centres sufficiently far
// ahead, renders the events, and then reads the current output block. This class
// deliberately does not mix dry audio or participate in the active tuner path.
class PsolaGrainRenderer final {
public:
    static constexpr std::size_t ringCapacity = 65536;
    static constexpr std::size_t maximumChannels = 2;
    static constexpr float maximumSupportedHalfWindowSamples = 16384.0f;

    bool prepare(double sampleRate, int channels,
                 float maximumHalfWindowSamples) noexcept {
        if (!std::isfinite(sampleRate) || sampleRate < 8000.0 || sampleRate > 384000.0
            || channels < 1 || channels > static_cast<int>(maximumChannels)
            || !std::isfinite(maximumHalfWindowSamples)
            || maximumHalfWindowSamples < 4.0f
            || maximumHalfWindowSamples > maximumSupportedHalfWindowSamples
            || 2.0f * maximumHalfWindowSamples + 8.0f
                >= static_cast<float>(ringCapacity))
            return false;

        sampleRate_ = sampleRate;
        channelCount_ = channels;
        maximumHalfWindowSamples_ = maximumHalfWindowSamples;
        constexpr double pi = 3.1415926535897932384626433832795;
        for (std::size_t i = 0; i < windowTable_.size(); ++i) {
            const double phase = static_cast<double>(i)
                / static_cast<double>(windowTable_.size() - 1);
            windowTable_[i] = static_cast<float>(
                0.5 * (1.0 + std::cos(pi * (2.0 * phase - 1.0))));
        }
        prepared_ = true;
        reset();
        return true;
    }

    void reset() noexcept {
        invalidateTimeline();
        stats_ = {};
    }

    bool pushInputBlock(const float* const* input, int channels,
                        std::uint64_t blockStart, int blockSamples) noexcept {
        if (!prepared_ || input == nullptr || channels < 1 || blockSamples <= 0
            || static_cast<std::size_t>(blockSamples) >= ringCapacity
            || static_cast<std::uint64_t>(blockSamples)
                > std::numeric_limits<std::uint64_t>::max() - blockStart)
            return false;

        const int suppliedChannels = std::min(channels, channelCount_);
        for (int channel = 0; channel < suppliedChannels; ++channel)
            if (input[channel] == nullptr)
                return false;

        if (hasInputClock_ && blockStart != expectedInputSample_) {
            ++stats_.timelineDiscontinuities;
            invalidateTimeline();
        }

        if (!hasOutputClock_) {
            outputReadCursor_ = blockStart;
            hasOutputClock_ = true;
        }

        for (int i = 0; i < blockSamples; ++i) {
            const std::uint64_t absoluteSample = blockStart + static_cast<std::uint64_t>(i);
            auto& slot = inputRing_[static_cast<std::size_t>(absoluteSample % ringCapacity)];
            slot.sampleTag = absoluteSample;
            slot.generation = generation_;
            for (int channel = 0; channel < channelCount_; ++channel) {
                float value = channel < suppliedChannels ? input[channel][i] : 0.0f;
                if (!std::isfinite(value)) {
                    value = 0.0f;
                    ++stats_.nonFiniteInputSamples;
                }
                slot.samples[static_cast<std::size_t>(channel)] = value;
            }
        }

        expectedInputSample_ = blockStart + static_cast<std::uint64_t>(blockSamples);
        inputWriteEnd_ = expectedInputSample_;
        hasInputClock_ = true;
        ++stats_.inputBlocks;
        return true;
    }

    bool renderGrain(const PsolaGrainEvent& event) noexcept {
        if (!prepared_ || !hasInputClock_ || !hasOutputClock_
            || !std::isfinite(event.sourceMarkSample)
            || !std::isfinite(event.outputMarkSample)
            || !std::isfinite(event.sourcePeriodSamples)
            || !std::isfinite(event.synthesisPeriodSamples)
            || event.sourceMarkSample < 2.0
            || event.outputMarkSample < 0.0
            || event.sourcePeriodSamples <= 0.0f
            || event.synthesisPeriodSamples <= 0.0f) {
            ++stats_.rejectedGrains;
            return false;
        }

        // TD-PSOLA uses separate left/right support. Each side is bounded by
        // the smaller adjacent source period and the local synthesis period,
        // avoiding a symmetric average that can smear skipped/repeated cycles.
        const double sourcePeriodBefore = event.sourcePeriodBeforeSamples > 0.0f
            ? event.sourcePeriodBeforeSamples : event.sourcePeriodSamples;
        const double sourcePeriodAfter = event.sourcePeriodAfterSamples > 0.0f
            ? event.sourcePeriodAfterSamples : event.sourcePeriodSamples;
        const double synthesisPeriodBefore = event.synthesisPeriodBeforeSamples > 0.0f
            ? event.synthesisPeriodBeforeSamples : event.synthesisPeriodSamples;
        const double synthesisPeriodAfter = event.synthesisPeriodAfterSamples > 0.0f
            ? event.synthesisPeriodAfterSamples : event.synthesisPeriodSamples;
        const double leftHalfWindow = std::min(sourcePeriodBefore, synthesisPeriodBefore);
        const double rightHalfWindow = std::min(sourcePeriodAfter, synthesisPeriodAfter);
        if (!std::isfinite(leftHalfWindow) || !std::isfinite(rightHalfWindow)
            || leftHalfWindow < 4.0 || rightHalfWindow < 4.0
            || leftHalfWindow > maximumHalfWindowSamples_
            || rightHalfWindow > maximumHalfWindowSamples_) {
            ++stats_.rejectedGrains;
            return false;
        }

        const double sourceFirst = event.sourceMarkSample - leftHalfWindow;
        const double sourceLast = event.sourceMarkSample + rightHalfWindow;
        if (sourceFirst < 2.0
            || sourceLast + 2.0 >= static_cast<double>(inputWriteEnd_)) {
            ++stats_.unavailableSourceGrains;
            return false;
        }

        const auto oldestAvailable = inputWriteEnd_ > ringCapacity
            ? inputWriteEnd_ - ringCapacity : 0u;
        const auto requiredSourceFirst = static_cast<std::uint64_t>(
            std::floor(sourceFirst)) - 1u;
        const auto requiredSourceLast = static_cast<std::uint64_t>(
            std::floor(sourceLast)) + 2u;
        if (requiredSourceFirst < oldestAvailable
            || !hasInputSample(requiredSourceFirst)
            || !hasInputSample(requiredSourceLast)) {
            ++stats_.unavailableSourceGrains;
            return false;
        }

        const double destinationFirst = std::ceil(event.outputMarkSample - leftHalfWindow);
        const double destinationLast = std::floor(event.outputMarkSample + rightHalfWindow);
        if (destinationFirst < static_cast<double>(outputReadCursor_)) {
            ++stats_.lateGrains;
            return false;
        }
        if (destinationLast >= static_cast<double>(outputReadCursor_)
                + static_cast<double>(ringCapacity - 4u)
            || destinationLast < destinationFirst
            || destinationLast > static_cast<double>(
                std::numeric_limits<std::int64_t>::max() - 4)) {
            ++stats_.futureOverflowGrains;
            return false;
        }

        const auto firstSample = static_cast<std::uint64_t>(destinationFirst);
        const auto lastSample = static_cast<std::uint64_t>(destinationLast);
        for (std::uint64_t destination = firstSample; destination <= lastSample; ++destination) {
            const double offset = static_cast<double>(destination) - event.outputMarkSample;
            const double activeHalfWindow = offset < 0.0
                ? leftHalfWindow : rightHalfWindow;
            const double normalized = offset / activeHalfWindow;
            if (std::abs(normalized) >= 1.0)
                continue;

            const float window = windowAt(static_cast<float>(normalized));
            if (window <= 1.0e-7f)
                continue;

            const double sourcePosition = event.sourceMarkSample + offset;
            std::array<float, maximumChannels> grainSamples {};
            for (int channel = 0; channel < channelCount_; ++channel) {
                if (!readCubic(channel, sourcePosition,
                               grainSamples[static_cast<std::size_t>(channel)])) {
                    // Endpoint validation above guarantees this for a contiguous
                    // input stream. Keep the failure path defensive and bounded.
                    ++stats_.unavailableSourceGrains;
                    return false;
                }
            }

            auto& output = outputRing_[static_cast<std::size_t>(destination % ringCapacity)];
            if (output.generation != generation_ || output.sampleTag != destination) {
                output.sampleTag = destination;
                output.generation = generation_;
                output.weight = 0.0f;
                output.samples.fill(0.0f);
            }
            for (int channel = 0; channel < channelCount_; ++channel)
                output.samples[static_cast<std::size_t>(channel)] +=
                    grainSamples[static_cast<std::size_t>(channel)] * window;
            output.weight += window;
        }

        ++stats_.renderedGrains;
        return true;
    }

    bool renderGrains(const PsolaGrainEvent* events, std::size_t eventCount) noexcept {
        if (!prepared_ || (events == nullptr && eventCount != 0))
            return false;
        bool allRendered = true;
        for (std::size_t i = 0; i < eventCount; ++i)
            allRendered = renderGrain(events[i]) && allRendered;
        return allRendered;
    }

    bool renderOutputBlock(std::uint64_t blockStart, int blockSamples,
                           float* const* output, int outputChannels,
                           float* coverage = nullptr) noexcept {
        if (!prepared_ || output == nullptr || blockSamples <= 0
            || static_cast<std::size_t>(blockSamples) >= ringCapacity
            || blockStart != outputReadCursor_
            || outputChannels < 1
            || static_cast<std::uint64_t>(blockSamples)
                > std::numeric_limits<std::uint64_t>::max() - blockStart)
            return false;

        const int channels = std::min(outputChannels, channelCount_);
        for (int channel = 0; channel < channels; ++channel)
            if (output[channel] == nullptr)
                return false;

        for (int i = 0; i < blockSamples; ++i) {
            const auto absoluteSample = blockStart + static_cast<std::uint64_t>(i);
            auto& slot = outputRing_[static_cast<std::size_t>(absoluteSample % ringCapacity)];
            const bool available = slot.generation == generation_
                && slot.sampleTag == absoluteSample && slot.weight > minimumWeight;
            if (coverage != nullptr)
                coverage[i] = available ? std::clamp(slot.weight, 0.0f, 1.0f) : 0.0f;

            for (int channel = 0; channel < channels; ++channel) {
                output[channel][i] = available
                    ? slot.samples[static_cast<std::size_t>(channel)] / slot.weight
                    : 0.0f;
            }
            for (int channel = channels; channel < outputChannels; ++channel)
                if (output[channel] != nullptr)
                    output[channel][i] = 0.0f;

            if (slot.generation == generation_ && slot.sampleTag == absoluteSample) {
                slot.generation = 0;
                slot.sampleTag = invalidSample;
                slot.weight = 0.0f;
            }
        }

        outputReadCursor_ += static_cast<std::uint64_t>(blockSamples);
        ++stats_.outputBlocks;
        return true;
    }

    bool isPrepared() const noexcept { return prepared_; }
    double sampleRate() const noexcept { return sampleRate_; }
    int channels() const noexcept { return channelCount_; }
    std::uint64_t outputReadCursor() const noexcept { return outputReadCursor_; }
    std::uint64_t inputWriteEnd() const noexcept { return inputWriteEnd_; }
    const PsolaGrainRendererStats& stats() const noexcept { return stats_; }

private:
    static constexpr std::uint64_t invalidSample =
        std::numeric_limits<std::uint64_t>::max();
    static constexpr float minimumWeight = 1.0e-6f;
    static constexpr std::size_t windowTableSize = 2049;

    float windowAt(float normalizedPosition) const noexcept {
        const float position = std::clamp(normalizedPosition, -1.0f, 1.0f);
        const float tablePosition = (position + 1.0f) * 0.5f
            * static_cast<float>(windowTableSize - 1);
        const auto index = static_cast<std::size_t>(tablePosition);
        if (index >= windowTableSize - 1)
            return windowTable_[windowTableSize - 1];
        const float fraction = tablePosition - static_cast<float>(index);
        const float first = windowTable_[index];
        return first + fraction * (windowTable_[index + 1] - first);
    }

    struct InputSlot {
        std::uint64_t sampleTag = invalidSample;
        std::uint32_t generation = 0;
        std::array<float, maximumChannels> samples {};
    };
    struct OutputSlot {
        std::uint64_t sampleTag = invalidSample;
        std::uint32_t generation = 0;
        std::array<float, maximumChannels> samples {};
        float weight = 0.0f;
    };

    void invalidateTimeline() noexcept {
        ++generation_;
        if (generation_ == 0) {
            generation_ = 1;
            for (auto& slot : inputRing_)
                slot.generation = 0;
            for (auto& slot : outputRing_)
                slot.generation = 0;
        }
        inputWriteEnd_ = 0;
        expectedInputSample_ = 0;
        outputReadCursor_ = 0;
        hasInputClock_ = false;
        hasOutputClock_ = false;
    }

    bool hasInputSample(std::uint64_t absoluteSample) const noexcept {
        const auto& slot = inputRing_[static_cast<std::size_t>(absoluteSample % ringCapacity)];
        return slot.generation == generation_ && slot.sampleTag == absoluteSample;
    }

    bool readCubic(int channel, double position, float& value) const noexcept {
        if (inputWriteEnd_ < 4u || !std::isfinite(position) || position < 1.0
            || position >= static_cast<double>(inputWriteEnd_ - 2u))
            return false;
        const double baseDouble = std::floor(position);
        if (baseDouble < 1.0
            || baseDouble > static_cast<double>(
                std::numeric_limits<std::int64_t>::max() - 3))
            return false;

        const auto base = static_cast<std::uint64_t>(baseDouble);
        const float fraction = static_cast<float>(position - baseDouble);
        std::array<float, 4> s {};
        for (int tap = -1; tap <= 2; ++tap) {
            const auto absolute = static_cast<std::uint64_t>(
                static_cast<std::int64_t>(base) + tap);
            if (!hasInputSample(absolute))
                return false;
            s[static_cast<std::size_t>(tap + 1)] =
                inputRing_[static_cast<std::size_t>(absolute % ringCapacity)]
                    .samples[static_cast<std::size_t>(channel)];
        }

        const float c0 = s[1];
        const float c1 = 0.5f * (s[2] - s[0]);
        const float c2 = s[0] - 2.5f * s[1] + 2.0f * s[2] - 0.5f * s[3];
        const float c3 = 0.5f * (s[3] - s[0]) + 1.5f * (s[1] - s[2]);
        value = ((c3 * fraction + c2) * fraction + c1) * fraction + c0;
        return std::isfinite(value);
    }

    double sampleRate_ = 44100.0;
    int channelCount_ = 1;
    float maximumHalfWindowSamples_ = 0.0f;
    bool prepared_ = false;

    std::array<float, windowTableSize> windowTable_ {};
    std::array<InputSlot, ringCapacity> inputRing_ {};
    std::array<OutputSlot, ringCapacity> outputRing_ {};
    std::uint32_t generation_ = 1;
    std::uint64_t inputWriteEnd_ = 0;
    std::uint64_t expectedInputSample_ = 0;
    std::uint64_t outputReadCursor_ = 0;
    bool hasInputClock_ = false;
    bool hasOutputClock_ = false;
    PsolaGrainRendererStats stats_ {};
};

} // namespace spirit
