#include "PluginProcessor.h"
#include "TransportTimeline.h"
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

    std::int64_t hostStartSample = -1;
    double hostStartPpq = -1.0;
    double hostBpm = -1.0;
    if (auto* playHead = getPlayHead())
    {
        const auto position = playHead->getPosition();
        if (position.hasValue())
        {
            const auto hostTime = position->getTimeInSamples();
            if (hostTime.hasValue() && *hostTime >= 0)
                hostStartSample = *hostTime;
            const auto ppq = position->getPpqPosition();
            if (ppq.hasValue() && std::isfinite(*ppq) && *ppq >= 0.0)
                hostStartPpq = *ppq;
            const auto bpm = position->getBpm();
            if (bpm.hasValue() && std::isfinite(*bpm) && *bpm > 0.0)
                hostBpm = *bpm;
        }
    }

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
                  static_cast<int>(value("mode")) == 1,
                  hostStartSample, hostStartPpq, hostBpm);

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

bool SpiritTuneAudioProcessor::setPhraseNoteOffset(std::uint64_t startSample,
                                                    std::uint64_t endSample,
                                                    int midiNote, float semitones,
                                                     double startPpq, double endPpq) noexcept
{
    if (endSample < startSample || midiNote < 0 || midiNote >= 128 || !std::isfinite(semitones))
        return false;
    const float bounded = juce::jlimit(-12.0f, 12.0f, semitones);
    if (!tuner.setPhraseNoteOffset(startSample, endSample, midiNote, bounded, startPpq, endPpq))
        return false;

    auto edits = parameters.state.getChildWithName("PhraseNoteEdits");
    if (!edits.isValid())
    {
        edits = juce::ValueTree("PhraseNoteEdits");
        parameters.state.addChild(edits, -1, nullptr);
    }

    juce::ValueTree entry("Edit");
    entry.setProperty("start", juce::String(static_cast<juce::int64>(startSample)), nullptr);
    entry.setProperty("end", juce::String(static_cast<juce::int64>(endSample)), nullptr);
    entry.setProperty("note", midiNote, nullptr);
    entry.setProperty("semitones", bounded, nullptr);
    if (std::isfinite(startPpq) && std::isfinite(endPpq) && endPpq >= startPpq)
    {
        entry.setProperty("startPpq", startPpq, nullptr);
        entry.setProperty("endPpq", endPpq, nullptr);
    }

    bool wasBypassed = false;
    for (int i = edits.getNumChildren() - 1; i >= 0; --i)
    {
        const auto old = edits.getChild(i);
        const bool oldHasPpq = old.hasProperty("startPpq") && old.hasProperty("endPpq");
        const bool incomingPpq = std::isfinite(startPpq) && std::isfinite(endPpq) && endPpq >= startPpq;
        const bool samePpq = incomingPpq && oldHasPpq
            && spirit::ppqPositionsMatch(static_cast<double>(old.getProperty("startPpq")), startPpq)
            && spirit::ppqPositionsMatch(static_cast<double>(old.getProperty("endPpq")), endPpq);
        const bool sameSamples = (!incomingPpq || !oldHasPpq)
            && old.getProperty("start").toString().getLargeIntValue() == static_cast<juce::int64>(startSample)
            && old.getProperty("end").toString().getLargeIntValue() == static_cast<juce::int64>(endSample);
        if ((samePpq || sameSamples) && static_cast<int>(old.getProperty("note")) == midiNote)
        {
            wasBypassed = static_cast<bool>(old.getProperty("bypassed", false));
            edits.removeChild(i, nullptr);
        }
    }
    if (wasBypassed)
        entry.setProperty("bypassed", true, nullptr);
    edits.addChild(entry, -1, nullptr);
    return true;
}

bool SpiritTuneAudioProcessor::setPhraseNoteBypassed(std::uint64_t startSample,
                                                            std::uint64_t endSample,
                                                            int midiNote, bool bypassed,
                                                             double startPpq, double endPpq) noexcept
{
    if (endSample < startSample || midiNote < 0 || midiNote >= 128)
        return false;

    const float offset = getPhraseNoteOffset(startSample, endSample, midiNote, startPpq, endPpq);
    if (!tuner.setPhraseNoteOffset(startSample, endSample, midiNote, offset, startPpq, endPpq)
        || !tuner.setPhraseNoteBypassed(startSample, endSample, midiNote, bypassed, startPpq, endPpq))
        return false;

    auto edits = parameters.state.getChildWithName("PhraseNoteEdits");
    if (!edits.isValid())
    {
        edits = juce::ValueTree("PhraseNoteEdits");
        parameters.state.addChild(edits, -1, nullptr);
    }

    juce::ValueTree entry;
    for (int i = 0; i < edits.getNumChildren(); ++i)
    {
        auto candidate = edits.getChild(i);
        const bool ppqValid = std::isfinite(startPpq) && std::isfinite(endPpq) && endPpq >= startPpq;
        const bool candidateHasPpq = candidate.hasProperty("startPpq") && candidate.hasProperty("endPpq");
        const bool samePpq = ppqValid && candidateHasPpq
            && spirit::ppqPositionsMatch(static_cast<double>(candidate.getProperty("startPpq")), startPpq)
            && spirit::ppqPositionsMatch(static_cast<double>(candidate.getProperty("endPpq")), endPpq);
        const bool sameSamples = (!ppqValid || !candidateHasPpq)
            && candidate.getProperty("start").toString().getLargeIntValue() == static_cast<juce::int64>(startSample)
            && candidate.getProperty("end").toString().getLargeIntValue() == static_cast<juce::int64>(endSample);
        if ((samePpq || sameSamples) && static_cast<int>(candidate.getProperty("note")) == midiNote)
        {
            entry = candidate;
            break;
        }
    }

    if (!entry.isValid())
    {
        entry = juce::ValueTree("Edit");
        entry.setProperty("start", juce::String(static_cast<juce::int64>(startSample)), nullptr);
        entry.setProperty("end", juce::String(static_cast<juce::int64>(endSample)), nullptr);
        entry.setProperty("note", midiNote, nullptr);
        entry.setProperty("semitones", offset, nullptr);
        if (std::isfinite(startPpq) && std::isfinite(endPpq) && endPpq >= startPpq)
        {
            entry.setProperty("startPpq", startPpq, nullptr);
            entry.setProperty("endPpq", endPpq, nullptr);
        }
        edits.addChild(entry, -1, nullptr);
    }
    // Keep the sample fallback current even when the edit is primarily
    // anchored to PPQ, and migrate legacy sample-only entries on first edit.
    entry.setProperty("start", juce::String(static_cast<juce::int64>(startSample)), nullptr);
    entry.setProperty("end", juce::String(static_cast<juce::int64>(endSample)), nullptr);
    if (std::isfinite(startPpq) && std::isfinite(endPpq) && endPpq >= startPpq)
    {
        entry.setProperty("startPpq", startPpq, nullptr);
        entry.setProperty("endPpq", endPpq, nullptr);
    }
    else
    {
        entry.removeProperty("startPpq", nullptr);
        entry.removeProperty("endPpq", nullptr);
    }
    entry.setProperty("bypassed", bypassed, nullptr);
    return true;
}

bool SpiritTuneAudioProcessor::isPhraseNoteBypassed(std::uint64_t startSample,
                                                     std::uint64_t endSample,
                                                     int midiNote, double startPpq, double endPpq) const noexcept
{
    const auto edits = parameters.state.getChildWithName("PhraseNoteEdits");
    for (int i = 0; i < edits.getNumChildren(); ++i)
    {
        const auto entry = edits.getChild(i);
        const bool ppqValid = std::isfinite(startPpq) && std::isfinite(endPpq) && endPpq >= startPpq;
        const bool entryHasPpq = entry.hasProperty("startPpq") && entry.hasProperty("endPpq");
        const bool samePpq = ppqValid && entryHasPpq
            && spirit::ppqPositionsMatch(static_cast<double>(entry.getProperty("startPpq")), startPpq)
            && spirit::ppqPositionsMatch(static_cast<double>(entry.getProperty("endPpq")), endPpq);
        const bool sameSamples = !entryHasPpq
            && entry.getProperty("start").toString().getLargeIntValue() == static_cast<juce::int64>(startSample)
            && entry.getProperty("end").toString().getLargeIntValue() == static_cast<juce::int64>(endSample);
        if ((samePpq || sameSamples) && static_cast<int>(entry.getProperty("note")) == midiNote)
            return static_cast<bool>(entry.getProperty("bypassed", false));
    }
    return false;
}

float SpiritTuneAudioProcessor::getPhraseNoteOffset(std::uint64_t startSample,
                                                     std::uint64_t endSample,
                                                     int midiNote, double startPpq,
                                                     double endPpq) const noexcept
{
    const auto edits = parameters.state.getChildWithName("PhraseNoteEdits");
    for (int i = 0; i < edits.getNumChildren(); ++i)
    {
        const auto entry = edits.getChild(i);
        const bool ppqValid = std::isfinite(startPpq) && std::isfinite(endPpq) && endPpq >= startPpq;
        const bool entryHasPpq = entry.hasProperty("startPpq") && entry.hasProperty("endPpq");
        const bool samePpq = ppqValid && entryHasPpq
            && spirit::ppqPositionsMatch(static_cast<double>(entry.getProperty("startPpq")), startPpq)
            && spirit::ppqPositionsMatch(static_cast<double>(entry.getProperty("endPpq")), endPpq);
        const bool sameSamples = (!ppqValid || !entryHasPpq)
            && entry.getProperty("start").toString().getLargeIntValue() == static_cast<juce::int64>(startSample)
            && entry.getProperty("end").toString().getLargeIntValue() == static_cast<juce::int64>(endSample);
        if ((samePpq || sameSamples) && static_cast<int>(entry.getProperty("note")) == midiNote)
            return static_cast<float>(entry.getProperty("semitones"));
    }
    return 0.0f;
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

    const auto phraseEdits = parameters.state.getChildWithName("PhraseNoteEdits");
    for (int i = 0; i < phraseEdits.getNumChildren(); ++i)
    {
        const auto entry = phraseEdits.getChild(i);
        const auto start = entry.getProperty("start").toString().getLargeIntValue();
        const auto end = entry.getProperty("end").toString().getLargeIntValue();
        const int note = static_cast<int>(entry.getProperty("note"));
        const float offset = static_cast<float>(entry.getProperty("semitones"));
        const double startPpq = entry.hasProperty("startPpq")
            ? static_cast<double>(entry.getProperty("startPpq")) : std::numeric_limits<double>::quiet_NaN();
        const double endPpq = entry.hasProperty("endPpq")
            ? static_cast<double>(entry.getProperty("endPpq")) : std::numeric_limits<double>::quiet_NaN();
        if (start >= 0 && end >= start && note >= 0 && note < 128 && std::isfinite(offset))
        {
            tuner.setPhraseNoteOffset(static_cast<std::uint64_t>(start),
                                      static_cast<std::uint64_t>(end), note,
                                      juce::jlimit(-12.0f, 12.0f, offset), startPpq, endPpq);
            tuner.setPhraseNoteBypassed(static_cast<std::uint64_t>(start),
                                        static_cast<std::uint64_t>(end), note,
                                        static_cast<bool>(entry.getProperty("bypassed", false)),
                                        startPpq, endPpq);
        }
    }
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new SpiritTuneAudioProcessor();
}
