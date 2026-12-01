// test_wave_decoder.cpp - WAV decoder tests
// Part of audio-io-1.0.0

#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <cmath>
#include <filesystem>
#include <limits>
#include <string>
#include <utility>
#include <vector>

using namespace audio_io;
namespace fs = std::filesystem;

fs::path make_temp_wav_path(const char* label) {
    static std::atomic<std::uint64_t> sequence{0};
    const auto timestamp = std::chrono::steady_clock::now()
        .time_since_epoch().count();
    return fs::temp_directory_path() /
        (std::string("audio_io_") + label + "_" +
         std::to_string(timestamp) + "_" +
         std::to_string(sequence.fetch_add(1)) + ".wav");
}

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
    fs::path testFile = make_temp_wav_path("16bit");
    
    if (!writer.writeFile(testFile, original, 16)) {
        results.fail("WAV 16-bit roundtrip", "Write failed");
        return;
    }
    
    AudioReader reader;
    auto readResult = reader.readFile(testFile);
    auto metadataResult = reader.readMetadata(testFile);
    fs::remove(testFile);
    
    if (!readResult || !validateFormat(readResult->format, 44100, 2)) {
        results.fail("WAV 16-bit roundtrip", "Read/format failed");
        return;
    }
    
    if (!compareAudio(original.samples, readResult->samples, 0.001f)) {
        results.fail("WAV 16-bit roundtrip", "Audio mismatch");
        return;
    }

    if (!metadataResult) {
        results.fail("WAV 16-bit roundtrip",
                     metadataResult.error().message.c_str());
        return;
    }
    
    results.pass("WAV 16-bit roundtrip");
}

// Test: 24-bit WAV roundtrip
void test_wav_24bit_roundtrip(TestResults& results) {
    AudioData original = generateTestAudio(48000, 1, 0.01f, 1000.0f);
    
    AudioWriter writer;
    fs::path testFile = make_temp_wav_path("24bit");
    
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
    fs::path testFile = make_temp_wav_path("float32");
    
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
    
    auto result = reader.readFile(make_temp_wav_path("nonexistent"));
    
    if (result) {
        results.fail("Invalid file handling", "Should have failed");
        return;
    }
    
    results.pass("Invalid file handling");
}

void test_missing_metadata_file(TestResults& results) {
    AudioReader reader;
    const auto path = make_temp_wav_path("metadata_nonexistent");
    const auto result = reader.readMetadata(path);
    if (result) {
        results.fail("Missing metadata file handling",
                     "Metadata read should fail for a missing file");
        return;
    }

    results.pass("Missing metadata file handling");
}

void test_wav_bwf_metadata(TestResults& results) {
    const AudioData original = generateTestAudio(44100, 1, 1.0f);
    AudioMetadata metadata;
    metadata.bwf.description = "A production take";
    metadata.bwf.originator = "audio-io tests";
    metadata.bwf.originatorReference = "REF-2026-001";
    metadata.bwf.originationDate = "2026-11-30";
    metadata.bwf.originationTime = "12:34:56";
    metadata.bwf.timeReference = 0x0102030405060708ull;
    metadata.bwf.version = 1;
    metadata.bwf.umid = std::string(64, 'A');
    metadata.bwf.umid[7] = '\0';
    metadata.bwf.hasData = true;

    const fs::path testFile = make_temp_wav_path("bwf_metadata");
    AudioWriter writer;
    auto written = writer.writeFile(testFile, original, 16, &metadata);
    if (!written) {
        results.fail("WAV BWF metadata", written.error().message.c_str());
        return;
    }

    AudioReader reader;
    auto read = reader.readMetadata(testFile);
    if (!read || fs::file_size(testFile) <= 65536 ||
        !read->bwf.hasData ||
        read->bwf.description != metadata.bwf.description ||
        read->bwf.originator != metadata.bwf.originator ||
        read->bwf.originatorReference != metadata.bwf.originatorReference ||
        read->bwf.originationDate != metadata.bwf.originationDate ||
        read->bwf.originationTime != metadata.bwf.originationTime ||
        read->bwf.timeReference != metadata.bwf.timeReference ||
        read->bwf.version != metadata.bwf.version ||
        read->bwf.umid != metadata.bwf.umid) {
        std::error_code removeError;
        fs::remove(testFile, removeError);
        results.fail("WAV BWF metadata", "BWF fields did not round-trip");
        return;
    }

#ifdef _WIN32
    char* fixtureDirectoryValue = nullptr;
    size_t fixtureDirectoryLength = 0;
    std::string fixtureDirectory;
    if (_dupenv_s(
            &fixtureDirectoryValue, &fixtureDirectoryLength,
            "AUDIO_IO_WAV_BWF_FIXTURE_DIR") == 0 &&
        fixtureDirectoryValue != nullptr) {
        fixtureDirectory = fixtureDirectoryValue;
        std::free(fixtureDirectoryValue);
    }
#else
    const char* fixtureDirectoryValue =
        std::getenv("AUDIO_IO_WAV_BWF_FIXTURE_DIR");
    const std::string fixtureDirectory =
        fixtureDirectoryValue ? fixtureDirectoryValue : "";
#endif
    if (!fixtureDirectory.empty()) {
        std::error_code fixtureError;
        fs::create_directories(fixtureDirectory, fixtureError);
        if (!fixtureError) {
            fs::copy_file(
                testFile,
                fs::path(fixtureDirectory) / "audio-io-bwf-metadata.wav",
                fs::copy_options::overwrite_existing,
                fixtureError);
        }
        if (fixtureError) {
            std::error_code removeError;
            fs::remove(testFile, removeError);
            results.fail("WAV BWF metadata", "Unable to preserve interop fixture");
            return;
        }
    }

    metadata.bwf.version = 0;
    metadata.bwf.umid.clear();
    written = writer.writeFile(testFile, original, 16, &metadata);
    if (!written) {
        std::error_code removeError;
        fs::remove(testFile, removeError);
        results.fail("WAV BWF metadata", written.error().message.c_str());
        return;
    }
    read = reader.readMetadata(testFile);
    if (!read || !read->bwf.hasData || read->bwf.version != 0 ||
        !read->bwf.umid.empty() ||
        read->bwf.timeReference != metadata.bwf.timeReference) {
        std::error_code removeError;
        fs::remove(testFile, removeError);
        results.fail("WAV BWF metadata", "BWF version 0 did not round-trip");
        return;
    }

    metadata.bwf.version = 1;
    metadata.bwf.umid = std::string(64, 'A');
    metadata.bwf.umid[7] = '\0';
    const float oddSample = 0.25f;
    const fs::path oddFile = make_temp_wav_path("bwf_odd_data_padding");
    AudioData oddAudio;
    oddAudio.format.sampleRateHz = 44100;
    oddAudio.format.channelCount = 1;
    oddAudio.format.sampleFormat = SampleFormat::Float32;
    oddAudio.format.fileFormat = FileFormat::Wave;
    oddAudio.format.bitDepth = 32;
    oddAudio.format.totalSampleFrames = 1;
    oddAudio.samples = {oddSample};
    written = writer.writeFile(
        oddFile, oddAudio, 24, &metadata);
    if (!written) {
        std::error_code removeError;
        fs::remove(testFile, removeError);
        results.fail("WAV BWF odd data padding", written.error().message.c_str());
        return;
    }
    auto oddDecoded = reader.readFile(oddFile);
    auto oddMetadata = reader.readMetadata(oddFile);
    const bool oddValid = oddDecoded &&
        oddDecoded->format.totalSampleFrames == 1 &&
        oddDecoded->samples.size() == 1 &&
        std::abs(oddDecoded->samples[0] - oddSample) < 0.0001f &&
        oddMetadata && oddMetadata->bwf.hasData &&
        oddMetadata->bwf.umid == metadata.bwf.umid;
    std::error_code oddRemoveError;
    fs::remove(oddFile, oddRemoveError);
    if (!oddValid) {
        std::error_code removeError;
        fs::remove(testFile, removeError);
        results.fail("WAV BWF odd data padding",
                     "Odd-sized PCM data did not retain valid RIFF layout");
        return;
    }

    std::error_code removeError;
    fs::remove(testFile, removeError);
    results.pass("WAV BWF metadata");
}

void test_wav_info_metadata_precedes_large_data(TestResults& results) {
    const AudioData original = generateTestAudio(44100, 1, 1.0f);
    AudioMetadata metadata;
    metadata.title = "Metadata before large audio data";
    const fs::path testFile = make_temp_wav_path("large_info_metadata");

    AudioWriter writer;
    auto written = writer.writeFile(testFile, original, 16, &metadata);
    if (!written) {
        results.fail("WAV INFO metadata with large data",
                     written.error().message.c_str());
        return;
    }

    AudioReader reader;
    auto read = reader.readMetadata(testFile);
    const bool valid = read && fs::file_size(testFile) > 65536 &&
        read->title == metadata.title;
    std::error_code removeError;
    fs::remove(testFile, removeError);
    if (!valid) {
        results.fail("WAV INFO metadata with large data",
                     "Metadata was not found before the bounded read limit");
        return;
    }
    results.pass("WAV INFO metadata with large data");
}

void test_wav_info_metadata_after_large_data(TestResults& results) {
    const AudioData original = generateTestAudio(44100, 1, 1.0f);
    AudioWriter writer;
    auto encoded = writer.encodeWav(
        original.samples.data(), original.format.totalSampleFrames,
        44100, 1, 16, nullptr);
    if (!encoded) {
        results.fail("WAV INFO metadata after large data",
                     encoded.error().message.c_str());
        return;
    }

    std::vector<uint8_t> bytes = std::move(*encoded);
    const std::string title = "Metadata after large audio data";
    std::vector<uint8_t> infoSubchunk = {'I', 'N', 'A', 'M'};
    const uint32_t titleSize = static_cast<uint32_t>(title.size() + 1);
    for (int i = 0; i < 4; ++i)
        infoSubchunk.push_back(static_cast<uint8_t>((titleSize >> (i * 8)) & 0xFF));
    infoSubchunk.insert(infoSubchunk.end(), title.begin(), title.end());
    infoSubchunk.push_back(0);
    if ((titleSize & 1u) != 0) infoSubchunk.push_back(0);

    const uint32_t listSize =
        4u + static_cast<uint32_t>(infoSubchunk.size());
    bytes.insert(bytes.end(), {'L', 'I', 'S', 'T'});
    for (int i = 0; i < 4; ++i)
        bytes.push_back(static_cast<uint8_t>((listSize >> (i * 8)) & 0xFF));
    bytes.insert(bytes.end(), {'I', 'N', 'F', 'O'});
    bytes.insert(bytes.end(), infoSubchunk.begin(), infoSubchunk.end());
    const uint32_t riffSize = static_cast<uint32_t>(bytes.size() - 8);
    for (int i = 0; i < 4; ++i)
        bytes[4 + i] = static_cast<uint8_t>((riffSize >> (i * 8)) & 0xFF);

    const fs::path testFile = make_temp_wav_path("after_data_info_metadata");
    {
        std::ofstream file(testFile, std::ios::binary);
        file.write(reinterpret_cast<const char*>(bytes.data()),
                   static_cast<std::streamsize>(bytes.size()));
        if (!file) {
            results.fail("WAV INFO metadata after large data",
                         "Fixture write failed");
            return;
        }
    }

    AudioReader reader;
    auto read = reader.readMetadata(testFile);
    std::error_code removeError;
    fs::remove(testFile, removeError);
    if (!read || read->title != title) {
        results.fail("WAV INFO metadata after large data",
                     "Metadata after audio data was not found");
        return;
    }
    results.pass("WAV INFO metadata after large data");
}

void test_wav_bwf_rejects_unsupported_fields(TestResults& results) {
    AudioWriter writer;
    const float samples[] = {0.0f, 0.25f};
    AudioMetadata metadata;
    metadata.bwf.hasData = true;
    metadata.bwf.version = 2;
    auto unsupportedVersion =
        writer.encodeWav(samples, 2, 44100, 1, 16, &metadata);

    metadata.bwf.version = 1;
    metadata.bwf.description.assign(257, 'x');
    auto oversizedText =
        writer.encodeWav(samples, 2, 44100, 1, 16, &metadata);

    metadata.bwf.description.clear();
    metadata.bwf.version = 0;
    metadata.bwf.umid = "UMID";
    auto unsupportedUmid =
        writer.encodeWav(samples, 2, 44100, 1, 16, &metadata);

    metadata.bwf.version = 1;
    metadata.bwf.umid.clear();
    metadata.bwf.originationDate = "2026/11/30";
    auto invalidDate =
        writer.encodeWav(samples, 2, 44100, 1, 16, &metadata);

    metadata.bwf.originationDate = "2026-13-40";
    auto invalidCalendarDate =
        writer.encodeWav(samples, 2, 44100, 1, 16, &metadata);
    metadata.bwf.originationDate.clear();
    metadata.bwf.originationTime = "25:60:60";
    auto invalidTime =
        writer.encodeWav(samples, 2, 44100, 1, 16, &metadata);
    metadata.bwf.originationTime.clear();
    metadata.bwf.description.assign(1, '\x01');
    auto controlText =
        writer.encodeWav(samples, 2, 44100, 1, 16, &metadata);

    if (unsupportedVersion || oversizedText || unsupportedUmid || invalidDate ||
        invalidCalendarDate || invalidTime || controlText) {
        results.fail("WAV BWF rejects unsupported fields",
                     "Invalid BWF metadata was accepted");
        return;
    }
    results.pass("WAV BWF rejects unsupported fields");
}

void test_wav_odd_data_padding(TestResults& results) {
    AudioWriter writer;
    AudioReader reader;
    const float sample = 0.25f;
    auto encoded = writer.encodeWav(&sample, 1, 44100, 1, 24);
    if (!encoded || encoded->size() != 48 ||
        (*encoded)[47] != 0 ||
        (*encoded)[4] != 40 || (*encoded)[5] != 0 ||
        (*encoded)[6] != 0 || (*encoded)[7] != 0 ||
        (*encoded)[40] != 3 || (*encoded)[41] != 0 ||
        (*encoded)[42] != 0 || (*encoded)[43] != 0) {
        results.fail("WAV odd-sized data padding",
                     "RIFF/data sizes or final pad byte are invalid");
        return;
    }

    const fs::path testFile = make_temp_wav_path("odd_data_padding");
    {
        std::ofstream file(testFile, std::ios::binary);
        file.write(reinterpret_cast<const char*>(encoded->data()),
                   static_cast<std::streamsize>(encoded->size()));
        if (!file) {
            results.fail("WAV odd-sized data padding", "Fixture write failed");
            return;
        }
    }

    auto decoded = reader.readFile(testFile);
    std::error_code removeError;
    fs::remove(testFile, removeError);
    if (!decoded || decoded->format.totalSampleFrames != 1 ||
        decoded->samples.size() != 1 ||
        std::abs(decoded->samples[0] - sample) > 0.0001f) {
        results.fail("WAV odd-sized data padding",
                     "Padded WAV did not decode to its original sample");
        return;
    }
    results.pass("WAV odd-sized data padding");
}

void test_truncated_bwf_chunk(TestResults& results) {
    const uint8_t wavBytes[] = {
        'R', 'I', 'F', 'F', 12, 0, 0, 0, 'W', 'A', 'V', 'E',
        'b', 'e', 'x', 't', 0x5A, 0x02, 0, 0
    };
    const fs::path testFile = make_temp_wav_path("truncated_bwf");
    {
        std::ofstream file(testFile, std::ios::binary);
        file.write(reinterpret_cast<const char*>(wavBytes), sizeof(wavBytes));
        if (!file) {
            results.fail("Truncated WAV BWF chunk", "Fixture write failed");
            return;
        }
    }

    AudioReader reader;
    auto read = reader.readMetadata(testFile);
    std::error_code removeError;
    fs::remove(testFile, removeError);
    if (!read || read->bwf.hasData) {
        results.fail("Truncated WAV BWF chunk",
                     "Truncated BWF data was accepted");
        return;
    }
    results.pass("Truncated WAV BWF chunk");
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

void test_truncated_data_chunk(TestResults& results) {
    const uint8_t wavBytes[] = {
        'R', 'I', 'F', 'F', 37, 0, 0, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 16, 0, 0, 0,
        1, 0, 1, 0, 0x44, 0xAC, 0, 0, 0x44, 0xAC, 0, 0, 1, 0, 8, 0,
        'd', 'a', 't', 'a', 4, 0, 0, 0, 128
    };
    const fs::path testFile =
        make_temp_wav_path("truncated_data_chunk");
    {
        std::ofstream file(testFile, std::ios::binary);
        file.write(reinterpret_cast<const char*>(wavBytes), sizeof(wavBytes));
        if (!file) {
            results.fail("Truncated WAV data chunk", "Fixture write failed");
            return;
        }
    }

    AudioReader reader;
    auto decodeResult = reader.readFile(testFile);
    auto formatResult = reader.readFormat(testFile);
    std::error_code removeError;
    fs::remove(testFile, removeError);

    if (decodeResult || formatResult) {
        results.fail("Truncated WAV data chunk", "Truncated data was accepted");
        return;
    }
    results.pass("Truncated WAV data chunk");
}

void test_unaligned_int32_samples(TestResults& results) {
    const uint8_t wavBytes[] = {
        'R', 'I', 'F', 'F', 50, 0, 0, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 16, 0, 0, 0,
        1, 0, 1, 0, 0x44, 0xAC, 0, 0, 0x10, 0xB1, 2, 0, 4, 0, 32, 0,
        'J', 'U', 'N', 'K', 1, 0, 0, 0, 0x7F, 0,
        'd', 'a', 't', 'a', 4, 0, 0, 0, 0, 0, 0, 0x40
    };
    const fs::path testFile =
        make_temp_wav_path("unaligned_int32");
    {
        std::ofstream file(testFile, std::ios::binary);
        file.write(reinterpret_cast<const char*>(wavBytes), sizeof(wavBytes));
        if (!file) {
            results.fail("Unaligned WAV int32 samples", "Fixture write failed");
            return;
        }
    }

    AudioReader reader;
    auto decoded = reader.readFile(testFile);
    std::error_code removeError;
    fs::remove(testFile, removeError);
    if (!decoded || decoded->samples.size() != 1 ||
        std::abs(decoded->samples[0] - 0.5f) > 0.000001f) {
        results.fail("Unaligned WAV int32 samples", "Sample decode mismatch");
        return;
    }
    results.pass("Unaligned WAV int32 samples");
}

void test_wav_8bit_pcm(TestResults& results) {
    const uint8_t wavBytes[] = {
        'R', 'I', 'F', 'F', 40, 0, 0, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 16, 0, 0, 0,
        1, 0, 1, 0, 0x40, 0x1F, 0, 0, 0x40, 0x1F, 0, 0, 1, 0, 8, 0,
        'd', 'a', 't', 'a', 3, 0, 0, 0, 0, 128, 255, 0
    };
    const fs::path testFile =
        make_temp_wav_path("8bit_pcm");
    {
        std::ofstream file(testFile, std::ios::binary);
        file.write(reinterpret_cast<const char*>(wavBytes), sizeof(wavBytes));
        if (!file) {
            results.fail("WAV 8-bit PCM", "Fixture write failed");
            return;
        }
    }

    AudioReader reader;
    auto decoded = reader.readFile(testFile);
    std::error_code removeError;
    fs::remove(testFile, removeError);
    if (!decoded || decoded->samples.size() != 3 ||
        decoded->samples[0] != -1.0f || decoded->samples[1] != 0.0f ||
        std::abs(decoded->samples[2] - 127.0f / 128.0f) > 0.000001f) {
        results.fail("WAV 8-bit PCM", "Sample decode mismatch");
        return;
    }
    results.pass("WAV 8-bit PCM");
}

void test_unaligned_float64_samples(TestResults& results) {
    const uint8_t wavBytes[] = {
        'R', 'I', 'F', 'F', 54, 0, 0, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 16, 0, 0, 0,
        3, 0, 1, 0, 0x80, 0xBB, 0, 0, 0, 0xDC, 5, 0, 8, 0, 64, 0,
        'J', 'U', 'N', 'K', 1, 0, 0, 0, 0x7F, 0,
        'd', 'a', 't', 'a', 8, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0xE0, 0x3F
    };
    const fs::path testFile =
        make_temp_wav_path("unaligned_float64");
    {
        std::ofstream file(testFile, std::ios::binary);
        file.write(reinterpret_cast<const char*>(wavBytes), sizeof(wavBytes));
        if (!file) {
            results.fail("Unaligned WAV float64 samples", "Fixture write failed");
            return;
        }
    }

    AudioReader reader;
    auto decoded = reader.readFile(testFile);
    std::error_code removeError;
    fs::remove(testFile, removeError);
    if (!decoded || decoded->samples.size() != 1 ||
        std::abs(decoded->samples[0] - 0.5f) > 0.000001f) {
        results.fail("Unaligned WAV float64 samples", "Sample decode mismatch");
        return;
    }
    results.pass("Unaligned WAV float64 samples");
}

void test_wav_encoder_rejects_invalid_input(TestResults& results) {
    AudioWriter writer;
    float sample = 0.0f;
    auto nullInput = writer.encodeWav(nullptr, 1, 44100, 1, 16);
    auto invalidDimensions = writer.encodeWav(&sample, -1, 44100, 1, 16);
    auto oversized = writer.encodeWav(
        &sample, (std::numeric_limits<int64_t>::max)(), 44100, 1, 16);
    auto invalidChannels = writer.encodeWav(&sample, 1, 44100, 9, 16);

    if (nullInput || invalidDimensions || oversized || invalidChannels) {
        results.fail("WAV encoder input validation", "Invalid input was accepted");
        return;
    }
    results.pass("WAV encoder input validation");
}

void test_wav_rate_channel_matrix(TestResults& results) {
    const int sampleRates[] = {
        8000, 11025, 16000, 22050, 32000, 44100,
        48000, 88200, 96000, 176400, 192000
    };
    constexpr int frameCount = 4;
    const fs::path testFile =
        make_temp_wav_path("wav_matrix");
    AudioWriter writer;
    AudioReader reader;

    for (int sampleRate : sampleRates) {
        for (int channels = 1; channels <= 8; ++channels) {
            std::vector<float> samples(frameCount * channels);
            for (int frame = 0; frame < frameCount; ++frame) {
                for (int channel = 0; channel < channels; ++channel) {
                    samples[frame * channels + channel] =
                        static_cast<float>(frame + channel) / 16.0f;
                }
            }

            auto encoded = writer.encodeWav(
                samples.data(), frameCount, sampleRate, channels, 16);
            if (!encoded) {
                results.fail("WAV sample-rate/channel matrix", "Encode failed");
                return;
            }
            {
                std::ofstream file(testFile, std::ios::binary);
                file.write(reinterpret_cast<const char*>(encoded->data()),
                           static_cast<std::streamsize>(encoded->size()));
                if (!file) {
                    results.fail("WAV sample-rate/channel matrix", "Fixture write failed");
                    return;
                }
            }

            auto decoded = reader.readFile(testFile);
            if (!decoded || decoded->format.sampleRateHz != sampleRate ||
                decoded->format.channelCount != channels ||
                decoded->format.totalSampleFrames != frameCount ||
                decoded->samples.size() != samples.size()) {
                std::error_code removeError;
                fs::remove(testFile, removeError);
                results.fail("WAV sample-rate/channel matrix", "Decode mismatch");
                return;
            }
            for (size_t i = 0; i < samples.size(); ++i) {
                if (std::abs(decoded->samples[i] - samples[i]) > 0.0001f) {
                    std::error_code removeError;
                    fs::remove(testFile, removeError);
                    results.fail("WAV sample-rate/channel matrix", "PCM mismatch");
                    return;
                }
            }
        }
    }

    std::error_code removeError;
    fs::remove(testFile, removeError);
    results.pass("WAV sample-rate/channel matrix");
}

void test_wav_resample_48k_to_44k1(TestResults& results) {
    const AudioData original = generateTestAudio(48000, 1, 0.1f, 997.0f);
    const fs::path testFile =
        make_temp_wav_path("wav_resample_48k_to_44k1");
    AudioWriter writer;
    auto written = writer.writeFile(testFile, original, 16);
    if (!written) {
        results.fail("WAV resample 48 kHz to 44.1 kHz",
                     written.error().message.c_str());
        return;
    }

    ReadOptions options;
    options.targetSampleRateHz = 44100;
    AudioReader reader;
    auto resampled = reader.readFile(testFile, options);
    std::error_code removeError;
    fs::remove(testFile, removeError);
    if (!resampled || resampled->format.sampleRateHz != 44100 ||
        resampled->format.channelCount != 1 ||
        resampled->format.totalSampleFrames != 4410 ||
        resampled->samples.size() != 4410 ||
        !std::all_of(resampled->samples.begin(), resampled->samples.end(),
                     [](float sample) { return std::isfinite(sample); })) {
        results.fail("WAV resample 48 kHz to 44.1 kHz",
                     "Resampled format, frame count, or samples are invalid");
        return;
    }
    results.pass("WAV resample 48 kHz to 44.1 kHz");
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
    test_missing_metadata_file(results);
    test_wav_bwf_metadata(results);
    test_wav_info_metadata_precedes_large_data(results);
    test_wav_info_metadata_after_large_data(results);
    test_wav_bwf_rejects_unsupported_fields(results);
    test_wav_odd_data_padding(results);
    test_truncated_bwf_chunk(results);
    test_mono_stereo(results);
    test_sample_range(results);
    test_truncated_data_chunk(results);
    test_unaligned_int32_samples(results);
    test_wav_8bit_pcm(results);
    test_unaligned_float64_samples(results);
    test_wav_encoder_rejects_invalid_input(results);
    test_wav_rate_channel_matrix(results);
    test_wav_resample_48k_to_44k1(results);
    
    // Summary
    results.summary();
    
    return (results.passedTests == results.totalTests) ? 0 : 1;
}
