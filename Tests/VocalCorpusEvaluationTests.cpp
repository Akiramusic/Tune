#define SPIRIT_VOCAL_CORPUS_EVAL_NO_MAIN
#include "../tools/vocal-corpus-eval.cpp"

#include <chrono>
#include <filesystem>

namespace
{
bool check(bool condition, const char* message)
{
    if (!condition)
        std::cerr << "FAILED: " << message << '\n';
    return condition;
}

void writeU16(std::ofstream& file, std::uint16_t value)
{
    const unsigned char bytes[2] {
        static_cast<unsigned char>(value & 0xffu),
        static_cast<unsigned char>((value >> 8) & 0xffu)
    };
    file.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
}

void writeU32(std::ofstream& file, std::uint32_t value)
{
    const unsigned char bytes[4] {
        static_cast<unsigned char>(value & 0xffu),
        static_cast<unsigned char>((value >> 8) & 0xffu),
        static_cast<unsigned char>((value >> 16) & 0xffu),
        static_cast<unsigned char>((value >> 24) & 0xffu)
    };
    file.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
}

bool writeStereoPcm16Fixture(const std::filesystem::path& path)
{
    constexpr std::uint32_t sampleRate = 48000;
    constexpr std::uint16_t channels = 2;
    constexpr std::uint16_t bits = 16;
    constexpr std::uint32_t frames = 72000;
    constexpr std::uint32_t dataBytes = frames * channels * (bits / 8);

    std::ofstream file(path, std::ios::binary);
    if (!file)
        return false;

    file.write("RIFF", 4);
    writeU32(file, 36u + dataBytes);
    file.write("WAVE", 4);
    file.write("fmt ", 4);
    writeU32(file, 16);
    writeU16(file, 1);
    writeU16(file, channels);
    writeU32(file, sampleRate);
    writeU32(file, sampleRate * channels * (bits / 8));
    writeU16(file, channels * (bits / 8));
    writeU16(file, bits);
    file.write("data", 4);
    writeU32(file, dataBytes);

    constexpr double pi = 3.14159265358979323846;
    for (std::uint32_t i = 0; i < frames; ++i)
    {
        const double time = static_cast<double>(i) / sampleRate;
        const bool voiced = time < 0.90;
        const double tone = voiced ? std::sin(2.0 * pi * 220.0 * time) : 0.0;
        const auto left = static_cast<std::int16_t>(std::lround(0.01 * tone * 32767.0));
        const auto right = static_cast<std::int16_t>(std::lround(0.25 * tone * 32767.0));
        writeU16(file, static_cast<std::uint16_t>(left));
        writeU16(file, static_cast<std::uint16_t>(right));
    }
    return static_cast<bool>(file);
}

bool writeAnnotationFixture(const std::filesystem::path& path)
{
    std::ofstream file(path);
    if (!file)
        return false;
    file << "time_s,reference_f0_hz,voiced,expected_midi\n";
    file << std::fixed << std::setprecision(3);
    for (int i = 0; i <= 60; ++i)
    {
        const double time = static_cast<double>(i) * 0.025;
        const bool voiced = time < 0.90;
        file << time << ',' << (voiced ? 220.0 : 0.0) << ','
             << (voiced ? 1 : 0) << ','
             << (voiced ? "57" : "") << '\n';
    }
    return static_cast<bool>(file);
}
}

int main()
{
    using namespace spirit::vocal_corpus;
    bool ok = true;

    const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto stem = std::string("spirit-vocal-eval-")
        + std::to_string(static_cast<long long>(unique));
    const auto temp = std::filesystem::temp_directory_path();
    const auto wavPath = temp / (stem + ".wav");
    const auto csvPath = temp / (stem + ".csv");
    const auto reportPath = temp / (stem + "-report.csv");
    const auto invalidPath = temp / (stem + "-invalid.wav");

    ok &= check(writeStereoPcm16Fixture(wavPath),
                "writes a deterministic stereo PCM16 WAV fixture");
    ok &= check(writeAnnotationFixture(csvPath),
                "writes a timestamped reference-F0 CSV fixture");

    WavAudio audio;
    std::string error;
    ok &= check(readWav(wavPath.string(), audio, error),
                "reads a standards-compliant RIFF PCM16 WAV file");
    if (!audio.mono.empty())
    {
        ok &= check(audio.sampleRate == 48000.0 && audio.channels == 2
                        && audio.frames == 72000,
                    "reports WAV sample rate, channel count and frame count");
        ok &= check(audio.selectedChannel == 1,
                    "selects the strongest vocal channel without stereo phase cancellation");
    }

    std::vector<Annotation> annotations;
    error.clear();
    ok &= check(readAnnotations(csvPath.string(), annotations, error),
                "loads time-aligned reference annotations");
    ok &= check(annotations.size() == 61,
                "retains all strictly increasing annotation rows");

    std::vector<FrameResult> frames;
    error.clear();
    if (!audio.mono.empty() && !annotations.empty())
        ok &= check(evaluate(audio, annotations, 0, 2, 50.0f, frames, error),
                    "evaluates the vocal file using the pitch detector");
    const auto stats = summarize(frames);
    ok &= check(stats.frames > 50 && stats.referenceCoveredFrames > 40,
                "produces sufficient frames and annotation coverage");
    ok &= check(stats.detectedVoicedFrames > 40 && stats.referenceVoicedFrames > 30,
                "detects the sustained reference vowel");
    ok &= check(stats.falsePositiveFrames < 4,
                "does not classify the annotated silence as sustained voicing");
    ok &= check(std::isfinite(stats.p95AbsoluteCents)
                    && stats.p95AbsoluteCents < 12.0,
                "measured F0 error stays within the synthetic fixture tolerance");
    ok &= check(std::isfinite(stats.meanTargetSemitoneError)
                    && stats.meanTargetSemitoneError < 0.05,
                "chromatic note target follows the annotated MIDI note");

    error.clear();
    ok &= check(writeFrameReport(reportPath.string(), frames, error),
                "writes a machine-readable per-frame CSV report");
    {
        std::ifstream report(reportPath);
        std::string header;
        std::getline(report, header);
        ok &= check(header.find("time_s,detected_voiced,detected_f0_hz")
                        == 0,
                    "report CSV includes frame time and detected pitch columns");
    }

    // Duplicate annotation timestamps are rejected rather than silently
    // double-counting or ambiguously matching a detector frame.
    {
        std::ofstream bad(csvPath);
        bad << "time_s,reference_f0_hz,voiced,expected_midi\n"
            << "0.0,220,1,57\n"
            << "0.0,220,1,57\n";
    }
    std::vector<Annotation> invalidAnnotations;
    error.clear();
    ok &= check(!readAnnotations(csvPath.string(), invalidAnnotations, error),
                "rejects duplicate annotation timestamps");

    // Missing/corrupt paths must return a diagnostic, not crash.
    WavAudio invalidAudio;
    error.clear();
    ok &= check(!readWav(invalidPath.string(), invalidAudio, error),
                "rejects a missing WAV path cleanly");

    std::error_code ignored;
    std::filesystem::remove(wavPath, ignored);
    std::filesystem::remove(csvPath, ignored);
    std::filesystem::remove(reportPath, ignored);
    if (!ok)
        return 1;

    std::cout << "SPIRIT TUNE vocal corpus evaluator tests passed\n";
    return 0;
}
