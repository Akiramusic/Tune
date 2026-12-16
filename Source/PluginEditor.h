#pragma once

// The processor header pulls in RealtimeTuner/Signalsmith first, ensuring
// Apple Accelerate headers are parsed before JuceHeader.h imports namespace juce.
#include "PluginProcessor.h"

#include <JuceHeader.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>
#include "PluginProcessor.h"

class SpiritTuneAudioProcessorEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit SpiritTuneAudioProcessorEditor(SpiritTuneAudioProcessor&);
    ~SpiritTuneAudioProcessorEditor() override = default;

    void paint(juce::Graphics&) override;
    void resized() override;
    void timerCallback() override;
    void mouseDown(const juce::MouseEvent&) override;
    void mouseDrag(const juce::MouseEvent&) override;
    void mouseUp(const juce::MouseEvent&) override;

private:
    SpiritTuneAudioProcessor& audioProcessor;

    juce::Slider retuneSpeed, humanize, flexTune, tracking, formant, vibrato, hyperpop;
    juce::ComboBox keySelector, scaleSelector, modeSelector, inputTypeSelector;
    juce::TextButton undoButton { "UNDO" }, redoButton { "REDO" }, bypassButton { "BYPASS" };
    struct EditCommand
    {
        std::uint64_t startSample = 0, endSample = 0;
        int midiNote = -1;
        float beforeOffset = 0.0f, afterOffset = 0.0f;
        bool beforeBypassed = false, afterBypassed = false;
        double startPpq = std::numeric_limits<double>::quiet_NaN();
        double endPpq = std::numeric_limits<double>::quiet_NaN();
    };
    std::vector<EditCommand> undoStack, redoStack;
    bool dragChanged = false;
    bool dragStartBypassed = false;
    void recordEdit(const EditCommand&);
    void applyEditState(const EditCommand&, bool useAfter);
    void undoEdit();
    void redoEdit();
    void toggleSelectedBypass();
    static constexpr std::size_t pitchHistoryCapacity = 512;
    struct PitchNoteSegment
    {
        std::uint64_t startSample = 0;
        std::uint64_t endSample = 0;
        double startPpq = std::numeric_limits<double>::quiet_NaN();
        double endPpq = std::numeric_limits<double>::quiet_NaN();
        int targetMidiNote = -1;
        float meanMidiNote = 0.0f;
        float meanConfidence = 0.0f;
        std::uint16_t frameCount = 0;
    };
    static constexpr std::size_t noteSegmentCapacity = 128;
    std::array<PitchNoteSegment, noteSegmentCapacity> noteSegments {};
    std::size_t noteSegmentCount = 0;
    std::array<float, 128> manualNoteOffsets {};
    int selectedTargetMidiNote = -1;
    std::uint64_t selectedStartSample = 0;
    std::uint64_t selectedEndSample = 0;
    double selectedStartPpq = std::numeric_limits<double>::quiet_NaN();
    double selectedEndPpq = std::numeric_limits<double>::quiet_NaN();
    float dragStartY = 0.0f;
    float dragStartOffset = 0.0f;
    std::array<spirit::PitchFrame, pitchHistoryCapacity> pitchHistory {};
    std::size_t pitchHistoryWrite = 0;
    std::size_t pitchHistoryCount = 0;
    std::uint64_t lastSamplePosition = 0;
    juce::String localPitchInsight { "Waiting for vocal input..." };
    void updateLocalPitchInsight();
    void rebuildNoteSegments();
    void drawPitchEditor(juce::Graphics& g);
    float pitchPlotYForMidi(float midi) const noexcept;
    bool getPitchPlotBounds(juce::Rectangle<float>& bounds) const noexcept;

    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ComboAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    std::unique_ptr<SliderAttachment> retuneAttachment, humanizeAttachment,
        flexAttachment, trackingAttachment, formantAttachment, vibratoAttachment, hyperpopAttachment;
    std::unique_ptr<ComboAttachment> keyAttachment, scaleAttachment, modeAttachment, inputTypeAttachment;

    void styleSlider(juce::Slider&, const juce::String&);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SpiritTuneAudioProcessorEditor)
};
