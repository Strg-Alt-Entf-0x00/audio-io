// Direct test of mpeg_decode_frame with DEBUG output
#define MPEG_LAYER3_IMPLEMENTATION
#define MPEG_FLOAT_OUTPUT
#include "../src/mp3/mpeg_layer3_decoder.h"
#include <cstdio>
#include <fstream>
#include <vector>
#include <cstring>

int main() {
    printf("=== Direct Decoder Test with DEBUG ===\n\n");
    
    // Read MP3 file
    std::ifstream file("example_mp3/COCONUT BILLIONAIRE.mp3", std::ios::binary);
    if (!file) {
        printf("ERROR: Cannot open file\n");
        return 1;
    }
    
    std::vector<uint8_t> mp3Data((std::istreambuf_iterator<char>(file)), 
                                  std::istreambuf_iterator<char>());
    file.close();
    
    printf("Loaded %d bytes\n", (int)mp3Data.size());
    
    // Dump first 100 bytes of MP3 data in hex
    printf("\nFirst 100 bytes of MP3 file (looking for frame header):\n");
    for (int i = 0; i < 100 && i < (int)mp3Data.size(); i++) {
        printf("%02X ", mp3Data[i]);
        if ((i + 1) % 16 == 0) printf("\n");
    }
    printf("\n");
    
    // Initialize decoder
    MpegDecoderContext decoder;
    mpeg_decoder_initialize(&decoder);
    
    // FILL BUFFER WITH KNOWN PATTERN BEFORE DECODE
    MpegSample pcmBuffer[MAX_MPEG_SAMPLES_PER_FRAME];
    memset(pcmBuffer, 0xAB, sizeof(pcmBuffer)); // Fill with 0xAB pattern
    
    printf("\nBEFORE decode - First 20 bytes (should be AB AB AB...):\n");
    uint8_t* raw = (uint8_t*)pcmBuffer;
    for (int i = 0; i < 20; i++) {
        printf("%02X ", raw[i]);
    }
    printf("\n");
    
    MpegFrameInfo frameInfo;
    
    // Decode frames sequentially from the FULL buffer
    // The decoder tracks position internally via dec->header
    
    printf("\nDecoding MP3 frames sequentially...\n");
    
    int samplesDecoded = 0;
    int totalBytesProcessed = 0;
    int frameNum = 0;
    bool foundAudio = false;
    
    // Decode up to 5 frames to handle Xing frame and bit reservoir
    while (frameNum < 5 && totalBytesProcessed < (int)mp3Data.size()) {
        frameNum++;
        
        memset(pcmBuffer, 0xAB, sizeof(pcmBuffer));
        
        samplesDecoded = mpeg_decode_frame(
            &decoder,
            mp3Data.data() + totalBytesProcessed,
            (int)mp3Data.size() - totalBytesProcessed,
            pcmBuffer,
            &frameInfo
        );
        
        printf("Frame %d: offset=%d, size=%d, samples=%d\n", 
               frameNum, totalBytesProcessed + frameInfo.frame_offset, 
               frameInfo.frame_bytes, samplesDecoded);
        
        // Check if we got non-zero audio
        bool hasNonZero = false;
        if (samplesDecoded > 0) {
            for (int i = 0; i < samplesDecoded * frameInfo.channels && i < MAX_MPEG_SAMPLES_PER_FRAME; i++) {
                if (pcmBuffer[i] != 0.0f) {
                    hasNonZero = true;
                    break;
                }
            }
        }
        
        if (hasNonZero) {
            printf("  -> Got real audio! First non-zero sample found.\n");
            foundAudio = true;
            break;
        } else if (samplesDecoded == 0) {
            printf("  -> Decode failed (probably reservoir issue)\n");
        } else {
            printf("  -> All samples are zero (Xing/Info frame or silence)\n");
        }
        
        totalBytesProcessed += frameInfo.frame_bytes;
    }
    
    if (!foundAudio) {
        printf("\nWARNING: No non-zero audio found in first %d frames!\n", frameNum);
    }
    
    printf("\nAFTER decode - First 20 bytes:\n");
    for (int i = 0; i < 20; i++) {
        printf("%02X ", raw[i]);
    }
    printf("\n");
    
    printf("\nFirst frame decode:\n");
    printf("  samplesDecoded = %d\n", samplesDecoded);
    printf("  frame_bytes = %d\n", frameInfo.frame_bytes);
    printf("  frame_offset = %d\n", frameInfo.frame_offset);
    printf("  channels = %d\n", frameInfo.channels);
    printf("  hz = %d\n", frameInfo.hz);
    printf("  bitrate_kbps = %d\n", frameInfo.bitrate_kbps);
    printf("  layer = %d\n", frameInfo.layer);
    
    // Check if buffer was ACTUALLY modified
    bool bufferModified = false;
    for (size_t i = 0; i < sizeof(pcmBuffer); i++) {
        if (raw[i] != 0xAB) {
            bufferModified = true;
            break;
        }
    }
    
    printf("\nBuffer modification check: %s\n", bufferModified ? "YES - buffer was written" : "NO - buffer still has 0xAB pattern!");
    
    if (samplesDecoded > 0) {
        printf("\nFirst 10 PCM samples:\n");
        for (int i = 0; i < 10 && i < samplesDecoded * frameInfo.channels; i++) {
            printf("  [%d] = %.6f (hex: ", i, pcmBuffer[i]);
            uint8_t* sampleBytes = (uint8_t*)&pcmBuffer[i];
            for (int b = 0; b < 4; b++) {
                printf("%02X", sampleBytes[b]);
            }
            printf(")\n");
        }
        
        // Check if all samples are zero
        bool allZero = true;
        for (int i = 0; i < samplesDecoded * frameInfo.channels; i++) {
            if (pcmBuffer[i] != 0.0f) {
                allZero = false;
                break;
            }
        }
        
        if (allZero) {
            printf("\nERROR: ALL SAMPLES ARE ZERO - Decoder returned samples but they are all 0.0!\n");
        } else {
            printf("\nOK: DECODER WORKS - samples have non-zero values!\n");
        }
    } else {
        printf("\nERROR: DECODER RETURNED ZERO SAMPLES!\n");
    }
    
    return 0;
}
