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
## Real-recording exercise (2026-12-15)

The compiled C++ renderer and mark diagnostic were run locally against a private 134.163-second stereo PCM24 / 44.1 kHz WAV. The recording itself was not committed to this public repository.

- Initial C++ diagnostic: 6,601 voiced frames, 4,934 quality-accepted frames (74.7% of voiced frames), and 1,373 phase-continuity rejections.
- Investigation found that the overlap gate compared marks inside the previous frame's right-edge support tail, where the previous correlation analyzer could not yet validate a mark.
- The gate now excludes only this unsupported tail (the analyzer's 0.10-period forward-template support plus its two-sample search boundary). A regression verifies that a newly supportable edge mark is accepted while a genuine half-cycle phase splice is still rejected.
- After this correction, the same C++ diagnostic accepted 6,117 of 6,601 voiced frames (92.7%); phase-continuity rejections fell from 1,373 to 189 (86.2% fewer).
- The C++ +3-semitone render produced 313 voiced segments (previously 819), 20,472 rendered grains, 56.3% full-coverage samples, and zero renderer late-grain, unavailable-source, rejected-grain, unrendered-event or scheduler late-synthesis-mark counts. No segment reported scheduler lateness.
- The offline scheduler now stops scheduling after the final source mark can no longer provide the required future-mark support. The synthetic self-test also gates scheduler late-synthesis-mark catch-up to at most one.
- An exploratory YIN comparison on 2,815 matched candidate frames in the first 60 seconds measured a median +2.98-semitone shift for the +3 render (10th–90th percentile +2.33 to +3.24). This is not a calibrated vocal-only pitch-accuracy score; accompaniment or layered voices can influence the candidate F0.
- The unity render is not transparent against the original full mix (waveform NRMSE 0.923), even though adjacent-sample large-step counts did not increase in a coarse check. This is a significant real-recording quality limitation, not something the synthetic regression can rule out.
- These numbers establish that the C++ executable runs on this particular recording. They do not establish commercial-quality sound, formant fidelity or artifact-free performance. The renderer applies PSOLA to all channels wherever coverage exists, using a mono analysis signal, so a clean isolated vocal stem is the preferred quality-evaluation input.

macOS AU/VST3 build validation remains separate from the isolated Linux DSP tests; the latest macOS workflow attempt was cancelled before build completion.


## Unity phase-alignment follow-up (2026-12-15)

The earlier private full-mix exercise reported a unity waveform NRMSE of 0.923. One concrete failure mode was nearest-cycle source-mark snapping even when the requested pitch ratio was exactly 1:1: the chosen source mark could differ from the source time represented by the output centre, introducing avoidable phase/time displacement.

The scheduler now keeps the exact fixed-latency source mapping at unity (sourceMarkSample = outputMarkSample - latencySamples). It still uses adjacent detected marks to obtain local period geometry for grain support. The non-unity nearest-cycle selection and pitch-shift path are unchanged.

Regression coverage now includes:
- A variable-period mark sequence that verifies exact source/output latency alignment at unity.
- An end-to-end dynamic vocal fixture with portamento and vibrato that checks the rendered unity waveform against its source.
- unity_nrmse and unity_max_abs_error diagnostics when the offline renderer is run with a fixed 0-semitone request.

The Clang AddressSanitizer/UndefinedBehaviorSanitizer workflow passed, including the offline PSOLA self-test, after this change. The reported 0.923 value is the pre-fix real-recording measurement; it has not yet been re-measured on that private recording. A passing synthetic regression is not a substitute for that real-vocal rerun.
