# SPIRIT TUNE

A native vocal pitch-correction plugin built with C++17 and JUCE.

## Current implementation

- AU and VST3 plugin targets for macOS.
- Monophonic vocal pitch detection using a fixed-window YIN detector.
- Key and scale quantization (major, minor, chromatic), plus vocal input ranges (Soprano, Alto/Tenor, Low Male, Instrument).
- Sample-rate-aware analysis for common 44.1–192 kHz DAW sessions.
- Real-time pitch shifting using Signalsmith Stretch.
- Retune Speed, Humanize-on-sustained-notes, Flex-Tune tolerance, Tracking sensitivity, periodicity-gated natural-vibrato preservation, scale-boundary note hysteresis, and smoothed formant shift controls.
- Stereo pitch analysis with smoothed channel-energy selection and hysteresis to prevent left/right channel hopping.
- HYPERPOP macro tightens the tuning window, accelerates retuning, and adds a restrained formant lift for a more synthetic vocal character.
- Modern response and instant Hard Tune response.
- Parameter state saved through JUCE AudioProcessorValueTreeState.
- Live five-second, sample-clocked pitch-capture lane in the editor, fed by a bounded lock-free single-producer/single-consumer queue; gaps and transport clock resets are handled without blocking the audio thread.
- Fixed-capacity note segmentation in the editor: adjacent voiced frames are grouped into note blocks by target pitch and continuity, with mean pitch/confidence metadata. Blocks are drawn behind the raw pitch trace using sample-position timing; segmentation runs only on the UI thread.
- First SPIRIT AI local-diagnostics prototype: deterministic on-device checks for low pitch confidence, the largest sustained sharp/flat note segment, possible pitch drift, and wide pitch movement. It runs on the UI timer, not in the audio callback, and makes no network calls.
- Pitch detector regression tests (A4 at 44.1 kHz, A3 at 96 kHz, silence rejection, MIDI conversion and scale quantization).

## Important limitations

This is an early functional DSP milestone, not yet a finished commercial-grade Auto-Tune replacement. The current detector is monophonic and intended for a lead vocal or other single-pitch source. The vibrato-preservation stage is an initial periodicity-gated implementation and still needs listening tests across singers and styles. A dedicated Classic algorithm, editable note segments, playback-linked per-note correction/bypass, scale learning, and trained SPIRIT AI are not implemented yet. The Pitch Editor now supports selecting and vertically dragging a detected note block. The edit applies a bounded semitone offset in real time through an atomic per-MIDI-note override. Corrections are stored in a `ManualNoteEdits` child of the APVTS state and are restored when the host recalls the plugin state or preset. This first editing pass is MIDI-note scoped: every occurrence of the same MIDI note is affected, rather than only one captured phrase segment. Playback-linked phrase-specific edits, per-note bypass, and undo are still future work. The current formant stage is based on a general-purpose polyphonic pitch/time stretcher and needs listening tests against real vocals.

## Architecture

- The audio callback uses preallocated buffers and fixed-size analysis storage.
- Pitch detection runs at a fixed cadence and does not allocate memory.
- Pitch shifting is performed by Signalsmith Stretch.
- SPIRIT AI is planned as a separate offline/local analysis subsystem; it must not run inside the audio callback or require an internet connection at runtime.

## Dependencies and licensing

- JUCE 8.0.6
- Signalsmith Stretch (MIT): https://github.com/Signalsmith-Audio/signalsmith-stretch
- Signalsmith Linear (fetched by Signalsmith Stretch)

The build downloads dependencies during configuration. No network connection is required by the plugin at runtime.

## Build requirements

- macOS with Xcode Command Line Tools
- CMake 3.24+
- C++17
- Internet access for the initial dependency download

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --config Release --target SpiritTune_AU SpiritTune_VST3
ctest --test-dir build -C Release --output-on-failure
```
