// Test decoding a known-good MP3
#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"
#include <cstdio>

using namespace audio_io;

int main() {
    printf("=== Test: Decode existing MP3 ===\n\n");
    
    AudioReader reader;
    auto result = reader.readFile("example_mp3/COCONUT BILLIONAIRE.mp3");
    
    if (!result) {
        printf("ERROR: %s\n", result.error().message.c_str());
        return 1;
    }
    
    AudioData audio = std::move(result.value());
    printf("Decoded: %d samples at %d Hz\n", 
           (int)audio.samples.size(), 
           audio.format.sampleRateHz);
    
    // Check first 50 samples
    printf("\nFirst 50 samples:\n");
    for (int i = 0; i < 50 && i < (int)audio.samples.size(); i++) {
        printf("  [%2d] = %.6f\n", i, audio.samples[i]);
    }
    
    // Save as WAV
    AudioWriter writer;
    auto wav_result = writer.writeFile(std::string("test_existing_decoded.wav"), audio, 16);
    if (wav_result) {
        printf("\nSaved: test_existing_decoded.wav\n");
        printf("Listen to this file - it should sound good!\n");
    }
    
    return 0;
}
