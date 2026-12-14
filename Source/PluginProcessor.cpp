#include "PluginProcessor.h"
#include "PluginEditor.h"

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
        NormalisableRange<float>(0.0f, 100.0f, 0.1f), 35.0f));
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{"humanize", 1}, "Humanize",
        NormalisableRange<float>(0.0f, 100.0f, 0.1f), 20.0f));
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{"flexTune", 1}, "Flex-Tune",
        NormalisableRange<float>(0.0f, 100.0f, 0.1f), 15.0f));
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{"formant", 1}, "Formant",
        NormalisableRange<float>(-12.0f, 12.0f, 0.01f), 0.0f));
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{"vibrato", 1}, "Vibrato",
        NormalisableRange<float>(0.0f, 100.0f, 0.1f), 0.0f));
    params.push_back(std::make_unique<AudioParameterFloat>(
        ParameterID{"hyperpop", 1}, "HYPERPOP",
        NormalisableRange<float>(0.0f, 100.0f, 0.1f), 0.0f));

    params.push_back(std::make_unique<AudioParameterChoice>(
        ParameterID{"key", 1}, "Key",
        StringArray{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"}, 0));
    params.push_back(std::make_unique<AudioParameterChoice>(
        ParameterID{"scale", 1}, "Scale",
        StringArray{"Major", "Minor", "Chromatic"}, 1));

    return { params.begin(), params.end() };
}

void SpiritTuneAudioProcessor::prepareToPlay(double, int) {}
void SpiritTuneAudioProcessor::releaseResources() {}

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
    // Milestone 1: transparent pass-through. Pitch processing will be added
    // only after the detector/corrector has dedicated DSP regression tests.
    for (int channel = getTotalNumInputChannels(); channel < getTotalNumOutputChannels(); ++channel)
        buffer.clear(channel, 0, buffer.getNumSamples());
}

juce::AudioProcessorEditor* SpiritTuneAudioProcessor::createEditor()
{
    return new SpiritTuneAudioProcessorEditor(*this);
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
    if (xmlState != nullptr && xmlState->hasTagName(parameters.state.getType()))
        parameters.replaceState(juce::ValueTree::fromXml(*xmlState));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SpiritTuneAudioProcessor();
}
