// Debug decoder in detail - print what decoder returns
#include "audio_io/audio_reader.h"
#include <cstdio>

using namespace audio_io;

int main() {
    printf("=== Detailed Decoder Debug ===\n\n");
    
    // First check: Can we decode the sine MP3 we just created?
    printf("Test 1: Decode test_sine.mp3\n");
    AudioReader reader;
    auto result = reader.readFile("test_sine.mp3");
    
    if (!result) {
        printf("ERROR: %s\n", result.error().message.c_str());
        return 1;
    }
    
    const AudioData& audio = result.value();
    printf("Decoded successfully:\n");
    printf("  Sample rate: %d Hz\n", audio.format.sampleRateHz);
    printf("  Channels: %d\n", audio.format.channelCount);
    printf("  Total samples: %d\n", (int)audio.samples.size());
    printf("  Bitrate: %d kbps\n", audio.format.bitrateKbps);
    printf("\n");
    
    // Print first 50 samples to see what we got
    printf("First 50 samples:\n");
    for (int i = 0; i < 50 && i < (int)audio.samples.size(); i++) {
        printf("  [%2d] = %9.6f\n", i, audio.samples[i]);
    }
    printf("\n");
    
    // Check statistics
    int zero_count = 0;
    int non_zero_count = 0;
    float max_val = 0.0f;
    float min_val = 0.0f;
    
    for (float s : audio.samples) {
        if (s == 0.0f) {
            zero_count++;
        } else {
            non_zero_count++;
            if (s > max_val) max_val = s;
            if (s < min_val) min_val = s;
        }
    }
    
    printf("Statistics:\n");
    printf("  Zero samples: %d (%.1f%%)\n", zero_count, 100.0f * zero_count / audio.samples.size());
    printf("  Non-zero samples: %d (%.1f%%)\n", non_zero_count, 100.0f * non_zero_count / audio.samples.size());
    printf("  Min value: %.6f\n", min_val);
    printf("  Max value: %.6f\n", max_val);
    printf("\n");
    
    if (zero_count == (int)audio.samples.size()) {
        printf("ERROR: Decoder returned ONLY ZEROS!\n");
        printf("This means the decoder is broken or not copying data correctly.\n");
    } else if (zero_count > audio.samples.size() * 0.9) {
        printf("WARNING: >90%% zeros - decoder might have a bug\n");
    } else {
        printf("Decoder seems to return data (not all zeros)\n");
    }
    
    printf("\n=== Test 2: Try decoding the existing MP3 ===\n");
    auto existing = reader.readFile("example_mp3/COCONUT BILLIONAIRE.mp3");
    if (existing) {
        printf("Decoded existing MP3: %d samples\n", (int)existing.value().samples.size());
        
        // Check first 20 samples
        printf("First 20 samples:\n");
        for (int i = 0; i < 20 && i < (int)existing.value().samples.size(); i++) {
            printf("  [%2d] = %9.6f\n", i, existing.value().samples[i]);
        }
    }
    
    return 0;
}
