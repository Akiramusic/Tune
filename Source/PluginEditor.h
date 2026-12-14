#pragma once

#include <JuceHeader.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include "PluginProcessor.h"

class SpiritTuneAudioProcessorEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit SpiritTuneAudioProcessorEditor(SpiritTuneAudioProcessor&);
    ~SpiritTuneAudioProcessorEditor() override = default;

    void paint(juce::Graphics&) override;
    void resized() override;
    void timerCallback() override;

private:
    SpiritTuneAudioProcessor& audioProcessor;

    juce::Slider retuneSpeed, humanize, flexTune, tracking, formant, vibrato, hyperpop;
    juce::ComboBox keySelector, scaleSelector, modeSelector, inputTypeSelector;
    static constexpr std::size_t pitchHistoryCapacity = 512;
    std::array<spirit::PitchFrame, pitchHistoryCapacity> pitchHistory {};
    std::size_t pitchHistoryWrite = 0;
    std::size_t pitchHistoryCount = 0;
    std::uint64_t lastSamplePosition = 0;
    juce::String localPitchInsight { "Waiting for vocal input..." };
    void updateLocalPitchInsight();
    void drawPitchEditor(juce::Graphics& g);

    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ComboAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    std::unique_ptr<SliderAttachment> retuneAttachment, humanizeAttachment,
        flexAttachment, trackingAttachment, formantAttachment, vibratoAttachment, hyperpopAttachment;
    std::unique_ptr<ComboAttachment> keyAttachment, scaleAttachment, modeAttachment, inputTypeAttachment;

    void styleSlider(juce::Slider&, const juce::String&);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SpiritTuneAudioProcessorEditor)
};
