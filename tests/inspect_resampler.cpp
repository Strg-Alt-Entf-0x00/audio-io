// Inspect resampler output in detail
#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"
#include <cstdio>
#include <cmath>
#include <algorithm>

using namespace audio_io;

void print_samples(const char* label, const float* data, int count, int stride = 1) {
    printf("%s (first 20 samples):\n", label);
    for (int i = 0; i < std::min(20, count); i++) {
        printf("  [%d] = %.6f\n", i, data[i * stride]);
    }
    printf("\n");
}

void analyze_audio(const char* label, const AudioData& audio) {
    printf("=== %s ===\n", label);
    printf("Sample rate: %d Hz\n", audio.format.sampleRateHz);
    printf("Channels: %d\n", audio.format.channelCount);
    printf("Total samples: %d\n", (int)audio.samples.size());
    
    // Statistics
    float min_val = audio.samples[0];
    float max_val = audio.samples[0];
    double sum = 0.0;
    double sum_sq = 0.0;
    int zero_count = 0;
    
    for (float s : audio.samples) {
        min_val = std::min(min_val, s);
        max_val = std::max(max_val, s);
        sum += s;
        sum_sq += s * s;
        if (s == 0.0f) zero_count++;
    }
    
    double mean = sum / audio.samples.size();
    double rms = std::sqrt(sum_sq / audio.samples.size());
    
    printf("Min: %.6f\n", min_val);
    printf("Max: %.6f\n", max_val);
    printf("Mean: %.6f\n", mean);
    printf("RMS: %.6f\n", rms);
    printf("Zero samples: %d\n", zero_count);
    
    print_samples("Sample values", audio.samples.data(), audio.samples.size());
}

int main() {
    printf("====================================\n");
    printf("Resampler Output Inspection\n");
    printf("====================================\n\n");
    
    AudioReader reader;
    AudioWriter writer;
    
    // Load original 16kHz file
    printf("Loading original 16kHz speech...\n");
    auto original = reader.readFile("example_wave/speech-welcome-varied-volume.wav");
    if (!original) {
        printf("ERROR: %s\n", original.error().message.c_str());
        return 1;
    }
    
    analyze_audio("ORIGINAL 16kHz", original.value());
    
    // Save original as WAV to compare
    writer.writeFile(std::string("debug_original_16k.wav"), original.value(), 16);
    printf("Saved: debug_original_16k.wav\n\n");
    
    // Resample to 48kHz
    printf("Resampling 16kHz -> 48kHz...\n");
    ReadOptions opts;
    opts.targetSampleRateHz = 48000;
    
    auto resampled = reader.readFile("example_wave/speech-welcome-varied-volume.wav", opts);
    if (!resampled) {
        printf("ERROR: %s\n", resampled.error().message.c_str());
        return 1;
    }
    
    analyze_audio("RESAMPLED 48kHz", resampled.value());
    
    // Save resampled as WAV to listen
    writer.writeFile(std::string("debug_resampled_48k.wav"), resampled.value(), 16);
    printf("Saved: debug_resampled_48k.wav\n\n");
    
    // Also try resampling to 32kHz to see if different ratio helps
    printf("Resampling 16kHz -> 32kHz (simpler 1:2 ratio)...\n");
    ReadOptions opts32;
    opts32.targetSampleRateHz = 32000;
    
    auto resampled32 = reader.readFile("example_wave/speech-welcome-varied-volume.wav", opts32);
    if (!resampled32) {
        printf("ERROR: %s\n", resampled32.error().message.c_str());
        return 1;
    }
    
    analyze_audio("RESAMPLED 32kHz", resampled32.value());
    
    // Save as WAV
    writer.writeFile(std::string("debug_resampled_32k.wav"), resampled32.value(), 16);
    printf("Saved: debug_resampled_32k.wav\n\n");
    
    // Encode 32kHz to MP3
    printf("Encoding 32kHz to MP3...\n");
    auto mp3_result = writer.writeFile(std::string("debug_speech_32k.mp3"), resampled32.value(), 128);
    if (mp3_result) {
        printf("SUCCESS: debug_speech_32k.mp3\n");
    } else {
        printf("ERROR: %s\n", mp3_result.error().message.c_str());
    }
    
    printf("\n====================================\n");
    printf("Files to listen to:\n");
    printf("  - debug_original_16k.wav (original)\n");
    printf("  - debug_resampled_48k.wav (resampled to 48k)\n");
    printf("  - debug_resampled_32k.wav (resampled to 32k)\n");
    printf("  - debug_speech_32k.mp3 (32kHz MP3)\n");
    printf("====================================\n");
    
    return 0;
}
