#include "audio_io/audio_reader.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace {

void printSamples(const float* data, size_t count) {
    std::printf("First samples:\n");
    for (size_t i = 0; i < std::min<size_t>(20, count); ++i) {
        std::printf("  [%zu] = %.6f\n", i, data[i]);
    }
}

void analyzeAudio(const char* label, const audio_io::AudioData& audio) {
    std::printf("=== %s ===\n", label);
    std::printf("Sample rate: %d Hz\n", audio.format.sampleRateHz);
    std::printf("Channels: %d\n", audio.format.channelCount);
    std::printf("Interleaved samples: %zu\n", audio.samples.size());
    if (audio.samples.empty()) {
        std::printf("No samples.\n\n");
        return;
    }

    float minimum = audio.samples.front();
    float maximum = audio.samples.front();
    double sum = 0.0;
    double sumSquares = 0.0;
    size_t zeroCount = 0;
    for (float sample : audio.samples) {
        minimum = std::min(minimum, sample);
        maximum = std::max(maximum, sample);
        sum += sample;
        sumSquares += static_cast<double>(sample) * sample;
        if (sample == 0.0f) ++zeroCount;
    }

    const double count = static_cast<double>(audio.samples.size());
    std::printf("Min: %.6f\n", minimum);
    std::printf("Max: %.6f\n", maximum);
    std::printf("Mean: %.6f\n", sum / count);
    std::printf("RMS: %.6f\n", std::sqrt(sumSquares / count));
    std::printf("Zero samples: %zu\n", zeroCount);
    printSamples(audio.samples.data(), audio.samples.size());
    std::printf("\n");
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "Usage: audio-io-resampler-inspector <audio-file>\n");
        return 2;
    }

    audio_io::AudioReader reader;
    auto original = reader.readFile(argv[1]);
    if (!original) {
        std::fprintf(stderr, "Could not read input: %s\n",
                     original.error().message.c_str());
        return 1;
    }
    analyzeAudio("Input", original.value());

    for (const int sampleRate : std::array<int, 2>{48000, 32000}) {
        audio_io::ReadOptions options;
        options.targetSampleRateHz = sampleRate;
        auto resampled = reader.readFile(argv[1], options);
        if (!resampled) {
            std::fprintf(stderr, "Could not resample to %d Hz: %s\n",
                         sampleRate, resampled.error().message.c_str());
            return 1;
        }

        char label[64];
        std::snprintf(label, sizeof(label), "Resampled to %d Hz", sampleRate);
        analyzeAudio(label, resampled.value());
    }

    return 0;
}
