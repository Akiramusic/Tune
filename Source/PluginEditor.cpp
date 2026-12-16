#include "PluginEditor.h"
#include "TransportTimeline.h"

#include <algorithm>
#include <cmath>
#include <limits>

SpiritTuneAudioProcessorEditor::SpiritTuneAudioProcessorEditor(SpiritTuneAudioProcessor& p)
    : AudioProcessorEditor(&p), audioProcessor(p)
{
    setSize(800, 570);
    startTimerHz(30);

    // Restore manual pitch edits from the processor's session state.
    for (int note = 0; note < 128; ++note)
        manualNoteOffsets[static_cast<std::size_t>(note)] = audioProcessor.getManualNoteOffset(note);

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

    for (auto* button : { &undoButton, &redoButton, &bypassButton })
    {
        button->setColour(juce::TextButton::buttonColourId, juce::Colour(0xff25252d));
        button->setColour(juce::TextButton::buttonOnColourId, juce::Colour(0xffc5ff48));
        button->setColour(juce::TextButton::textColourOffId, juce::Colour(0xffe8e8ee));
        button->setColour(juce::TextButton::textColourOnId, juce::Colour(0xff111116));
        addAndMakeVisible(*button);
    }
    undoButton.onClick = [this] { undoEdit(); };
    redoButton.onClick = [this] { redoEdit(); };
    bypassButton.onClick = [this] { toggleSelectedBypass(); };
    undoButton.setEnabled(false);
    redoButton.setEnabled(false);
    bypassButton.setEnabled(false);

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

bool SpiritTuneAudioProcessorEditor::getPitchPlotBounds(juce::Rectangle<float>& bounds) const noexcept
{
    bounds = juce::Rectangle<float>(28.0f, 444.0f, 744.0f, 106.0f).reduced(12.0f, 12.0f);
    return true;
}

float SpiritTuneAudioProcessorEditor::pitchPlotYForMidi(float midi) const noexcept
{
    juce::Rectangle<float> plot;
    getPitchPlotBounds(plot);
    const float normalized = (midi - 36.0f) / 48.0f;
    return plot.getBottom() - juce::jlimit(0.0f, 1.0f, normalized) * plot.getHeight();
}

void SpiritTuneAudioProcessorEditor::mouseDown(const juce::MouseEvent& event)
{
    juce::Rectangle<float> plot;
    getPitchPlotBounds(plot);
    const auto point = event.position;
    if (!plot.contains(point))
        return;

    const std::size_t newestIndex = pitchHistoryCount > 0
        ? (pitchHistoryWrite + pitchHistoryCapacity - 1) % pitchHistoryCapacity : 0;
    if (pitchHistoryCount == 0)
        return;

    const std::uint64_t newestSample = pitchHistory[newestIndex].samplePosition;
    const double visibleSamples = std::max(8000.0, audioProcessor.getSampleRate()) * 5.0;
    float bestDistance = 18.0f;
    int bestNote = -1;
    std::uint64_t bestStartSample = 0;
    std::uint64_t bestEndSample = 0;
    double bestStartPpq = std::numeric_limits<double>::quiet_NaN();
    double bestEndPpq = std::numeric_limits<double>::quiet_NaN();

    for (std::size_t i = 0; i < noteSegmentCount; ++i)
    {
        const auto& segment = noteSegments[i];
        if (segment.startSample > newestSample
            || newestSample - segment.endSample > static_cast<std::uint64_t>(visibleSamples))
            continue;
        const auto visibleStart = std::max(segment.startSample,
            newestSample > static_cast<std::uint64_t>(visibleSamples)
                ? newestSample - static_cast<std::uint64_t>(visibleSamples) : 0u);
        const float leftAge = static_cast<float>(
            static_cast<double>(newestSample - visibleStart) / visibleSamples);
        const float rightAge = static_cast<float>(
            static_cast<double>(newestSample - segment.endSample) / visibleSamples);
        const float left = plot.getRight() - leftAge * plot.getWidth();
        const float right = plot.getRight() - rightAge * plot.getWidth();
        const float xDistance = point.x < left ? left - point.x
                             : (point.x > right ? point.x - right : 0.0f);
        const bool segmentBypassed = audioProcessor.isPhraseNoteBypassed(
            segment.startSample, segment.endSample, segment.targetMidiNote,
            segment.startPpq, segment.endPpq);
        const float displayedOffset = segmentBypassed ? 0.0f
            : audioProcessor.getPhraseNoteOffset(segment.startSample, segment.endSample,
                                                 segment.targetMidiNote, segment.startPpq, segment.endPpq);
        const float yDistance = std::abs(point.y - pitchPlotYForMidi(
            static_cast<float>(segment.targetMidiNote) + displayedOffset));
        const float distance = std::sqrt(xDistance * xDistance + yDistance * yDistance);
        if (distance < bestDistance)
        {
            bestDistance = distance;
            bestNote = segment.targetMidiNote;
            bestStartSample = segment.startSample;
            bestEndSample = segment.endSample;
            bestStartPpq = segment.startPpq;
            bestEndPpq = segment.endPpq;
        }
    }

    if (bestNote >= 0)
    {
        selectedTargetMidiNote = bestNote;
        selectedStartSample = bestStartSample;
        selectedEndSample = bestEndSample;
        selectedStartPpq = bestStartPpq;
        selectedEndPpq = bestEndPpq;
        dragStartY = point.y;
        dragStartOffset = audioProcessor.getPhraseNoteOffset(
            selectedStartSample, selectedEndSample, bestNote, selectedStartPpq, selectedEndPpq);
        dragStartBypassed = audioProcessor.isPhraseNoteBypassed(
            selectedStartSample, selectedEndSample, bestNote, selectedStartPpq, selectedEndPpq);
        dragChanged = false;
        bypassButton.setEnabled(true);
        bypassButton.setToggleState(dragStartBypassed, juce::dontSendNotification);
        bypassButton.setButtonText(dragStartBypassed ? "BYPASSED" : "BYPASS");
        repaint(24, 420, 752, 140);
    }
}

void SpiritTuneAudioProcessorEditor::mouseDrag(const juce::MouseEvent& event)
{
    if (selectedTargetMidiNote < 0)
        return;
    // Eight vertical pixels per semitone gives useful precision in the compact
    // editor. The offset is quantized to semitones for reliable note editing.
    const float semitoneDelta = (dragStartY - event.position.y) / 8.0f;
    const float offset = juce::jlimit(-12.0f, 12.0f,
        std::round(dragStartOffset + semitoneDelta));
    if (std::abs(offset - audioProcessor.getPhraseNoteOffset(
            selectedStartSample, selectedEndSample, selectedTargetMidiNote, selectedStartPpq, selectedEndPpq)) > 0.001f)
        dragChanged = true;
    audioProcessor.setPhraseNoteOffset(selectedStartSample, selectedEndSample,
                                        selectedTargetMidiNote, offset, selectedStartPpq, selectedEndPpq);
    repaint(24, 420, 752, 140);
}

void SpiritTuneAudioProcessorEditor::mouseUp(const juce::MouseEvent&)
{
    if (selectedTargetMidiNote < 0 || !dragChanged)
        return;

    const float afterOffset = audioProcessor.getPhraseNoteOffset(
        selectedStartSample, selectedEndSample, selectedTargetMidiNote, selectedStartPpq, selectedEndPpq);
    if (std::abs(afterOffset - dragStartOffset) > 0.001f)
        recordEdit({ selectedStartSample, selectedEndSample, selectedTargetMidiNote,
                     dragStartOffset, afterOffset, dragStartBypassed, dragStartBypassed, selectedStartPpq, selectedEndPpq });
    dragChanged = false;
    repaint(24, 420, 752, 140);
}

void SpiritTuneAudioProcessorEditor::recordEdit(const EditCommand& command)
{
    undoStack.push_back(command);
    if (undoStack.size() > 100)
        undoStack.erase(undoStack.begin());
    redoStack.clear();
    undoButton.setEnabled(!undoStack.empty());
    redoButton.setEnabled(false);
}

void SpiritTuneAudioProcessorEditor::applyEditState(const EditCommand& command, bool useAfter)
{
    const float offset = useAfter ? command.afterOffset : command.beforeOffset;
    const bool bypassed = useAfter ? command.afterBypassed : command.beforeBypassed;
    audioProcessor.setPhraseNoteOffset(command.startSample, command.endSample,
                                        command.midiNote, offset, command.startPpq, command.endPpq);
    audioProcessor.setPhraseNoteBypassed(command.startSample, command.endSample,
                                          command.midiNote, bypassed, command.startPpq, command.endPpq);
    selectedTargetMidiNote = command.midiNote;
    selectedStartSample = command.startSample;
    selectedEndSample = command.endSample;
    selectedStartPpq = command.startPpq;
    selectedEndPpq = command.endPpq;
    bypassButton.setEnabled(true);
    bypassButton.setToggleState(bypassed, juce::dontSendNotification);
    bypassButton.setButtonText(bypassed ? "BYPASSED" : "BYPASS");
    repaint(24, 420, 752, 140);
}

void SpiritTuneAudioProcessorEditor::undoEdit()
{
    if (undoStack.empty())
        return;
    const auto command = undoStack.back();
    undoStack.pop_back();
    applyEditState(command, false);
    redoStack.push_back(command);
    undoButton.setEnabled(!undoStack.empty());
    redoButton.setEnabled(true);
}

void SpiritTuneAudioProcessorEditor::redoEdit()
{
    if (redoStack.empty())
        return;
    const auto command = redoStack.back();
    redoStack.pop_back();
    applyEditState(command, true);
    undoStack.push_back(command);
    undoButton.setEnabled(true);
    redoButton.setEnabled(!redoStack.empty());
}

void SpiritTuneAudioProcessorEditor::toggleSelectedBypass()
{
    if (selectedTargetMidiNote < 0)
        return;
    const bool before = audioProcessor.isPhraseNoteBypassed(
        selectedStartSample, selectedEndSample, selectedTargetMidiNote, selectedStartPpq, selectedEndPpq);
    const float offset = audioProcessor.getPhraseNoteOffset(
        selectedStartSample, selectedEndSample, selectedTargetMidiNote, selectedStartPpq, selectedEndPpq);
    const bool after = !before;
    if (!audioProcessor.setPhraseNoteBypassed(selectedStartSample, selectedEndSample,
                                               selectedTargetMidiNote, after, selectedStartPpq, selectedEndPpq))
        return;
    recordEdit({ selectedStartSample, selectedEndSample, selectedTargetMidiNote,
                 offset, offset, before, after, selectedStartPpq, selectedEndPpq });
    bypassButton.setToggleState(after, juce::dontSendNotification);
    bypassButton.setButtonText(after ? "BYPASSED" : "BYPASS");
    repaint(24, 420, 752, 140);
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
    drawPitchEditor(g);
}

void SpiritTuneAudioProcessorEditor::timerCallback()
{
    spirit::PitchFrame frame;
    bool receivedFrame = false;
    while (audioProcessor.popPitchFrame(frame))
    {
        // A transport restart or sample-rate re-prepare can reset the sample
        // clock. Start a fresh visible trace rather than drawing backwards.
        if (pitchHistoryCount > 0 && frame.samplePosition < lastSamplePosition)
        {
            pitchHistoryWrite = 0;
            pitchHistoryCount = 0;
        }

        pitchHistory[pitchHistoryWrite] = frame;
        pitchHistoryWrite = (pitchHistoryWrite + 1) % pitchHistoryCapacity;
        pitchHistoryCount = std::min(pitchHistoryCount + 1, pitchHistoryCapacity);
        lastSamplePosition = frame.samplePosition;
        receivedFrame = true;
    }
    if (receivedFrame)
    {
        rebuildNoteSegments();
        updateLocalPitchInsight();
        repaint(24, 420, 752, 140);
    }
}

void SpiritTuneAudioProcessorEditor::updateLocalPitchInsight()
{
    // Transparent, deterministic on-device diagnostics. This is the first
    // local SPIRIT AI layer; it uses no network and never runs in processBlock.
    constexpr std::size_t framesToInspect = 128;
    const std::size_t count = std::min(pitchHistoryCount, framesToInspect);
    double confidenceSum = 0.0;
    double absoluteDeviationSum = 0.0;
    float minimumDeviation = 1000.0f;
    float maximumDeviation = -1000.0f;
    std::size_t voicedCount = 0;

    for (std::size_t i = 0; i < count; ++i)
    {
        const std::size_t index = (pitchHistoryWrite + pitchHistoryCapacity
                                  - 1 - i) % pitchHistoryCapacity;
        const auto& frame = pitchHistory[index];
        if (!frame.voiced || frame.targetMidiNote < 0)
            continue;

        const float deviation = frame.midiNote - static_cast<float>(frame.targetMidiNote);
        confidenceSum += frame.confidence;
        absoluteDeviationSum += std::abs(deviation);
        minimumDeviation = std::min(minimumDeviation, deviation);
        maximumDeviation = std::max(maximumDeviation, deviation);
        ++voicedCount;
    }

    if (voicedCount < 8)
    {
        localPitchInsight = "Waiting for a stable vocal signal...";
        return;
    }

    const double averageConfidence = confidenceSum / static_cast<double>(voicedCount);
    const double averageDeviationCents = 100.0 * absoluteDeviationSum
                                       / static_cast<double>(voicedCount);
    const float pitchRange = maximumDeviation - minimumDeviation;

    // Find the strongest sustained per-note offset, rather than averaging
    // every note together and hiding one consistently sharp/flat phrase.
    float largestNoteError = 0.0f;
    for (std::size_t i = 0; i < noteSegmentCount; ++i)
    {
        const auto& segment = noteSegments[i];
        if (segment.frameCount < 4 || segment.meanConfidence < 0.55f)
            continue;
        const float error = segment.meanMidiNote - static_cast<float>(segment.targetMidiNote);
        if (std::abs(error) > std::abs(largestNoteError))
            largestNoteError = error;
    }

    if (averageConfidence < 0.55)
        localPitchInsight = "Low pitch confidence — reduce bleed or improve the input level.";
    else if (std::abs(largestNoteError) > 0.35f)
    {
        const int cents = juce::roundToInt(std::abs(largestNoteError) * 100.0f);
        localPitchInsight = "Note segment is about " + juce::String(cents) + " cents "
                          + (largestNoteError < 0.0f ? "flat" : "sharp")
                          + " — review Retune and Flex-Tune.";
    }
    else if (averageDeviationCents > 38.0 && pitchRange < 0.55f)
        localPitchInsight = "Possible pitch drift — try a faster Retune setting.";
    else if (pitchRange > 0.75f)
        localPitchInsight = "Wide pitch movement — review Vibrato and Flex-Tune.";
    else
        localPitchInsight = "Pitch tracking looks stable.";
}


void SpiritTuneAudioProcessorEditor::rebuildNoteSegments()
{
    noteSegmentCount = 0;
    const double sampleRate = std::max(8000.0, audioProcessor.getSampleRate());
    const std::uint64_t maximumGap = static_cast<std::uint64_t>(sampleRate * 0.08);

    PitchNoteSegment current;
    double pitchSum = 0.0;
    double confidenceSum = 0.0;
    bool active = false;
    spirit::PitchFrame previousVoicedFrame {};
    bool hasPreviousVoicedFrame = false;

    const auto finishSegment = [this, &current, &pitchSum, &confidenceSum, &active]()
    {
        if (active && current.frameCount >= 3 && noteSegmentCount < noteSegmentCapacity)
        {
            current.meanMidiNote = static_cast<float>(pitchSum / current.frameCount);
            current.meanConfidence = static_cast<float>(confidenceSum / current.frameCount);
            noteSegments[noteSegmentCount++] = current;
        }
        active = false;
        current = {};
        pitchSum = 0.0;
        confidenceSum = 0.0;
    };

    // Segment only in the editor thread. The audio callback publishes immutable
    // pitch frames and never performs note grouping or dynamic allocation.
    for (std::size_t i = 0; i < pitchHistoryCount; ++i)
    {
        const std::size_t index = (pitchHistoryWrite + pitchHistoryCapacity
                                  - pitchHistoryCount + i) % pitchHistoryCapacity;
        const auto& frame = pitchHistory[index];
        if (!frame.voiced || frame.targetMidiNote < 0)
        {
            finishSegment();
            hasPreviousVoicedFrame = false;
            continue;
        }

        const bool noteChanged = active && frame.targetMidiNote != current.targetMidiNote;
        const bool gapTooLarge = active && frame.samplePosition > current.endSample
                              && frame.samplePosition - current.endSample > maximumGap;
        const bool canSplitAtMidpoint = noteChanged && !gapTooLarge && hasPreviousVoicedFrame
            && frame.samplePosition >= previousVoicedFrame.samplePosition;

        // Adjacent notes share the exact midpoint between their analysis
        // timestamps. The previous phrase ends there and the next begins there.
        const auto boundarySample = canSplitAtMidpoint
            ? spirit::midpointSample(previousVoicedFrame.samplePosition, frame.samplePosition)
            : frame.samplePosition;
        const double boundaryPpq = canSplitAtMidpoint
            ? spirit::midpointPpq(previousVoicedFrame.ppqPosition, frame.ppqPosition)
            : frame.ppqPosition;

        if (noteChanged || gapTooLarge)
        {
            if (canSplitAtMidpoint)
            {
                current.endSample = boundarySample;
                current.endPpq = boundaryPpq;
            }
            finishSegment();
        }

        if (!active)
        {
            current.startSample = noteChanged && canSplitAtMidpoint
                ? boundarySample : frame.samplePosition;
            current.endSample = frame.samplePosition;
            current.startPpq = noteChanged && canSplitAtMidpoint
                ? boundaryPpq : frame.ppqPosition;
            current.endPpq = frame.ppqPosition;
            current.targetMidiNote = frame.targetMidiNote;
            active = true;
        }

        current.endSample = frame.samplePosition;
        if (std::isfinite(frame.ppqPosition)) current.endPpq = frame.ppqPosition;
        if (current.frameCount < std::numeric_limits<std::uint16_t>::max())
            ++current.frameCount;
        pitchSum += frame.midiNote;
        confidenceSum += frame.confidence;
        previousVoicedFrame = frame;
        hasPreviousVoicedFrame = true;
    }
    finishSegment();
}

void SpiritTuneAudioProcessorEditor::drawPitchEditor(juce::Graphics& g)
{
    const juce::Rectangle<float> panel(28.0f, 444.0f, 744.0f, 106.0f);
    g.setColour(juce::Colour(0xff19191f));
    g.fillRoundedRectangle(panel, 8.0f);

    g.setColour(juce::Colour(0xffc5ff48));
    g.setFont(juce::Font(12.0f, juce::Font::bold));
    g.drawText("PITCH EDITOR", 40, 426, 150, 16, juce::Justification::left);
    g.setColour(juce::Colour(0xff777783));
    g.setFont(juce::Font(9.0f));
    g.drawText("SPIRIT AI  /  LOCAL RULES", 190, 426, 160, 16,
               juce::Justification::left);
    g.setColour(juce::Colour(0xffb8b8c2));
    g.setFont(juce::Font(9.0f));
    const juce::String editStatus = selectedTargetMidiNote >= 0
        ? "EDIT MIDI " + juce::String(selectedTargetMidiNote) + "  "
          + juce::String(audioProcessor.getPhraseNoteOffset(
                selectedStartSample, selectedEndSample, selectedTargetMidiNote,
                 selectedStartPpq, selectedEndPpq), 0) + " st"
        : "CLICK + DRAG NOTE TO EDIT";
    g.drawText(editStatus, 350, 426, 150, 16, juce::Justification::right, true);

    const auto plot = panel.reduced(12.0f, 12.0f);
    constexpr float lowestMidi = 36.0f;
    constexpr float highestMidi = 84.0f;
    const auto yForMidi = [&plot](float midi)
    {
        const float normalized = (midi - lowestMidi) / (highestMidi - lowestMidi);
        return plot.getBottom() - juce::jlimit(0.0f, 1.0f, normalized) * plot.getHeight();
    };

    g.setColour(juce::Colour(0xff303039));
    for (int midi = 36; midi <= 84; midi += 12)
    {
        const float y = yForMidi(static_cast<float>(midi));
        g.drawHorizontalLine(static_cast<int>(y), plot.getX(), plot.getRight());
        g.setColour(juce::Colour(0xff777783));
        g.setFont(juce::Font(9.0f));
        const juce::String octave = juce::String(midi / 12 - 1);
        g.drawText("C" + octave, 40, static_cast<int>(y) - 9, 22, 14,
                   juce::Justification::left);
        g.setColour(juce::Colour(0xff303039));
    }


    // Stable note blocks sit behind the raw pitch trace. Their horizontal
    // extent comes from captured sample positions, not wall-clock repaint time.
    if (pitchHistoryCount > 0)
    {
        const std::size_t newestIndex = (pitchHistoryWrite + pitchHistoryCapacity - 1)
                                      % pitchHistoryCapacity;
        const std::uint64_t newestSample = pitchHistory[newestIndex].samplePosition;
        const double sampleRate = std::max(8000.0, audioProcessor.getSampleRate());
        const double visibleSamples = sampleRate * 5.0;
        for (std::size_t i = 0; i < noteSegmentCount; ++i)
        {
            const auto& segment = noteSegments[i];
            if (segment.startSample > newestSample
                || newestSample - segment.endSample > static_cast<std::uint64_t>(visibleSamples))
                continue;

            const std::uint64_t visibleStart = std::max(segment.startSample,
                newestSample > static_cast<std::uint64_t>(visibleSamples)
                    ? newestSample - static_cast<std::uint64_t>(visibleSamples) : 0u);
            const float leftAge = static_cast<float>(
                static_cast<double>(newestSample - visibleStart) / visibleSamples);
            const float rightAge = static_cast<float>(
                static_cast<double>(newestSample - segment.endSample) / visibleSamples);
            const float left = plot.getRight() - leftAge * plot.getWidth();
            const float right = plot.getRight() - rightAge * plot.getWidth();
            const bool bypassed = audioProcessor.isPhraseNoteBypassed(
                segment.startSample, segment.endSample, segment.targetMidiNote,
                    segment.startPpq, segment.endPpq);
            const float noteOffset = bypassed ? 0.0f
                : audioProcessor.getPhraseNoteOffset(
                    segment.startSample, segment.endSample, segment.targetMidiNote,
                     segment.startPpq, segment.endPpq);
            const float y = yForMidi(static_cast<float>(segment.targetMidiNote) + noteOffset);
            const bool selected = selectedTargetMidiNote == segment.targetMidiNote
                               && selectedStartSample == segment.startSample;
            const float blockWidth = std::max(2.0f, right - left);
            const float alpha = juce::jlimit(0.18f, 0.58f, 0.18f + segment.meanConfidence * 0.4f);
            const auto noteColour = bypassed ? juce::Colour(0xff777783)
                                             : juce::Colour(0xffc5ff48);
            g.setColour(selected ? juce::Colour(0xffffd166) : noteColour.withAlpha(alpha));
            g.fillRoundedRectangle(left, y - (selected ? 4.0f : 3.0f), blockWidth,
                                   selected ? 8.0f : 6.0f, 2.0f);
        }
    }

    if (pitchHistoryCount == 0)
    {
        g.setColour(juce::Colour(0xff777783));
        g.setFont(juce::Font(11.0f));
        g.drawText("Play or record a vocal to see detected pitch here.",
                   plot.toNearestInt(), juce::Justification::centred);
        return;
    }

    const std::size_t newestIndex = (pitchHistoryWrite + pitchHistoryCapacity - 1)
                                  % pitchHistoryCapacity;
    const std::uint64_t newestSample = pitchHistory[newestIndex].samplePosition;
    const double sampleRate = std::max(8000.0, audioProcessor.getSampleRate());
    const double visibleSamples = sampleRate * 5.0;

    juce::Path pitchPath;
    bool pathStarted = false;
    std::uint64_t previousSample = 0;
    for (std::size_t i = 0; i < pitchHistoryCount; ++i)
    {
        const std::size_t index = (pitchHistoryWrite + pitchHistoryCapacity
                                  - pitchHistoryCount + i) % pitchHistoryCapacity;
        const auto& point = pitchHistory[index];
        if (point.samplePosition > newestSample)
        {
            pathStarted = false;
            continue;
        }

        const auto ageSamples = newestSample - point.samplePosition;
        if (static_cast<double>(ageSamples) > visibleSamples)
        {
            pathStarted = false;
            continue;
        }

        const float age = static_cast<float>(static_cast<double>(ageSamples) / visibleSamples);
        const float x = plot.getRight() - age * plot.getWidth();
        if (!point.voiced)
        {
            pathStarted = false;
            previousSample = point.samplePosition;
            continue;
        }

        if (pathStarted && point.samplePosition - previousSample
                               > static_cast<std::uint64_t>(sampleRate * 0.08))
            pathStarted = false;

        const float y = yForMidi(point.midiNote);
        if (!pathStarted)
        {
            pitchPath.startNewSubPath(x, y);
            pathStarted = true;
        }
        else
            pitchPath.lineTo(x, y);

        const float targetY = yForMidi(static_cast<float>(point.targetMidiNote));
        g.setColour(juce::Colour(0xffc5ff48).withAlpha(0.35f + 0.65f * point.confidence));
        g.fillEllipse(x - 2.0f, targetY - 2.0f, 4.0f, 4.0f);
        previousSample = point.samplePosition;
    }

    g.setColour(juce::Colour(0xffe8e8ee));
    g.strokePath(pitchPath, juce::PathStrokeType(1.5f));
    g.setColour(juce::Colour(0xff777783));
    g.setFont(juce::Font(9.0f));
    g.drawText("5 s", plot.getX(), plot.getBottom() - 10.0f, 24.0f, 10.0f,
               juce::Justification::left);
    g.drawText("NOW", plot.getRight() - 30.0f, plot.getBottom() - 10.0f, 28.0f, 10.0f,
               juce::Justification::right);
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
    undoButton.setBounds(510, 422, 52, 20);
    redoButton.setBounds(566, 422, 52, 20);
    bypassButton.setBounds(622, 422, 76, 20);
}
