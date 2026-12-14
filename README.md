# SPIRIT TUNE

A native vocal tuning plugin project built with C++ and JUCE.

## Targets
- macOS Audio Unit (AU)
- VST3
- Ableton Live compatibility
- Local-first analysis architecture for SPIRIT AI

## Planned features
- Automatic pitch correction: Retune Speed, Humanize, Flex-Tune
- Key and scale selection
- Formant and vibrato controls
- Manual Pitch Editor
- HYPERPOP macro
- SPIRIT AI: offline vocal analysis and correction suggestions

## Architecture principles
- The audio callback must remain real-time safe.
- Analysis and AI inference run outside the audio callback.
- SPIRIT AI is designed to work locally without an internet connection at runtime.
- Suggestions are reviewable; the user remains in control of applying edits.

## Build requirements
- macOS with Xcode Command Line Tools
- CMake 3.22+
- C++17
- Internet access for the initial JUCE FetchContent download

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --target SpiritTune_AU SpiritTune_VST3
```

The first milestone is the compilable plugin foundation. The current audio processor is intentionally transparent/pass-through; pitch detection and correction are subsequent milestones and are not yet implemented.
