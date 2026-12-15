#include "RealtimeTuner.h"
#include "TransportTimeline.h"
#include "PitchMotion.h"
#include "VocalTransientGuard.h"
#include "SignalsmithConfiguration.h"

#include <algorithm>
#include <cmath>

namespace spirit
{
void RealtimeTuner::prepare(double sampleRate, int /*maximumBlockSize*/, int channels)
{
    sampleRateHz = std::max(8000.0, sampleRate);
    transientGuard.prepare(sampleRateHz);
    decimationFactor = std::max(1, static_cast<int>(std::ceil(sampleRateHz / 24000.0)));
    analysisRateHz = sampleRateHz / static_cast<double>(decimationFactor);
    channelCount = juce::jlimit(1, maximumChannels, channels);
    psolaAnalysisClock.prepare(
        static_cast<std::uint32_t>(decimationFactor),
        decimationFactor > 1 ? static_cast<std::uint32_t>(antiAliasTaps / 2) : 0u);
    psolaGrainScheduler.prepare(sampleRateHz, 1u);
    psolaPitchMarkAdapter.reset();
    psolaPitchMarkTracker.prepare(
        analysisRateHz, static_cast<std::uint32_t>(decimationFactor),
        static_cast<std::uint32_t>(analysisInterval),
        static_cast<std::uint32_t>(analysisFrame.size()));
    psolaMarkQualityGate.prepare(
        analysisRateHz, static_cast<std::uint32_t>(decimationFactor),
        static_cast<std::uint32_t>(analysisInterval),
        static_cast<std::uint32_t>(analysisFrame.size()));

    // Windowed-sinc FIR low-pass before decimation. The cutoff is 90% of the
    // post-decimation Nyquist frequency; a Blackman window controls stop-band
    // ripple. Coefficients are prepared off the audio thread.
    antiAliasCoefficients.fill(0.0f);
    antiAliasHistory.fill(0.0f);
    antiAliasWritePosition = 0;
    if (decimationFactor > 1)
    {
        const double cutoff = 0.45 / static_cast<double>(decimationFactor);
        const double centre = static_cast<double>(antiAliasTaps - 1) * 0.5;
        double coefficientSum = 0.0;
        for (int tap = 0; tap < antiAliasTaps; ++tap)
        {
            const double x = static_cast<double>(tap) - centre;
            const double sinc = std::abs(x) < 1.0e-12
                ? 2.0 * cutoff
                : std::sin(2.0 * juce::MathConstants<double>::pi * cutoff * x)
                    / (juce::MathConstants<double>::pi * x);
            const double phase = 2.0 * juce::MathConstants<double>::pi * tap
                               / static_cast<double>(antiAliasTaps - 1);
            const double window = 0.42 - 0.5 * std::cos(phase) + 0.08 * std::cos(2.0 * phase);
            const double coefficient = sinc * window;
            antiAliasCoefficients[static_cast<std::size_t>(tap)] = static_cast<float>(coefficient);
            coefficientSum += coefficient;
        }
        if (std::abs(coefficientSum) > 1.0e-12)
            for (auto& coefficient : antiAliasCoefficients)
                coefficient = static_cast<float>(coefficient / coefficientSum);
    }

    // Only 256 samples are ever passed to the stretcher per call. Keeping the
    // scratch buffers fixed avoids reallocations and supports arbitrarily large
    // host blocks without silently bypassing the effect.
    shifterInput.setSize(channelCount, processingChunkSize, false, true, true);
    shifterOutput.setSize(channelCount, processingChunkSize, false, true, true);

    const auto shifterConfig = makeSignalsmithConfiguration(sampleRateHz);
    shifter.configure(channelCount,
                      shifterConfig.windowSamples,
                      shifterConfig.intervalSamples,
                      true);
    reset();
}

void RealtimeTuner::reset() noexcept
{
    analysisRing.fill(0.0f);
    analysisFrame.fill(0.0f);
    analysisWritePosition = 0;
    samplesUntilAnalysis = analysisInterval;
    samplesSinceVoice = 0;
    sampleClock = 0;
    hasHostClock = false;
    decimationCounter = 0;
    psolaAnalysisClock.reset();
    psolaGrainScheduler.reset();
    psolaPitchMarkAdapter.reset();
    psolaPitchMarkTracker.reset();
    psolaMarkQualityGate.reset();
    antiAliasHistory.fill(0.0f);
    antiAliasWritePosition = 0;
    channelEnergySmoothed.fill(0.0);
    analysisChannel = 0;
    sustainedNoteSamples = 0;
    analysisReady = false;
    hasTarget = false;
    latestPitch = {};
    targetCorrection = 0.0f;
    smoothedCorrection = 0.0f;
    smoothedFormantSemitones = 0.0f;
    activeTargetNote = -1.0f;
    pitchCentreMidi = -1.0f;
    vibratoDeviationHistory.fill(0.0f);
    vibratoHistoryWritePosition = 0;
    vibratoHistoryCount = 0;
    pitchMotionTracker.reset();
    portamentoProtectionTarget = 0.0f;
    smoothedPortamentoProtection = 0.0f;
    smoothedHumanizeMs = 0.0f;
    vocalVoicingTarget = 0.0f;
    smoothedVocalVoicing = 0.0f;
    transientGuard.reset();
    smoothedTransientProtection = 0.0f;
    shifter.reset();
}

void RealtimeTuner::resetPitchTracking() noexcept
{
    // A seek/loop can place unrelated audio next to the previous analysis
    // window. Clear detector history and correction state, but leave the
    // time-stretcher's delay line intact to avoid an unnecessary audio cut.
    analysisRing.fill(0.0f);
    analysisFrame.fill(0.0f);
    analysisWritePosition = 0;
    samplesUntilAnalysis = analysisInterval;
    samplesSinceVoice = 0;
    decimationCounter = 0;
    psolaAnalysisClock.reset();
    psolaGrainScheduler.reset();
    psolaPitchMarkAdapter.reset();
    psolaPitchMarkTracker.reset();
    psolaMarkQualityGate.reset();
    antiAliasHistory.fill(0.0f);
    antiAliasWritePosition = 0;
    channelEnergySmoothed.fill(0.0);
    analysisChannel = 0;
    analysisReady = false;
    hasTarget = false;
    latestPitch = {};
    targetCorrection = 0.0f;
    smoothedCorrection = 0.0f;
    activeTargetNote = -1.0f;
    pitchCentreMidi = -1.0f;
    sustainedNoteSamples = 0;
    vibratoDeviationHistory.fill(0.0f);
    vibratoHistoryWritePosition = 0;
    vibratoHistoryCount = 0;
    pitchMotionTracker.reset();
    portamentoProtectionTarget = 0.0f;
    smoothedPortamentoProtection = 0.0f;
    smoothedHumanizeMs = 0.0f;
    vocalVoicingTarget = 0.0f;
    smoothedVocalVoicing = 0.0f;
    transientGuard.reset();
    smoothedTransientProtection = 0.0f;
}

void RealtimeTuner::analyseLatestFrame(int key, int scale, float flexTune, float tracking,
                                       float vibratoPreserve, float minimumHz, float maximumHz) noexcept
{
    for (std::size_t i = 0; i < analysisFrame.size(); ++i)
        analysisFrame[i] = analysisRing[(static_cast<std::size_t>(analysisWritePosition) + i)
                                         % analysisRing.size()];

    // Do not feed the immediately preceding raw F0 back into YIN. A single
    // octave-subharmonic decision can become the next frame's prior and keep
    // the detector one octave away from the singer for an entire note. The
    // active path uses independent per-frame F0 candidates and downstream
    // note/portamento tracking for continuity.
    latestPitch = detector.analyse(analysisFrame.data(), analysisFrame.size(),
                                   analysisRateHz, key, scale, flexTune, tracking,
                                   minimumHz, maximumHz, -1.0f);

#if SPIRIT_ENABLE_EXPERIMENTAL_PSOLA_MARK_CAPTURE
    // Optional analysis-only capture. It is disabled by default because the
    // correlation-based pitch-mark pass is not part of the production callback
    // until its worst-case CPU budget is measured on target hosts.
    if (psolaAnalysisClock.hasTimestamp())
    {
        const double frameEndHostSample =
            psolaAnalysisClock.latestEffectiveHostSamplePosition();
        const auto marks = psolaPitchMarkTracker.analyse(
            analysisFrame.data(), analysisFrame.size(), latestPitch.frequencyHz,
            frameEndHostSample, latestPitch.voiced);

        const auto quality = psolaMarkQualityGate.evaluate(
            marks, latestPitch.frequencyHz, frameEndHostSample, latestPitch.voiced);
        if (quality.accepted) {
            if (!psolaPitchMarkAdapter.pushFrame(
                    marks, analysisFrame.size(), psolaAnalysisClock, psolaGrainScheduler)) {
                psolaPitchMarkTracker.invalidate();
                psolaPitchMarkAdapter.reset();
                psolaGrainScheduler.reset();
            } else {
                psolaPitchMarkTracker.commit(marks, frameEndHostSample);
            }
        } else {
            psolaPitchMarkTracker.invalidate();
            // A rejected/unvoiced frame breaks the experimental pitch-synchronous
            // stream. Do not allow cycles from before the gap to be paired with
            // new cycles after it. Unvoiced frames skip correlation analysis entirely.
            psolaPitchMarkAdapter.reset();
            psolaGrainScheduler.reset();
        }
    }
#endif
    // YIN confidence is a periodicity measure, not a probability. Convert it
    // into a conservative correction weight so noisy/unvoiced consonants are
    // not transposed as aggressively as sustained periodic vowels.
    vocalVoicingTarget = vocalVoicingCorrectionWeight(
        latestPitch.confidence, tracking, latestPitch.voiced);
    if (latestPitch.voiced)
    {
        const auto pitchMotion = pitchMotionTracker.push(
            latestPitch.midiNote,
            static_cast<float>(analysisInterval) / static_cast<float>(analysisRateHz));
        portamentoProtectionTarget = pitchMotion.portamento
            ? pitchMotion.correctionProtection : 0.0f;
        samplesSinceVoice = 0;
        // Keep the audio target and the editor's note identity on the same
        // hysteresis decision, so vibrato near a scale boundary cannot create
        // false note changes in the Pitch Editor.
        const float newTarget = PitchEngine::stabilizeTargetNote(
            activeTargetNote, latestPitch.quantizedMidiNote, latestPitch.midiNote);

        const bool sameNote = activeTargetNote >= 0.0f
                           && std::abs(newTarget - activeTargetNote) < 0.35f;
        if (sameNote)
            sustainedNoteSamples += analysisInterval;
        else
        {
            sustainedNoteSamples = 0;
            pitchCentreMidi = latestPitch.midiNote;
            vibratoDeviationHistory.fill(0.0f);
            vibratoHistoryWritePosition = 0;
            vibratoHistoryCount = 0;
        }

        activeTargetNote = newTarget;

        // Track the slowly moving centre of the sung note, then preserve only
        // the periodic pitch motion around that centre. This avoids treating
        // ordinary scoops or note transitions as vibrato.
        if (pitchCentreMidi < 0.0f)
            pitchCentreMidi = latestPitch.midiNote;
        const float centreCoefficient = std::exp(-static_cast<float>(analysisInterval)
                                                  / (static_cast<float>(analysisRateHz) * 0.18f));
        pitchCentreMidi = latestPitch.midiNote
                        + centreCoefficient * (pitchCentreMidi - latestPitch.midiNote);
        const float vibratoDeviation = latestPitch.midiNote - pitchCentreMidi;
        vibratoDeviationHistory[static_cast<std::size_t>(vibratoHistoryWritePosition)] = vibratoDeviation;
        vibratoHistoryWritePosition = (vibratoHistoryWritePosition + 1)
                                    % static_cast<int>(vibratoDeviationHistory.size());
        vibratoHistoryCount = std::min(vibratoHistoryCount + 1,
                                       static_cast<int>(vibratoDeviationHistory.size()));

        float minimumDeviation = 0.0f;
        float maximumDeviation = 0.0f;
        int directionChanges = 0;
        int previousDirection = 0;
        if (vibratoHistoryCount >= 8)
        {
            for (int i = 0; i < vibratoHistoryCount; ++i)
            {
                const int index = (vibratoHistoryWritePosition - vibratoHistoryCount + i
                                   + static_cast<int>(vibratoDeviationHistory.size()))
                                  % static_cast<int>(vibratoDeviationHistory.size());
                const float value = vibratoDeviationHistory[static_cast<std::size_t>(index)];
                minimumDeviation = std::min(minimumDeviation, value);
                maximumDeviation = std::max(maximumDeviation, value);
                const int direction = value > 0.035f ? 1 : (value < -0.035f ? -1 : 0);
                if (direction != 0)
                {
                    if (previousDirection != 0 && direction != previousDirection)
                        ++directionChanges;
                    previousDirection = direction;
                }
            }
        }

        const bool vibratoDetected = vibratoHistoryCount >= 8
                                  && directionChanges >= 2
                                  && maximumDeviation - minimumDeviation >= 0.12f;
        const float preserveAmount = std::clamp(vibratoPreserve, 0.0f, 100.0f) / 100.0f;
        const float preservedMotion = vibratoDetected ? vibratoDeviation * preserveAmount : 0.0f;
        const float distanceToStableTarget = activeTargetNote - latestPitch.midiNote;
        const float flexDeadZone = std::clamp(flexTune, 0.0f, 100.0f) * 0.005f;
        const float stableCorrection = std::abs(distanceToStableTarget) > flexDeadZone
            ? distanceToStableTarget : 0.0f;
        targetCorrection = stableCorrection - preservedMotion;
        hasTarget = true;
    }
    else
    {
        pitchMotionTracker.reset();
        portamentoProtectionTarget = 0.0f;
    }

    if (!latestPitch.voiced && hasTarget
        && samplesSinceVoice > static_cast<int>(sampleRateHz * 0.08))
    {
        targetCorrection = 0.0f;
        activeTargetNote = -1.0f;
        pitchCentreMidi = -1.0f;
        vibratoDeviationHistory.fill(0.0f);
        vibratoHistoryWritePosition = 0;
        vibratoHistoryCount = 0;
        sustainedNoteSamples = 0;
            hasTarget = false;
    }

    publishPitchFrame();
}

void RealtimeTuner::publishPitchFrame() noexcept
{
    const auto write = pitchQueueWrite.load(std::memory_order_relaxed);
    const auto next = static_cast<std::uint32_t>((write + 1u) % pitchQueueSize);
    if (next == pitchQueueRead.load(std::memory_order_acquire))
        return; // Never block the audio thread; discard if the UI falls behind.

    double ppqPosition = std::numeric_limits<double>::quiet_NaN();
    if (std::isfinite(ppqBlockStart) && std::isfinite(ppqTempo)
        && ppqTempo > 0.0 && sampleClock >= ppqBlockStartSample)
    {
        const double elapsedSamples = static_cast<double>(sampleClock - ppqBlockStartSample);
        ppqPosition = sampleOffsetToPpq(ppqBlockStart, ppqTempo, elapsedSamples, sampleRateHz);
    }
    const int stableTarget = latestPitch.voiced && activeTargetNote >= 0.0f
        ? static_cast<int>(std::lround(activeTargetNote)) : -1;
    pitchQueue[write] = { sampleClock, ppqPosition, latestPitch.midiNote, latestPitch.confidence,
                          stableTarget, latestPitch.voiced };
    pitchQueueWrite.store(next, std::memory_order_release);
}

void RealtimeTuner::setManualNoteOffset(int midiNote, float semitones) noexcept
{
    if (midiNote >= 0 && midiNote < static_cast<int>(manualNoteOffsets.size()))
        manualNoteOffsets[static_cast<std::size_t>(midiNote)].store(
            std::clamp(semitones, -12.0f, 12.0f), std::memory_order_relaxed);
}

bool RealtimeTuner::setPhraseNoteOffset(std::uint64_t startSample, std::uint64_t endSample,
                                        int midiNote, float semitones, double startPpq, double endPpq) noexcept
{
    if (midiNote < 0 || midiNote >= 128 || endSample < startSample || !std::isfinite(semitones))
        return false;

    const bool ppqValid = std::isfinite(startPpq) && std::isfinite(endPpq) && endPpq >= startPpq;
    PhraseEditSlot* destination = nullptr;
    for (auto& slot : phraseEdits)
    {
        const bool slotPpq = slot.hasPpq.load(std::memory_order_relaxed);
        const bool samePpq = ppqValid && slotPpq
            && ppqPositionsMatch(slot.startPpq.load(std::memory_order_relaxed), startPpq)
            && ppqPositionsMatch(slot.endPpq.load(std::memory_order_relaxed), endPpq);
        const bool sameSamples = !slotPpq
            && slot.startSample.load(std::memory_order_relaxed) == startSample
            && slot.endSample.load(std::memory_order_relaxed) == endSample;
        if (slot.enabled.load(std::memory_order_acquire) && (samePpq || sameSamples)
            && slot.midiNote.load(std::memory_order_relaxed) == midiNote)
        {
            destination = &slot;
            break;
        }
        if (destination == nullptr && !slot.enabled.load(std::memory_order_acquire))
            destination = &slot;
    }
    if (destination == nullptr)
        return false;

    destination->enabled.store(false, std::memory_order_release);
    destination->startSample.store(startSample, std::memory_order_relaxed);
    destination->endSample.store(endSample, std::memory_order_relaxed);
    destination->midiNote.store(midiNote, std::memory_order_relaxed);
    destination->semitones.store(std::clamp(semitones, -12.0f, 12.0f), std::memory_order_relaxed);
    destination->startPpq.store(ppqValid ? startPpq : std::numeric_limits<double>::quiet_NaN(), std::memory_order_relaxed);
    destination->endPpq.store(ppqValid ? endPpq : std::numeric_limits<double>::quiet_NaN(), std::memory_order_relaxed);
    destination->hasPpq.store(ppqValid, std::memory_order_relaxed);
    destination->enabled.store(true, std::memory_order_release);
    return true;
}

bool RealtimeTuner::setPhraseNoteBypassed(std::uint64_t startSample,
                                               std::uint64_t endSample,
                                               int midiNote, bool bypassed,
                                               double startPpq, double endPpq) noexcept
{
    const bool ppqValid = std::isfinite(startPpq) && std::isfinite(endPpq) && endPpq >= startPpq;
    for (auto& slot : phraseEdits)
    {
        const bool slotPpq = slot.hasPpq.load(std::memory_order_relaxed);
        const bool samePpq = ppqValid && slotPpq
            && ppqPositionsMatch(slot.startPpq.load(std::memory_order_relaxed), startPpq)
            && ppqPositionsMatch(slot.endPpq.load(std::memory_order_relaxed), endPpq);
        const bool sameSamples = !slotPpq
            && slot.startSample.load(std::memory_order_relaxed) == startSample
            && slot.endSample.load(std::memory_order_relaxed) == endSample;
        if (slot.enabled.load(std::memory_order_acquire) && (samePpq || sameSamples)
            && slot.midiNote.load(std::memory_order_relaxed) == midiNote)
        {
            slot.bypassed.store(bypassed, std::memory_order_release);
            return true;
        }
    }
    return false;
}

float RealtimeTuner::getPhraseNoteOffset(std::uint64_t startSample, std::uint64_t endSample,
                                         int midiNote, double startPpq, double endPpq) const noexcept
{
    const bool ppqValid = std::isfinite(startPpq) && std::isfinite(endPpq) && endPpq >= startPpq;
    for (const auto& slot : phraseEdits)
    {
        const bool slotPpq = slot.hasPpq.load(std::memory_order_relaxed);
        const bool samePpq = ppqValid && slotPpq
            && ppqPositionsMatch(slot.startPpq.load(std::memory_order_relaxed), startPpq)
            && ppqPositionsMatch(slot.endPpq.load(std::memory_order_relaxed), endPpq);
        const bool sameSamples = !slotPpq
            && slot.startSample.load(std::memory_order_relaxed) == startSample
            && slot.endSample.load(std::memory_order_relaxed) == endSample;
        if (slot.enabled.load(std::memory_order_acquire) && (samePpq || sameSamples)
            && slot.midiNote.load(std::memory_order_relaxed) == midiNote)
            return slot.semitones.load(std::memory_order_relaxed);
    }
    return 0.0f;
}

bool RealtimeTuner::tryPopPitchFrame(PitchFrame& frame) noexcept
{
    const auto read = pitchQueueRead.load(std::memory_order_relaxed);
    if (read == pitchQueueWrite.load(std::memory_order_acquire))
        return false;
    frame = pitchQueue[read];
    pitchQueueRead.store(static_cast<std::uint32_t>((read + 1u) % pitchQueueSize),
                         std::memory_order_release);
    return true;
}

void RealtimeTuner::process(juce::AudioBuffer<float>& audio,
                            int key, int scale,
                            float retuneSpeedMs, float humanize, float flexTune,
                            float vibratoPreserve, float tracking, int inputType, float formantSemitones, float hyperpop,
                            bool hardTuneMode, std::int64_t hostStartSample,
                            double hostStartPpq, double hostBpm) noexcept
{
    // Prefer the DAW's absolute sample timeline whenever it is available.
    // This keeps phrase edits attached to the arrangement across seeks and loops.
    // If the host cannot provide a position, retain the monotonic local clock.
    if (hostStartSample >= 0)
    {
        const auto hostSample = static_cast<std::uint64_t>(hostStartSample);
        if (!hasHostClock || hostSample != sampleClock)
            resetPitchTracking();
        sampleClock = hostSample;
        hasHostClock = true;
    }

    ppqBlockStart = std::isfinite(hostStartPpq) && std::isfinite(hostBpm)
        && hostBpm > 0.0 ? hostStartPpq : std::numeric_limits<double>::quiet_NaN();
    ppqTempo = std::isfinite(ppqBlockStart)
        ? hostBpm : std::numeric_limits<double>::quiet_NaN();
    ppqBlockStartSample = sampleClock;

    const int samples = audio.getNumSamples();
    const int channels = std::min(channelCount, audio.getNumChannels());
    if (samples <= 0 || channels <= 0)
        return;

    const float hyperpopAmount = std::clamp(hyperpop, 0.0f, 100.0f) / 100.0f;
    const float hyperpopTightening = 1.0f - 0.85f * hyperpopAmount;

    for (int offset = 0; offset < samples; offset += processingChunkSize)
    {
        const int chunkSamples = std::min(processingChunkSize, samples - offset);
        const std::uint64_t chunkStartSample = sampleClock;
        float chunkTransientProtection = 0.0f;

        // Analyse one channel to avoid phase cancellation. Smooth channel energy
        // and require a clear 1.5x advantage before switching, preventing the
        // pitch detector from hopping between stereo sides on every chunk.
        analysisChannel = juce::jlimit(0, channels - 1, analysisChannel);
        const float* analysisSource = audio.getReadPointer(analysisChannel, offset);
        if (channels > 1)
        {
            double chunkEnergy[maximumChannels] { 0.0, 0.0 };
            for (int channel = 0; channel < channels; ++channel)
            {
                const float* data = audio.getReadPointer(channel, offset);
                for (int i = 0; i < chunkSamples; ++i)
                    chunkEnergy[channel] += static_cast<double>(data[i]) * data[i];
                chunkEnergy[channel] /= static_cast<double>(chunkSamples);
                channelEnergySmoothed[static_cast<std::size_t>(channel)] =
                    0.75 * channelEnergySmoothed[static_cast<std::size_t>(channel)]
                    + 0.25 * chunkEnergy[channel];
            }

            const int otherChannel = 1 - analysisChannel;
            const double selectedEnergy = channelEnergySmoothed[static_cast<std::size_t>(analysisChannel)];
            const double otherEnergy = channelEnergySmoothed[static_cast<std::size_t>(otherChannel)];
            if (otherEnergy > std::max(1.0e-12, selectedEnergy * 1.5))
                analysisChannel = otherChannel;
            analysisSource = audio.getReadPointer(analysisChannel, offset);
        }

        for (int i = 0; i < chunkSamples; ++i)
        {
            const float input = analysisSource[i];
            const std::uint64_t inputHostSamplePosition = sampleClock;
            chunkTransientProtection = std::max(
                chunkTransientProtection, transientGuard.process(input));
            antiAliasHistory[static_cast<std::size_t>(antiAliasWritePosition)] = input;
            antiAliasWritePosition = (antiAliasWritePosition + 1) % antiAliasTaps;
            ++decimationCounter;
            ++samplesSinceVoice;
            ++sampleClock;

            if (decimationCounter >= decimationFactor)
            {
                float filteredSample = input;
                if (decimationFactor > 1)
                {
                    double filtered = 0.0;
                    for (int tap = 0; tap < antiAliasTaps; ++tap)
                    {
                        const int index = (antiAliasWritePosition - 1 - tap + antiAliasTaps)
                                        % antiAliasTaps;
                        filtered += static_cast<double>(antiAliasCoefficients[static_cast<std::size_t>(tap)])
                                  * antiAliasHistory[static_cast<std::size_t>(index)];
                    }
                    filteredSample = static_cast<float>(filtered);
                }
                analysisRing[static_cast<std::size_t>(analysisWritePosition)] = filteredSample;
                analysisWritePosition = (analysisWritePosition + 1)
                                      % static_cast<int>(analysisRing.size());
                // The symmetric 63-tap FIR is causal in the callback and has
                // an exact 31-host-sample group delay. Store the input sample
                // which closed this decimation interval; the clock maps it
                // to the effective centre time represented by this output.
                psolaAnalysisClock.recordDecimatedSample(inputHostSamplePosition);
                decimationCounter = 0;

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
                            case 0: minimumHz = 150.0f; maximumHz = 1200.0f; break;
                            case 1: minimumHz = 90.0f;  maximumHz = 800.0f;  break;
                            case 2: minimumHz = 55.0f;  maximumHz = 450.0f;  break;
                            default: break;
                        }
                        analyseLatestFrame(key, scale, flexTune * hyperpopTightening, tracking,
                                           vibratoPreserve, minimumHz, maximumHz);
                    }
                    samplesUntilAnalysis = analysisInterval;
                }
            }
        }

        // Preserve short broadband/high-frequency articulation attacks without
        // creating a latency-mismatched dry path. The transient detector runs
        // sample-by-sample; its chunk peak gets a fast attack and slower release.
        const float transientTransitionMs = chunkTransientProtection > smoothedTransientProtection
            ? 2.0f : 28.0f;
        smoothedTransientProtection = smoothOnePole(
            smoothedTransientProtection, chunkTransientProtection,
            chunkSamples, sampleRateHz, transientTransitionMs);

        // Humanize should ease in on sustained notes instead of changing the
        // correction time constant abruptly at the 250 ms sustain threshold.
        const float desiredHumanizeMs = !hardTuneMode
            && sustainedNoteSamples > static_cast<int>(analysisRateHz * 0.25)
                ? std::clamp(humanize, 0.0f, 100.0f) * 0.8f : 0.0f;
        const float humanizeTransitionMs = desiredHumanizeMs > smoothedHumanizeMs
            ? 35.0f : 18.0f;
        smoothedHumanizeMs = smoothOnePole(
            smoothedHumanizeMs, desiredHumanizeMs, chunkSamples,
            sampleRateHz, humanizeTransitionMs);

        // Portamento protection attacks quickly while the singer is sliding and
        // releases more gently when the pitch settles. Only automatic correction
        // is attenuated; explicit phrase and per-note edits remain authoritative.
        const bool instantTune = hardTuneMode || retuneSpeedMs <= 0.01f;
        // Reduce pitch transposition on non-periodic material (fricatives,
        // aspirated consonants and breaths) without a latency-mismatched dry
        // parallel path. Re-entry is eased to avoid a hard correction edge.
        const float voicingTransitionMs = vocalVoicingTarget > smoothedVocalVoicing
            ? (instantTune ? 2.0f : 12.0f) : 4.0f;
        smoothedVocalVoicing = smoothOnePole(
            smoothedVocalVoicing, vocalVoicingTarget,
            chunkSamples, sampleRateHz, voicingTransitionMs);

        const float desiredPortamentoProtection = instantTune
            ? 0.0f : portamentoProtectionTarget;
        const float glideTransitionMs = desiredPortamentoProtection > smoothedPortamentoProtection
            ? 12.0f : 48.0f;
        smoothedPortamentoProtection = smoothOnePole(
            smoothedPortamentoProtection, desiredPortamentoProtection,
            chunkSamples, sampleRateHz, glideTransitionMs);

        const float effectiveRetuneMs = hardTuneMode ? 0.0f
            : std::clamp(retuneSpeedMs, 0.0f, 100.0f) * hyperpopTightening
                + smoothedHumanizeMs;

        float manualNoteOffset = 0.0f;
        const int activeMidi = juce::roundToInt(activeTargetNote);
        if (activeMidi >= 0 && activeMidi < static_cast<int>(manualNoteOffsets.size()))
            manualNoteOffset = manualNoteOffsets[static_cast<std::size_t>(activeMidi)]
                                   .load(std::memory_order_relaxed);
        const std::uint64_t editProbeSample = chunkStartSample
            + static_cast<std::uint64_t>(chunkSamples / 2);
        const double editProbePpq = std::isfinite(ppqBlockStart)
            ? sampleOffsetToPpq(ppqBlockStart, ppqTempo,
                static_cast<double>(editProbeSample - ppqBlockStartSample), sampleRateHz)
            : std::numeric_limits<double>::quiet_NaN();
        float phraseOffset = 0.0f;
        bool phraseBypassed = false;
        if (activeMidi >= 0 && activeMidi < 128)
        {
            for (const auto& slot : phraseEdits)
            {
                if (!slot.enabled.load(std::memory_order_acquire))
                    continue;
                const bool slotPpq = slot.hasPpq.load(std::memory_order_relaxed);
                const bool editMatches = phraseEditRangeContains(
                    slotPpq, editProbePpq, editProbeSample,
                    slot.startPpq.load(std::memory_order_relaxed),
                    slot.endPpq.load(std::memory_order_relaxed),
                    slot.startSample.load(std::memory_order_relaxed),
                    slot.endSample.load(std::memory_order_relaxed));
                if (slot.midiNote.load(std::memory_order_relaxed) == activeMidi && editMatches)
                {
                    phraseBypassed = slot.bypassed.load(std::memory_order_relaxed);
                    if (!phraseBypassed)
                        phraseOffset = slot.semitones.load(std::memory_order_relaxed);
                    break;
                }
            }
        }

        // A bypassed phrase is left at its detected pitch: neither automatic
        // scale correction nor manual offsets are applied to that note.
        const float portamentoAwareCorrection = targetCorrection
            * (1.0f - std::clamp(smoothedPortamentoProtection, 0.0f, 0.65f));
        const float combinedCorrection = portamentoAwareCorrection
            + manualNoteOffset + phraseOffset;
        const float requestedCorrection = phraseBypassed ? 0.0f : combinedCorrection;

        if (effectiveRetuneMs <= 0.01f)
        {
            smoothedCorrection = requestedCorrection;
        }
        else
        {
            smoothedCorrection = smoothOnePole(
                smoothedCorrection, requestedCorrection,
                chunkSamples, sampleRateHz, effectiveRetuneMs);
        }

        // Apply consonant protection after the musical retune envelope. This
        // lets unvoiced material return to neutral quickly even when the user's
        // Retune Speed is intentionally slow for sustained vowels.
        const float articulationWeight = 1.0f
            - 0.85f * std::clamp(smoothedTransientProtection, 0.0f, 1.0f);
        const float outputCorrection = smoothedCorrection
            * smoothedVocalVoicing * articulationWeight;
        // Signalsmith's tonality limit shifts upper partials by a bounded
        // frequency offset above this point, preserving more vocal brightness
        // than a uniform ratio shift. The library normalises this Hz limit by
        // the host sample rate and balances input/output thresholds internally.
        const float upperTimbreLimit = 8000.0f / static_cast<float>(sampleRateHz);
        shifter.setTransposeSemitones(outputCorrection, upperTimbreLimit);

        const float clampedFormant = std::clamp(formantSemitones + 2.0f * hyperpopAmount, -12.0f, 12.0f);
        smoothedFormantSemitones = smoothOnePole(
            smoothedFormantSemitones, clampedFormant,
            chunkSamples, sampleRateHz, 20.0f);
        // Formant movement is independent from pitch correction: compensate
        // the transposition first, then apply only the user's intentional
        // formant shift. Without compensatePitch=true, fast retuning also
        // moves the vocal resonances and can make the singer sound smaller,
        // larger, or unnaturally chipmunk-like.
        shifter.setFormantBase(latestPitch.voiced && latestPitch.frequencyHz > 0.0f
            ? latestPitch.frequencyHz / static_cast<float>(sampleRateHz)
            : 0.0f);
        shifter.setFormantFactor(std::pow(2.0f, smoothedFormantSemitones / 12.0f), true);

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
