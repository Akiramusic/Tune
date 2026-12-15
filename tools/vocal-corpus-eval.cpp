#include "../Source/PitchEngine.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace spirit::vocal_corpus
{
constexpr std::size_t maximumDecodedSamples = 40000000;
constexpr std::size_t analysisFrameSamples = 2048;
constexpr std::size_t analysisHopSamples = 256;
constexpr int antiAliasTaps = 63;

struct WavAudio
{
    double sampleRate = 0.0;
    std::uint16_t channels = 0;
    std::uint16_t format = 0;
    std::uint16_t bitsPerSample = 0;
    std::size_t frames = 0;
    int selectedChannel = 0;
    std::size_t nonFiniteSamples = 0;
    std::vector<float> mono;
    // Retained only when a caller explicitly requests channel-preserving I/O.
    std::vector<float> interleaved;
};

struct Annotation
{
    double timeSeconds = 0.0;
    double referenceF0Hz = 0.0;
    bool voiced = false;
    double expectedMidi = std::numeric_limits<double>::quiet_NaN();
};

struct ReferenceAtTime
{
    bool covered = false;
    bool voiced = false;
    double f0Hz = 0.0;
    double expectedMidi = std::numeric_limits<double>::quiet_NaN();
};

struct FrameResult
{
    double timeSeconds = 0.0;
    PitchResult pitch {};
    ReferenceAtTime reference {};
    double absoluteCentsError = std::numeric_limits<double>::quiet_NaN();
    double targetSemitoneError = std::numeric_limits<double>::quiet_NaN();
};

struct EvaluationStats
{
    std::size_t frames = 0;
    std::size_t detectedVoicedFrames = 0;
    std::size_t referenceCoveredFrames = 0;
    std::size_t referenceVoicedFrames = 0;
    std::size_t falsePositiveFrames = 0;
    std::size_t falseNegativeFrames = 0;
    std::size_t octaveErrors = 0;
    double meanConfidence = 0.0;
    double medianAbsoluteCents = std::numeric_limits<double>::quiet_NaN();
    double p95AbsoluteCents = std::numeric_limits<double>::quiet_NaN();
    double meanTargetSemitoneError = std::numeric_limits<double>::quiet_NaN();
    std::vector<double> absoluteCentsErrors;
    std::vector<double> targetSemitoneErrors;
};

inline std::uint16_t readU16(const unsigned char* p) noexcept
{
    return static_cast<std::uint16_t>(p[0])
        | static_cast<std::uint16_t>(static_cast<std::uint16_t>(p[1]) << 8);
}

inline std::uint32_t readU32(const unsigned char* p) noexcept
{
    return static_cast<std::uint32_t>(p[0])
        | (static_cast<std::uint32_t>(p[1]) << 8)
        | (static_cast<std::uint32_t>(p[2]) << 16)
        | (static_cast<std::uint32_t>(p[3]) << 24);
}

bool readWav(const std::string& path, WavAudio& audio, std::string& error,
             bool preserveInterleaved = false)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        error = "cannot open WAV file";
        return false;
    }

    unsigned char riffHeader[12] {};
    if (!file.read(reinterpret_cast<char*>(riffHeader), sizeof(riffHeader))
        || std::memcmp(riffHeader, "RIFF", 4) != 0
        || std::memcmp(riffHeader + 8, "WAVE", 4) != 0)
    {
        error = "file is not a little-endian RIFF/WAVE file";
        return false;
    }

    std::uint16_t format = 0;
    std::uint16_t channels = 0;
    std::uint16_t bitsPerSample = 0;
    std::uint16_t blockAlign = 0;
    std::uint32_t sampleRate = 0;
    std::uint32_t dataSize = 0;
    std::streampos dataPosition {};
    bool foundFormat = false;
    bool foundData = false;

    while (file && (!foundFormat || !foundData))
    {
        unsigned char chunkHeader[8] {};
        if (!file.read(reinterpret_cast<char*>(chunkHeader), sizeof(chunkHeader)))
            break;
        const std::uint32_t chunkSize = readU32(chunkHeader + 4);
        const std::streampos chunkStart = file.tellg();
        if (chunkStart < 0)
            break;

        if (std::memcmp(chunkHeader, "fmt ", 4) == 0)
        {
            if (chunkSize < 16 || chunkSize > 4096)
            {
                error = "invalid or unsupported WAV fmt chunk";
                return false;
            }
            std::vector<unsigned char> fmt(chunkSize);
            if (!file.read(reinterpret_cast<char*>(fmt.data()),
                           static_cast<std::streamsize>(fmt.size())))
            {
                error = "truncated WAV fmt chunk";
                return false;
            }
            format = readU16(fmt.data());
            channels = readU16(fmt.data() + 2);
            sampleRate = readU32(fmt.data() + 4);
            blockAlign = readU16(fmt.data() + 12);
            bitsPerSample = readU16(fmt.data() + 14);

            if (format == 0xfffeu)
            {
                // WAVE_FORMAT_EXTENSIBLE: the first DWORD of SubFormat's GUID
                // identifies PCM (1) or IEEE float (3).
                if (fmt.size() < 40 || readU16(fmt.data() + 16) < 22)
                {
                    error = "invalid WAVE_FORMAT_EXTENSIBLE fmt chunk";
                    return false;
                }
                const std::uint32_t subFormat = readU32(fmt.data() + 24);
                if (subFormat != 1u && subFormat != 3u)
                {
                    error = "unsupported extensible WAV subformat";
                    return false;
                }
                format = static_cast<std::uint16_t>(subFormat);
            }
            foundFormat = true;
        }
        else if (std::memcmp(chunkHeader, "data", 4) == 0 && !foundData)
        {
            dataPosition = chunkStart;
            dataSize = chunkSize;
            foundData = true;
        }

        const std::uint64_t paddedSize = static_cast<std::uint64_t>(chunkSize)
            + (chunkSize & 1u);
        if (paddedSize > static_cast<std::uint64_t>(
                std::numeric_limits<std::streamoff>::max()))
        {
            error = "WAV chunk size exceeds supported limits";
            return false;
        }
        file.seekg(chunkStart + static_cast<std::streamoff>(paddedSize));
    }

    if (!foundFormat || !foundData)
    {
        error = "WAV file is missing a fmt or data chunk";
        return false;
    }
    if (channels < 1 || channels > 8 || sampleRate < 8000 || sampleRate > 384000)
    {
        error = "WAV must contain 1–8 channels at 8–384 kHz";
        return false;
    }
    if (format != 1u && format != 3u)
    {
        error = "only PCM integer and IEEE-float WAV files are supported";
        return false;
    }
    const bool validDepth = format == 1u
        ? (bitsPerSample == 16 || bitsPerSample == 24 || bitsPerSample == 32)
        : (bitsPerSample == 32 || bitsPerSample == 64);
    if (!validDepth)
    {
        error = "unsupported WAV bit depth";
        return false;
    }

    const std::uint16_t bytesPerSample = static_cast<std::uint16_t>(bitsPerSample / 8);
    const std::uint32_t expectedBlockAlign =
        static_cast<std::uint32_t>(channels) * bytesPerSample;
    if (blockAlign != expectedBlockAlign || blockAlign == 0
        || dataSize == 0 || dataSize % blockAlign != 0)
    {
        error = "invalid WAV block alignment or data length";
        return false;
    }

    const std::size_t frames = static_cast<std::size_t>(dataSize / blockAlign);
    if (frames == 0 || frames > maximumDecodedSamples / channels)
    {
        error = "WAV exceeds the evaluator's 40-million-sample safety limit";
        return false;
    }

    file.clear();
    file.seekg(dataPosition);
    if (!file)
    {
        error = "cannot seek to WAV audio data";
        return false;
    }

    std::vector<float> interleaved(frames * channels, 0.0f);
    std::vector<double> channelEnergy(channels, 0.0);
    std::vector<unsigned char> sampleBytes(bytesPerSample);
    std::size_t nonFinite = 0;

    for (std::size_t frame = 0; frame < frames; ++frame)
    {
        for (std::uint16_t channel = 0; channel < channels; ++channel)
        {
            if (!file.read(reinterpret_cast<char*>(sampleBytes.data()), bytesPerSample))
            {
                error = "truncated WAV audio data";
                return false;
            }

            double decoded = 0.0;
            if (format == 1u && bitsPerSample == 16)
            {
                const std::uint16_t raw = readU16(sampleBytes.data());
                const std::int32_t value = raw >= 0x8000u
                    ? static_cast<std::int32_t>(raw) - 65536
                    : static_cast<std::int32_t>(raw);
                decoded = static_cast<double>(value) / 32768.0;
            }
            else if (format == 1u && bitsPerSample == 24)
            {
                std::int32_t value = static_cast<std::int32_t>(sampleBytes[0])
                    | (static_cast<std::int32_t>(sampleBytes[1]) << 8)
                    | (static_cast<std::int32_t>(sampleBytes[2]) << 16);
                if ((value & 0x00800000) != 0)
                    value -= 0x01000000;
                decoded = static_cast<double>(value) / 8388608.0;
            }
            else if (format == 1u && bitsPerSample == 32)
            {
                const std::uint32_t raw = readU32(sampleBytes.data());
                const std::int64_t value = raw >= 0x80000000u
                    ? static_cast<std::int64_t>(raw) - 4294967296LL
                    : static_cast<std::int64_t>(raw);
                decoded = static_cast<double>(value) / 2147483648.0;
            }
            else if (format == 3u && bitsPerSample == 32)
            {
                std::uint32_t raw = readU32(sampleBytes.data());
                float value = 0.0f;
                std::memcpy(&value, &raw, sizeof(value));
                decoded = value;
            }
            else
            {
                std::uint64_t raw = 0;
                for (std::size_t byte = 0; byte < sizeof(raw); ++byte)
                    raw |= static_cast<std::uint64_t>(sampleBytes[byte]) << (byte * 8);
                double value = 0.0;
                std::memcpy(&value, &raw, sizeof(value));
                decoded = value;
            }

            if (!std::isfinite(decoded))
            {
                decoded = 0.0;
                ++nonFinite;
            }
            decoded = std::clamp(decoded, -1.0, 1.0);
            const std::size_t index = frame * channels + channel;
            interleaved[index] = static_cast<float>(decoded);
            channelEnergy[channel] += decoded * decoded;
        }
    }

    const int selectedChannel = static_cast<int>(std::distance(
        channelEnergy.begin(),
        std::max_element(channelEnergy.begin(), channelEnergy.end())));
    std::vector<float> mono(frames);
    for (std::size_t frame = 0; frame < frames; ++frame)
        mono[frame] = interleaved[frame * channels
                                  + static_cast<std::size_t>(selectedChannel)];

    audio.sampleRate = static_cast<double>(sampleRate);
    audio.channels = channels;
    audio.format = format;
    audio.bitsPerSample = bitsPerSample;
    audio.frames = frames;
    audio.selectedChannel = selectedChannel;
    audio.nonFiniteSamples = nonFinite;
    audio.mono = std::move(mono);
    if (preserveInterleaved)
        audio.interleaved = std::move(interleaved);
    return true;
}

bool readAnnotations(const std::string& path, std::vector<Annotation>& annotations,
                     std::string& error)
{
    std::ifstream file(path);
    if (!file)
    {
        error = "cannot open annotation CSV";
        return false;
    }

    std::string line;
    std::size_t lineNumber = 0;
    while (std::getline(file, line))
    {
        ++lineNumber;
        if (line.empty() || line[0] == '#')
            continue;
        if (lineNumber == 1 && line.find("time_s") != std::string::npos)
            continue;

        std::array<std::string, 4> fields {};
        std::size_t field = 0;
        std::stringstream row(line);
        std::string cell;
        while (std::getline(row, cell, ',') && field < fields.size())
            fields[field++] = cell;
        if (field < 3)
        {
            error = "invalid annotation CSV row " + std::to_string(lineNumber);
            return false;
        }

        try
        {
            Annotation annotation;
            annotation.timeSeconds = std::stod(fields[0]);
            annotation.referenceF0Hz = std::stod(fields[1]);
            annotation.voiced = std::stoi(fields[2]) != 0;
            if (field >= 4 && !fields[3].empty())
                annotation.expectedMidi = std::stod(fields[3]);
            if (!std::isfinite(annotation.timeSeconds) || annotation.timeSeconds < 0.0
                || !std::isfinite(annotation.referenceF0Hz)
                || annotation.referenceF0Hz < 0.0
                || (annotation.voiced && annotation.referenceF0Hz <= 0.0)
                || (!std::isnan(annotation.expectedMidi)
                    && (!std::isfinite(annotation.expectedMidi)
                        || annotation.expectedMidi < 0.0 || annotation.expectedMidi > 127.0)))
            {
                error = "out-of-range annotation value on row " + std::to_string(lineNumber);
                return false;
            }
            annotations.push_back(annotation);
        }
        catch (...)
        {
            error = "invalid numeric annotation value on row " + std::to_string(lineNumber);
            return false;
        }
    }

    if (annotations.empty())
    {
        error = "annotation CSV contains no data rows";
        return false;
    }
    std::sort(annotations.begin(), annotations.end(),
              [](const Annotation& a, const Annotation& b) {
                  return a.timeSeconds < b.timeSeconds;
              });
    for (std::size_t i = 1; i < annotations.size(); ++i)
    {
        if (annotations[i].timeSeconds <= annotations[i - 1].timeSeconds)
        {
            error = "annotation timestamps must be strictly increasing";
            return false;
        }
    }
    return true;
}

ReferenceAtTime referenceAt(double timeSeconds,
                            const std::vector<Annotation>& annotations)
{
    ReferenceAtTime result;
    if (annotations.empty())
        return result;

    const auto upper = std::lower_bound(
        annotations.begin(), annotations.end(), timeSeconds,
        [](const Annotation& annotation, double time) {
            return annotation.timeSeconds < time;
        });

    const Annotation* nearest = nullptr;
    if (upper == annotations.begin())
        nearest = &*upper;
    else if (upper == annotations.end())
        nearest = &annotations.back();
    else
    {
        const auto& before = *(upper - 1);
        const auto& after = *upper;
        nearest = (timeSeconds - before.timeSeconds
                   <= after.timeSeconds - timeSeconds) ? &before : &after;
    }

    constexpr double annotationToleranceSeconds = 0.035;
    if (nearest == nullptr
        || std::abs(nearest->timeSeconds - timeSeconds) > annotationToleranceSeconds)
        return result;

    result.covered = true;
    result.voiced = nearest->voiced;
    result.expectedMidi = nearest->expectedMidi;
    if (!result.voiced)
        return result;

    if (upper != annotations.begin() && upper != annotations.end())
    {
        const auto& before = *(upper - 1);
        const auto& after = *upper;
        const double span = after.timeSeconds - before.timeSeconds;
        if (before.voiced && after.voiced && span > 0.0 && span <= 0.100)
        {
            const double fraction = std::clamp(
                (timeSeconds - before.timeSeconds) / span, 0.0, 1.0);
            result.f0Hz = before.referenceF0Hz
                + fraction * (after.referenceF0Hz - before.referenceF0Hz);
            if (std::isnan(result.expectedMidi))
                result.expectedMidi = before.expectedMidi;
            return result;
        }
    }
    result.f0Hz = nearest->referenceF0Hz;
    return result;
}

std::vector<float> decimateForAnalysis(const std::vector<float>& input,
                                      double hostSampleRate,
                                      double& analysisSampleRate)
{
    const int factor = std::max(1, static_cast<int>(
        std::ceil(hostSampleRate / 24000.0)));
    analysisSampleRate = hostSampleRate / static_cast<double>(factor);
    if (factor == 1)
        return input;

    std::array<double, antiAliasTaps> coefficients {};
    std::array<float, antiAliasTaps> history {};
    const double cutoff = 0.45 / static_cast<double>(factor);
    const double centre = static_cast<double>(antiAliasTaps - 1) * 0.5;
    double coefficientSum = 0.0;
    for (int tap = 0; tap < antiAliasTaps; ++tap)
    {
        const double x = static_cast<double>(tap) - centre;
        const double sinc = std::abs(x) < 1.0e-12
            ? 2.0 * cutoff
            : std::sin(2.0 * 3.14159265358979323846 * cutoff * x)
                / (3.14159265358979323846 * x);
        const double phase = 2.0 * 3.14159265358979323846 * tap
                           / static_cast<double>(antiAliasTaps - 1);
        const double window = 0.42 - 0.5 * std::cos(phase) + 0.08 * std::cos(2.0 * phase);
        coefficients[static_cast<std::size_t>(tap)] = sinc * window;
        coefficientSum += sinc * window;
    }
    if (std::abs(coefficientSum) > 1.0e-12)
        for (auto& coefficient : coefficients)
            coefficient /= coefficientSum;

    std::vector<float> output;
    output.reserve(input.size() / static_cast<std::size_t>(factor) + 1);
    int writePosition = 0;
    int counter = 0;
    for (const float sample : input)
    {
        history[static_cast<std::size_t>(writePosition)] = sample;
        writePosition = (writePosition + 1) % antiAliasTaps;
        ++counter;
        if (counter >= factor)
        {
            double filtered = 0.0;
            for (int tap = 0; tap < antiAliasTaps; ++tap)
            {
                const int index = (writePosition - 1 - tap + antiAliasTaps) % antiAliasTaps;
                filtered += coefficients[static_cast<std::size_t>(tap)]
                    * history[static_cast<std::size_t>(index)];
            }
            output.push_back(static_cast<float>(filtered));
            counter = 0;
        }
    }
    return output;
}

EvaluationStats summarize(const std::vector<FrameResult>& frames)
{
    EvaluationStats stats;
    stats.frames = frames.size();
    double confidenceSum = 0.0;
    std::size_t confidenceCount = 0;

    for (const auto& frame : frames)
    {
        if (frame.pitch.voiced)
            ++stats.detectedVoicedFrames;
        if (std::isfinite(frame.pitch.confidence))
        {
            confidenceSum += frame.pitch.confidence;
            ++confidenceCount;
        }
        if (!frame.reference.covered)
            continue;

        ++stats.referenceCoveredFrames;
        if (frame.reference.voiced)
        {
            ++stats.referenceVoicedFrames;
            if (!frame.pitch.voiced)
            {
                ++stats.falseNegativeFrames;
                continue;
            }
            if (std::isfinite(frame.absoluteCentsError))
            {
                const double absoluteError = std::abs(frame.absoluteCentsError);
                stats.absoluteCentsErrors.push_back(absoluteError);
                if (absoluteError >= 700.0)
                    ++stats.octaveErrors;
            }
            if (std::isfinite(frame.targetSemitoneError))
                stats.targetSemitoneErrors.push_back(
                    std::abs(frame.targetSemitoneError));
        }
        else if (frame.pitch.voiced)
        {
            ++stats.falsePositiveFrames;
        }
    }

    stats.meanConfidence = confidenceCount > 0
        ? confidenceSum / static_cast<double>(confidenceCount) : 0.0;
    if (!stats.absoluteCentsErrors.empty())
    {
        std::sort(stats.absoluteCentsErrors.begin(), stats.absoluteCentsErrors.end());
        const auto quantile = [&](double q) {
            const auto index = static_cast<std::size_t>(std::ceil(
                q * static_cast<double>(stats.absoluteCentsErrors.size()))) - 1;
            return stats.absoluteCentsErrors[std::min(
                index, stats.absoluteCentsErrors.size() - 1)];
        };
        stats.medianAbsoluteCents = quantile(0.50);
        stats.p95AbsoluteCents = quantile(0.95);
    }
    if (!stats.targetSemitoneErrors.empty())
    {
        double sum = 0.0;
        for (double error : stats.targetSemitoneErrors)
            sum += error;
        stats.meanTargetSemitoneError =
            sum / static_cast<double>(stats.targetSemitoneErrors.size());
    }
    return stats;
}

bool evaluate(const WavAudio& audio, const std::vector<Annotation>& annotations,
              int key, int scale, float tracking,
              std::vector<FrameResult>& frames, std::string& error)
{
    if (audio.mono.size() < 4096 || !std::isfinite(audio.sampleRate)
        || audio.sampleRate < 8000.0)
    {
        error = "WAV is too short for stable pitch analysis";
        return false;
    }

    double analysisSampleRate = 0.0;
    const auto analysis = decimateForAnalysis(
        audio.mono, audio.sampleRate, analysisSampleRate);
    if (analysis.size() < analysisFrameSamples)
    {
        error = "not enough post-decimation audio for pitch analysis";
        return false;
    }

    PitchEngine detector;
    const int decimationFactor = std::max(1, static_cast<int>(
        std::ceil(audio.sampleRate / 24000.0)));
    constexpr double firGroupDelaySamples = 31.0;

    for (std::size_t start = 0;
         start + analysisFrameSamples <= analysis.size();
         start += analysisHopSamples)
    {
        FrameResult frame;
        // The realtime ring fills 2048 analysis samples and updates every 256.
        // PitchEngine's YIN kernel currently consumes its first 1024 samples.
        // Mirror the production RealtimeTuner path: use the frame-local YIN
        // result rather than recursively feeding a possibly octave-wrong F0
        // estimate back as the next frame's prior.
        frame.pitch = detector.analyse(
            analysis.data() + start, analysisFrameSamples, analysisSampleRate,
            key, scale, 0.0f, tracking, 55.0f, 1200.0f, -1.0f);

        const double representedHostSample =
            (static_cast<double>(start) + 0.5 * PitchEngine::windowSize)
                * static_cast<double>(decimationFactor)
            + static_cast<double>(decimationFactor - 1)
            - (decimationFactor > 1 ? firGroupDelaySamples : 0.0);
        frame.timeSeconds = std::max(0.0, representedHostSample / audio.sampleRate);
        frame.reference = referenceAt(frame.timeSeconds, annotations);

        if (frame.reference.covered && frame.reference.voiced && frame.pitch.voiced)
        {
            frame.absoluteCentsError = 1200.0 * std::log2(
                static_cast<double>(frame.pitch.frequencyHz) / frame.reference.f0Hz);
            if (std::isfinite(frame.reference.expectedMidi))
                frame.targetSemitoneError =
                    static_cast<double>(frame.pitch.targetMidiNote)
                    - frame.reference.expectedMidi;
        }
        frames.push_back(frame);
    }

    if (frames.empty())
    {
        error = "no pitch-analysis frames were generated";
        return false;
    }
    return true;
}

bool writeFrameReport(const std::string& path,
                      const std::vector<FrameResult>& frames,
                      std::string& error)
{
    std::ofstream file(path);
    if (!file)
    {
        error = "cannot create per-frame report CSV";
        return false;
    }
    file << "time_s,detected_voiced,detected_f0_hz,midi_note,confidence,"
            "target_midi,reference_covered,reference_voiced,reference_f0_hz,"
            "signed_error_cents,expected_midi,target_error_semitones\n";
    file << std::fixed << std::setprecision(6);
    for (const auto& frame : frames)
    {
        file << frame.timeSeconds << ','
             << (frame.pitch.voiced ? 1 : 0) << ','
             << frame.pitch.frequencyHz << ','
             << frame.pitch.midiNote << ','
             << frame.pitch.confidence << ','
             << frame.pitch.targetMidiNote << ','
             << (frame.reference.covered ? 1 : 0) << ','
             << (frame.reference.voiced ? 1 : 0) << ','
             << frame.reference.f0Hz << ','
             << frame.absoluteCentsError << ','
             << frame.reference.expectedMidi << ','
             << frame.targetSemitoneError << '\n';
    }
    return true;
}

} // namespace spirit::vocal_corpus

#ifndef SPIRIT_VOCAL_CORPUS_EVAL_NO_MAIN
namespace
{
bool parseScale(const std::string& value, int& scale)
{
    if (value == "major") { scale = 0; return true; }
    if (value == "minor") { scale = 1; return true; }
    if (value == "chromatic") { scale = 2; return true; }
    return false;
}
}

int main(int argc, char** argv)
{
    using namespace spirit::vocal_corpus;
    if (argc < 2 || std::string(argv[1]) == "--help")
    {
        std::cout
            << "SPIRIT TUNE vocal corpus evaluator\n"
            << "Usage: vocal-corpus-eval input.wav [annotations.csv|-] [report.csv|-] "
               "[key 0-11] [major|minor|chromatic] [tracking 0-100]\n"
            << "WAV: RIFF PCM16/24/32 or IEEE float32/64, mono or up to 8 channels.\n"
            << "CSV columns: time_s,reference_f0_hz,voiced,expected_midi\n"
            << "The input remains local; report CSV is optional.\n";
        return argc < 2 ? 2 : 0;
    }

    const std::string wavPath = argv[1];
    const std::string annotationPath = argc > 2 ? argv[2] : "-";
    const std::string reportPath = argc > 3 ? argv[3] : "-";
    int key = 0;
    int scale = 2;
    float tracking = 50.0f;

    try
    {
        if (argc > 4)
        {
            key = std::stoi(argv[4]);
            if (key < 0 || key > 11)
                throw std::out_of_range("key must be 0–11");
        }
        if (argc > 5 && !parseScale(argv[5], scale))
            throw std::invalid_argument("scale must be major, minor or chromatic");
        if (argc > 6)
        {
            tracking = std::stof(argv[6]);
            if (!std::isfinite(tracking) || tracking < 0.0f || tracking > 100.0f)
                throw std::out_of_range("tracking must be 0–100");
        }
    }
    catch (const std::exception& exception)
    {
        std::cerr << "Argument error: " << exception.what() << '\n';
        return 2;
    }

    WavAudio audio;
    std::string error;
    if (!readWav(wavPath, audio, error))
    {
        std::cerr << "WAV error: " << error << '\n';
        return 1;
    }

    std::vector<Annotation> annotations;
    if (annotationPath != "-" && !readAnnotations(annotationPath, annotations, error))
    {
        std::cerr << "Annotation error: " << error << '\n';
        return 1;
    }

    std::vector<FrameResult> frames;
    if (!evaluate(audio, annotations, key, scale, tracking, frames, error))
    {
        std::cerr << "Evaluation error: " << error << '\n';
        return 1;
    }
    const auto stats = summarize(frames);

    if (reportPath != "-" && !writeFrameReport(reportPath, frames, error))
    {
        std::cerr << "Report error: " << error << '\n';
        return 1;
    }

    const double analysisRate = audio.sampleRate / static_cast<double>(
        std::max(1, static_cast<int>(std::ceil(audio.sampleRate / 24000.0))));
    std::cout << std::fixed << std::setprecision(3)
              << "file=" << wavPath << '\n'
              << "sample_rate_hz=" << audio.sampleRate << '\n'
              << "analysis_rate_hz=" << analysisRate << '\n'
              << "channels=" << audio.channels << '\n'
              << "selected_channel=" << audio.selectedChannel << '\n'
              << "duration_seconds="
              << static_cast<double>(audio.frames) / audio.sampleRate << '\n'
              << "non_finite_samples_sanitized=" << audio.nonFiniteSamples << '\n'
              << "analysis_frames=" << stats.frames << '\n'
              << "detected_voiced_frames=" << stats.detectedVoicedFrames << '\n'
              << "mean_yin_confidence=" << stats.meanConfidence << '\n';

    if (!annotations.empty())
    {
        std::cout << "reference_covered_frames=" << stats.referenceCoveredFrames << '\n'
                  << "reference_voiced_frames=" << stats.referenceVoicedFrames << '\n'
                  << "false_positive_frames=" << stats.falsePositiveFrames << '\n'
                  << "false_negative_frames=" << stats.falseNegativeFrames << '\n'
                  << "octave_error_frames=" << stats.octaveErrors << '\n'
                  << "median_absolute_f0_error_cents=" << stats.medianAbsoluteCents << '\n'
                  << "p95_absolute_f0_error_cents=" << stats.p95AbsoluteCents << '\n'
                  << "mean_absolute_target_note_error_semitones="
                  << stats.meanTargetSemitoneError << '\n';
    }
    else
    {
        std::cout << "reference_metrics=not_available (no annotations supplied)\n";
    }
    if (reportPath != "-")
        std::cout << "frame_report=" << reportPath << '\n';
    return 0;
}
#endif
