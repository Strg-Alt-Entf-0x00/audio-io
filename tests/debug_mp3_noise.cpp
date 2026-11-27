// Debug MP3 noise issue - compare encoding with/without resampling
#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"
#include <cstdio>
#include <cmath>

using namespace audio_io;

int main() {
    printf("=== DEBUG: MP3 Noise Investigation ===\n\n");
    
    AudioReader reader;
    AudioWriter writer;
    
    // Test 1: Generate clean test signal at 48kHz directly
    printf("Test 1: Generate 48kHz sine wave and encode\n");
    AudioData test_signal;
    test_signal.format.sampleRateHz = 48000;
    test_signal.format.channelCount = 1;
    test_signal.format.sampleFormat = SampleFormat::Float32;
    test_signal.format.totalSampleFrames = 48000;  // 1 second
    
    // 440 Hz sine wave (A4 note)
    test_signal.samples.resize(48000);
    for (int i = 0; i < 48000; i++) {
        float t = i / 48000.0f;
        test_signal.samples[i] = 0.5f * sinf(2.0f * 3.14159f * 440.0f * t);
    }
    
    printf("  Generated: %d samples at 48kHz\n", (int)test_signal.samples.size());
    printf("  Encoding to MP3 at 128kbps...\n");
    
    auto result1 = writer.writeFile(std::string("debug_sine_48k_direct.mp3"), test_signal, 128);
    if (result1) {
        printf("  SUCCESS: debug_sine_48k_direct.mp3\n\n");
    } else {
        printf("  ERROR: %s\n\n", result1.error().message.c_str());
    }
    
    // Test 2: Load 16kHz file WITHOUT resampling and try to check it
    printf("Test 2: Load 16kHz speech WITHOUT resampling\n");
    auto speech16k = reader.readFile("example_wave/speech-welcome-varied-volume.wav");
    if (speech16k) {
        printf("  Loaded: %d Hz, %d samples\n", 
               speech16k.value().format.sampleRateHz,
               (int)speech16k.value().samples.size());
        printf("  MP3 encoder requires 32k/44.1k/48k, so 16k will fail\n\n");
    }
    
    // Test 3: Load 16kHz and resample to 48kHz, inspect samples
    printf("Test 3: Load 16kHz speech and resample to 48kHz\n");
    ReadOptions opts;
    opts.targetSampleRateHz = 48000;
    
    auto speech_resampled = reader.readFile("example_wave/speech-welcome-varied-volume.wav", opts);
    if (speech_resampled) {
        AudioData& audio = speech_resampled.value();
        printf("  Loaded: %d Hz, %d samples\n", 
               audio.format.sampleRateHz,
               (int)audio.samples.size());
        
        // Check for NaN or extreme values
        int nan_count = 0;
        int extreme_count = 0;
        float min_val = 1000.0f;
        float max_val = -1000.0f;
        
        for (float sample : audio.samples) {
            if (std::isnan(sample) || std::isinf(sample)) {
                nan_count++;
            }
            if (std::abs(sample) > 1.5f) {
                extreme_count++;
            }
            if (sample < min_val) min_val = sample;
            if (sample > max_val) max_val = sample;
        }
        
        printf("  Sample range: [%.6f, %.6f]\n", min_val, max_val);
        printf("  NaN/Inf count: %d\n", nan_count);
        printf("  Extreme (>1.5) count: %d\n", extreme_count);
        
        if (nan_count > 0 || extreme_count > 0) {
            printf("  WARNING: Resampled data has invalid samples!\n");
        } else {
            printf("  Sample values look OK\n");
        }
        
        // Try encoding the resampled speech
        printf("  Encoding to MP3 at 128kbps...\n");
        auto result3 = writer.writeFile(std::string("debug_speech_resampled.mp3"), audio, 128);
        if (result3) {
            printf("  SUCCESS: debug_speech_resampled.mp3\n");
        } else {
            printf("  ERROR: %s\n", result3.error().message.c_str());
        }
    } else {
        printf("  ERROR loading: %s\n", speech_resampled.error().message.c_str());
    }
    
    printf("\n=== Generated files for listening: ===\n");
    printf("  - debug_sine_48k_direct.mp3 (should be clean 440Hz tone)\n");
    printf("  - debug_speech_resampled.mp3 (check for noise)\n");
    
    return 0;
}
