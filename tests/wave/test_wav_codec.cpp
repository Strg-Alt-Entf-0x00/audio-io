// test_wave_decoder.cpp - WAV decoder tests
// Part of audio-io-1.0.0

#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"
#include <iostream>
#include <cmath>
#include <filesystem>
#include <vector>

using namespace audio_io;
namespace fs = std::filesystem;

// Test result tracking
struct TestResults {
    int totalTests = 0;
    int passedTests = 0;
    
    void pass(const char* testName) {
        totalTests++;
        passedTests++;
        std::cout << "[PASS] " << testName << std::endl;
    }
    
    void fail(const char* testName, const char* reason) {
        totalTests++;
        std::cout << "[FAIL] " << testName << ": " << reason << std::endl;
    }
    
    void summary() {
        std::cout << "\n========================================\n";
        std::cout << "Test Results: " << passedTests << "/" << totalTests << " passed\n";
        if (passedTests == totalTests) {
            std::cout << "ALL TESTS PASSED!\n";
        } else {
            std::cout << "SOME TESTS FAILED!\n";
        }
        std::cout << "========================================\n";
    }
};

// Generate synthetic audio for testing
AudioData generateTestAudio(int sampleRate, int channels, float durationSec, float frequency = 440.0f) {
    AudioData audio;
    audio.format.sampleRateHz = sampleRate;
    audio.format.channelCount = channels;
    audio.format.sampleFormat = SampleFormat::Float32;
    audio.format.fileFormat = FileFormat::Wave;
    audio.format.bitDepth = 32; // Float32 = 32-bit
    
    size_t frameCount = static_cast<size_t>(sampleRate * durationSec);
    audio.samples.resize(frameCount * channels);
    
    // CRITICAL: Set totalSampleFrames!
    audio.format.totalSampleFrames = static_cast<int64_t>(frameCount);
    
    for (size_t frame = 0; frame < frameCount; frame++) {
        float t = static_cast<float>(frame) / sampleRate;
        float value = 0.3f * std::sin(2.0f * 3.14159265f * frequency * t);
        
        for (int ch = 0; ch < channels; ch++) {
            audio.samples[frame * channels + ch] = value;
        }
    }
    
    return audio;
}

// Validate audio format
bool validateFormat(const AudioFormat& format, 
                   int expectedRate, int expectedChannels) {
    return format.sampleRateHz == expectedRate &&
           format.channelCount == expectedChannels;
}

// Compare two audio signals (allows small numerical error)
bool compareAudio(const std::vector<float>& a, const std::vector<float>& b, float tolerance = 0.01f) {
    if (a.size() != b.size()) return false;
    
    for (size_t i = 0; i < a.size(); i++) {
        if (std::abs(a[i] - b[i]) > tolerance) {
            return false;
        }
    }
    return true;
}

// Test: 16-bit WAV roundtrip
void test_wav_16bit_roundtrip(TestResults& results) {
    AudioData original = generateTestAudio(44100, 2, 0.01f, 440.0f);
    
    AudioWriter writer;
    fs::path testFile = "test_16bit.wav";
    
    if (!writer.writeFile(testFile, original, 16)) {
        results.fail("WAV 16-bit roundtrip", "Write failed");
        return;
    }
    
    AudioReader reader;
    auto readResult = reader.readFile(testFile);
    fs::remove(testFile);
    
    if (!readResult || !validateFormat(readResult->format, 44100, 2)) {
        results.fail("WAV 16-bit roundtrip", "Read/format failed");
        return;
    }
    
    if (!compareAudio(original.samples, readResult->samples, 0.001f)) {
        results.fail("WAV 16-bit roundtrip", "Audio mismatch");
        return;
    }
    
    results.pass("WAV 16-bit roundtrip");
}

// Test: 24-bit WAV roundtrip
void test_wav_24bit_roundtrip(TestResults& results) {
    AudioData original = generateTestAudio(48000, 1, 0.01f, 1000.0f);
    
    AudioWriter writer;
    fs::path testFile = "test_24bit.wav";
    
    if (!writer.writeFile(testFile, original, 24)) {
        results.fail("WAV 24-bit roundtrip", "Write failed");
        return;
    }
    
    AudioReader reader;
    auto readResult = reader.readFile(testFile);
    fs::remove(testFile);
    
    if (!readResult || !validateFormat(readResult->format, 48000, 1)) {
        results.fail("WAV 24-bit roundtrip", "Read/format failed");
        return;
    }
    
    if (!compareAudio(original.samples, readResult->samples, 0.0001f)) {
        results.fail("WAV 24-bit roundtrip", "Audio mismatch");
        return;
    }
    
    results.pass("WAV 24-bit roundtrip");
}

// Test: Float32 WAV roundtrip
void test_wav_float32_roundtrip(TestResults& results) {
    AudioData original = generateTestAudio(48000, 2, 0.01f, 880.0f);
    
    AudioWriter writer;
    fs::path testFile = "test_float32.wav";
    
    if (!writer.writeFile(testFile, original, 32)) {
        results.fail("WAV float32 roundtrip", "Write failed");
        return;
    }
    
    AudioReader reader;
    auto readResult = reader.readFile(testFile);
    fs::remove(testFile);
    
    if (!readResult || !validateFormat(readResult->format, 48000, 2)) {
        results.fail("WAV float32 roundtrip", "Read/format failed");
        return;
    }
    
    if (!compareAudio(original.samples, readResult->samples, 0.00001f)) {
        results.fail("WAV float32 roundtrip", "Audio mismatch");
        return;
    }
    
    results.pass("WAV float32 roundtrip");
}

// Test: Invalid file
void test_invalid_file(TestResults& results) {
    AudioReader reader;
    
    auto result = reader.readFile("nonexistent_file_12345.wav");
    
    if (result) {
        results.fail("Invalid file handling", "Should have failed");
        return;
    }
    
    results.pass("Invalid file handling");
}

// Test: Mono to Stereo conversion
void test_mono_stereo(TestResults& results) {
    AudioData mono = generateTestAudio(44100, 1, 0.1f, 440.0f);
    AudioData stereo = generateTestAudio(44100, 2, 0.1f, 440.0f);
    
    // Both should have valid samples
    if (mono.samples.empty() || stereo.samples.empty()) {
        results.fail("Mono/Stereo generation", "Empty samples");
        return;
    }
    
    // Stereo should have 2x samples
    if (stereo.samples.size() != mono.samples.size() * 2) {
        results.fail("Mono/Stereo generation", "Size mismatch");
        return;
    }
    
    results.pass("Mono/Stereo generation");
}

// Test: Sample range validation
void test_sample_range(TestResults& results) {
    AudioData audio = generateTestAudio(44100, 2, 0.5f, 440.0f);
    
    // All samples should be in [-1.0, 1.0] range
    for (float sample : audio.samples) {
        if (std::abs(sample) > 1.0f) {
            results.fail("Sample range validation", "Sample out of range");
            return;
        }
    }
    
    results.pass("Sample range validation");
}

int main() {
    std::cout << "========================================\n";
    std::cout << "audio-io-1.0.0 WAV Decoder Tests\n";
    std::cout << "========================================\n\n";
    
    TestResults results;
    
    // Run tests
    test_wav_16bit_roundtrip(results);
    test_wav_24bit_roundtrip(results);
    test_wav_float32_roundtrip(results);
    test_invalid_file(results);
    test_mono_stereo(results);
    test_sample_range(results);
    
    // Summary
    results.summary();
    
    return (results.passedTests == results.totalTests) ? 0 : 1;
}
