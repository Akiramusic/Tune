#define SPIRIT_VOCAL_CORPUS_RENDER_NO_MAIN
#include "../tools/vocal-corpus-render.cpp"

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

bool writeStereoTone(const std::filesystem::path& path)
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
    writeU32(file, 16u);
    writeU16(file, 1u);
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
        const double tone = std::sin(2.0 * pi * 220.0 * time);
        const auto left = static_cast<std::int16_t>(std::lround(0.10 * tone * 32767.0));
        const auto right = static_cast<std::int16_t>(std::lround(0.25 * tone * 32767.0));
        writeU16(file, static_cast<std::uint16_t>(left));
        writeU16(file, static_cast<std::uint16_t>(right));
    }
    return static_cast<bool>(file);
}
}

int main()
{
    using namespace spirit::vocal_corpus;
    bool ok = true;
    const auto unique = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto stem = std::string("spirit-vocal-render-")
        + std::to_string(static_cast<long long>(unique));
    const auto temp = std::filesystem::temp_directory_path();
    const auto inputPath = temp / (stem + ".wav");
    const auto outputPath = temp / (stem + "-render.wav");
    const auto invalidPath = temp / (stem + "-invalid.wav");

    ok &= check(writeStereoTone(inputPath), "writes a stereo PCM16 vocal test WAV");

    WavAudio input;
    std::string error;
    ok &= check(readWav(inputPath.string(), input, error, true),
                "reads WAV and retains both original channels");
    ok &= check(input.interleaved.size() == input.frames * input.channels,
                "channel-preserving read has exact interleaved frame count");
    if (input.channels == 2 && !input.interleaved.empty())
    {
        ok &= check(input.selectedChannel == 1,
                    "the evaluator's analysis channel remains the higher-energy right channel");
    }

    RenderResult result;
    error.clear();
    if (input.interleaved.size() == input.frames * input.channels)
        ok &= check(renderSignalsmith(input, 5.0f, 0.0f, result, error),
                    "renders a fixed +5 semitone shift through Signalsmith");
    ok &= check(result.frames == input.frames,
                "latency-compensated render preserves the original duration");
    ok &= check(result.interleaved.size() == input.interleaved.size(),
                "render preserves the original channel count and frame count");
    ok &= check(result.reportedLatencySamples > 0,
                "reports the configured Signalsmith latency");
    ok &= check(result.nonFiniteSamples == 0 && std::isfinite(result.peak),
                "renderer output is finite");

    if (result.interleaved.size() == input.interleaved.size())
    {
        const auto renderedPathOk = writeFloatWav(
            outputPath.string(), input.sampleRate, input.channels, result.interleaved, error);
        ok &= check(renderedPathOk, "writes a float32 RIFF/WAVE output");
        WavAudio roundTrip;
        error.clear();
        ok &= check(readWav(outputPath.string(), roundTrip, error, true),
                    "reads the rendered float32 WAV back");
        ok &= check(roundTrip.format == 3u && roundTrip.bitsPerSample == 32,
                    "rendered WAV declares IEEE float32 format");
        ok &= check(roundTrip.frames == input.frames && roundTrip.channels == input.channels,
                    "rendered WAV round-trip preserves duration and stereo");

        // Inspect a settled interior frame on the stronger right channel. The
        // first latency-compensated output frames are intentionally not used
        // as a pitch-quality gate because the stretcher needs time to settle.
        std::array<float, 2048> detectorFrame {};
        const std::size_t probeStart = 24000;
        for (std::size_t i = 0; i < detectorFrame.size(); ++i)
            detectorFrame[i] = result.interleaved[
                (probeStart + i) * input.channels + 1u];
        spirit::PitchEngine detector;
        const auto shifted = detector.analyse(
            detectorFrame.data(), detectorFrame.size(), input.sampleRate,
            0, 2, 0.0f, 50.0f, 55.0f, 1200.0f);
        const float expectedFrequency = 220.0f * std::pow(2.0f, 5.0f / 12.0f);
        const double centsError = shifted.voiced
            ? std::abs(1200.0 * std::log2(shifted.frequencyHz / expectedFrequency))
            : std::numeric_limits<double>::infinity();
        ok &= check(shifted.voiced && centsError < 35.0,
                    "rendered 220 Hz tone is detected near the expected +5 semitone F0");

        error.clear();
        RenderResult invalidRender;
        ok &= check(!renderSignalsmith(input, 36.0f, 0.0f, invalidRender, error),
                    "rejects unsafe transposition range");
        error.clear();
        ok &= check(!renderSignalsmith(input, 5.0f, 20.0f, invalidRender, error),
                    "rejects unsafe formant range");
    }

    std::error_code ignored;
    std::filesystem::remove(inputPath, ignored);
    std::filesystem::remove(outputPath, ignored);
    if (!ok)
        return 1;
    std::cout << "SPIRIT TUNE vocal corpus renderer tests passed\n";
    return 0;
}
