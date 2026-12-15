# Experimental offline TD-PSOLA renderer

The offline renderer is an isolated experiment for evaluating the PSOLA grain scheduler and renderer. It does not participate in the plugin's realtime audio callback. The plugin's audible pitch-shifting path remains Signalsmith Stretch.

## Build

Configure the project with tests enabled, then build the renderer target:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON
cmake --build build --config Release --target SpiritTune_PsolaVocalRenderer
```

The executable is normally located at `build/SpiritTune_PsolaVocalRenderer` (or the active multi-configuration build directory).

## Usage

Fixed transposition:

```sh
./build/SpiritTune_PsolaVocalRenderer input.wav output.wav 7
```

Key/scale correction (key is an integer from 0 through 11; 0 is C):

```sh
./build/SpiritTune_PsolaVocalRenderer input.wav output.wav auto 0 minor 50
```

The optional arguments are key, scale (`major`, `minor`, or `chromatic`) and Tracking (0–100). For fixed-semitone mode, the transposition argument is limited to −12 through +12 semitones.

The tool accepts mono or stereo RIFF/WAVE PCM16/24/32 and IEEE float32/64 files at 8–384 kHz. It writes latency-trimmed IEEE float32 WAV while retaining the input duration and channel count.

## What is measured

The tool reports voiced-analysis acceptance, pitch-mark and grain counts, scheduler rejections/duplicates/overflows, missed or late grains, unavailable source support, full-coverage sample ratio, output peak/RMS, and internal latency. Scheduler counters are accumulated over every voiced segment, not just the final segment.

Samples without sufficient PSOLA overlap coverage are mixed from the original input. This is intended to preserve unvoiced consonants, breaths, silence and unsupported regions rather than creating artificial holes. The coverage value is not a phoneme classifier.

## Regression coverage

The isolated `vocal-psola-render --self-test` checks:

- Unity reconstruction on a periodic harmonic-rich source.
- Fixed and key/scale octave-up transposition.
- A mid-phrase target change from octave-up to unity.
- A rising portamento with 5 Hz vibrato, measured at multiple output windows after a +7-semitone shift.
- Dry-signal identity in regions outside a voiced island, with high-frequency consonant-like material.
- Grain coverage, scheduler completion, late-grain and unavailable-source safeguards.

These are deterministic synthetic regressions. A passing test validates the tested signal fixtures, not subjective audio quality or performance on every singer.

## Current limitations

- This is an offline evaluation executable, not an enabled realtime PSOLA mode.
- The current analysis is monophonic and intended for a lead vocal.
- Formant preservation, consonant behavior, vibrato character, transient integrity and musical quality still require listening tests with real vocals and comparison renders.
- The user's private recording has not yet been rendered through this C++ executable. No real-vocal quality result is claimed.
- macOS AU/VST3 build validation remains separate from the isolated Linux DSP tests; the latest macOS workflow attempt was cancelled before build completion.
