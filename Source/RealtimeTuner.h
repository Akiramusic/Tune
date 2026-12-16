#pragma once

// Signalsmith may include Apple's Accelerate/CoreServices headers. Include it
// before JuceHeader.h, whose generated umbrella header exposes the juce
// namespace globally. This avoids collisions between legacy CoreServices
// names (Point, Component) and JUCE's classes on macOS.
#include "signalsmith-stretch.h"

#include <JuceHeader.h>
#include "PitchEngine.h"
#include "PitchMotion.h"
#include "VocalTransientGuard.h"
#include "PsolaAnalysisClock.h"
#include "PsolaPitchMarkAdapter.h"
#include "PsolaPitchMarkTracker.h"
#include "PsolaMarkQualityGate.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstddef>
#include <limits>

namespace spirit
{
struct PitchFrame
{
    std::uint64_t samplePosition = 0;
    double ppqPosition = std::numeric_limits<double>::quiet_NaN();
    float midiNote = 0.0f;
    float confidence = 0.0f;
    int targetMidiNote = -1;
    bool voiced = false;
};

class RealtimeTuner final
{
public:
    void prepare(double sampleRate, int maximumBlockSize, int channels);
    void reset() noexcept;
    void process(juce::AudioBuffer<float>& audio,
                 int key, int scale,
                 float retuneSpeedMs, float humanize, float flexTune,
                 float vibratoPreserve, float tracking, int inputType, float formantSemitones, float hyperpop,
                 bool hardTuneMode, std::int64_t hostStartSample = -1,
                 double hostStartPpq = -1.0, double hostBpm = -1.0) noexcept;

    int getLatencySamples() const noexcept;
    bool tryPopPitchFrame(PitchFrame& frame) noexcept;
    void setManualNoteOffset(int midiNote, float semitones) noexcept;
    bool setPhraseNoteOffset(std::uint64_t startSample, std::uint64_t endSample,
                             int midiNote, float semitones, double startPpq = std::numeric_limits<double>::quiet_NaN(), double endPpq = std::numeric_limits<double>::quiet_NaN()) noexcept;
    float getPhraseNoteOffset(std::uint64_t startSample, std::uint64_t endSample,
                              int midiNote, double startPpq = std::numeric_limits<double>::quiet_NaN(), double endPpq = std::numeric_limits<double>::quiet_NaN()) const noexcept;
    bool setPhraseNoteBypassed(std::uint64_t startSample, std::uint64_t endSample,
                               int midiNote, bool bypassed, double startPpq = std::numeric_limits<double>::quiet_NaN(), double endPpq = std::numeric_limits<double>::quiet_NaN()) noexcept;

private:
    void analyseLatestFrame(int key, int scale, float flexTune, float tracking, float vibratoPreserve,
                            float minimumHz, float maximumHz) noexcept;

    static constexpr int analysisInterval = 256;
    static constexpr int maximumChannels = 2;
    static constexpr int processingChunkSize = 256;
    static constexpr int antiAliasTaps = 63;
    static constexpr std::size_t pitchQueueSize = 2048;

    double sampleRateHz = 44100.0;
    double analysisRateHz = 44100.0;
    int decimationFactor = 1;
    int decimationCounter = 0;
    std::array<float, antiAliasTaps> antiAliasCoefficients {};
    std::array<float, antiAliasTaps> antiAliasHistory {};
    int antiAliasWritePosition = 0;
    int channelCount = 2;
    int analysisChannel = 0;
    std::array<double, maximumChannels> channelEnergySmoothed {};
    PsolaAnalysisClock psolaAnalysisClock;
    PsolaGrainScheduler psolaGrainScheduler;
    PsolaPitchMarkAdapter psolaPitchMarkAdapter;
    PsolaPitchMarkTracker psolaPitchMarkTracker;
    PsolaMarkQualityGate psolaMarkQualityGate;
    int analysisWritePosition = 0;
    int samplesUntilAnalysis = analysisInterval;
    int samplesSinceVoice = 0;
    int sustainedNoteSamples = 0;
    bool analysisReady = false;
    bool hasTarget = false;

    std::array<float, PitchEngine::windowSize> analysisRing {};
    std::array<float, PitchEngine::windowSize> analysisFrame {};

    PitchEngine detector;
    PitchResult latestPitch;
    std::array<PitchFrame, pitchQueueSize> pitchQueue {};
    std::atomic<std::uint32_t> pitchQueueWrite { 0 };
    std::atomic<std::uint32_t> pitchQueueRead { 0 };
    std::uint64_t sampleClock = 0;
    bool hasHostClock = false;
    std::uint64_t ppqBlockStartSample = 0;
    double ppqBlockStart = std::numeric_limits<double>::quiet_NaN();
    double ppqTempo = std::numeric_limits<double>::quiet_NaN();
    std::array<std::atomic<float>, 128> manualNoteOffsets {};
    struct PhraseEditSlot
    {
        std::atomic<std::uint64_t> startSample { 0 };
        std::atomic<std::uint64_t> endSample { 0 };
        std::atomic<int> midiNote { -1 };
        std::atomic<float> semitones { 0.0f };
        std::atomic<bool> bypassed { false };
        std::atomic<double> startPpq { std::numeric_limits<double>::quiet_NaN() };
        std::atomic<double> endPpq { std::numeric_limits<double>::quiet_NaN() };
        std::atomic<bool> hasPpq { false };
        std::atomic<bool> enabled { false };
    };
    static constexpr std::size_t phraseEditCapacity = 64;
    std::array<PhraseEditSlot, phraseEditCapacity> phraseEdits {};

    void publishPitchFrame() noexcept;
    void resetPitchTracking() noexcept;

    juce::AudioBuffer<float> shifterInput;
    juce::AudioBuffer<float> shifterOutput;
    std::array<float*, maximumChannels> inputPointers {};
    std::array<float*, maximumChannels> outputPointers {};

    signalsmith::stretch::SignalsmithStretch<float> shifter;

    float targetCorrection = 0.0f;
    float smoothedCorrection = 0.0f;
    float smoothedFormantSemitones = 0.0f;
    float smoothedHumanizeMs = 0.0f;
    float vocalVoicingTarget = 0.0f;
    float smoothedVocalVoicing = 0.0f;
    float portamentoProtectionTarget = 0.0f;
    float smoothedPortamentoProtection = 0.0f;
    PitchMotionTracker pitchMotionTracker;
    VocalTransientGuard transientGuard;
    float smoothedTransientProtection = 0.0f;
    float activeTargetNote = -1.0f;
    float pitchCentreMidi = -1.0f;
    std::array<float, 16> vibratoDeviationHistory {};
    int vibratoHistoryWritePosition = 0;
    int vibratoHistoryCount = 0;
};
}
