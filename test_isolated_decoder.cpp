// Isolated decoder test - NO audio-io wrapper, direct minimp3 usage
#define MPEG_LAYER3_IMPLEMENTATION
#define MPEG_FLOAT_OUTPUT
#include "src/mp3/mpeg_layer3_decoder.h"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>

// Simple WAV writer
void writeWav(const char* filename, const float* samples, int numSamples, int sampleRate, int channels) {
    FILE* f = fopen(filename, "wb");
    if (!f) return;
    
    int byteRate = sampleRate * channels * 2; // 16-bit
    int dataSize = numSamples * 2;
    int fileSize = 36 + dataSize;
    
    // RIFF header
    fwrite("RIFF", 4, 1, f);
    fwrite(&fileSize, 4, 1, f);
    fwrite("WAVE", 4, 1, f);
    
    // fmt chunk
    fwrite("fmt ", 4, 1, f);
    int fmtSize = 16;
    short audioFormat = 1; // PCM
    short numChannels = channels;
    int sr = sampleRate;
    short blockAlign = channels * 2;
    short bitsPerSample = 16;
    fwrite(&fmtSize, 4, 1, f);
    fwrite(&audioFormat, 2, 1, f);
    fwrite(&numChannels, 2, 1, f);
    fwrite(&sr, 4, 1, f);
    fwrite(&byteRate, 4, 1, f);
    fwrite(&blockAlign, 2, 1, f);
    fwrite(&bitsPerSample, 2, 1, f);
    
    // data chunk
    fwrite("data", 4, 1, f);
    fwrite(&dataSize, 4, 1, f);
    
    // Convert float to int16 and write
    for (int i = 0; i < numSamples; i++) {
        float s = samples[i];
        // Clamp to [-1, 1]
        if (s > 1.0f) s = 1.0f;
        if (s < -1.0f) s = -1.0f;
        // Scale to int16
        short sample16 = (short)(s * 32767.0f);
        fwrite(&sample16, 2, 1, f);
    }
    
    fclose(f);
}

int main() {
    printf("=== ISOLATED DECODER TEST ===\n");
    printf("Direct minimp3 usage, no audio-io wrapper\n\n");
    
    // Read MP3
    std::ifstream file("example_mp3/COCONUT BILLIONAIRE.mp3", std::ios::binary);
    if (!file) {
        printf("ERROR: Cannot open MP3 file\n");
        return 1;
    }
    
    std::vector<uint8_t> mp3Data((std::istreambuf_iterator<char>(file)), 
                                  std::istreambuf_iterator<char>());
    file.close();
    
    printf("Loaded MP3: %d bytes\n", (int)mp3Data.size());
    
    // Initialize decoder
    MpegDecoderContext decoder;
    mpeg_decoder_initialize(&decoder);
    
    // Decode all frames
    std::vector<float> allSamples;
    allSamples.reserve(10000000); // Pre-allocate
    
    int totalBytesProcessed = 0;
    int frameCount = 0;
    int sampleRate = 0;
    int channels = 0;
    
    while (totalBytesProcessed < (int)mp3Data.size()) {
        MpegSample pcmBuffer[MAX_MPEG_SAMPLES_PER_FRAME];
        MpegFrameInfo frameInfo;
        
        int samplesDecoded = mpeg_decode_frame(
            &decoder,
            mp3Data.data() + totalBytesProcessed,
            (int)mp3Data.size() - totalBytesProcessed,
            pcmBuffer,
            &frameInfo
        );
        
        if (frameInfo.frame_bytes == 0) {
            break; // End of file
        }
        
        if (frameCount == 0) {
            sampleRate = frameInfo.hz;
            channels = frameInfo.channels;
            printf("Format: %d Hz, %d channels\n", sampleRate, channels);
        }
        
        // Collect samples
        if (samplesDecoded > 0) {
            int totalSamples = samplesDecoded * channels;
            for (int i = 0; i < totalSamples; i++) {
                allSamples.push_back(pcmBuffer[i]);
            }
            
            // Debug first frame
            if (frameCount == 0) {
                printf("\nFirst frame samples:\n");
                for (int i = 0; i < 10; i++) {
                    printf("  [%d] = %.10f\n", i, pcmBuffer[i]);
                }
            }
        }
        
        totalBytesProcessed += frameInfo.frame_bytes;
        frameCount++;
        
        if (frameCount % 1000 == 0) {
            printf("Decoded %d frames...\n", frameCount);
        }
    }
    
    printf("\nDecoding complete!\n");
    printf("Total frames: %d\n", frameCount);
    printf("Total samples: %d\n", (int)allSamples.size());
    
    // Check sample range
    float minVal = 999, maxVal = -999;
    for (float s : allSamples) {
        if (s < minVal) minVal = s;
        if (s > maxVal) maxVal = s;
    }
    printf("Sample range: %.10f to %.10f\n", minVal, maxVal);
    
    // Write WAV
    printf("\nWriting WAV file...\n");
    writeWav("isolated_test_output.wav", allSamples.data(), (int)allSamples.size(), sampleRate, channels);
    printf("Saved: isolated_test_output.wav\n");
    
    printf("\nDONE! Play isolated_test_output.wav to verify\n");
    return 0;
}
