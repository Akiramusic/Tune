#include "../Source/PitchEngine.h"

#include <array>
#include <cassert>
#include <cmath>
#include <iostream>

int main()
{
    constexpr double sampleRate = 44100.0;
    std::array<float, spirit::PitchEngine::windowSize> tone {};
    for (std::size_t i = 0; i < tone.size(); ++i)
        tone[i] = 0.5f * std::sin(2.0 * 3.14159265358979323846 * 440.0
                                  * static_cast<double>(i) / sampleRate);

    spirit::PitchEngine engine;
    const auto result = engine.analyse(tone.data(), tone.size(), sampleRate, 9, 1, 0.0f);
    assert(result.voiced);
    assert(std::abs(result.frequencyHz - 440.0f) < 3.0f);
    assert(std::abs(result.midiNote - 69.0f) < 0.15f);
    assert(std::abs(result.targetMidiNote - 69.0f) < 0.15f);

    assert(spirit::PitchEngine::frequencyToMidi(440.0f) == 69);
    assert(std::abs(spirit::PitchEngine::midiToFrequency(69.0f) - 440.0f) < 0.01f);
    assert(spirit::PitchEngine::quantizeMidi(70, 9, 1) == 69); // A# -> A in A minor
    assert(spirit::PitchEngine::quantizeMidi(70, 9, 2) == 70); // Chromatic keeps the note

    // The same detector must work at common high-rate DAW sessions.
    std::array<float, 8192> highRateTone {};
    for (std::size_t i = 0; i < highRateTone.size(); ++i)
        highRateTone[i] = 0.5f * std::sin(2.0 * 3.14159265358979323846 * 220.0
                                          * static_cast<double>(i) / 96000.0);
    const auto highRate = engine.analyse(highRateTone.data(), highRateTone.size(),
                                         96000.0, 9, 1, 0.0f, 50.0f);
    assert(highRate.voiced);
    assert(std::abs(highRate.frequencyHz - 220.0f) < 3.0f);

    tone.fill(0.0f);
    const auto silence = engine.analyse(tone.data(), tone.size(), sampleRate, 9, 1);
    assert(!silence.voiced);

    std::cout << "SPIRIT TUNE pitch engine tests passed\n";
    return 0;
}
