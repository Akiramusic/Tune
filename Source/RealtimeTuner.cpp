#include "RealtimeTuner.h"

#include <algorithm>
#include <cmath>

namespace spirit
{
void RealtimeTuner::prepare(double sampleRate, int maximumBlockSize, int channels)
{
    sampleRateHz = std::max(8000.0, sampleRate);
    decimationFactor = std::max(1, static_cast<int>(std::ceil(sampleRateHz / 24000.0)));
    analysisRateHz = sampleRateHz / static_cast<double>(decimationFactor);
    channelCount = juce::jlimit(1, maximumChannels, channels);
    preparedBlockSize = std::max(8192, maximumBlockSize);

    shifterInput.setSize(channelCount, preparedBlockSize, false, true, true);
    shifterOutput.setSize(channelCount, preparedBlockSize, false, true, true);

    // A compact 1024-sample analysis window and 256-sample hop balance vocal clarity,
    // transient response, and CPU. Split computation smooths real-time load.
    shifter.configure(channelCount, 2048, 256, true);
    reset();
}

void RealtimeTuner::reset() noexcept
{
    analysisRing.fill(0.0f);
    analysisFrame.fill(0.0f);
    analysisWritePosition = 0;
    samplesUntilAnalysis = analysisInterval;
    samplesSinceVoice = 0;
    decimationCounter = 0;
    decimationAccumulator = 0.0f;
    sustainedNoteSamples = 0;
    analysisReady = false;
    hasTarget = false;
    latestPitch = {};
    targetCorrection = 0.0f;
    smoothedCorrection = 0.0f;
    smoothedFormantSemitones = 0.0f;
    activeTargetNote = -1.0f;
    shifter.reset();
}

void RealtimeTuner::analyseLatestFrame(int key, int scale, float flexTune, float tracking,
                                       float minimumHz, float maximumHz) noexcept
{
    // The ring is copied oldest-to-newest into a contiguous analysis frame.
    for (std::size_t i = 0; i < analysisFrame.size(); ++i)
        analysisFrame[i] = analysisRing[(static_cast<std::size_t>(analysisWritePosition) + i)
                                         % analysisRing.size()];

    latestPitch = detector.analyse(analysisFrame.data(), analysisFrame.size(),
                                   analysisRateHz, key, scale, flexTune, tracking, minimumHz, maximumHz);
    if (latestPitch.voiced)
    {
        samplesSinceVoice = 0;
        const float newTarget = latestPitch.targetMidiNote;
        if (activeTargetNote >= 0.0f && std::abs(newTarget - activeTargetNote) < 0.35f)
            sustainedNoteSamples += analysisInterval;
        else
            sustainedNoteSamples = 0;

        activeTargetNote = newTarget;
        targetCorrection = latestPitch.correctionSemitones;
        hasTarget = true;
    }
    else
    {
        // Hold the last stable correction briefly through consonants and breath gaps.
        if (hasTarget && samplesSinceVoice > static_cast<int>(sampleRateHz * 0.08))
        {
            targetCorrection = 0.0f;
            activeTargetNote = -1.0f;
            sustainedNoteSamples = 0;
            hasTarget = false;
        }
    }
}

void RealtimeTuner::process(juce::AudioBuffer<float>& audio,
                            int key, int scale,
                            float retuneSpeedMs, float humanize, float flexTune,
                            float vibratoPreserve, float tracking, int inputType, float formantSemitones,
                            bool hardTuneMode) noexcept
{
    constexpr int processingChunkSize = 256;
    const int samples = audio.getNumSamples();
    const int channels = std::min(channelCount, audio.getNumChannels());
    if (samples <= 0 || channels <= 0 || samples > preparedBlockSize)
        return;

    // Process in short chunks so a newly detected note never changes the
    // transposition retroactively across an entire large host block.
    for (int offset = 0; offset < samples; offset += processingChunkSize)
    {
        const int chunkSamples = std::min(processingChunkSize, samples - offset);
        const float* left = audio.getReadPointer(0, offset);
        const float* right = channels > 1 ? audio.getReadPointer(1, offset) : left;

        // Analyse the original vocal before pitch shifting. Analysis cadence is
        // fixed in the decimated domain, independent of host block size.
        for (int i = 0; i < chunkSamples; ++i)
        {
            const float mono = 0.5f * (left[i] + right[i]);
            decimationAccumulator += mono;
            ++decimationCounter;
            ++samplesSinceVoice;

            if (decimationCounter >= decimationFactor)
            {
                const float decimatedSample = decimationAccumulator
                                            / static_cast<float>(decimationFactor);
                analysisRing[static_cast<std::size_t>(analysisWritePosition)] = decimatedSample;
                analysisWritePosition = (analysisWritePosition + 1)
                                      % static_cast<int>(analysisRing.size());
                decimationCounter = 0;
                decimationAccumulator = 0.0f;

                if (analysisWritePosition == 0)
                    analysisReady = true;

                --samplesUntilAnalysis;
                if (samplesUntilAnalysis <= 0)
                {
                    if (analysisReady)
                    {
                        float minimumHz = 55.0f;
                        float maximumHz = 1200.0f;
                        switch (inputType)
                        {
                            case 0: minimumHz = 150.0f; maximumHz = 1200.0f; break; // Soprano
                            case 1: minimumHz = 90.0f;  maximumHz = 800.0f;  break; // Alto/Tenor
                            case 2: minimumHz = 55.0f;  maximumHz = 450.0f;  break; // Low male
                            default: break; // Instrument / full range
                        }
                        analyseLatestFrame(key, scale, flexTune, tracking, minimumHz, maximumHz);
                    }
                    samplesUntilAnalysis = analysisInterval;
                }
            }
        }

        const float humanizeMs = sustainedNoteSamples > static_cast<int>(analysisRateHz * 0.25)
            ? std::clamp(humanize, 0.0f, 100.0f) * 0.8f : 0.0f;
        const float vibratoSmoothingMs = std::clamp(vibratoPreserve, 0.0f, 100.0f) * 0.35f;
        const float effectiveRetuneMs = hardTuneMode ? 0.0f
            : std::clamp(retuneSpeedMs, 0.0f, 100.0f) + humanizeMs + vibratoSmoothingMs;

        if (effectiveRetuneMs <= 0.01f)
        {
            smoothedCorrection = targetCorrection;
        }
        else
        {
            const float timeConstant = effectiveRetuneMs * 0.001f;
            const float coefficient = std::exp(-static_cast<float>(chunkSamples)
                                               / (static_cast<float>(sampleRateHz) * timeConstant));
            smoothedCorrection = targetCorrection
                               + coefficient * (smoothedCorrection - targetCorrection);
        }

        shifter.setTransposeSemitones(smoothedCorrection);

        const float formantCoefficient = std::exp(-static_cast<float>(chunkSamples)
                                                   / (static_cast<float>(sampleRateHz) * 0.02f));
        const float clampedFormant = std::clamp(formantSemitones, -12.0f, 12.0f);
        smoothedFormantSemitones = clampedFormant
                                 + formantCoefficient * (smoothedFormantSemitones - clampedFormant);
        if (latestPitch.voiced && latestPitch.frequencyHz > 0.0f)
            shifter.setFormantBase(latestPitch.frequencyHz / static_cast<float>(sampleRateHz));
        shifter.setFormantFactor(std::pow(2.0f, smoothedFormantSemitones / 12.0f));

        for (int channel = 0; channel < channels; ++channel)
        {
            auto* in = shifterInput.getWritePointer(channel);
            auto* out = shifterOutput.getWritePointer(channel);
            const auto* source = audio.getReadPointer(channel, offset);
            juce::FloatVectorOperations::copy(in, source, chunkSamples);
            inputPointers[static_cast<std::size_t>(channel)] = in;
            outputPointers[static_cast<std::size_t>(channel)] = out;
        }

        shifter.process(inputPointers.data(), chunkSamples, outputPointers.data(), chunkSamples);

        for (int channel = 0; channel < channels; ++channel)
            audio.copyFrom(channel, offset, shifterOutput, channel, 0, chunkSamples);
    }
}

int RealtimeTuner::getLatencySamples() const noexcept
{
    return shifter.inputLatency() + shifter.outputLatency();
}
}
