// Test if planar conversion is correct
#include <cstdio>
#include <vector>
#include <cmath>

int main() {
    printf("=== Test Planar Conversion ===\n\n");
    
    // Create test signal: 10 samples, 1 channel (mono)
    // Sine wave: 0, 0.5, 0.866, 1.0, 0.866, 0.5, 0, -0.5, -0.866, -1.0
    std::vector<float> interleaved = {
        0.0f, 0.5f, 0.866f, 1.0f, 0.866f, 
        0.5f, 0.0f, -0.5f, -0.866f, -1.0f
    };
    
    int sampleFrameCount = 10;
    int channelCount = 1;
    
    printf("Input (interleaved, mono):\n");
    for (int i = 0; i < sampleFrameCount; i++) {
        printf("  [%d] = %.3f\n", i, interleaved[i]);
    }
    
    // Convert to planar (as in mpeg_layer3_codec.cpp line 256-267)
    std::vector<float> planarSamples(sampleFrameCount * channelCount);
    
    for (int64_t i = 0; i < sampleFrameCount; i++) {
        for (int ch = 0; ch < channelCount; ch++) {
            float s = interleaved[i * channelCount + ch];
            if (s >  1.0f) s =  1.0f;
            if (s < -1.0f) s = -1.0f;
            // Scale to int16 range
            planarSamples[ch * sampleFrameCount + i] = s * 32768.0f;
        }
    }
    
    printf("\nOutput (planar, scaled to int16 range):\n");
    for (int i = 0; i < sampleFrameCount; i++) {
        printf("  [%d] = %.1f\n", i, planarSamples[i]);
    }
    
    printf("\nExpected values:\n");
    for (int i = 0; i < sampleFrameCount; i++) {
        float expected = interleaved[i] * 32768.0f;
        float actual = planarSamples[i];
        float diff = actual - expected;
        printf("  [%d] expected=%.1f, actual=%.1f, diff=%.1f %s\n", 
               i, expected, actual, diff, 
               (fabs(diff) < 0.1f) ? "OK" : "ERROR");
    }
    
    // Now test stereo
    printf("\n\n=== Test Stereo Conversion ===\n\n");
    
    // Stereo: [L0, R0, L1, R1, L2, R2]
    std::vector<float> stereoInterleaved = {
        0.0f, 0.1f,   // Frame 0: L=0.0, R=0.1
        0.5f, 0.6f,   // Frame 1: L=0.5, R=0.6
        1.0f, 0.9f    // Frame 2: L=1.0, R=0.9
    };
    
    int stereoFrames = 3;
    int stereoChannels = 2;
    
    printf("Input (interleaved stereo):\n");
    for (int i = 0; i < stereoFrames; i++) {
        printf("  Frame %d: L=%.1f, R=%.1f\n", 
               i, 
               stereoInterleaved[i * 2 + 0],
               stereoInterleaved[i * 2 + 1]);
    }
    
    // Convert
    std::vector<float> stereoPlanar(stereoFrames * stereoChannels);
    
    for (int64_t i = 0; i < stereoFrames; i++) {
        for (int ch = 0; ch < stereoChannels; ch++) {
            float s = stereoInterleaved[i * stereoChannels + ch];
            stereoPlanar[ch * stereoFrames + i] = s * 32768.0f;
        }
    }
    
    printf("\nOutput (planar stereo):\n");
    printf("Left channel:\n");
    for (int i = 0; i < stereoFrames; i++) {
        printf("  [%d] = %.1f\n", i, stereoPlanar[0 * stereoFrames + i]);
    }
    printf("Right channel:\n");
    for (int i = 0; i < stereoFrames; i++) {
        printf("  [%d] = %.1f\n", i, stereoPlanar[1 * stereoFrames + i]);
    }
    
    printf("\nExpected layout:\n");
    printf("  stereoPlanar[0..2] should be LEFT channel\n");
    printf("  stereoPlanar[3..5] should be RIGHT channel\n");
    
    printf("\nActual values:\n");
    for (int i = 0; i < stereoFrames * stereoChannels; i++) {
        printf("  stereoPlanar[%d] = %.1f\n", i, stereoPlanar[i]);
    }
    
    return 0;
}
