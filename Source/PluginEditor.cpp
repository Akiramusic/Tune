#include "PluginEditor.h"

SpiritTuneAudioProcessorEditor::SpiritTuneAudioProcessorEditor(SpiritTuneAudioProcessor& p)
    : AudioProcessorEditor(&p), audioProcessor(p)
{
    setSize(800, 440);

    styleSlider(retuneSpeed, "RETUNE");
    styleSlider(humanize, "HUMANIZE");
    styleSlider(flexTune, "FLEX-TUNE");
    styleSlider(tracking, "TRACKING");
    styleSlider(formant, "FORMANT");
    styleSlider(vibrato, "VIBRATO");
    styleSlider(hyperpop, "HYPERPOP");

    for (auto* combo : { &keySelector, &scaleSelector, &modeSelector, &inputTypeSelector })
    {
        combo->setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff202027));
        combo->setColour(juce::ComboBox::textColourId, juce::Colours::white);
        combo->setColour(juce::ComboBox::outlineColourId, juce::Colour(0xff44444d));
        addAndMakeVisible(*combo);
    }
    keySelector.addItemList(juce::StringArray{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"}, 1);
    scaleSelector.addItemList(juce::StringArray{"Major", "Minor", "Chromatic"}, 1);
    modeSelector.addItemList(juce::StringArray{"Modern", "Hard Tune"}, 1);
    inputTypeSelector.addItemList(juce::StringArray{"Soprano", "Alto/Tenor", "Low Male", "Instrument"}, 1);

    auto& state = audioProcessor.parameters;
    retuneAttachment = std::make_unique<SliderAttachment>(state, "retuneSpeed", retuneSpeed);
    humanizeAttachment = std::make_unique<SliderAttachment>(state, "humanize", humanize);
    flexAttachment = std::make_unique<SliderAttachment>(state, "flexTune", flexTune);
    trackingAttachment = std::make_unique<SliderAttachment>(state, "tracking", tracking);
    formantAttachment = std::make_unique<SliderAttachment>(state, "formant", formant);
    vibratoAttachment = std::make_unique<SliderAttachment>(state, "vibrato", vibrato);
    hyperpopAttachment = std::make_unique<SliderAttachment>(state, "hyperpop", hyperpop);
    keyAttachment = std::make_unique<ComboAttachment>(state, "key", keySelector);
    scaleAttachment = std::make_unique<ComboAttachment>(state, "scale", scaleSelector);
    modeAttachment = std::make_unique<ComboAttachment>(state, "mode", modeSelector);
    inputTypeAttachment = std::make_unique<ComboAttachment>(state, "inputType", inputTypeSelector);
}

void SpiritTuneAudioProcessorEditor::styleSlider(juce::Slider& slider, const juce::String& name)
{
    slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 72, 20);
    slider.setName(name);
    slider.setColour(juce::Slider::rotarySliderFillColourId, juce::Colour(0xffc5ff48));
    slider.setColour(juce::Slider::thumbColourId, juce::Colour(0xfff4f4f4));
    slider.setColour(juce::Slider::textBoxTextColourId, juce::Colours::white);
    slider.setColour(juce::Slider::textBoxBackgroundColourId, juce::Colour(0xff202027));
    addAndMakeVisible(slider);
}

void SpiritTuneAudioProcessorEditor::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(0xff111116));
    g.setColour(juce::Colour(0xffc5ff48));
    g.setFont(juce::Font(25.0f, juce::Font::bold));
    g.drawText("SPIRIT TUNE", 28, 20, 260, 36, juce::Justification::left);
    g.setColour(juce::Colour(0xff8e8e99));
    g.setFont(juce::Font(11.0f));
    g.drawText("VOCAL ENGINE  /  LOCAL-FIRST", 30, 55, 300, 18, juce::Justification::left);
    g.setColour(juce::Colour(0xff34343d));
    g.drawLine(28.0f, 84.0f, 772.0f, 84.0f, 1.0f);
    g.setColour(juce::Colour(0xff777783));
    g.drawText("PITCH CONTROL", 30, 96, 180, 18, juce::Justification::left);
    g.drawText("VOICE DESIGN", 30, 258, 180, 18, juce::Justification::left);
}

void SpiritTuneAudioProcessorEditor::resized()
{
    const int knobW = 112;
    const int knobH = 132;
    const int startX = 28;
    const int gap = 14;

    juce::Slider* firstRow[] = { &retuneSpeed, &humanize, &flexTune, &tracking };
    for (int i = 0; i < 4; ++i)
        firstRow[i]->setBounds(startX + i * (knobW + gap), 116, knobW, knobH);

    juce::Slider* secondRow[] = { &formant, &vibrato, &hyperpop };
    const int secondStart = 88;
    const int secondGap = 34;
    const int secondWidth = 150;
    for (int i = 0; i < 3; ++i)
        secondRow[i]->setBounds(secondStart + i * (secondWidth + secondGap), 278,
                                secondWidth, knobH);

    modeSelector.setBounds(450, 90, 72, 30);
    keySelector.setBounds(530, 90, 64, 30);
    scaleSelector.setBounds(602, 90, 90, 30);
    inputTypeSelector.setBounds(700, 90, 92, 30);
}
