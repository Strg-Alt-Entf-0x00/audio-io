// Test if the problem is in encoding or decoding
#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"
#include <filesystem>
#include <cstdio>
#include <cmath>

using namespace audio_io;

int main(int argc, char** argv) {
    if (argc > 2) {
        std::fprintf(stderr, "Usage: audio-io-mp3-roundtrip-test [output-directory]\n");
        return 2;
    }

    const std::filesystem::path output_directory = argc == 2
        ? std::filesystem::path(argv[1])
        : std::filesystem::temp_directory_path() / "audio-io-mp3-roundtrip";
    std::filesystem::create_directories(output_directory);
    const auto reference_wav = output_directory / "test_sine_reference.wav";
    const auto encoded_mp3 = output_directory / "test_sine.mp3";
    const auto decoded_wav = output_directory / "test_sine_decoded.wav";

    printf("=== Test: Does MP3 encoding actually work? ===\n\n");
    
    // Generate clean 440Hz sine wave at 48kHz
    AudioData sine;
    sine.format.sampleRateHz = 48000;
    sine.format.channelCount = 1;
    sine.format.sampleFormat = SampleFormat::Float32;
    sine.format.totalSampleFrames = 48000;  // 1 second
    
    sine.samples.resize(48000);
    for (int i = 0; i < 48000; i++) {
        float t = i / 48000.0f;
        sine.samples[i] = 0.5f * sinf(2.0f * 3.14159265359f * 440.0f * t);
    }
    
    printf("Generated 440Hz sine wave: %d samples\n", (int)sine.samples.size());
    
    // Save as WAV first (reference)
    AudioWriter writer;
    auto wav_result = writer.writeFile(reference_wav.string(), sine, 16);
    if (!wav_result) {
        std::fprintf(stderr, "ERROR writing reference WAV: %s\n",
                     wav_result.error().message.c_str());
        return 1;
    }
    printf("Saved reference WAV: %s\n", reference_wav.string().c_str());
    
    // Encode to MP3
    printf("Encoding to MP3 at 128kbps...\n");
    auto mp3_result = writer.writeFile(encoded_mp3.string(), sine, 128);
    if (!mp3_result) {
        printf("ERROR encoding: %s\n", mp3_result.error().message.c_str());
        return 1;
    }
    printf("SUCCESS: %s\n\n", encoded_mp3.string().c_str());
    
    // Now decode the MP3
    printf("Decoding %s...\n", encoded_mp3.string().c_str());
    AudioReader reader;
    auto decoded = reader.readFile(encoded_mp3.string());
    if (!decoded) {
        printf("ERROR decoding: %s\n", decoded.error().message.c_str());
        return 1;
    }
    
    printf("Decoded: %d samples at %d Hz\n", 
           (int)decoded.value().samples.size(),
           decoded.value().format.sampleRateHz);
    
    // Save decoded as WAV
    auto decoded_wav_result =
        writer.writeFile(decoded_wav.string(), decoded.value(), 16);
    if (!decoded_wav_result) {
        std::fprintf(stderr, "ERROR writing decoded WAV: %s\n",
                     decoded_wav_result.error().message.c_str());
        return 1;
    }
    printf("Saved decoded WAV: %s\n\n", decoded_wav.string().c_str());
    
    // Compare first 100 samples
    printf("Comparing first 100 samples:\n");
    printf("Sample | Original  | Decoded   | Diff\n");
    printf("-------+-----------+-----------+-----------\n");
    
    int compare_count = std::min(100, (int)std::min(sine.samples.size(), decoded.value().samples.size()));
    for (int i = 0; i < compare_count; i += 10) {
        float orig = sine.samples[i];
        float dec = decoded.value().samples[i];
        float diff = orig - dec;
        printf("%6d | %9.6f | %9.6f | %9.6f\n", i, orig, dec, diff);
    }

    auto projectedTone = [](const std::vector<float>& samples, float sampleRate,
                            float toneHz) {
        const int count = static_cast<int>(std::min<size_t>(samples.size(), 48000));
        double re = 0.0;
        double im = 0.0;
        const double step = 2.0 * 3.14159265358979323846 * toneHz / sampleRate;
        for (int i = 0; i < count; i++) {
            re += static_cast<double>(samples[i]) * std::cos(step * i);
            im -= static_cast<double>(samples[i]) * std::sin(step * i);
        }
        return std::sqrt(re * re + im * im) / count;
    };

    const float tone440 = static_cast<float>(
        projectedTone(decoded.value().samples, 48000.0f, 440.0f));
    const float tone1107 = static_cast<float>(
        projectedTone(decoded.value().samples, 48000.0f, 1107.0f));
    printf("\nTone acceptance: 440Hz=%.6f, 1107Hz=%.6f\n", tone440, tone1107);
    float decodedRms = 0.0f;
    for (float sample : decoded.value().samples) {
        decodedRms += sample * sample;
    }
    decodedRms = std::sqrt(decodedRms / decoded.value().samples.size());

    if (!(tone440 > tone1107 * 10.0f)) {
        printf("FAIL: 440Hz is not the dominant accepted tone.\n");
        return 1;
    }
    if (decodedRms > 0.353553f * 1.10f || decodedRms < 0.353553f * 0.90f) {
        printf("FAIL: Decoded RMS %.6f is outside the 10%% acceptance band.\n", decodedRms);
        return 1;
    }
    
    printf("\nRound-trip outputs are in: %s\n", output_directory.string().c_str());
    
    return 0;
}
