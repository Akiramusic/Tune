#pragma once

// Load Signalsmith's Apple Accelerate backend before JUCE's global namespace
// import. RealtimeTuner.h handles that ordering for all processor consumers.
#include "RealtimeTuner.h"

#include <JuceHeader.h>

class SpiritTuneAudioProcessor final : public juce::AudioProcessor
{
public:
    SpiritTuneAudioProcessor();
    ~SpiritTuneAudioProcessor() override = default;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState parameters;
    bool popPitchFrame(spirit::PitchFrame& frame) noexcept { return tuner.tryPopPitchFrame(frame); }
    void setManualNoteOffset(int midiNote, float semitones) noexcept;
    float getManualNoteOffset(int midiNote) const noexcept;
    bool setPhraseNoteOffset(std::uint64_t startSample, std::uint64_t endSample,
                             int midiNote, float semitones, double startPpq = std::numeric_limits<double>::quiet_NaN(), double endPpq = std::numeric_limits<double>::quiet_NaN()) noexcept;
    float getPhraseNoteOffset(std::uint64_t startSample, std::uint64_t endSample,
                              int midiNote, double startPpq = std::numeric_limits<double>::quiet_NaN(), double endPpq = std::numeric_limits<double>::quiet_NaN()) const noexcept;
    bool setPhraseNoteBypassed(std::uint64_t startSample, std::uint64_t endSample,
                               int midiNote, bool bypassed, double startPpq = std::numeric_limits<double>::quiet_NaN(), double endPpq = std::numeric_limits<double>::quiet_NaN()) noexcept;
    bool isPhraseNoteBypassed(std::uint64_t startSample, std::uint64_t endSample,
                              int midiNote, double startPpq = std::numeric_limits<double>::quiet_NaN(), double endPpq = std::numeric_limits<double>::quiet_NaN()) const noexcept;

private:
    spirit::RealtimeTuner tuner;

public:

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SpiritTuneAudioProcessor)
};
