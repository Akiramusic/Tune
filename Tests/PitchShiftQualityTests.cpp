#include "../Source/PitchEngine.h"
#include "../Source/PitchMarkAnalyzer.h"
#include "../Source/PsolaWindow.h"
#include "../Source/SignalsmithConfiguration.h"
#include "../Source/HarmonicSpectralEnvelopeMetrics.h"
#include "signalsmith-stretch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <vector>

namespace
{
constexpr double kPi = 3.14159265358979323846;

struct RenderedAudio
{
    std::vector<float> samples;
    int reportedLatency = 0;
};

RenderedAudio render(const std::vector<float>& input, double sampleRate,
                     float transposeSemitones, float tonalityLimitHz,
                     float formantBaseHz, bool compensateFormants,
                     float formantFactor = 1.0f)
{
    constexpr int blockSize = 256;
    if (input.empty() || input.size() % blockSize != 0)
        return {};

    signalsmith::stretch::SignalsmithStretch<float> shifter(0x535049524954ULL);
    const auto shifterConfig = spirit::makeSignalsmithConfiguration(sampleRate);
    shifter.configure(1, shifterConfig.windowSamples,
                      shifterConfig.intervalSamples, true);
    shifter.setTransposeSemitones(
        transposeSemitones,
        tonalityLimitHz > 0.0f ? tonalityLimitHz / static_cast<float>(sampleRate) : 0.0f);
    shifter.setFormantBase(formantBaseHz > 0.0f
        ? formantBaseHz / static_cast<float>(sampleRate) : 0.0f);
    shifter.setFormantFactor(formantFactor, compensateFormants);

    RenderedAudio result;
    result.samples.resize(input.size(), 0.0f);
    result.reportedLatency = shifter.inputLatency() + shifter.outputLatency();

    std::array<float*, 1> inputPointers {};
    std::array<float*, 1> outputPointers {};
    for (std::size_t offset = 0; offset < input.size(); offset += blockSize)
    {
        inputPointers[0] = const_cast<float*>(input.data() + offset);
        outputPointers[0] = result.samples.data() + offset;
        shifter.process(inputPointers.data(), blockSize,
                        outputPointers.data(), blockSize);
    }
    return result;
}

std::vector<float> makeSine(double sampleRate, float frequencyHz)
{
    const auto requested = static_cast<std::size_t>(sampleRate * 1.5);
    const auto count = (requested / 256u) * 256u;
    std::vector<float> result(count);
    for (std::size_t i = 0; i < count; ++i)
        result[i] = 0.4f * std::sin(
            2.0 * kPi * static_cast<double>(frequencyHz)
            * static_cast<double>(i) / sampleRate);
    return result;
}

std::vector<float> makeSyntheticVowel(double sampleRate, float fundamentalHz)
{
    const auto requested = static_cast<std::size_t>(sampleRate * 1.5);
    const auto count = (requested / 256u) * 256u;
    std::vector<float> result(count, 0.0f);

    for (std::size_t i = 0; i < count; ++i)
    {
        const double time = static_cast<double>(i) / sampleRate;
        double sample = 0.0;
        for (int harmonic = 1; harmonic <= 80; ++harmonic)
        {
            const double frequency = static_cast<double>(fundamentalHz * harmonic);
            if (frequency >= sampleRate * 0.45)
                break;

            const auto gaussian = [](double f, double centre, double width)
            {
                const double distance = (f - centre) / width;
                return std::exp(-0.5 * distance * distance);
            };
            const double envelope = 0.012
                + 0.75 * gaussian(frequency, 720.0, 145.0)
                + 0.56 * gaussian(frequency, 1280.0, 210.0)
                + 0.30 * gaussian(frequency, 2750.0, 430.0);
            const double phase = 0.17 * harmonic;
            sample += envelope * std::sin(2.0 * kPi * frequency * time + phase);
        }
        result[i] = static_cast<float>(0.12 * sample);
    }
    return result;
}

spirit::PitchResult analysePitch(const std::vector<float>& audio,
                                 double sampleRate, std::size_t start)
{
    spirit::PitchEngine detector;
    const int decimation = std::max(1, static_cast<int>(std::ceil(sampleRate / 24000.0)));
    const std::size_t required =
        (spirit::PitchEngine::windowSize - 1) * static_cast<std::size_t>(decimation) + 1;
    if (start > audio.size() || required > audio.size() - start)
        return {};
    return detector.analyse(audio.data() + start, required, sampleRate,
                            0, 2, 0.0f, 50.0f, 55.0f, 1200.0f);
}

double zeroCrossingFrequency(const std::vector<float>& audio, double sampleRate,
                             std::size_t start, std::size_t count)
{
    if (start >= audio.size() || count < 2 || count > audio.size() - start)
        return 0.0;

    double firstCrossing = -1.0;
    double lastCrossing = -1.0;
    int crossings = 0;
    for (std::size_t i = start + 1; i < start + count; ++i)
    {
        const float previous = audio[i - 1];
        const float current = audio[i];
        if (previous <= 0.0f && current > 0.0f)
        {
            const double denominator = static_cast<double>(current) - previous;
            if (denominator <= 1.0e-12)
                continue;
            const double fraction = -static_cast<double>(previous) / denominator;
            const double position = static_cast<double>(i - 1) + fraction;
            if (firstCrossing < 0.0)
                firstCrossing = position;
            lastCrossing = position;
            ++crossings;
        }
    }

    if (crossings < 2 || lastCrossing <= firstCrossing)
        return 0.0;
    return static_cast<double>(crossings - 1) * sampleRate
        / (lastCrossing - firstCrossing);
}

double estimateFundamentalByAutocorrelation(
    const std::vector<float>& audio, double sampleRate,
    std::size_t start, std::size_t count,
    double minimumHz, double maximumHz)
{
    if (start >= audio.size() || count < 512 || count > audio.size() - start
        || !std::isfinite(sampleRate) || sampleRate <= 0.0
        || !std::isfinite(minimumHz) || !std::isfinite(maximumHz)
        || minimumHz <= 0.0 || maximumHz <= minimumHz
        || maximumHz >= sampleRate * 0.5)
        return 0.0;

    double mean = 0.0;
    for (std::size_t i = 0; i < count; ++i)
        mean += audio[start + i];
    mean /= static_cast<double>(count);

    const int minimumLag = std::max(2, static_cast<int>(std::floor(sampleRate / maximumHz)));
    const int maximumLag = std::min(static_cast<int>(count / 2u),
        static_cast<int>(std::ceil(sampleRate / minimumHz)));
    if (maximumLag <= minimumLag + 2)
        return 0.0;

    std::vector<double> correlations(
        static_cast<std::size_t>(maximumLag - minimumLag + 1),
        -std::numeric_limits<double>::infinity());
    int bestLag = -1;
    double bestScore = -std::numeric_limits<double>::infinity();
    for (int lag = minimumLag; lag <= maximumLag; ++lag)
    {
        double cross = 0.0, energyA = 0.0, energyB = 0.0;
        for (std::size_t i = 0; i + static_cast<std::size_t>(lag) < count; i += 2u)
        {
            const double a = static_cast<double>(audio[start + i]) - mean;
            const double b = static_cast<double>(
                audio[start + i + static_cast<std::size_t>(lag)]) - mean;
            cross += a * b;
            energyA += a * a;
            energyB += b * b;
        }
        const double denominator = std::sqrt(energyA * energyB);
        if (denominator <= 1.0e-18)
            continue;
        const double score = cross / denominator;
        correlations[static_cast<std::size_t>(lag - minimumLag)] = score;
        if (score > bestScore) { bestScore = score; bestLag = lag; }
    }
    if (bestLag <= minimumLag || bestLag >= maximumLag || !std::isfinite(bestScore))
        return 0.0;

    const double left = correlations[static_cast<std::size_t>(bestLag - 1 - minimumLag)];
    const double centre = correlations[static_cast<std::size_t>(bestLag - minimumLag)];
    const double right = correlations[static_cast<std::size_t>(bestLag + 1 - minimumLag)];
    const double curvature = left - 2.0 * centre + right;
    const double offset = std::abs(curvature) > 1.0e-12
        ? std::clamp(0.5 * (left - right) / curvature, -0.5, 0.5) : 0.0;
    const double refinedLag = static_cast<double>(bestLag) + offset;
    return refinedLag > 0.0 ? sampleRate / refinedLag : 0.0;
}

double harmonicBandEnergy(const std::vector<float>& audio, double sampleRate,
                          std::size_t start, std::size_t count, double fundamentalHz,
                          double lowerHz, double upperHz)
{
    if (start >= audio.size() || count == 0 || count > audio.size() - start
        || fundamentalHz <= 0.0)
        return 0.0;

    double energy = 0.0;
    const int firstHarmonic = std::max(1, static_cast<int>(std::ceil(lowerHz / fundamentalHz)));
    const int lastHarmonic = static_cast<int>(std::floor(upperHz / fundamentalHz));
    for (int harmonic = firstHarmonic; harmonic <= lastHarmonic; ++harmonic)
    {
        const double frequency = fundamentalHz * harmonic;
        double real = 0.0;
        double imaginary = 0.0;
        for (std::size_t i = 0; i < count; ++i)
        {
            const double phase = 2.0 * kPi * frequency * static_cast<double>(i) / sampleRate;
            const double value = audio[start + i];
            real += value * std::cos(phase);
            imaginary -= value * std::sin(phase);
        }
        const double amplitude = 2.0 * std::hypot(real, imaginary)
            / static_cast<double>(count);
        energy += amplitude * amplitude;
    }
    return energy;
}

bool check(bool condition, const char* message)
{
    if (!condition)
        std::cerr << "FAILED: " << message << '\n';
    return condition;
}
}

int main()
{
    bool ok = true;
    const std::array<double, 7> configurationRates {
        8000.0, 44100.0, 48000.0, 88200.0, 96000.0, 192000.0, 384000.0
    };
    const std::array<int, 7> expectedScales { 1, 1, 1, 2, 2, 4, 8 };
    for (std::size_t i = 0; i < configurationRates.size(); ++i)
    {
        const auto config = spirit::makeSignalsmithConfiguration(configurationRates[i]);
        ok &= check(config.timeScale == expectedScales[i],
                    "Signalsmith time scale follows the configured host sample rate");
        ok &= check(config.windowSamples == 2048 * expectedScales[i]
                        && config.intervalSamples == 256 * expectedScales[i],
                    "Signalsmith window and update interval use the same bounded scale");
    }
    const auto invalidRateConfig = spirit::makeSignalsmithConfiguration(
        std::numeric_limits<double>::quiet_NaN());
    ok &= check(invalidRateConfig.timeScale == 1,
                "invalid sample rate uses the safe reference Signalsmith configuration");
    // Complementary PSOLA grain windows must form a partition of unity
    // across the complete boundary, including clamped out-of-range positions.
    float minimumOutgoing = 1.0f;
    float maximumIncoming = 0.0f;
    for (int step = -10; step <= 110; ++step)
    {
        const float progress = static_cast<float>(step) / 100.0f;
        const auto weights = spirit::psolaComplementaryHann(progress);
        ok &= check(std::abs((weights.outgoing + weights.incoming) - 1.0f) < 1.0e-6f,
                    "PSOLA complementary windows sum to unity");
        ok &= check(weights.outgoing >= 0.0f && weights.outgoing <= 1.0f
                        && weights.incoming >= 0.0f && weights.incoming <= 1.0f,
                    "PSOLA complementary window weights remain bounded");
        minimumOutgoing = std::min(minimumOutgoing, weights.outgoing);
        maximumIncoming = std::max(maximumIncoming, weights.incoming);
    }
    const auto windowStart = spirit::psolaComplementaryHann(0.0f);
    const auto windowMiddle = spirit::psolaComplementaryHann(0.5f);
    const auto windowEnd = spirit::psolaComplementaryHann(1.0f);
    ok &= check(windowStart.outgoing == 1.0f && windowStart.incoming == 0.0f,
                "PSOLA crossfade starts with the outgoing grain");
    ok &= check(std::abs(windowMiddle.outgoing - 0.5f) < 1.0e-6f
                    && std::abs(windowMiddle.incoming - 0.5f) < 1.0e-6f,
                "PSOLA crossfade is balanced at its centre");
    ok &= check(windowEnd.outgoing == 0.0f && windowEnd.incoming == 1.0f,
                "PSOLA crossfade ends with the incoming grain");
    ok &= check(std::isfinite(minimumOutgoing) && std::isfinite(maximumIncoming),
                "PSOLA window sweep remains finite");
    const auto invalidWindow = spirit::psolaComplementaryHann(
        std::numeric_limits<float>::quiet_NaN());
    ok &= check(invalidWindow.outgoing == 1.0f && invalidWindow.incoming == 0.0f,
                "non-finite PSOLA crossfade position falls back to outgoing grain");

    // PSOLA foundation: pitch marks should retain a consistent phase across
    // a clean tone, a harmonic-rich voice, and a moderate portamento.
    constexpr double markRate = 24000.0;
    const auto markTone = makeSine(markRate, 220.0f);
    const auto sineMarks = spirit::PitchMarkAnalyzer::analyse(
        markTone.data(), 1024, markRate, 220.0f);
    ok &= check(sineMarks.valid && sineMarks.count >= 5,
                "pitch-mark tracker finds multiple cycles in a clean voiced frame");
    ok &= check(std::abs(sineMarks.averagePeriodSamples - markRate / 220.0) < 1.0,
                "fractional pitch marks recover the expected clean-tone period");
    ok &= check(sineMarks.periodJitterRmsSamples < 0.10f
                    && sineMarks.maximumPeriodDeviationSamples < 0.20f,
                "clean-tone pitch marks have low cycle-to-cycle jitter");
    ok &= check(sineMarks.slopePolarity == 1,
                "pitch-mark analyzer reports the selected positive-slope phase");

    // Overlapping 1024-sample windows shifted by 256 samples must return to
    // the same global cycle lattice. This catches a half-cycle polarity flip.
    float maximumOverlappedPhaseError = 0.0f;
    for (std::size_t frameStart = 0; frameStart <= 2048; frameStart += 256)
    {
        const auto frameMarks = spirit::PitchMarkAnalyzer::analyse(
            markTone.data() + frameStart, 1024, markRate, 220.0f,
            sineMarks.slopePolarity);
        ok &= check(frameMarks.valid && frameMarks.count >= 6,
                    "overlapping pitch-mark frame contains a stable mark sequence");
        for (std::size_t markIndex = 0; markIndex < frameMarks.count; ++markIndex)
        {
            const double globalPosition = static_cast<double>(frameStart)
                                        + frameMarks.positions[markIndex];
            const double relative = globalPosition - sineMarks.positions[0];
            const double nearestCycle = std::round(relative / sineMarks.averagePeriodSamples);
            const double phaseError = std::abs(
                relative - nearestCycle * sineMarks.averagePeriodSamples);
            maximumOverlappedPhaseError = std::max(
                maximumOverlappedPhaseError, static_cast<float>(phaseError));
        }
    }
    ok &= check(maximumOverlappedPhaseError < 0.12f,
                "overlapping frames preserve one consistent pitch-mark phase");

    std::array<float, 1024> invertedTone {};
    for (std::size_t i = 0; i < invertedTone.size(); ++i)
        invertedTone[i] = -0.4f * std::sin(
            2.0 * kPi * 220.0 * static_cast<double>(i) / markRate);
    const auto negativeSlopeMarks = spirit::PitchMarkAnalyzer::analyse(
        invertedTone.data(), invertedTone.size(), markRate, 220.0f, -1);
    ok &= check(negativeSlopeMarks.valid && negativeSlopeMarks.slopePolarity == -1
                    && std::abs(negativeSlopeMarks.averagePeriodSamples
                                - sineMarks.averagePeriodSamples) < 0.1f,
                "explicit negative-slope marks retain the same cycle period");

    std::array<float, 1024> harmonicVoice {};
    for (std::size_t i = 0; i < harmonicVoice.size(); ++i)
    {
        const double time = static_cast<double>(i) / markRate;
        harmonicVoice[i] = static_cast<float>(
            0.035 * std::sin(2.0 * kPi * 110.0 * time)
          + 0.50 * std::sin(2.0 * kPi * 220.0 * time)
          + 0.26 * std::sin(2.0 * kPi * 330.0 * time)
          + 0.18 * std::sin(2.0 * kPi * 440.0 * time)
          + 0.08 * std::sin(2.0 * kPi * 550.0 * time));
    }
    const auto harmonicMarks = spirit::PitchMarkAnalyzer::analyse(
        harmonicVoice.data(), harmonicVoice.size(), markRate, 110.0f);
    ok &= check(harmonicMarks.valid
                    && std::abs(harmonicMarks.averagePeriodSamples - markRate / 110.0) < 2.0,
                "pitch marks follow the fundamental in a harmonic-rich low voice");
    ok &= check(harmonicMarks.periodJitterRmsSamples < 0.10f,
                "harmonic-rich low voice retains stable cycle marks");

    std::array<float, 1024> glideVoice {};
    double glidePhase = 0.0;
    for (std::size_t i = 0; i < glideVoice.size(); ++i)
    {
        const double progress = static_cast<double>(i) / static_cast<double>(glideVoice.size());
        const double frequency = 220.0 + 20.0 * progress;
        glidePhase += 2.0 * kPi * frequency / markRate;
        glideVoice[i] = static_cast<float>(0.45 * std::sin(glidePhase)
                                         + 0.14 * std::sin(2.0 * glidePhase));
    }
    const auto glideMarks = spirit::PitchMarkAnalyzer::analyse(
        glideVoice.data(), glideVoice.size(), markRate, 230.0f);
    ok &= check(glideMarks.valid && glideMarks.count >= 4,
                "pitch marks remain trackable during a moderate vocal portamento");
    ok &= check(glideMarks.periodJitterRmsSamples > sineMarks.periodJitterRmsSamples,
                "portamento period changes are measurable rather than flattened");

    std::array<float, 1024> markNoise {};
    std::uint32_t markNoiseState = 0x51f15e5du;
    for (auto& sample : markNoise)
    {
        markNoiseState = 1664525u * markNoiseState + 1013904223u;
        sample = 0.4f * (2.0f * static_cast<float>(
            static_cast<double>(markNoiseState) / 4294967296.0) - 1.0f);
    }
    const auto noiseMarks = spirit::PitchMarkAnalyzer::analyse(
        markNoise.data(), markNoise.size(), markRate, 220.0f);
    ok &= check(!noiseMarks.valid,
                "aperiodic noise is rejected by pitch-mark correlation");

    markNoise[17] = std::numeric_limits<float>::quiet_NaN();
    const auto invalidMarks = spirit::PitchMarkAnalyzer::analyse(
        markNoise.data(), markNoise.size(), markRate, 220.0f);
    ok &= check(!invalidMarks.valid,
                "non-finite input is rejected by pitch-mark analysis");

    constexpr std::array<double, 4> sampleRates { 44100.0, 48000.0, 96000.0, 192000.0 };
    constexpr float inputFrequency = 220.0f;
    constexpr float shiftSemitones = 5.0f;
    const float expectedFrequency = inputFrequency * std::pow(2.0f, shiftSemitones / 12.0f);

    for (const double sampleRate : sampleRates)
    {
        const auto input = makeSine(sampleRate, inputFrequency);
        const auto shifted = render(input, sampleRate, shiftSemitones,
                                    8000.0f, inputFrequency, true);
        const auto pitch = analysePitch(shifted.samples, sampleRate,
                                        static_cast<std::size_t>(sampleRate * 0.30));
        const double cents = pitch.voiced
            ? 1200.0 * std::log2(static_cast<double>(pitch.frequencyHz) / expectedFrequency)
            : 1.0e9;
        std::cout << "sampleRate=" << sampleRate
                  << " shiftedPitchHz=" << pitch.frequencyHz
                  << " centsError=" << cents
                  << " reportedLatency=" << shifted.reportedLatency << '\n';
        ok &= check(pitch.voiced && std::abs(cents) < 35.0,
                    "Signalsmith vocal-range pitch shift remains accurate across sample rates");
        ok &= check(shifted.reportedLatency > 0,
                    "Signalsmith reports a positive processing latency");
        const double latencyMilliseconds =
            1000.0 * static_cast<double>(shifted.reportedLatency) / sampleRate;
        ok &= check(latencyMilliseconds >= 45.0 && latencyMilliseconds <= 55.0,
                    "Signalsmith latency remains approximately constant in milliseconds");
    }

    // Neutral processing must retain the input pitch, and downward
    // corrections must be as well-behaved as upward corrections.
    constexpr double directionRate = 48000.0;
    const auto directionInput = makeSine(directionRate, inputFrequency);
    const auto unity = render(directionInput, directionRate, 0.0f,
                              8000.0f, inputFrequency, true);
    const auto downward = render(directionInput, directionRate, -5.0f,
                                 8000.0f, inputFrequency, true);
    const auto unityPitch = analysePitch(unity.samples, directionRate,
                                         static_cast<std::size_t>(directionRate * 0.30));
    const auto downwardPitch = analysePitch(downward.samples, directionRate,
                                            static_cast<std::size_t>(directionRate * 0.30));
    const double unityCents = unityPitch.voiced
        ? 1200.0 * std::log2(static_cast<double>(unityPitch.frequencyHz) / inputFrequency)
        : 1.0e9;
    const double expectedDownward = inputFrequency * std::pow(2.0, -5.0 / 12.0);
    const double downwardCents = downwardPitch.voiced
        ? 1200.0 * std::log2(static_cast<double>(downwardPitch.frequencyHz) / expectedDownward)
        : 1.0e9;
    ok &= check(unityPitch.voiced && std::abs(unityCents) < 15.0,
                "zero-shift processing preserves the original vocal pitch");
    ok &= check(downwardPitch.voiced && std::abs(downwardCents) < 35.0,
                "downward vocal pitch correction remains accurate");

    // Validate the documented tonality-limit map above 8 kHz. Lower vocal
    // fundamentals still receive the requested semitone ratio, while upper
    // partials approach a constant frequency offset instead of moving by the
    // full ratio. This protects some high-frequency brightness.
    constexpr double highRate = 44100.0;
    constexpr float highToneHz = 10000.0f;
    constexpr float highShift = 3.0f;
    const auto highInput = makeSine(highRate, highToneHz);
    const auto highShifted = render(highInput, highRate, highShift,
                                    8000.0f, 0.0f, false);
    const double ratio = std::pow(2.0, static_cast<double>(highShift) / 12.0);
    const double expectedHighTone = highToneHz
        + (ratio - 1.0) * 8000.0 / std::sqrt(ratio);
    const double measuredHighTone = zeroCrossingFrequency(
        highShifted.samples, highRate, static_cast<std::size_t>(highRate * 0.30),
        static_cast<std::size_t>(highRate * 0.30));
    const double highToneCents = measuredHighTone > 0.0
        ? 1200.0 * std::log2(measuredHighTone / expectedHighTone) : 1.0e9;
    std::cout << "tonalityLimit expectedHighHz=" << expectedHighTone
              << " measuredHighHz=" << measuredHighTone
              << " centsError=" << highToneCents << '\n';
    ok &= check(measuredHighTone > 0.0 && std::abs(highToneCents) < 45.0,
                "Signalsmith tonality limit preserves the documented high-frequency mapping");

    // Formant metrics are recorded rather than hard-gated until their thresholds
    // are calibrated with a larger range of real vocal recordings.
    constexpr double formantRate = 48000.0;
    constexpr float vowelF0 = 220.0f;
    const auto vowelInput = makeSyntheticVowel(formantRate, vowelF0);
    const auto vowelPlain = render(vowelInput, formantRate, shiftSemitones,
                                   8000.0f, vowelF0, false);
    const auto vowelCompensated = render(vowelInput, formantRate, shiftSemitones,
                                         8000.0f, vowelF0, true);
    const auto plainPitch = analysePitch(vowelPlain.samples, formantRate,
                                         static_cast<std::size_t>(formantRate * 0.30));
    const auto compensatedPitch = analysePitch(vowelCompensated.samples, formantRate,
                                                static_cast<std::size_t>(formantRate * 0.30));
    const std::size_t metricStart = static_cast<std::size_t>(formantRate * 0.45);
    const std::size_t metricLength = 8192;
    const double inputF1 = harmonicBandEnergy(vowelInput, formantRate, metricStart,
        metricLength, vowelF0, 550.0, 900.0);
    const double inputF2 = harmonicBandEnergy(vowelInput, formantRate, metricStart,
        metricLength, vowelF0, 1000.0, 1550.0);
    const double plainF1 = harmonicBandEnergy(vowelPlain.samples, formantRate, metricStart,
        metricLength, expectedFrequency, 550.0, 900.0);
    const double plainF2 = harmonicBandEnergy(vowelPlain.samples, formantRate, metricStart,
        metricLength, expectedFrequency, 1000.0, 1550.0);
    const double compensatedF1 = harmonicBandEnergy(vowelCompensated.samples, formantRate,
        metricStart, metricLength, expectedFrequency, 550.0, 900.0);
    const double compensatedF2 = harmonicBandEnergy(vowelCompensated.samples, formantRate,
        metricStart, metricLength, expectedFrequency, 1000.0, 1550.0);
    const auto vowelReference = makeSyntheticVowel(formantRate, expectedFrequency);
    const double referenceF1 = harmonicBandEnergy(vowelReference, formantRate, metricStart,
        metricLength, expectedFrequency, 550.0, 900.0);
    const double referenceF2 = harmonicBandEnergy(vowelReference, formantRate, metricStart,
        metricLength, expectedFrequency, 1000.0, 1550.0);
    const double inputRatio = inputF1 / std::max(inputF2, 1.0e-20);
    const double referenceRatio = referenceF1 / std::max(referenceF2, 1.0e-20);
    const double plainRatio = plainF1 / std::max(plainF2, 1.0e-20);
    const double compensatedRatio = compensatedF1 / std::max(compensatedF2, 1.0e-20);
    const double plainRelativeRatioError = std::abs(
        plainRatio / std::max(referenceRatio, 1.0e-20) - 1.0);
    const double compensatedRelativeRatioError = std::abs(
        compensatedRatio / std::max(referenceRatio, 1.0e-20) - 1.0);

    // Compare the complete smoothed harmonic envelope, not just a ratio of
    // two broad bands. Measure each engine at its own observed F0 so a small
    // pitch-tracking offset is not misreported as a timbral/formant error.
    std::vector<double> referenceEnvelope;
    std::vector<double> plainEnvelope;
    std::vector<double> compensatedEnvelope;
    const bool referenceEnvelopeValid = spirit::measureHarmonicLogEnvelope(
        vowelReference, formantRate, metricStart, metricLength, expectedFrequency,
        250.0, 4500.0, 100.0, 180.0, referenceEnvelope);
    const bool plainEnvelopeValid = spirit::measureHarmonicLogEnvelope(
        vowelPlain.samples, formantRate, metricStart, metricLength,
        plainPitch.frequencyHz, 250.0, 4500.0, 100.0, 180.0, plainEnvelope);
    const bool compensatedEnvelopeValid = spirit::measureHarmonicLogEnvelope(
        vowelCompensated.samples, formantRate, metricStart, metricLength,
        compensatedPitch.frequencyHz, 250.0, 4500.0, 100.0, 180.0,
        compensatedEnvelope);
    const double plainRefinedF0 = estimateFundamentalByAutocorrelation(
        vowelPlain.samples, formantRate, metricStart, metricLength, 280.0, 310.0);
    const double compensatedRefinedF0 = estimateFundamentalByAutocorrelation(
        vowelCompensated.samples, formantRate, metricStart, metricLength, 280.0, 310.0);
    std::vector<double> plainRefinedEnvelope;
    std::vector<double> compensatedRefinedEnvelope;
    const bool plainRefinedEnvelopeValid = spirit::measureHarmonicLogEnvelope(
        vowelPlain.samples, formantRate, metricStart, metricLength, plainRefinedF0,
        250.0, 4500.0, 100.0, 180.0, plainRefinedEnvelope);
    const bool compensatedRefinedEnvelopeValid = spirit::measureHarmonicLogEnvelope(
        vowelCompensated.samples, formantRate, metricStart, metricLength,
        compensatedRefinedF0, 250.0, 4500.0, 100.0, 180.0,
        compensatedRefinedEnvelope);
    const double plainRefinedEnvelopeRmseDb = spirit::harmonicLogEnvelopeRmseDb(
        referenceEnvelope, plainRefinedEnvelope);
    const double compensatedRefinedEnvelopeRmseDb =
        spirit::harmonicLogEnvelopeRmseDb(referenceEnvelope, compensatedRefinedEnvelope);

    // Sweep the formant multiplier offline to determine whether the current
    // default is the right mapping for upward pitch correction. This is a
    // diagnostic matrix only; it does not change the plugin's live default.
    constexpr std::array<float, 5> formantFactorSweep {
        0.75f, 0.875f, 1.0f, 1.125f, 1.3333333f
    };
    std::array<double, formantFactorSweep.size()> formantFactorErrors {};
    for (std::size_t i = 0; i < formantFactorSweep.size(); ++i)
    {
        const auto swept = render(vowelInput, formantRate, shiftSemitones,
            8000.0f, vowelF0, true, formantFactorSweep[i]);
        const double sweptF0 = estimateFundamentalByAutocorrelation(
            swept.samples, formantRate, metricStart, metricLength, 280.0, 310.0);
        std::vector<double> sweptEnvelope;
        const bool sweptValid = spirit::measureHarmonicLogEnvelope(
            swept.samples, formantRate, metricStart, metricLength, sweptF0,
            250.0, 4500.0, 100.0, 180.0, sweptEnvelope);
        formantFactorErrors[i] = spirit::harmonicLogEnvelopeRmseDb(
            referenceEnvelope, sweptEnvelope);
        ok &= check(sweptValid && std::isfinite(formantFactorErrors[i]),
                    "Formant-factor sweep produces a finite envelope metric");
        std::cout << "formantFactorSweep factor=" << formantFactorSweep[i]
                  << " outputF0=" << sweptF0
                  << " envelopeRmseDb=" << formantFactorErrors[i] << std::endl;
    }

    const float downwardExpectedFrequency = vowelF0
        * std::pow(2.0f, -shiftSemitones / 12.0f);
    const auto downwardReference = makeSyntheticVowel(
        formantRate, downwardExpectedFrequency);
    std::vector<double> downwardReferenceEnvelope;
    const bool downwardReferenceValid = spirit::measureHarmonicLogEnvelope(
        downwardReference, formantRate, metricStart, metricLength,
        downwardExpectedFrequency, 250.0, 4500.0, 100.0, 180.0,
        downwardReferenceEnvelope);
    ok &= check(downwardReferenceValid,
                "Downward transposition reference envelope is valid");
    for (const float factor : formantFactorSweep)
    {
        const auto swept = render(vowelInput, formantRate, -shiftSemitones,
            8000.0f, vowelF0, true, factor);
        const double minimumSweptF0 = downwardExpectedFrequency * 0.90;
        const double maximumSweptF0 = downwardExpectedFrequency * 1.10;
        const double sweptF0 = estimateFundamentalByAutocorrelation(
            swept.samples, formantRate, metricStart, metricLength,
            minimumSweptF0, maximumSweptF0);
        std::vector<double> sweptEnvelope;
        const bool sweptValid = spirit::measureHarmonicLogEnvelope(
            swept.samples, formantRate, metricStart, metricLength, sweptF0,
            250.0, 4500.0, 100.0, 180.0, sweptEnvelope);
        const double errorDb = spirit::harmonicLogEnvelopeRmseDb(
            downwardReferenceEnvelope, sweptEnvelope);
        ok &= check(sweptValid && std::isfinite(errorDb),
                    "Downward formant-factor sweep produces a finite envelope metric");
        std::cout << "downwardFormantSweep factor=" << factor
                  << " outputF0=" << sweptF0
                  << " envelopeRmseDb=" << errorDb << std::endl;
    }
    auto gainScaledReference = vowelReference;
    for (float& sample : gainScaledReference)
        sample *= 0.37f;
    std::vector<double> gainScaledEnvelope;
    const bool gainScaledEnvelopeValid = spirit::measureHarmonicLogEnvelope(
        gainScaledReference, formantRate, metricStart, metricLength,
        expectedFrequency, 250.0, 4500.0, 100.0, 180.0, gainScaledEnvelope);
    const double gainInvariantRmseDb = spirit::harmonicLogEnvelopeRmseDb(
        referenceEnvelope, gainScaledEnvelope);
    const double plainEnvelopeRmseDb = spirit::harmonicLogEnvelopeRmseDb(
        referenceEnvelope, plainEnvelope);
    const double compensatedEnvelopeRmseDb = spirit::harmonicLogEnvelopeRmseDb(
        referenceEnvelope, compensatedEnvelope);

    std::cout << "formants inputF1F2=" << inputRatio
              << " referenceOutputF1F2=" << referenceRatio
              << " uncompensatedF1F2=" << plainRatio
              << " compensatedF1F2=" << compensatedRatio
              << " uncompensatedRelativeRatioError=" << plainRelativeRatioError
              << " compensatedRelativeRatioError=" << compensatedRelativeRatioError
              << " plainEnvelopeRmseDb=" << plainEnvelopeRmseDb
              << " compensatedEnvelopeRmseDb=" << compensatedEnvelopeRmseDb
              << " gainInvariantRmseDb=" << gainInvariantRmseDb
              << " plainPitchHz=" << plainPitch.frequencyHz
              << " compensatedPitchHz=" << compensatedPitch.frequencyHz << '\n';
    std::cout << "refinedFormants plainF0=" << plainRefinedF0
              << " compensatedF0=" << compensatedRefinedF0
              << " plainEnvelopeRmseDb=" << plainRefinedEnvelopeRmseDb
              << " compensatedEnvelopeRmseDb=" << compensatedRefinedEnvelopeRmseDb
              << '\n';
    ok &= check(plainPitch.voiced && compensatedPitch.voiced,
                "Synthetic vowel remains voiced through both formant settings");
    ok &= check(referenceEnvelopeValid && plainEnvelopeValid
                    && compensatedEnvelopeValid
                    && plainRefinedEnvelopeValid
                    && compensatedRefinedEnvelopeValid
                    && std::isfinite(plainRefinedEnvelopeRmseDb)
                    && std::isfinite(compensatedRefinedEnvelopeRmseDb)
                    && std::isfinite(plainEnvelopeRmseDb)
                    && std::isfinite(compensatedEnvelopeRmseDb)
                    && gainScaledEnvelopeValid
                    && std::isfinite(gainInvariantRmseDb)
                    && gainInvariantRmseDb < 1.0e-4,
                "Multi-band harmonic spectral-envelope comparison is finite and gain-invariant");

    if (!ok)
        return 1;

    std::cout << "SPIRIT TUNE pitch-shift quality baseline passed\n";
    return 0;
}
