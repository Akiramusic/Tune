#pragma once

#include <JuceHeader.h>
#include "PluginProcessor.h"

class SpiritTuneAudioProcessorEditor final : public juce::AudioProcessorEditor
{
public:
    explicit SpiritTuneAudioProcessorEditor(SpiritTuneAudioProcessor&);
    ~SpiritTuneAudioProcessorEditor() override = default;

    void paint(juce::Graphics&) override;
    void resized() override;

private:
    SpiritTuneAudioProcessor& audioProcessor;

    juce::Slider retuneSpeed, humanize, flexTune, formant, vibrato, hyperpop;
    juce::ComboBox keySelector, scaleSelector;

    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ComboAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    std::unique_ptr<SliderAttachment> retuneAttachment, humanizeAttachment,
        flexAttachment, formantAttachment, vibratoAttachment, hyperpopAttachment;
    std::unique_ptr<ComboAttachment> keyAttachment, scaleAttachment;

    void styleSlider(juce::Slider&, const juce::String&);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SpiritTuneAudioProcessorEditor)
};
