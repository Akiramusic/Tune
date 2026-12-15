#define SPIRIT_VOCAL_CORPUS_EVAL_NO_MAIN
#include "vocal-corpus-eval.cpp"
#include "../Source/SignalsmithConfiguration.h"
#include "signalsmith-stretch.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace spirit::vocal_corpus
{
constexpr int renderBlockSize = 256;
constexpr int maximumRenderChannels = 2;

struct RenderResult
{
    std::vector<float> interleaved;
    std::size_t frames = 0;
    int reportedLatencySamples = 0;
    std::size_t nonFiniteSamples = 0;
    double peak = 0.0;
};

bool renderSignalsmith(const WavAudio& input, float transposeSemitones,
                       float formantSemitones, RenderResult& output,
                       std::string& error)
{
    if (input.channels < 1 || input.channels > maximumRenderChannels)
    {
        error = "offline renderer supports mono or stereo WAV files";
        return false;
    }
    if (input.sampleRate < 8000.0 || input.sampleRate > 384000.0
        || !std::isfinite(input.sampleRate))
    {
        error = "unsupported render sample rate";
        return false;
    }
    if (!std::isfinite(transposeSemitones)
        || transposeSemitones < -24.0f || transposeSemitones > 24.0f
        || !std::isfinite(formantSemitones)
        || formantSemitones < -12.0f || formantSemitones > 12.0f)
    {
        error = "transpose must be -24..24 semitones and formant must be -12..12";
        return false;
    }
    if (input.frames == 0
        || input.interleaved.size() != input.frames * input.channels)
    {
        error = "WAV channel data was not retained; call readWav with preserveInterleaved=true";
        return false;
    }

    signalsmith::stretch::SignalsmithStretch<float> shifter;
    const auto configuration = makeSignalsmithConfiguration(input.sampleRate);
    shifter.configure(static_cast<int>(input.channels),
                      configuration.windowSamples,
                      configuration.intervalSamples,
                      true);
    const float tonalityLimit = 8000.0f / static_cast<float>(input.sampleRate);
    shifter.setTransposeSemitones(transposeSemitones, tonalityLimit);
    shifter.setFormantBase(0.0f);
    shifter.setFormantFactor(
        std::pow(2.0f, formantSemitones / 12.0f), true);

    const int latency = shifter.inputLatency() + shifter.outputLatency();
    if (latency < 0)
    {
        error = "Signalsmith returned an invalid negative latency";
        return false;
    }

    const std::size_t requiredOutput = static_cast<std::size_t>(latency) + input.frames;
    const std::size_t paddedFrames =
        ((requiredOutput + renderBlockSize - 1) / renderBlockSize) * renderBlockSize;
    if (paddedFrames > std::numeric_limits<std::uint32_t>::max() / input.channels
                       / sizeof(float))
    {
        error = "render output exceeds the supported RIFF/WAVE size";
        return false;
    }

    std::vector<float> rawOutput(paddedFrames * input.channels, 0.0f);
    std::array<std::array<float, renderBlockSize>, maximumRenderChannels> inputBlock {};
    std::array<std::array<float, renderBlockSize>, maximumRenderChannels> outputBlock {};
    std::array<float*, maximumRenderChannels> inputPointers {};
    std::array<float*, maximumRenderChannels> outputPointers {};
    const int channels = static_cast<int>(input.channels);
    for (int channel = 0; channel < channels; ++channel)
    {
        inputPointers[static_cast<std::size_t>(channel)] =
            inputBlock[static_cast<std::size_t>(channel)].data();
        outputPointers[static_cast<std::size_t>(channel)] =
            outputBlock[static_cast<std::size_t>(channel)].data();
    }

    for (std::size_t offset = 0; offset < paddedFrames; offset += renderBlockSize)
    {
        for (int channel = 0; channel < channels; ++channel)
        {
            auto& block = inputBlock[static_cast<std::size_t>(channel)];
            for (int i = 0; i < renderBlockSize; ++i)
            {
                const std::size_t frame = offset + static_cast<std::size_t>(i);
                block[static_cast<std::size_t>(i)] = frame < input.frames
                    ? input.interleaved[frame * input.channels
                                        + static_cast<std::size_t>(channel)]
                    : 0.0f;
            }
        }

        shifter.process(inputPointers.data(), renderBlockSize,
                        outputPointers.data(), renderBlockSize);

        for (int channel = 0; channel < channels; ++channel)
        {
            const auto& block = outputBlock[static_cast<std::size_t>(channel)];
            for (int i = 0; i < renderBlockSize; ++i)
            {
                const std::size_t frame = offset + static_cast<std::size_t>(i);
                rawOutput[frame * input.channels + static_cast<std::size_t>(channel)] =
                    block[static_cast<std::size_t>(i)];
            }
        }
    }

    output = {};
    output.frames = input.frames;
    output.reportedLatencySamples = latency;
    output.interleaved.resize(input.frames * input.channels, 0.0f);
    for (std::size_t frame = 0; frame < input.frames; ++frame)
    {
        const std::size_t sourceFrame = frame + static_cast<std::size_t>(latency);
        for (std::size_t channel = 0; channel < input.channels; ++channel)
        {
            float sample = rawOutput[sourceFrame * input.channels + channel];
            if (!std::isfinite(sample))
            {
                sample = 0.0f;
                ++output.nonFiniteSamples;
            }
            output.peak = std::max(output.peak, std::abs(static_cast<double>(sample)));
            output.interleaved[frame * input.channels + channel] = sample;
        }
    }
    return true;
}

inline void writeLittleEndianU16(std::ostream& stream, std::uint16_t value)
{
    const unsigned char bytes[2] {
        static_cast<unsigned char>(value & 0xffu),
        static_cast<unsigned char>((value >> 8) & 0xffu)
    };
    stream.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
}

inline void writeLittleEndianU32(std::ostream& stream, std::uint32_t value)
{
    const unsigned char bytes[4] {
        static_cast<unsigned char>(value & 0xffu),
        static_cast<unsigned char>((value >> 8) & 0xffu),
        static_cast<unsigned char>((value >> 16) & 0xffu),
        static_cast<unsigned char>((value >> 24) & 0xffu)
    };
    stream.write(reinterpret_cast<const char*>(bytes), sizeof(bytes));
}

bool writeFloatWav(const std::string& path, double sampleRate,
                   std::uint16_t channels, const std::vector<float>& interleaved,
                   std::string& error)
{
    if (sampleRate < 8000.0 || sampleRate > 384000.0 || !std::isfinite(sampleRate)
        || channels < 1 || channels > maximumRenderChannels
        || interleaved.empty() || interleaved.size() % channels != 0)
    {
        error = "invalid output WAV properties";
        return false;
    }
    const double roundedRate = std::round(sampleRate);
    if (std::abs(roundedRate - sampleRate) > 1.0e-6)
    {
        error = "WAV output requires an integer sample rate";
        return false;
    }
    const std::uint64_t dataBytes64 =
        static_cast<std::uint64_t>(interleaved.size()) * sizeof(float);
    if (dataBytes64 > std::numeric_limits<std::uint32_t>::max() - 36u)
    {
        error = "output WAV exceeds the RIFF 32-bit size limit";
        return false;
    }
    const auto dataBytes = static_cast<std::uint32_t>(dataBytes64);
    const auto rate = static_cast<std::uint32_t>(roundedRate);
    const auto blockAlign = static_cast<std::uint16_t>(channels * sizeof(float));
    const std::uint64_t byteRate64 = static_cast<std::uint64_t>(rate) * blockAlign;
    if (byteRate64 > std::numeric_limits<std::uint32_t>::max())
    {
        error = "output WAV byte rate is out of range";
        return false;
    }

    std::ofstream file(path, std::ios::binary);
    if (!file)
    {
        error = "cannot open output WAV path";
        return false;
    }

    file.write("RIFF", 4);
    writeLittleEndianU32(file, 36u + dataBytes);
    file.write("WAVE", 4);
    file.write("fmt ", 4);
    writeLittleEndianU32(file, 16u);
    writeLittleEndianU16(file, 3u); // WAVE_FORMAT_IEEE_FLOAT
    writeLittleEndianU16(file, channels);
    writeLittleEndianU32(file, rate);
    writeLittleEndianU32(file, static_cast<std::uint32_t>(byteRate64));
    writeLittleEndianU16(file, blockAlign);
    writeLittleEndianU16(file, 32u);
    file.write("data", 4);
    writeLittleEndianU32(file, dataBytes);
    for (float sample : interleaved)
    {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &sample, sizeof(bits));
        writeLittleEndianU32(file, bits);
    }
    if (!file)
    {
        error = "failed while writing output WAV";
        return false;
    }
    return true;
}

} // namespace spirit::vocal_corpus

#ifndef SPIRIT_VOCAL_CORPUS_RENDER_NO_MAIN
int main(int argc, char** argv)
{
    using namespace spirit::vocal_corpus;
    if (argc < 2 || std::string(argv[1]) == "--help")
    {
        std::cout
            << "SPIRIT TUNE offline Signalsmith vocal renderer\n"
            << "Usage: vocal-corpus-render input.wav output.wav semitones [formant-semitones]\n"
            << "Input: RIFF/WAVE PCM16/24/32 or IEEE float32/64, mono or stereo, 8–384 kHz.\n"
            << "Output: latency-compensated, same-duration stereo/mono IEEE float32 WAV.\n"
            << "This renders fixed global transposition through Signalsmith only; it is not a full plugin render.\n";
        return 0;
    }
    if (argc < 4 || argc > 5)
    {
        std::cerr << "Argument error: expected input.wav output.wav semitones [formant-semitones]\n";
        return 2;
    }

    float semitones = 0.0f;
    float formantSemitones = 0.0f;
    try
    {
        semitones = std::stof(argv[3]);
        if (argc == 5)
            formantSemitones = std::stof(argv[4]);
    }
    catch (const std::exception& exception)
    {
        std::cerr << "Argument error: " << exception.what() << '\n';
        return 2;
    }

    WavAudio input;
    std::string error;
    if (!readWav(argv[1], input, error, true))
    {
        std::cerr << "Input WAV error: " << error << '\n';
        return 1;
    }

    RenderResult rendered;
    if (!renderSignalsmith(input, semitones, formantSemitones, rendered, error))
    {
        std::cerr << "Render error: " << error << '\n';
        return 1;
    }
    if (!writeFloatWav(argv[2], input.sampleRate, input.channels,
                       rendered.interleaved, error))
    {
        std::cerr << "Output WAV error: " << error << '\n';
        return 1;
    }

    std::cout << std::fixed << std::setprecision(3)
              << "input=" << argv[1] << '\n'
              << "output=" << argv[2] << '\n'
              << "sample_rate_hz=" << input.sampleRate << '\n'
              << "channels=" << input.channels << '\n'
              << "duration_seconds=" << static_cast<double>(rendered.frames) / input.sampleRate << '\n'
              << "transpose_semitones=" << semitones << '\n'
              << "formant_semitones=" << formantSemitones << '\n'
              << "reported_latency_samples=" << rendered.reportedLatencySamples << '\n'
              << "reported_latency_ms="
              << 1000.0 * static_cast<double>(rendered.reportedLatencySamples)
                    / input.sampleRate << '\n'
              << "output_peak_linear=" << rendered.peak << '\n'
              << "non_finite_output_samples_sanitized=" << rendered.nonFiniteSamples << '\n'
              << "render_scope=Signalsmith_fixed_transposition_only\n";
    return 0;
}
#endif
