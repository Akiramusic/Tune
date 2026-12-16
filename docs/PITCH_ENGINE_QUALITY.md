# SPIRIT TUNE pitch engine: quality gates and hybrid roadmap

## Current realtime path

The active correction path remains:

1. YIN-based monophonic F0 analysis.
2. Scale/note selection, Flex Tune, vibrato preservation and portamento-aware control.
3. Confidence and transient protection.
4. Signalsmith Stretch pitch shifting with formant compensation.
5. Host latency reporting through the shifter's input and output latency.

The current spectral shifter is retained as the production path. A pitch-synchronous engine is a separate research track; it must not replace the active engine until it passes the same quality and host-validation gates.

## Signalsmith timbre mapping

SPIRIT TUNE now supplies an 8 kHz tonality limit normalized by the host sample rate to `setTransposeSemitones`. Signalsmith's map applies the requested ratio below its balanced limit and a bounded frequency offset above it. This reduces how much the highest partials move compared with a uniform ratio shift.

This is a high-frequency timbre aid, not a substitute for a vocal formant model. Formant compensation remains enabled independently and uses the current F0 estimate as its base frequency.

## Automated spectral-shifter baseline

`SpiritTune_ShifterQualityTests` exercises the actual Signalsmith dependency in an offline test harness. It reports:

- Pitch error in cents for a +5 semitone correction at 44.1, 48, 96 and 192 kHz.
- Reported input-plus-output latency for each sample rate.
- Zero-shift transparency in pitch and a downward correction check.
- High-frequency mapping above the 8 kHz tonality threshold.
- A synthetic harmonic vowel comparison with formant compensation on and off, reporting F1/F2 band-energy ratios.

The formant ratio is currently diagnostic rather than a hard pass/fail threshold. Synthetic harmonic vowels are not a replacement for a labelled real-vocal corpus, and the threshold must be calibrated before it becomes a regression gate.

## PSOLA / hybrid engine research

TD-PSOLA is based on pitch-synchronous analysis and synthesis marks, windowed waveform grains and overlap-add. It can preserve the vocal spectral envelope more directly than a general polyphonic spectral shifter, but it makes mark accuracy, voiced/unvoiced transitions, grain boundaries and latency critical.

The original PSOLA family is described by Moulines and Charpentier, *Pitch-synchronous waveform processing techniques for text-to-speech synthesis using diphones*, Speech Communication 9 (1990), 453–467, DOI: 10.1016/0167-6393(90)90021-Z.

Recent implementation references reviewed for this project:

- Signalsmith Stretch documentation: https://github.com/Signalsmith-Audio/signalsmith-stretch
- Geraint Luff / Signalsmith Audio, ADC22 talk *Four Ways To Write A Pitch-Shifter*: https://adc22.sched.com/event/19wef/four-ways-to-write-a-pitch-shifter
- Skatotune's public 2026 design and evaluation notes: https://github.com/sdunifon/skatotune

Skatotune's README and October 2026 status report describe a separate Classic engine and a causal/lookahead PSOLA engine, with tests for latency, tuning, note onsets and real-vocal tracking. Its published figures are the project's own measurements, not independently reproduced by SPIRIT TUNE. No Skatotune source code has been copied into this repository.

### Required gates before PSOLA can become an active engine

1. Stable pitch-mark tracking through harmonic-rich voices, creaky voice, breathiness and rapid portamento.
2. Correct source-to-synthesis mark selection, fractional-sample interpolation and complementary grain windows.
3. Bounded latency that is reported correctly to JUCE hosts.
4. No allocation, locks or unbounded work in the audio callback.
5. Unity-transparency, F0 error, octave-error, formant-envelope, onset transient, vibrato-retention and CPU tests.
6. Listening tests with real vocal recordings from low, mid and high registers.

Until those gates pass, Signalsmith remains the default shifter. The goal is to compare engines objectively, not to switch to PSOLA merely because it is specialized for monophonic voice.

## Experimental pitch-mark analyzer

`Source/PitchMarkAnalyzer.h` now contains a frame-level prototype for the first PSOLA prerequisite:

- Seed across a complete phase-search interval using an explicit slope polarity, so overlapping frames do not alternate between rising and falling edges. The chosen polarity is returned and can be held constant by a future streaming tracker.
- Refine the seed to a fractional sample with a parabolic fit of neighboring slope magnitudes.
- Chain future same-phase marks with mean-removed normalized cross-correlation over a bounded ±10% period search.
- Retain fractional sample positions and report average period, average correlation, RMS period variation and maximum period deviation.
- Reject non-finite, insufficient-energy and weakly correlated material.

The analyzer is available in an opt-in diagnostic capture path inside `RealtimeTuner`, disabled by default, and it does not change the active shifter. Its frame-level synthetic test matrix covers a clean 220 Hz tone, a harmonic-rich 110 Hz voice, a 220→240 Hz glide, noise-only input and non-finite samples. Passing these cases is only a foundation; real-vocal pitch marks, creaky voice and voiced/unvoiced boundaries remain unvalidated.

### Complementary PSOLA grain windows

`Source/PsolaWindow.h` adds a complementary half-Hann boundary function. The outgoing and incoming weights are bounded in [0, 1] and sum to one across the full normalized crossfade. This helper remains a standalone boundary-weight invariant; the current renderer uses a normalized cosine window and overlap-weight accumulation of its own.

The quality harness checks the window endpoints, midpoint, the full sweep, clamped positions and non-finite input. This is a mathematical invariant, not a substitute for listening tests: real PSOLA grains can still produce phase cancellation when pitch marks are inaccurate or source cycles differ.


## Experimental PSOLA grain scheduler

Source/PsolaGrainScheduler.h adds the next isolated layer. It accepts strictly ordered, absolute **host-sample-domain** input marks and emits grain-centre events with separate source and synthesis positions. A future adapter must convert the analyzer's frame-relative analysis-rate marks into absolute host-sample coordinates before feeding this scheduler.

The scheduler currently provides:

- A fixed 512-mark ring buffer with no dynamic allocation, lock or audio dependency. It rejects invalid/out-of-order marks and filters duplicate marks even when they reappear inside overlapping analysis frames. Duplicate detection and nearest-cycle lookup use bounded binary searches over the ordered ring.
- Nearest-cycle source selection against the source-time corresponding to each output mark. Selection is monotonic, permits reusing a source cycle for upward shifts, and permits skipping source cycles for downward shifts. Each event also carries the original input-mark intervals immediately before and after its selected source mark, plus the actual preceding and following synthesis-mark intervals. Cycle repetition/skipping and retune-period slewing therefore do not collapse asymmetric window geometry into one averaged period.
- A continuous absolute synthesis-mark clock across adjacent host blocks. An optional output-centre look-ahead moves events into a future interval while callback continuity is still measured against the current block; non-contiguous callback timelines are detected and re-anchored. A host seek should also reset the upstream pitch-mark tracker before new marks are submitted.
- A fixed output-sample latency: outputMarkSample is the delayed synthesis timeline, while source lookup uses outputMarkSample minus latencySamples. The nearest source-cycle choice introduces at most approximately half an input period of phase snapping around that declared delay.
- A future-mark support check before scheduling, a bounded 15% per-grain synthesis-period slew, local input-period measurement around the selected mark, and counters for invalid marks, duplicates, late marks, overflow and timeline jumps.
- A latency helper that adds analysis look-ahead, twice the maximum grain half-window and the scheduler's nearest-mark future-support allowance (exposed by futureMarkSupportSamples). hasSufficientLatency() checks the configured fixed delay against that sum. All terms must be expressed in host-rate samples; the final value must be used by the future renderer and reported to the DAW.

SpiritTune_PsolaSchedulerTests covers upward and downward pitch ratios, overlapping-frame duplicate marks, monotonic source selection, exact block containment, continuous output phase over 80 blocks, period slew, reset/seek handling, latency alignment and bounded queue overflow. The standalone test was compiled with Clang 17 using -Wall -Wextra -Wpedantic -Werror and passed with AddressSanitizer and UndefinedBehaviorSanitizer enabled.

The scheduler remains a separate timing component and the renderer is still an experimental primitive: neither is connected to RealtimeTuner/JUCE, neither reports host latency, and neither is activated in the audible path. The renderer's tests are synthetic; voiced/unvoiced handoff, asymmetric pitch-mark windows, real-vocal F0 and formant preservation, CPU headroom and live-host latency remain open gates. Signalsmith remains the only active shifter.


The scheduler's period bounds are computed from the prepared host sample rate, not copied from the pitch analyzer's internal 24 kHz domain. This is important because a 110 Hz period occupies about 218 samples at 24 kHz, about 480 samples at 52.8 kHz, and about 1745 samples at 192 kHz. The current range allows synthesis fundamentals from 27.5 Hz through 2.4 kHz, and recommended output-event capacity is calculated from the sample-rate-specific minimum period. Regression coverage includes a 192 kHz host-rate fixture.


## Experimental PSOLA grain renderer

Source/PsolaGrainRenderer.h adds a separate fixed-memory TD-PSOLA rendering stage:

- It stores incoming audio in a tagged, fixed-capacity history ring and accumulates outgoing audio in a second tagged ring. Generation tags invalidate old history on reset/seek without clearing large buffers in the audio callback.
- Each event extracts a source grain centred at a fractional source mark, shifts it to the synthesis mark, applies an asymmetric cosine/Hann window, and adds it to the output ring. The left and right half-widths are independently bounded by the smaller of the adjacent source-side and synthesis-side periods. This follows the window-support rule documented by Praat's TD-PSOLA overlap-add description: https://praat.org/manual/overlap-add.html.
- Source reads use four-point cubic interpolation. The cosine window is precomputed into a fixed lookup table during prepare, avoiding trigonometric calls in the audio callback. Overlap weights are accumulated and normalized per output sample to prevent level modulation from imperfect overlap spacing; a separate coverage signal identifies samples receiving voiced grains.
- The renderer accepts no locks or dynamic allocations, checks input history support, rejects late grains and bounded-future overflow, and reports discontinuities and rejected events. It deliberately does not mix dry audio or alter RealtimeTuner.

The scheduler now accepts an output-centre look-ahead offset, keeping the callback clock contiguous while emitting grain centres in a future interval. The renderer must be called in this order: append current input block, schedule centres at least one maximum half-window into the future, render those grains, then read the current output block. A safe renderer delay must cover analysis look-ahead plus **twice** the maximum grain half-window and the scheduler's future-mark support: the first half-window moves each grain centre into the future, while the second ensures the source grain's forward edge has already arrived.

SpiritTune_PsolaRendererTests measure unity-delay waveform transparency, separate stereo channels, pulse-train repetition at 2x and 0.5x pitch, coverage continuity on the upward-shift fixture, invalid/late grain rejection and timeline reset behaviour. These are controlled synthetic checks, not real-vocal validation; voiced/unvoiced transitions, natural formant preservation, breathy/creaky voices and pitch-mark error tolerance remain unproven. These synthetic tests do not certify real-vocal quality or a live JUCE integration.


## Experimental analysis-frame to host-mark adapter

Source/PsolaPitchMarkAdapter.h bridges the units used by the pitch-mark analyzer and scheduler. PitchMarkAnalyzer returns fractional positions local to a decimated analysis frame; the scheduler consumes fractional absolute host-rate sample positions. The adapter maps each mark as:

host mark = latest analysis-frame sample's host timestamp - (frame length - 1) × decimation factor + frame-relative mark × decimation factor.

The timestamp passed by the caller must identify the **effective time** of the final filtered analysis sample, including FIR group-delay compensation. The adapter does not guess this timestamp; that is deliberate, because using the current callback end instead of the decimated sample's true time would shift marks and misreport PSOLA latency.

The adapter validates complete frames before publishing any marks, preserves fractional positions, rejects non-monotonic/out-of-frame/non-finite marks, and filters duplicate marks across overlapping analysis windows. It supports sample-rate changes through the explicit decimation factor. SpiritTune_PsolaMarkAdapterTests cover 48 kHz/2x and 192 kHz/8x analysis-to-host conversion, overlap deduplication, invalid frames and negative pre-roll handling.

RealtimeTuner now records the absolute host-sample endpoint for every decimated analysis sample and feeds it to PsolaAnalysisClock. The adapter overload consumes that clock directly, including the FIR group-delay correction. RealtimeTuner resets the clock, scheduler and adapter together on host transport discontinuities. Full pitch-mark correlation capture is wired behind SPIRIT_ENABLE_EXPERIMENTAL_PSOLA_MARK_CAPTURE, a CMake option that defaults to OFF until callback CPU cost is profiled. The optional capture is analysis-only and does not route PSOLA audio or alter Signalsmith latency.


## Realtime decimator clock integration

RealtimeTuner now records the absolute host sample that closes each decimation interval and passes it to PsolaAnalysisClock. For the existing 63-tap symmetric Blackman-windowed FIR, the linear-phase group delay is exactly 31 host samples; when decimation is bypassed (factor 1), the delay is zero. PsolaAnalysisClock converts the causal output timestamp into the effective sample time represented by the filtered output. The pitch-mark adapter has an overload that consumes this clock directly, so callers no longer need to guess the frame endpoint or separately re-enter the decimation factor.

The clock is reset together with the decimator and pitch-tracking state on host seeks, loops or transport discontinuities. It also counts unexpected gaps in the decimated timestamp sequence. Unit tests reproduce factor-two and factor-eight clocks, validate the exact FIR delay and frame start mapping, and verify discontinuity/reset handling.

The full correlation-based PSOLA mark capture inside RealtimeTuner is available only through the CMake option SPIRIT_ENABLE_EXPERIMENTAL_PSOLA_MARK_CAPTURE, which defaults to OFF. This avoids adding an unprofiled correlation pass to the production audio callback. Enabling it is an analysis-only profiling experiment; it does not route PSOLA audio, alter the active Signalsmith shifter or change the plugin's reported latency.


## Streaming PSOLA pitch-mark quality gate

Source/PsolaMarkQualityGate.h validates each analysis frame before its marks are sent to the scheduler. It checks a minimum mark count, finite and strictly increasing positions, period range, minimum normalized-correlation quality, adjacent-cycle jumps, robust period spread, residual jitter after removing a linear period trend, agreement against the independent YIN F0 estimate and the expected absolute host-frame hop. A polarity change or host timeline jump is rejected rather than spliced into the current grain stream.

The gate deliberately separates **valid pitch motion** from **bad marks**. It labels stable, vibrato-like, portamento-like and complex period motion for diagnostics, but does not reject a frame merely because its period changes smoothly or oscillates. Mean-centred linear-trend removal prevents a smooth glide from being counted as random cycle jitter; the vibrato classifier permits modest net drift so vibrato with an underlying phrase bend is not mislabelled as a simple portamento.

The optional RealtimeTuner capture path now evaluates the analyzer frame through this gate before publishing any marks to PsolaPitchMarkAdapter. Rejected, unvoiced or discontinuous frames flush the experimental adapter/scheduler queue so old source cycles cannot be paired with marks after a gap; unvoiced frames skip the correlation search entirely. A polarity change is rejected once and re-anchors the expected phase for subsequent frames. The path remains behind SPIRIT_ENABLE_EXPERIMENTAL_PSOLA_MARK_CAPTURE=ON; it is OFF in normal plugin builds until its worst-case CPU use is measured. Passing the gate only authorizes marks for experimental scheduling. It does **not** mean the renderer should be activated: source mark accuracy, formant preservation, grain-boundary quality and realtime CPU headroom still require objective and listening validation with real vocals.

When configured with the real analysis-frame length, the gate also converts each frame's marks into absolute host positions and compares the shared region with the previous accepted frame. The overlap check requires enough matching cycles, a high match ratio and bounded RMS/peak phase error. If the same local periods suddenly appear at a different absolute phase, it rejects the frame, flushes the old scheduler queue through the caller, and stores the new phase as a reference; the next frame must agree with it before marks resume.

SpiritTune_PsolaMarkQualityTests cover a harmonic-rich frame passed through the actual PitchMarkAnalyzer, stable periodic frames, vibrato with modest drift, monotonic portamento, low correlation, an abrupt cycle slip, octave disagreement against YIN, polarity flips and phase re-anchoring, overlapping-window phase continuity, half-cycle phase jump rejection, unvoiced frames, timestamp discontinuities, invalid marks and mismatched period-summary metadata.


## Experimental PSOLA/Signalsmith hybrid transition controller

Source/PsolaHybridTransition.h adds a fixed-state selector and sample-rate ramp for a future hybrid output stage. It starts on Signalsmith and only arms PSOLA after four consecutive voiced analysis frames with accepted pitch marks and confidence of at least 0.62. Stable, vibrato-like and portamento-like frames are eligible; complex motion, weak marks and transient-heavy frames stay on the Signalsmith path. Once PSOLA is active, the hold threshold is lower (0.38) to avoid path chatter from small confidence fluctuations. Two consecutive failed frames request a return to Signalsmith; a strong transient requests the return immediately.

The controller also requires three independent output-side conditions before entry: PSOLA samples must be ready, the Signalsmith/PSOLA paths must already be latency-aligned, and their phase relationship must have been checked as compatible. The controller does not estimate those conditions itself; the future renderer bridge must measure and supply them. The fade uses complementary linear weights whose sum is exactly one, avoiding a gain bump for fully correlated samples. Default attack/release durations are 24 ms and 12 ms. The fade is advanced once per output sample and performs no allocation, locking or trigonometric work.

A normal fade-out requires the caller to keep valid PSOLA tail samples available for the complete fade. If the renderer suddenly stops producing valid data, or the host timeline jumps, the controller fails closed and immediately removes the invalid PSOLA contribution rather than blending stale or unrelated samples. This emergency fallback is not claimed to be click-free; missing samples cannot be repaired by a crossfader. The next integration must therefore make renderer coverage and latency guarantees explicit before allowing this selector to control audible output.

SpiritTune_PsolaHybridTransitionTests cover entry dwell, hold/exit hysteresis, vibrato eligibility, complex-motion rejection, transient fallback, latency and phase gates, renderer-loss and transport emergency cases, ramp duration, unity-sum gains and correlated-signal level. These are deterministic controller tests; they do not validate two real audio streams, measure the PSOLA latency, or establish phase compatibility on real vocals. The controller is compiled as a component but is not connected to RealtimeTuner's audible output. Signalsmith remains the only active shifter.


## Experimental hybrid common-latency planner and aligned mixer

Source/PsolaHybridLatency.h separates intrinsic engine latency from the additional delay required to make the two output streams share a host timeline. It computes the PSOLA latency budget as:

`PSOLA latency = analysis look-ahead + 2 × maximum grain half-window + future-mark support`.

The common plugin latency is the greater of that requirement and the measured Signalsmith input+output latency. The planner calculates a compensation delay for each path, and verifies that both intrinsic-plus-compensation totals are exactly the same. It refuses configurations beyond the fixed 65,535-sample delay budget rather than silently truncating the delay. The analysis look-ahead and maximum grain support must be supplied from the actual adapter/renderer configuration; they are not guessed by this helper.

PsolaHybridAlignedMixer uses a fixed tagged ring to delay only the faster branch, in either direction, without allocation or clearing a large buffer during reset. Its processSample method obtains one set of sample-accurate transition weights and mixes both aligned branches. It reports when each compensation history has primed, sanitizes non-finite samples and invalidates old ring contents on reset. The caller must report the planner's commonOutputLatencySamples to the host and must not arm PSOLA until the renderer has valid coverage, both delay histories are primed and phase compatibility has been verified.

SpiritTune_PsolaHybridLatencyTests cover the latency formula, both compensation directions, maximum-delay rejection, reset invalidation, stereo/mono preparation, non-finite input handling and impulse coincidence after unequal intrinsic latencies. These tests exercise the common-latency arithmetic and integer-sample compensator with synthetic impulses; they do not measure the actual Signalsmith/PSOLA latency in a live JUCE host, validate fractional-phase alignment or establish a safe latency budget for real vocals. The planner/mixer is compiled as an experimental component only; RealtimeTuner still reports Signalsmith's current latency, the new component is not in the audible path, and Signalsmith remains the only active shifter.


## Experimental phase-coherence gate for aligned hybrid outputs

Source/PsolaHybridPhaseProbe.h measures rolling, DC-removed, zero-lag normalized correlation after the branch latency compensator. It uses a fixed 10 ms window by default, rolling energy/cross-energy sums, a configurable analysis hop and a two-window lock/unlock hysteresis. It also checks RMS level ratio so a low-level or grossly mismatched PSOLA stream cannot be admitted only because its waveform happens to correlate. The probe is stereo-aware, allocation-free and sanitizes non-finite samples.

The phase probe is deliberately a **permission gate**, not a phase rotator or delay estimator. It requires positive correlation above the configured threshold and a bounded RMS ratio. A quadrature, polarity-inverted or badly level-mismatched stream is refused; the caller should keep Signalsmith active. A valid result means the two signals showed adequate zero-lag coherence over the measurement window, not that all vowels, consonants and future frames will remain phase-compatible. The caller must keep feeding newly aligned samples and revoke PSOLA permission when the lock drops.

PsolaHybridAlignedMixer now also exposes the individually compensated branch samples before mixing, allowing the phase probe to evaluate the same timeline the output mixer will use. SpiritTune_PsolaHybridPhaseProbeTests cover identical streams, 90-degree phase offset, polarity inversion, level mismatch, silence, non-finite values, and an integrated fixture where a 40-sample compensation aligns two sine streams with different intrinsic latencies before coherence is measured. These checks are synthetic; real-vocal correlation behaviour and whether the threshold is musically acceptable still require listening and corpus evaluation. The probe remains experimental and is not connected to the active RealtimeTuner output.


## Experimental non-audible PSOLA shadow engine

Source/PsolaShadowEngine.h wraps the existing mark scheduler and grain renderer in a separate evaluation pipeline. For each caller-supplied audio block it copies input into the renderer's own tagged history ring, accepts absolute pitch marks from the quality-gated adapter, schedules future grain centres, renders into private preallocated scratch buffers and reads the shadow output/coverage. It never writes into the host audio buffer and never mixes into Signalsmith.

The engine is intentionally driven by explicit inputs: sample rate, channel count, a renderer latency budget, analysis look-ahead, maximum grain half-window, absolute input marks and target synthesis period. Preparation fails if the scheduler's latency contract cannot cover analysis look-ahead, both sides of the grain window and future-mark support. It bounds blocks to 4096 samples, input marks to 64 per block and scheduled events to a fixed 2048-entry array. Seeks/gaps flush the shadow scheduler and renderer together, so a mark from the previous transport position cannot be paired with new source history.

Per-block diagnostics include accepted/rejected marks, scheduled/rendered/rejected grains, covered-sample fraction, mean coverage, shadow output RMS/peak, elapsed processing microseconds and estimated CPU percentage relative to the block's host duration. Cumulative counters include coverage gaps, non-finite input/output samples, total measured processing time, worst block duration, worst observed CPU percentage and timeline discontinuities. Timing uses one steady-clock measurement around the block-level shadow operation, not a timer per sample. Because the shadow renderer adds CPU work, callers must keep it opt-in and profile its worst-case cost on target hardware; the engine is not connected to the production audio callback.

SPIRIT_ENABLE_EXPERIMENTAL_PSOLA_SHADOW defaults to OFF. The header is separately compiled by SpiritTune_PsolaShadowEngineTests and included in the independent sanitizer workflow. That fixture first streams synthetic 220 Hz stereo blocks through the complete shadow scheduler/renderer, then reuses the engine at 44.1, 48, 96 and 192 kHz with deliberately varying callback sizes (64, 127, 256, 511 and 1024 samples). The stress signal contains a harmonic-rich waveform and a controlled 5 Hz vibrato; fractional zero-crossing marks provide deterministic timing references. It checks finite stereo output and metrics, continuous absolute sample timelines, successful grain rendering, overlap coverage and the correctly calculated per-rate latency budget. The fixture also instruments global C++ new/new[] calls around processBlock and asserts that this processing method performs zero such allocations. This broadens host-rate, callback-boundary and allocation-regression coverage, but remains a synthetic fixture rather than a real-vocal corpus or live-Ableton test. docs/VOCAL_CORPUS_PROTOCOL.md defines a private, repeatable recording and annotation plan for the next real-voice validation stage. These are synthetic engineering tests, not a real-vocal corpus or live-Ableton test. Signalsmith remains the only audible shifter; the experimental PSOLA components have not changed its output path or latency.


## Active pitch and transient regression in sanitizer CI

The independent Ubuntu sanitizer workflow also compiles and runs `Tests/PitchEngineTests.cpp` together with `Source/PitchEngine.cpp`, so the active YIN detector, pitch-motion logic and vocal transient guard are checked alongside the isolated PSOLA components. Including this existing test uncovered a short-burst release regression in `VocalTransientGuard`: its broadband reference envelope attacked too slowly relative to the high-band envelope. The full-band attack was tightened from 5 ms to 3 ms, and the test now checks both burst detection and release after the burst at 44.1, 48, 96 and 192 kHz.

The resulting nine-executable Clang 18 run passed with `-Wall -Wextra -Wpedantic -Werror`, AddressSanitizer and UndefinedBehaviorSanitizer: https://github.com/Akiramusic/Tune/actions/runs/49447911244. This verifies the deterministic test fixtures; it does not replace real-vocal listening, a JUCE AU/VST3 build or validation inside Ableton.


## Sample-rate-aware active shifter configuration

The production `RealtimeTuner` and the offline Signalsmith quality fixture now share `Source/SignalsmithConfiguration.h`. It scales the 2048-sample analysis window and 256-sample update interval by `ceil(sampleRate / 48 kHz)`, bounded to a factor of eight. This avoids shrinking the shifter's analysis time at high rates: the fixed-window configuration previously used only about 10.7 ms at 192 kHz, which produced a 55.9-cent error in the synthetic +5-semitone test.

With the shared configuration, the measured synthetic +5-semitone error is 16.7 cents at 44.1 kHz and about 5.7 cents at 48, 96 and 192 kHz. Reported Signalsmith latency is 2304 samples at 44.1/48 kHz and 4608/9216 samples at 96/192 kHz; this is approximately 48–52 ms across the tested rates. The quality test also enforces a 45–55 ms latency interval and verifies the bounded configuration scale through 384 kHz.

The ten-executable sanitizer workflow passed on commit `c37e5939d25aa5ebcd09bf43ec7dc230851ec00e`: https://github.com/Akiramusic/Tune/actions/runs/49448680790. It compiles the active pitch detector, the Signalsmith quality baseline, and the isolated PSOLA/hybrid tests with Clang 18, `-Wall -Wextra -Wpedantic -Werror`, AddressSanitizer and UndefinedBehaviorSanitizer.

This is not yet a full JUCE/AU/VST3 build: the macOS workflow continues to cancel before its build steps execute. High-rate CPU load, the actual host-reported latency in Ableton, and real-vocal tone/formant quality still need target-Mac and listening validation.


## Offline private vocal-corpus evaluator

`tools/vocal-corpus-eval.cpp` is a standalone local CLI for checking the active YIN pitch tracker against manually annotated voice recordings. It reads RIFF/WAVE PCM 16/24/32-bit or IEEE float 32/64-bit audio (1–8 channels, 8–384 kHz), selects the strongest-energy channel, and runs the same 63-tap anti-alias decimator design and 24 kHz maximum analysis-rate policy as the realtime detector frontend. It evaluates 1024-sample YIN windows at 256-sample hops and accepts an optional reference CSV with `time_s,reference_f0_hz,voiced,expected_midi`.

The report can contain per-frame detected F0/MIDI/confidence/target note, annotation coverage, false-positive and false-negative frames, octave errors, median and 95th-percentile absolute cents error, plus target-note error against supplied expected MIDI. The WAV is read from a local path; there is no network or upload operation. Input memory is bounded to 40 million decoded samples.

`Tests/VocalCorpusEvaluationTests.cpp` generates a private temporary stereo PCM16 fixture at 48 kHz, with a 220 Hz vocal tone followed by silence and a matching annotated CSV. It verifies WAV parsing, strongest-channel selection, annotation parsing, F0 error, unvoiced false positives, expected MIDI comparison, CSV report creation and malformed-input handling. Temporary files are removed after the test.

The independent Clang 18 sanitizer workflow now builds and runs twelve executables, including both the evaluator test and a `--help` smoke check for the CLI. All twelve passed with `-Wall -Wextra -Wpedantic -Werror`, AddressSanitizer and UndefinedBehaviorSanitizer on commit `a5fa1563585f68db0dfada168acd023f967c9fa0`: https://github.com/Akiramusic/Tune/actions/runs/49449725807

**Scope limitation:** this tool evaluates raw pitch tracking and the detector's note-target decision. It does not render Signalsmith output or quantify corrected-output F0, formant preservation or naturalness. Those still require a separate offline shifter/processor path and listening tests with private human-vocal recordings. Do not commit voice files or personal annotations to the public repository.


## Realtime raw-F0 continuity policy

The active `RealtimeTuner` path now calls YIN without feeding the immediately preceding raw MIDI estimate back as an octave prior. A one-frame subharmonic decision can otherwise become the next frame's preferred note and keep subsequent frames locked one octave low. The standalone `PitchEngine` retains its optional prior parameter for controlled use and tests, but a caller should only enable it when the prior has been independently validated. Musical-note hysteresis and the existing pitch-motion tracker remain downstream; they do not bias the raw F0 candidate. The offline vocal-corpus evaluator mirrors this production policy.

## Overlap-anchored PSOLA pitch marks

`PsolaPitchMarkTracker` carries a fractional pitch mark from the last accepted frame into the shared portion of the next frame. The mark is translated through the decimator's host-sample clock and reused as the correlation chain's seed. This avoids choosing a new strongest waveform edge every time the analysis window moves.

The tracker commits only quality-accepted frames and invalidates its phase reference on unvoiced input, malformed input, transport discontinuities, or a rejected frame. The mark-quality gate remains in place: anchoring does not bypass correlation, period, jitter, detector-agreement, or overlap-continuity checks.

This is still an analysis/capture improvement, not an audible PSOLA shifter. Signalsmith remains the production pitch-shifting path until a PSOLA renderer passes offline and realtime audio-quality, latency, formant, onset, and CPU validation.
## Experimental offline TD-PSOLA renderer

`tools/vocal-psola-render.cpp` is the first end-to-end offline driver for the existing pitch-mark analyzer, overlap-anchored tracker, quality gate, grain scheduler, and fixed-memory TD-PSOLA renderer. It accepts mono/stereo RIFF/WAVE PCM or IEEE-float audio and writes a same-duration float32 WAV.

Usage:

- `vocal-psola-render input.wav output.wav auto [key 0-11] [major|minor|chromatic] [tracking 0-100]`
- `vocal-psola-render input.wav output.wav <semitones> [key 0-11] [major|minor|chromatic] [tracking 0-100]`

`auto` uses the pitch detector's stable target-note decision for the selected key/scale and updates the synthesis period along the vocal timeline. A numeric value applies a fixed global transposition and is intended as a controlled shifter baseline. Unvoiced or unsupported areas remain dry where the PSOLA renderer has no valid overlap coverage. The offline delay is trimmed from the output.

The executable is deliberately separate from `RealtimeTuner`: it does not replace Signalsmith, does not change plugin latency, and is not yet a realtime PSOLA mode. Its built-in `--self-test` uses a synthetic pulse-like 220 Hz source and verifies both fixed +12 semitone and auto-target +12 semitone rendering against a 440 Hz reference, minimum grain count/coverage, no late grains, no unavailable-source grains, and bounded event loss. The GitHub Actions regression workflow builds it with Clang 18, warnings-as-errors, AddressSanitizer and UndefinedBehaviorSanitizer and runs that self-test.

**Validation boundary:** the synthetic integration test has passed. The user's private WAV has not yet been run through this C++ executable; the earlier Python mirror analysis is not an audible render. Real-voice evaluation must still measure F0 error, transitions, formants, transients, coverage, clipping and listening quality against Signalsmith before any live activation.