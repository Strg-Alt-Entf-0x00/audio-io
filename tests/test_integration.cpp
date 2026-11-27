// test_integration.cpp - Comprehensive integration tests
// Tests real-world scenarios with real audio files

#include <audio_io/audio_reader.h>
#include <audio_io/audio_writer.h>
#include <cstdio>
#include <cmath>

using namespace audio_io;

int main() {
    printf("========================================\n");
    printf("audio-io-1.0.0 Integration Tests\n");
    printf("========================================\n\n");
    
    int passed = 0;
    int total = 0;
    
    // Test 1: Real speech file - WAV → MP3 128kbps → Decode
    {
        total++;
        printf("[TEST] Real speech: WAV → MP3 128kbps → WAV... ");
        
        AudioReader reader;
        auto result = reader.readFile("../example_wave/speech-welcome-varied-volume.wav");
        if (!result) {
            printf("[SKIP] File not found\n");
            goto next1;
        }
        
        AudioData original = std::move(result.value());
        
        // Encode to MP3
        AudioWriter writer;
        auto write_result = writer.writeFile(std::string("test_speech_128k.mp3"), original, 128);
        if (!write_result) {
            printf("[FAIL] Could not write MP3\n");
            goto next1;
        }
        
        // Decode back
        auto decode_result = reader.readFile("test_speech_128k.mp3");
        if (!decode_result) {
            printf("[FAIL] Could not decode MP3\n");
            goto next1;
        }
        
        AudioData decoded = std::move(decode_result.value());
        
        if (decoded.samples.size() > 0) {
            printf("[PASS] Original: %d samples, Decoded: %d samples\n", 
                   (int)original.samples.size(), (int)decoded.samples.size());
            passed++;
        } else {
            printf("[FAIL] Empty output\n");
        }
        next1:;
    }
    
    // Test 2: Real music file - WAV → MP3 192kbps → Decode
    {
        total++;
        printf("[TEST] Real music: WAV → MP3 192kbps → WAV... ");
        
        AudioReader reader;
        auto result = reader.readFile("../example_wave/music-rock.wav");
        if (!result) {
            printf("[SKIP] File not found\n");
            goto next2;
        }
        
        AudioData original = std::move(result.value());
        
        // Encode to MP3 at 192kbps (good for music)
        AudioWriter writer;
        auto write_result = writer.writeFile(std::string("test_music_192k.mp3"), original, 192);
        if (!write_result) {
            printf("[FAIL] Could not write MP3\n");
            goto next2;
        }
        
        // Decode back
        auto decode_result = reader.readFile("test_music_192k.mp3");
        if (!decode_result) {
            printf("[FAIL] Could not decode MP3\n");
            goto next2;
        }
        
        AudioData decoded = std::move(decode_result.value());
        
        if (decoded.samples.size() > 0) {
            printf("[PASS] Original: %d samples, Decoded: %d samples\n", 
                   (int)original.samples.size(), (int)decoded.samples.size());
            passed++;
        } else {
            printf("[FAIL] Empty output\n");
        }
        next2:;
    }
    
    // Test 3: Real music - MP3 64kbps (low bitrate stress test)
    {
        total++;
        printf("[TEST] Music → MP3 64kbps (low bitrate)... ");
        
        AudioReader reader;
        auto result = reader.readFile("../example_wave/music-rock.wav");
        if (!result) {
            printf("[SKIP] File not found\n");
            goto next3;
        }
        
        AudioData original = std::move(result.value());
        
        AudioWriter writer;
        auto write_result = writer.writeFile(std::string("test_music_64k.mp3"), original, 64);
        if (!write_result) {
            printf("[FAIL] Could not write MP3\n");
            goto next3;
        }
        
        auto decode_result = reader.readFile("test_music_64k.mp3");
        if (!decode_result) {
            printf("[FAIL] Could not decode MP3\n");
            goto next3;
        }
        
        AudioData decoded = std::move(decode_result.value());
        
        if (decoded.samples.size() > 0) {
            printf("[PASS] Decoded: %d samples\n", (int)decoded.samples.size());
            passed++;
        } else {
            printf("[FAIL] Empty output\n");
        }
        next3:;
    }
    
    // Test 4: Singing vocal - MP3 320kbps (high quality)
    {
        total++;
        printf("[TEST] Singing vocal → MP3 320kbps (high quality)... ");
        
        AudioReader reader;
        auto result = reader.readFile("../example_wave/singing-vocal.wav");
        if (!result) {
            printf("[SKIP] File not found\n");
            goto next4;
        }
        
        AudioData original = std::move(result.value());
        
        AudioWriter writer;
        auto write_result = writer.writeFile(std::string("test_vocal_320k.mp3"), original, 320);
        if (!write_result) {
            printf("[FAIL] Could not write MP3\n");
            goto next4;
        }
        
        auto decode_result = reader.readFile("test_vocal_320k.mp3");
        if (!decode_result) {
            printf("[FAIL] Could not decode MP3\n");
            goto next4;
        }
        
        AudioData decoded = std::move(decode_result.value());
        
        if (decoded.samples.size() > 0) {
            printf("[PASS] Decoded: %d samples\n", (int)decoded.samples.size());
            passed++;
        } else {
            printf("[FAIL] Empty output\n");
        }
        next4:;
    }
    
    // Test 5: White noise - MP3 128kbps (challenging for encoder)
    {
        total++;
        printf("[TEST] White noise → MP3 128kbps (challenging)... ");
        
        AudioReader reader;
        auto result = reader.readFile("../example_wave/noise-constant-white.wav");
        if (!result) {
            printf("[SKIP] File not found\n");
            goto next5;
        }
        
        AudioData original = std::move(result.value());
        
        AudioWriter writer;
        auto write_result = writer.writeFile(std::string("test_noise_128k.mp3"), original, 128);
        if (!write_result) {
            printf("[FAIL] Could not write MP3\n");
            goto next5;
        }
        
        auto decode_result = reader.readFile("test_noise_128k.mp3");
        if (!decode_result) {
            printf("[FAIL] Could not decode MP3\n");
            goto next5;
        }
        
        AudioData decoded = std::move(decode_result.value());
        
        if (decoded.samples.size() > 0) {
            printf("[PASS] Decoded: %d samples\n", (int)decoded.samples.size());
            passed++;
        } else {
            printf("[FAIL] Empty output\n");
        }
        next5:;
    }
    
    // Test 6: Decode existing MP3 file
    {
        total++;
        printf("[TEST] Decode existing MP3: COCONUT BILLIONAIRE.mp3... ");
        
        AudioReader reader;
        auto result = reader.readFile("../example_mp3/COCONUT BILLIONAIRE.mp3");
        if (!result) {
            printf("[SKIP] File not found\n");
            goto next6;
        }
        
        AudioData decoded = std::move(result.value());
        
        if (decoded.samples.size() > 0) {
            printf("[PASS] Decoded: %d samples\n", (int)decoded.samples.size());
            passed++;
        } else {
            printf("[FAIL] Empty output\n");
        }
        next6:;
    }
    
    // Test 7: WAV → WAV (lossless copy)
    {
        total++;
        printf("[TEST] WAV → WAV roundtrip (16-bit)... ");
        
        AudioReader reader;
        auto result = reader.readFile("../example_wave/speech-mic-test.wav");
        if (!result) {
            printf("[SKIP] File not found\n");
            goto next7;
        }
        
        AudioData original = std::move(result.value());
        
        AudioWriter writer;
        auto write_result = writer.writeFile(std::string("test_roundtrip.wav"), original, 16);
        if (!write_result) {
            printf("[FAIL] Could not write WAV\n");
            goto next7;
        }
        
        auto decode_result = reader.readFile("test_roundtrip.wav");
        if (!decode_result) {
            printf("[FAIL] Could not read WAV\n");
            goto next7;
        }
        
        AudioData roundtrip = std::move(decode_result.value());
        
        // Compare
        if (roundtrip.samples.size() == original.samples.size()) {
            double sum_sq = 0.0;
            for (size_t i = 0; i < original.samples.size(); i++) {
                double diff = original.samples[i] - roundtrip.samples[i];
                sum_sq += diff * diff;
            }
            double rms = std::sqrt(sum_sq / original.samples.size());
            
            if (rms < 0.001) {
                printf("[PASS] RMS error: %.6f\n", rms);
                passed++;
            } else {
                printf("[FAIL] RMS error too high: %.6f\n", rms);
            }
        } else {
            printf("[FAIL] Size mismatch\n");
        }
        next7:;
    }
    
    printf("\n========================================\n");
    printf("Test Results: %d/%d passed\n", passed, total);
    if (passed == total) {
        printf("ALL INTEGRATION TESTS PASSED!\n");
    } else {
        printf("SOME TESTS FAILED (missing test files is OK)\n");
    }
    printf("========================================\n");
    
    return (passed == total) ? 0 : 1;
}
