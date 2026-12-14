#include "PluginProcessor.h"
#include "PluginEditor.h"

#include <cmath>

SpiritTuneAudioProcessor::SpiritTuneAudioProcessor()
    : AudioProcessor(BusesProperties()
        .withInput("Input", juce::AudioChannelSet::stereo(), true)
        .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      parameters(*this, nullptr, "SPIRIT_TUNE_STATE", createParameterLayout())
{
}

juce::AudioProcessorValueTreeState::ParameterLayout SpiritTuneAudioProcessor::createParameterLayout()
{
    using namespace juce;
    std::vector<std::unique_ptr<RangedAudioParameter>> params;

    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{"retuneSpeed", 1}, "Retune Speed",
        NormalisableRange<float>(0.0f, 100.0f, 0.1f), 20.0f));
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{"humanize", 1}, "Humanize",
        NormalisableRange<float>(0.0f, 100.0f, 0.1f), 20.0f));
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{"flexTune", 1}, "Flex-Tune",
        NormalisableRange<float>(0.0f, 100.0f, 0.1f), 20.0f));
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{"formant", 1}, "Formant",
        NormalisableRange<float>(-12.0f, 12.0f, 0.01f), 0.0f));
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{"vibrato", 1}, "Vibrato",
        NormalisableRange<float>(0.0f, 100.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{"hyperpop", 1}, "HYPERPOP",
        NormalisableRange<float>(0.0f, 100.0f, 0.1f), 0.0f));

    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{"tracking", 1}, "Tracking",
        NormalisableRange<float>(0.0f, 100.0f, 0.1f), 50.0f));
    params.push_back(std::make_unique<AudioParameterChoice>(
        ParameterID{"mode", 1}, "Algorithm",
        StringArray{"Modern", "Hard Tune"}, 0));
    params.push_back(std::make_unique<AudioParameterChoice>(
        ParameterID{"inputType", 1}, "Input Type",
        StringArray{"Soprano", "Alto/Tenor", "Low Male", "Instrument"}, 3));

    params.push_back(std::make_unique<AudioParameterChoice>(
        ParameterID{"key", 1}, "Key",
        StringArray{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"}, 0));
    params.push_back(std::make_unique<AudioParameterChoice>(
        ParameterID{"scale", 1}, "Scale",
        StringArray{"Major", "Minor", "Chromatic"}, 1));

    return { params.begin(), params.end() };
}

void SpiritTuneAudioProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    tuner.prepare(sampleRate, samplesPerBlock, getTotalNumInputChannels());
    setLatencySamples(tuner.getLatencySamples());
}

void SpiritTuneAudioProcessor::releaseResources()
{
    tuner.reset();
}

bool SpiritTuneAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto& input = layouts.getMainInputChannelSet();
    const auto& output = layouts.getMainOutputChannelSet();
    return input == output && (output == juce::AudioChannelSet::mono()
                            || output == juce::AudioChannelSet::stereo());
}

void SpiritTuneAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const auto value = [this](const char* id) noexcept
    {
        const auto* parameter = parameters.getRawParameterValue(id);
        return parameter != nullptr ? parameter->load(std::memory_order_relaxed) : 0.0f;
    };

    tuner.process(buffer,
                  static_cast<int>(value("key")),
                  static_cast<int>(value("scale")),
                  value("retuneSpeed"),
                  value("humanize"),
                  value("flexTune"),
                  value("vibrato"),
                  value("tracking"),
                  static_cast<int>(value("inputType")),
                  value("formant"),
                  value("hyperpop"),
                  static_cast<int>(value("mode")) == 1);

    for (int channel = getTotalNumInputChannels(); channel < getTotalNumOutputChannels(); ++channel)
        buffer.clear(channel, 0, buffer.getNumSamples());
}

juce::AudioProcessorEditor* SpiritTuneAudioProcessor::createEditor()
{
    return new SpiritTuneAudioProcessorEditor(*this);
}

void SpiritTuneAudioProcessor::setManualNoteOffset(int midiNote, float semitones) noexcept
{
    if (midiNote < 0 || midiNote >= 128 || !std::isfinite(semitones))
        return;

    const float bounded = juce::jlimit(-12.0f, 12.0f, semitones);
    tuner.setManualNoteOffset(midiNote, bounded);

    // Store editor note corrections inside the APVTS tree so host presets and
    // sessions recall them together with the plugin parameters.
    auto edits = parameters.state.getChildWithName("ManualNoteEdits");
    if (!edits.isValid())
    {
        edits = juce::ValueTree("ManualNoteEdits");
        parameters.state.addChild(edits, -1, nullptr);
    }
    edits.setProperty("note" + juce::String(midiNote), bounded, nullptr);
}

float SpiritTuneAudioProcessor::getManualNoteOffset(int midiNote) const noexcept
{
    if (midiNote < 0 || midiNote >= 128)
        return 0.0f;

    const auto edits = parameters.state.getChildWithName("ManualNoteEdits");
    const auto property = "note" + juce::String(midiNote);
    return edits.isValid() && edits.hasProperty(property)
        ? static_cast<float>(edits.getProperty(property)) : 0.0f;
}

void SpiritTuneAudioProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    auto state = parameters.copyState();
    std::unique_ptr<juce::XmlElement> xml(state.createXml());
    copyXmlToBinary(*xml, destData);
}

void SpiritTuneAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xmlState(getXmlFromBinary(data, sizeInBytes));
    if (xmlState == nullptr || !xmlState->hasTagName(parameters.state.getType()))
        return;

    parameters.replaceState(juce::ValueTree::fromXml(*xmlState));
    const auto edits = parameters.state.getChildWithName("ManualNoteEdits");
    for (int note = 0; note < 128; ++note)
    {
        const auto property = "note" + juce::String(note);
        const float offset = edits.isValid() && edits.hasProperty(property)
            ? static_cast<float>(edits.getProperty(property)) : 0.0f;
        tuner.setManualNoteOffset(note, std::isfinite(offset)
            ? juce::jlimit(-12.0f, 12.0f, offset) : 0.0f);
    }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SpiritTuneAudioProcessor();
}
