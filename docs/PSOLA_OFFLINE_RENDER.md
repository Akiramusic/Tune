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
- A multi-vowel formant-envelope bank using six separated F1/F2/F3 profiles, three input-F0 regions, and both upward and downward five-semitone shifts. The bank reports each case and mean/maximum envelope RMSE; these are diagnostics, not calibrated perceptual pass thresholds.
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


## Private full-mix validation with En la wii.mp3 (2026-12-15)

A local MP3 upload was decoded to float32 WAV for offline analysis. The source is 134.163 seconds, stereo, 44.1 kHz. Listening confirms that it contains accompaniment and vocal material together; it is not an isolated vocal stem. The audio remained local and was not committed to the repository.

The source diagnostic reported 11,552 analysis frames, 6,594 YIN-voiced frames, 6,391 valid pitch-mark frames and 6,105 quality-accepted frames (92.6% of voiced frames). It reported 195 phase-discontinuity rejections, 41 detector-disagreement rejections, 320 accepted voiced segments, and 18,281 collected marks. The rejected frames also include unvoiced material, which is intentionally not sent through PSOLA.

A fixed 0-semitone PSOLA render processed 17,234 grains with zero late grains, unavailable-source grains, rejected grains, unrendered events, scheduler lateness or timeline discontinuities. Its full-coverage sample ratio was 55.4%; unsupported/partially covered samples retain a dry contribution. Comparing the float32 source and output directly gave unity NRMSE 4.2068e-8 and maximum absolute error 5.9605e-8. This confirms effectively transparent reconstruction on this full-mix file, superseding the earlier pre-fix unity NRMSE of 0.923 for the prior renderer revision.

For a directional pitch comparison, the original input's accepted YIN-voiced frames were time-matched against each +3 render's YIN estimates. PSOLA had 5,938 matched frames: median measured shift +300.04 cents, median absolute error to +300 cents 7.71 cents, 90th-percentile absolute error 34.23 cents, and 90.4% within +/-35 cents. Signalsmith had 5,860 matched frames: median +304.64 cents, median absolute error 7.10 cents, 90th-percentile absolute error 37.34 cents, and 89.2% within +/-35 cents. These are not ground-truth pitch-accuracy scores: YIN is analysing a complete musical mix without manually annotated vocal F0, so accompaniment and layered sources can influence the measurements. The two results are close and do not establish that one engine sounds better.

The same mark gate applied to the rendered +3 outputs found 5,896 accepted frames / 145 phase-discontinuity rejections on PSOLA output, versus 5,088 accepted frames / 817 phase-discontinuity rejections on Signalsmith output. These are diagnostic eligibility counts on the mixed waveform, not a subjective quality score or proof of improved formants.

A new offline harmonic-envelope proxy now compares smoothed partial levels from 250 Hz to 4.5 kHz on a 100 Hz grid, using a Hann-windowed analysis and 180 Hz Gaussian smoothing. The envelope is mean-normalised in dB, so global gain does not dominate the comparison. A gain-invariance regression scales the reference by 0.37 and measures only 1.11e-7 dB RMSE, confirming numerical gain independence for this fixture. This proxy is not LPC formant tracking or a perceptual score.

On the synthetic 220 Hz vowel shifted upward by five semitones, PSOLA measured 1.19 dB envelope RMSE against the matching output-F0 reference. Signalsmith with formant compensation and factor 1.0 measured 24.19 dB after the output F0 was refined by autocorrelation. An offline factor sweep gave 22.17 dB at 0.75, 20.27 dB at 0.875, 24.19 dB at 1.0, 27.53 dB at 1.125 and 33.41 dB at 1.333. For a five-semitone downward shift, the same factors gave 12.49, 10.37, 8.77, 7.34 and 13.55 dB respectively. The best tested factor therefore differed by direction (0.875 upward, 1.125 downward), and even those best values leave substantial residual error.

These are controlled synthetic-vowel diagnostics, not validated settings for real singers. The tests do not cover a range of vowel formants, vocal registers, vibrato, breathiness, consonants or changing pitch contours. No formant-factor sweep value has been applied as a live default. The result is evidence that the current Signalsmith compensation needs further study, not grounds to hard-code one correction curve or claim that PSOLA is already ready to replace the active engine.
A waveform-level transition regression now exercises the aligned mixer with two copies of the same 220 Hz sinusoid on different latency timelines (Signalsmith intrinsic delay 100 samples; PSOLA 90 samples plus 10 samples of compensation). It primes the compensation history before entry, applies a 20 ms fade-in and a 10 ms fade-out, and checks the rendered samples against the expected aligned waveform. CI measured maximum absolute sample error 2.98023e-8, maximum sample-to-sample step error 5.96046e-8 and output peak 0.5. This validates complementary crossfade arithmetic and the latency aligner for perfectly correlated paths; it does not prove click-free switching for arbitrary real branch outputs.

The aligned mixer now fails closed during delay warm-up: it outputs Signalsmith-only weights and does not advance the transition ramp until both latency histories are primed. The default phase/level permission gate is stricter (zero-lag normalized correlation >= 0.90 and branch RMS ratio in [0.90, 1.10]); regressions verify that a 30-degree phase mismatch and a 20% level mismatch cannot earn a lock. These are conservative experimental thresholds, not a substitute for evaluating phase coherence on real transformed vocals.

Scope: this recording validates the Unity reconstruction and exercises +3 scheduling on a real mixed recording. It does not validate isolated-vocal formant fidelity, consonant preservation, transition naturalness or the realtime shadow-to-audible hybrid. Signalsmith remains the only active plugin shifter. macOS AU/VST3 build validation is still separate and the current macOS workflow is cancelled before build steps.
