#pragma once

#include <array>
#include <cmath>
#include <cstddef>

namespace spirit
{
struct PitchResult
{
    float frequencyHz = 0.0f;
    float midiNote = 0.0f;
    float confidence = 0.0f; // YIN periodicity confidence; not a calibrated probability.
    float targetMidiNote = 0.0f;
    int quantizedMidiNote = -1;
    float correctionSemitones = 0.0f;
    bool voiced = false;
};

class PitchEngine final
{
public:
    static constexpr std::size_t windowSize = 1024;

    PitchResult analyse(const float* samples, std::size_t count, double sampleRate,
                        int key, int scale, float flexTune = 0.0f, float tracking = 50.0f,
                        float minimumHz = 55.0f, float maximumHz = 1200.0f,
                        // Optional external octave prior. Supply only a stable,
                        // independently validated note: a stale one-frame estimate
                        // can force a valid F0 to its subharmonic. Negative disables it.
                        float preferredMidiNote = -1.0f) noexcept;

    static int frequencyToMidi(float frequencyHz) noexcept;
    static float stabilizeTargetNote(float activeTargetNote, int candidateTargetNote,
                                     float measuredMidiNote, float hysteresisSemitones = 0.12f) noexcept;
    static float midiToFrequency(float midiNote) noexcept;
    static int quantizeMidi(int midiNote, int key, int scale) noexcept;

private:
    static constexpr int maxLag = 500;
    std::array<float, maxLag + 1> difference {};
    std::array<float, maxLag + 1> normalizedDifference {};
};
}
