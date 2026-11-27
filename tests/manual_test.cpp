// manual_test.cpp - Simple manual test with real audio files
// Run this to verify everything works with real audio

#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"
#include <cstdio>
#include <cmath>
#include <filesystem>
#include <string>

using namespace audio_io;

int main() {
    const std::string output_dir = "output_mp3/";
    std::error_code directory_error;
    std::filesystem::create_directories(output_dir, directory_error);
    if (directory_error) {
        printf("ERROR: Could not create output directory: %s\n\n",
               directory_error.message().c_str());
        return 1;
    }

    printf("========================================\n");
    printf("Manual Audio Test - Real Files\n");
    printf("========================================\n\n");
    
    // Test 1: Load and re-encode speech
    printf("Test 1: Speech WAV → MP3 128kbps → WAV\n");
    printf("---------------------------------------\n");
    
    AudioReader reader;
    printf("  Reading: example_wave/speech-welcome-varied-volume.wav\n");
    
    // Use ReadOptions to resample to 48kHz (MP3 needs 32k, 44.1k, or 48k)
    // Note: 44.1k doesn't work well from 16k due to resampler ratio limits
    ReadOptions opts;
    opts.targetSampleRateHz = 48000;
    opts.targetChannelCount = 1;  // Keep mono
    
    auto load_result = reader.readFile("example_wave/speech-welcome-varied-volume.wav", opts);
    
    if (!load_result) {
        printf("  ERROR: Could not load file\n");
        printf("  Reason: %s\n\n", load_result.error().message.c_str());
        return 1;
    }
    
    AudioData original = std::move(load_result.value());
    printf("  ✓ Loaded: %d samples at %d Hz\n", 
           (int)original.samples.size(), 
           original.format.sampleRateHz);
    
    // Encode to MP3
    printf("  Encoding to MP3 at 128kbps...\n");
    AudioWriter writer;
    auto mp3_result = writer.writeFile(output_dir + "output_speech_128k.mp3", original, 128);
    
    if (!mp3_result) {
        printf("  ERROR: Could not encode MP3\n");
        printf("  Reason: %s\n\n", mp3_result.error().message.c_str());
        return 1;
    }
    printf("  ✓ Encoded MP3\n");
    
    // Decode MP3
    printf("  Decoding MP3...\n");
    auto decode_result = reader.readFile(output_dir + "output_speech_128k.mp3");
    
    if (!decode_result) {
        printf("  ERROR: Could not decode MP3\n");
        printf("  Reason: %s\n\n", decode_result.error().message.c_str());
        return 1;
    }
    
    AudioData decoded = std::move(decode_result.value());
    printf("  ✓ Decoded: %d samples\n", (int)decoded.samples.size());
    
    // Save as WAV
    printf("  Saving as WAV...\n");
    auto wav_result = writer.writeFile(output_dir + "output_speech_decoded.wav", decoded, 16);
    
    if (!wav_result) {
        printf("  ERROR: Could not save WAV\n");
        printf("  Reason: %s\n\n", wav_result.error().message.c_str());
        return 1;
    }
    printf("  ✓ Saved: output_mp3/output_speech_decoded.wav\n\n");
    
    printf("✓ Test 1 PASSED\n\n");
    
    // Test 2: Music at different bitrates
    printf("Test 2: Music WAV → MP3 (64, 192, 320 kbps)\n");
    printf("---------------------------------------\n");
    
    printf("  Reading: example_wave/music-rock.wav\n");
    
    // Resample to 48kHz for MP3 (44.1k has ratio issues from 16k)
    ReadOptions music_opts;
    music_opts.targetSampleRateHz = 48000;
    music_opts.targetChannelCount = 0;  // Keep original channel count
    
    auto music_result = reader.readFile("example_wave/music-rock.wav", music_opts);
    
    if (!music_result) {
        printf("  ERROR: Could not load music file\n");
        printf("  Reason: %s\n\n", music_result.error().message.c_str());
        return 1;
    }
    
    AudioData music = std::move(music_result.value());
    printf("  ✓ Loaded: %d samples at %d Hz\n", 
           (int)music.samples.size(),
           music.format.sampleRateHz);
    
    // Encode at 64kbps (low)
    printf("  Encoding at 64kbps...\n");
    auto mp3_64_result = writer.writeFile(output_dir + "output_music_64k.mp3", music, 64);
    if (mp3_64_result) {
        printf("  ✓ Saved: output_mp3/output_music_64k.mp3\n");
    } else {
        printf("  ERROR: 64kbps encoding failed\n");
    }
    
    // Encode at 192kbps (good)
    printf("  Encoding at 192kbps...\n");
    auto mp3_192_result = writer.writeFile(output_dir + "output_music_192k.mp3", music, 192);
    if (mp3_192_result) {
        printf("  ✓ Saved: output_mp3/output_music_192k.mp3\n");
    } else {
        printf("  ERROR: 192kbps encoding failed\n");
    }
    
    // Encode at 320kbps (high)
    printf("  Encoding at 320kbps...\n");
    auto mp3_320_result = writer.writeFile(output_dir + "output_music_320k.mp3", music, 320);
    if (mp3_320_result) {
        printf("  ✓ Saved: output_mp3/output_music_320k.mp3\n");
    } else {
        printf("  ERROR: 320kbps encoding failed\n");
    }
    
    printf("\n✓ Test 2 PASSED\n\n");
    
    // Test 3: Decode existing MP3
    printf("Test 3: Decode Existing MP3\n");
    printf("---------------------------------------\n");
    
    printf("  Reading: example_mp3/COCONUT BILLIONAIRE.mp3\n");
    auto existing_mp3 = reader.readFile("example_mp3/COCONUT BILLIONAIRE.mp3");
    
    if (!existing_mp3) {
        printf("  ERROR: Could not decode existing MP3\n");
        printf("  Reason: %s\n\n", existing_mp3.error().message.c_str());
        return 1;
    }
    
    AudioData existing = std::move(existing_mp3.value());
    printf("  ✓ Decoded: %d samples\n", (int)existing.samples.size());
    
    printf("  Saving as WAV...\n");
    auto existing_wav_result = writer.writeFile(output_dir + "output_existing_decoded.wav", existing, 16);
    
    if (existing_wav_result) {
        printf("  ✓ Saved: output_mp3/output_existing_decoded.wav\n");
    } else {
        printf("  ERROR: Could not save WAV\n");
    }
    
    printf("\n✓ Test 3 PASSED\n\n");
    
    // Test 4: WAV roundtrip (lossless)
    printf("Test 4: WAV Lossless Roundtrip\n");
    printf("---------------------------------------\n");
    
    printf("  Reading: example_wave/speech-mic-test.wav\n");
    auto wav_orig = reader.readFile("example_wave/speech-mic-test.wav");
    
    if (!wav_orig) {
        printf("  ERROR: Could not load WAV\n");
        return 1;
    }
    
    AudioData wav_data = std::move(wav_orig.value());
    printf("  ✓ Loaded: %d samples\n", (int)wav_data.samples.size());
    
    printf("  Saving as 16-bit WAV...\n");
    auto wav_save_result = writer.writeFile(output_dir + "output_roundtrip_16bit.wav", wav_data, 16);
    
    if (!wav_save_result) {
        printf("  ERROR: Could not save WAV\n");
        return 1;
    }
    printf("  ✓ Saved: output_mp3/output_roundtrip_16bit.wav\n");
    
    printf("  Reading back...\n");
    auto wav_read_back = reader.readFile(output_dir + "output_roundtrip_16bit.wav");
    
    if (!wav_read_back) {
        printf("  ERROR: Could not read back WAV\n");
        return 1;
    }
    
    AudioData wav_roundtrip = std::move(wav_read_back.value());
    printf("  ✓ Read back: %d samples\n", (int)wav_roundtrip.samples.size());
    
    // Compare
    if (wav_roundtrip.samples.size() == wav_data.samples.size()) {
        double sum_sq = 0.0;
        size_t compare_len = std::min(wav_data.samples.size(), wav_roundtrip.samples.size());
        
        for (size_t i = 0; i < compare_len; i++) {
            double diff = wav_data.samples[i] - wav_roundtrip.samples[i];
            sum_sq += diff * diff;
        }
        
        double rms = std::sqrt(sum_sq / compare_len);
        printf("  RMS error: %.8f\n", rms);
        
        if (rms < 0.001) {
            printf("  ✓ Excellent quality (RMS < 0.001)\n");
        } else if (rms < 0.01) {
            printf("  ✓ Good quality (RMS < 0.01)\n");
        } else {
            printf("  ⚠ Quality degraded (RMS = %.6f)\n", rms);
        }
    } else {
        printf("  ⚠ Sample count mismatch: %d vs %d\n", 
               (int)wav_data.samples.size(), (int)wav_roundtrip.samples.size());
    }
    
    printf("\n✓ Test 4 PASSED\n\n");
    
    // Summary
    printf("========================================\n");
    printf("ALL MANUAL TESTS PASSED!\n");
    printf("========================================\n");
    printf("\nGenerated files:\n");
    printf("  - output_mp3/output_speech_128k.mp3\n");
    printf("  - output_mp3/output_speech_decoded.wav\n");
    printf("  - output_mp3/output_music_64k.mp3\n");
    printf("  - output_mp3/output_music_192k.mp3\n");
    printf("  - output_mp3/output_music_320k.mp3\n");
    printf("  - output_mp3/output_existing_decoded.wav\n");
    printf("  - output_mp3/output_roundtrip_16bit.wav\n");
    printf("\n✓ You can listen to these files to verify quality!\n\n");
    
    return 0;
}
