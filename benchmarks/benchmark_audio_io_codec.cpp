#include <audio_io/audio_reader.h>
#include <audio_io/audio_writer.h>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <numbers>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;
namespace fs = std::filesystem;

constexpr int kSampleRateHz = 44100;
constexpr int kChannels = 2;
constexpr int kBitrateKbps = 320;

struct Options {
    int durationSeconds = 10;
    int iterations = 3;
    bool showHelp = false;
};

int parseBoundedInteger(std::string_view text, int minimum, int maximum) {
    int value = 0;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    if (result.ec != std::errc{} || result.ptr != text.data() + text.size() ||
        value < minimum || value > maximum) {
        throw std::invalid_argument("value must be in range " + std::to_string(minimum) +
                                    ".." + std::to_string(maximum));
    }
    return value;
}

Options parseOptions(int argc, char** argv) {
    Options options;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--help" || argument == "-h") {
            options.showHelp = true;
            continue;
        }
        if (argument != "--duration-seconds" && argument != "--iterations") {
            throw std::invalid_argument("unknown option: " + std::string(argument));
        }
        if (index + 1 >= argc) {
            throw std::invalid_argument("missing value for " + std::string(argument));
        }
        const std::string_view value(argv[++index]);
        if (argument == "--duration-seconds") {
            options.durationSeconds = parseBoundedInteger(value, 1, 600);
        } else {
            options.iterations = parseBoundedInteger(value, 1, 20);
        }
    }
    return options;
}

fs::path createTemporaryDirectory() {
    const fs::path root = fs::temp_directory_path();
    std::random_device random;
    const auto timestamp = Clock::now().time_since_epoch().count();

    for (int attempt = 0; attempt < 32; ++attempt) {
        const std::uint64_t nonce =
            (static_cast<std::uint64_t>(random()) << 32) ^ random();
        const fs::path candidate =
            root / ("audio-io-benchmark-" + std::to_string(timestamp) + "-" +
                    std::to_string(nonce));
        std::error_code error;
        if (fs::create_directory(candidate, error)) {
            return candidate;
        }
        if (error && error != std::errc::file_exists) {
            throw fs::filesystem_error("Could not create temporary benchmark directory",
                                       candidate, error);
        }
    }
    throw std::runtime_error("Could not allocate a unique temporary benchmark directory");
}

class TemporaryDirectory {
public:
    TemporaryDirectory() : path_(createTemporaryDirectory()) {}

    ~TemporaryDirectory() {
        std::error_code error;
        fs::remove_all(path_, error);
        if (error) {
            std::cerr << "Warning: could not remove temporary benchmark directory "
                      << path_ << ": " << error.message() << '\n';
        }
    }

    const fs::path& path() const noexcept { return path_; }

private:
    fs::path path_;
};

std::vector<float> makeInput(std::size_t frameCount) {
    std::vector<float> samples(frameCount * kChannels);
    std::uint32_t noiseState = 0xA341316Cu;
    for (std::size_t frame = 0; frame < frameCount; ++frame) {
        noiseState ^= noiseState << 13;
        noiseState ^= noiseState >> 17;
        noiseState ^= noiseState << 5;
        const float noise =
            (static_cast<float>(noiseState >> 8) / 16777215.0f - 0.5f) * 0.05f;
        const float time = static_cast<float>(frame) / static_cast<float>(kSampleRateHz);
        const float signal =
            0.3f * std::sin(2.0f * std::numbers::pi_v<float> * 440.0f * time) +
            0.2f * std::sin(2.0f * std::numbers::pi_v<float> * 880.0f * time) +
            0.1f * std::sin(2.0f * std::numbers::pi_v<float> * 3100.0f * time) +
            noise;
        samples[frame * kChannels] = signal;
        samples[frame * kChannels + 1] = signal * 0.85f;
    }
    return samples;
}

double median(std::vector<double> values) {
    std::sort(values.begin(), values.end());
    const std::size_t middle = values.size() / 2;
    if (values.size() % 2 == 0) {
        return (values[middle - 1] + values[middle]) * 0.5;
    }
    return values[middle];
}

void printTiming(std::string_view label, const std::vector<double>& seconds,
                 std::size_t sampleCount, int durationSeconds) {
    const double medianSeconds = median(seconds);
    const auto bounds = std::minmax_element(seconds.begin(), seconds.end());
    const double megaSamplesPerSecond =
        static_cast<double>(sampleCount) / medianSeconds / 1e6;
    const double realtimeFactor = static_cast<double>(durationSeconds) / medianSeconds;

    std::cout << label << ": median " << std::fixed << std::setprecision(3)
              << medianSeconds << " s; range [" << *bounds.first << ", "
              << *bounds.second << "] s; " << std::setprecision(2)
              << realtimeFactor << "x realtime; " << megaSamplesPerSecond << " MS/s\n";
}

double calculateSnr(const std::vector<float>& source,
                    const std::vector<float>& decoded) {
    const std::size_t sourceFrames = source.size() / kChannels;
    const std::size_t decodedFrames = decoded.size() / kChannels;
    if (sourceFrames == 0 || decodedFrames == 0) {
        throw std::runtime_error("Codec round trip produced no audio frames");
    }

    const std::size_t commonFrames = std::min(sourceFrames, decodedFrames);
    const std::size_t maxDelayFrames = std::min<std::size_t>(2000, decodedFrames - 1);
    const std::size_t testFrames =
        std::min<std::size_t>({5000, sourceFrames, decodedFrames - maxDelayFrames});
    if (testFrames == 0) {
        throw std::runtime_error("Not enough decoded audio to estimate codec delay");
    }

    std::size_t bestDelayFrames = 0;
    double minDifference = std::numeric_limits<double>::infinity();
    for (std::size_t delay = 0; delay <= maxDelayFrames; ++delay) {
        double difference = 0.0;
        for (std::size_t frame = 0; frame < testFrames; ++frame) {
            for (std::size_t channel = 0; channel < kChannels; ++channel) {
                const std::size_t sample = frame * kChannels + channel;
                const double error = source[sample] -
                    decoded[(frame + delay) * kChannels + channel];
                difference += error * error;
            }
        }
        if (difference < minDifference) {
            minDifference = difference;
            bestDelayFrames = delay;
        }
    }

    if (bestDelayFrames >= commonFrames) {
        throw std::runtime_error("Estimated codec delay exceeds available audio");
    }
    const std::size_t compareFrames = commonFrames - bestDelayFrames;
    double signalPower = 0.0;
    double noisePower = 0.0;
    for (std::size_t frame = 0; frame < compareFrames; ++frame) {
        for (std::size_t channel = 0; channel < kChannels; ++channel) {
            const std::size_t sample = frame * kChannels + channel;
            const double original = source[sample];
            const double difference =
                original - decoded[(frame + bestDelayFrames) * kChannels + channel];
            signalPower += original * original;
            noisePower += difference * difference;
        }
    }

    const double snr = noisePower == 0.0
        ? std::numeric_limits<double>::infinity()
        : 10.0 * std::log10(signalPower / noisePower);
    std::cout << "Estimated decoder delay: " << bestDelayFrames << " frames\n";
    return snr;
}

void writeFile(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
    if (bytes.size() > static_cast<std::size_t>(
                           std::numeric_limits<std::streamsize>::max())) {
        throw std::length_error("Encoded output exceeds the stream write limit");
    }
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        throw std::runtime_error("Could not create temporary MP3 file");
    }
    file.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    file.close();
    if (!file) {
        throw std::runtime_error("Could not write complete temporary MP3 file");
    }
}

void printUsage() {
    std::cout << "Usage: audio-io-benchmark [--duration-seconds N] [--iterations N]\n"
                 "  --duration-seconds N  Synthetic input duration (1..600, default 10)\n"
                 "  --iterations N        Timed runs after one warm-up (1..20, default 3)\n"
                 "  --help                Show this help\n";
}

} // namespace

int main(int argc, char** argv) try {
    using namespace audio_io;

    const Options options = parseOptions(argc, argv);
    if (options.showHelp) {
        printUsage();
        return 0;
    }

    const std::size_t frameCount =
        static_cast<std::size_t>(kSampleRateHz) *
        static_cast<std::size_t>(options.durationSeconds);
    const std::vector<float> pcm = makeInput(frameCount);
    std::cout << "audio-io synthetic MP3 benchmark\n"
              << "Input: " << options.durationSeconds << " s, " << kSampleRateHz
              << " Hz, " << kChannels << " channels, " << kBitrateKbps
              << " kbps CBR\n"
              << "Timed iterations: " << options.iterations
              << " (one warm-up excluded)\n";

    AudioWriter writer;
    const auto encode = [&]() {
        auto result = writer.encodeMp3(
            pcm.data(), static_cast<int>(frameCount), kSampleRateHz, kChannels,
            kBitrateKbps);
        if (!result) {
            throw std::runtime_error("MP3 encoding failed: " + result.error().message);
        }
        return std::vector<std::uint8_t>(result->begin(), result->end());
    };

    (void)encode();
    std::vector<double> encodeTimes;
    std::vector<std::uint8_t> encoded;
    for (int iteration = 0; iteration < options.iterations; ++iteration) {
        const auto start = Clock::now();
        auto result = encode();
        const auto end = Clock::now();
        encodeTimes.push_back(std::chrono::duration<double>(end - start).count());
        if (iteration == 0) {
            encoded = std::move(result);
        }
    }

    TemporaryDirectory temporaryDirectory;
    const fs::path mp3Path = temporaryDirectory.path() / "roundtrip.mp3";
    writeFile(mp3Path, encoded);

    const auto decode = [&]() {
        AudioReader reader;
        auto result = reader.readFile(mp3Path);
        if (!result) {
            throw std::runtime_error("MP3 decoding failed: " + result.error().message);
        }
        return std::move(result->samples);
    };

    (void)decode();
    std::vector<double> decodeTimes;
    std::vector<float> decoded;
    for (int iteration = 0; iteration < options.iterations; ++iteration) {
        const auto start = Clock::now();
        auto result = decode();
        const auto end = Clock::now();
        decodeTimes.push_back(std::chrono::duration<double>(end - start).count());
        if (iteration == 0) {
            decoded = std::move(result);
        }
    }

    const std::size_t sampleCount = frameCount * kChannels;
    printTiming("Encode", encodeTimes, sampleCount, options.durationSeconds);
    printTiming("Decode", decodeTimes, sampleCount, options.durationSeconds);
    const double snr = calculateSnr(pcm, decoded);
    std::cout << "Synthetic round-trip SNR sanity metric (not a perceptual quality "
                 "measurement): "
              << std::fixed << std::setprecision(2) << snr << " dB\n";
    std::cout << "Encoded size: " << encoded.size() / 1024.0 << " KiB\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << "audio-io benchmark failed: " << error.what() << '\n';
    return 1;
}
