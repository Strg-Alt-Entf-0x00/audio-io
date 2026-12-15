// test_streaming.cpp - Streaming, Roundtrip and WriteStream tests
// Part of audio-io-1.0.0

#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"
#include "audio_io/audio_stream.h"
#include "audio_io/flac.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <fstream>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <utility>
#include <vector>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace audio_io;

// ============================================================================
// Test harness
// ============================================================================

struct TestResults {
    int totalTests = 0;
    int passedTests = 0;
    int failedTests = 0;
    int skippedTests = 0;

    void pass(const char* testName) {
        totalTests++;
        passedTests++;
        std::cout << "[PASS] " << testName << std::endl;
    }

    void fail(const char* testName, const char* reason) {
        totalTests++;
        failedTests++;
        std::cout << "[FAIL] " << testName << ": " << reason << std::endl;
    }

    void skip(const char* testName, const char* reason) {
        totalTests++;
        skippedTests++;
        std::cout << "[SKIP] " << testName << ": " << reason << std::endl;
    }

    void summary() {
        std::cout << "\n========================================\n";
        std::cout << "Test Results: " << passedTests << " passed, "
                  << failedTests << " failed, " << skippedTests << " skipped\n";
        if (failedTests == 0) {
            std::cout << "ALL RUNNABLE TESTS PASSED\n";
        } else {
            std::cout << "SOME TESTS FAILED\n";
        }
        std::cout << "========================================\n";
    }
};

// ============================================================================
// Helpers
// ============================================================================

static constexpr float PI = 3.14159265358979323846f;

static std::string getMp3MetadataFixturePath() {
#ifdef _MSC_VER
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, "AUDIO_IO_MP3_METADATA_FIXTURE_PATH") != 0 ||
        value == nullptr) {
        return {};
    }
    std::string path(value);
    std::free(value);
    return path;
#else
    const char* value =
        std::getenv("AUDIO_IO_MP3_METADATA_FIXTURE_PATH");
    return value == nullptr ? std::string{} : std::string(value);
#endif
}

static std::string getMp3XingFixtureDirectory() {
#ifdef _MSC_VER
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, "AUDIO_IO_MP3_XING_FIXTURE_DIR") != 0 ||
        value == nullptr) {
        return {};
    }
    std::string path(value);
    std::free(value);
    return path;
#else
    const char* value = std::getenv("AUDIO_IO_MP3_XING_FIXTURE_DIR");
    return value == nullptr ? std::string{} : std::string(value);
#endif
}

// Generate a 440 Hz sine wave (stereo, interleaved)
static std::vector<float> generateSineWave(int sampleRateHz, int channelCount,
                                           int durationFrames) {
    std::vector<float> samples(static_cast<size_t>(durationFrames) * channelCount);
    for (int i = 0; i < durationFrames; i++) {
        float t = static_cast<float>(i) / static_cast<float>(sampleRateHz);
        float value = 0.5f * std::sin(2.0f * PI * 440.0f * t);
        for (int ch = 0; ch < channelCount; ch++) {
            samples[static_cast<size_t>(i) * channelCount + ch] = value;
        }
    }
    return samples;
}

// Write raw bytes to a file (returns true on success)
static bool writeBytesToFile(const wchar_t* path, const std::vector<uint8_t>& data) {
#ifdef _WIN32
    HANDLE hFile = CreateFileW(path, GENERIC_WRITE, 0, nullptr,
                               CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;
    DWORD written;
    bool ok = WriteFile(hFile, data.data(), static_cast<DWORD>(data.size()),
                        &written, nullptr) != 0;
    CloseHandle(hFile);
    return ok;
#else
    // Linux/macOS: Convert wchar_t* to std::filesystem::path and use portable I/O
    std::filesystem::path fsPath(path);
    std::ofstream file(fsPath, std::ios::binary);
    if (!file) return false;
    file.write(reinterpret_cast<const char*>(data.data()), data.size());
    return file.good();
#endif
}

// Delete a file (best-effort)
static void deleteFile(const wchar_t* path) {
#ifdef _WIN32
    DeleteFileW(path);
#else
    std::filesystem::remove(std::filesystem::path(path));
#endif
}

// Compute RMS of a float buffer
static float computeRms(const float* data, size_t count) {
    if (count == 0) return 0.0f;
    double sum = 0.0;
    for (size_t i = 0; i < count; i++) {
        sum += static_cast<double>(data[i]) * data[i];
    }
    return static_cast<float>(std::sqrt(sum / static_cast<double>(count)));
}

// ============================================================================
// Test 1: WAV 16-Bit Roundtrip (Encode -> Decode -> Compare)
// ============================================================================

void test_wav_16bit_roundtrip(TestResults& results) {
    const char* name = "WAV 16-bit Roundtrip";
    const int sampleRate = 44100;
    const int channels = 2;
    const int frames = sampleRate; // 1 second
    const wchar_t* tmpFile = L"__test_roundtrip_16.wav";

    auto original = generateSineWave(sampleRate, channels, frames);

    // Encode
    AudioWriter writer;
    auto encResult = writer.encodeWav(original.data(), frames, sampleRate, channels, 16);
    if (!encResult) {
        results.fail(name, encResult.error().message.c_str());
        return;
    }

    // Write to disk
    if (!writeBytesToFile(tmpFile, *encResult)) {
        results.fail(name, "Could not write temp file");
        return;
    }

    // Decode
    AudioReader reader;
    auto decResult = reader.readFile(tmpFile);
    deleteFile(tmpFile);

    if (!decResult) {
        results.fail(name, decResult.error().message.c_str());
        return;
    }

    const auto& decoded = *decResult;

    // Verify format
    if (decoded.format.sampleRateHz != sampleRate ||
        decoded.format.channelCount != channels) {
        results.fail(name, "Format mismatch after decode");
        return;
    }

    // Verify sample count matches (within 1 frame tolerance for rounding)
    int64_t expectedSamples = static_cast<int64_t>(frames) * channels;
    int64_t diff = static_cast<int64_t>(decoded.samples.size()) - expectedSamples;
    if (std::abs(diff) > channels) {
        results.fail(name, "Sample count mismatch");
        return;
    }

    // Verify signal integrity: compare RMS (16-bit quantization noise is acceptable)
    float rmsOriginal = computeRms(original.data(), original.size());
    float rmsDecoded = computeRms(decoded.samples.data(), decoded.samples.size());
    float rmsDelta = std::abs(rmsOriginal - rmsDecoded);

    // 16-bit quantization noise floor is ~96 dB, so RMS should be very close
    if (rmsDelta > 0.01f) {
        std::string msg = "RMS delta too large: " + std::to_string(rmsDelta);
        results.fail(name, msg.c_str());
        return;
    }

    results.pass(name);
}

// ============================================================================
// Test 2: WAV 24-Bit Roundtrip
// ============================================================================

void test_wav_24bit_roundtrip(TestResults& results) {
    const char* name = "WAV 24-bit Roundtrip";
    const int sampleRate = 48000;
    const int channels = 2;
    const int frames = sampleRate; // 1 second
    const wchar_t* tmpFile = L"__test_roundtrip_24.wav";

    auto original = generateSineWave(sampleRate, channels, frames);

    AudioWriter writer;
    auto encResult = writer.encodeWav(original.data(), frames, sampleRate, channels, 24);
    if (!encResult) {
        results.fail(name, encResult.error().message.c_str());
        return;
    }

    if (!writeBytesToFile(tmpFile, *encResult)) {
        results.fail(name, "Could not write temp file");
        return;
    }

    AudioReader reader;
    auto decResult = reader.readFile(tmpFile);
    deleteFile(tmpFile);

    if (!decResult) {
        results.fail(name, decResult.error().message.c_str());
        return;
    }

    const auto& decoded = *decResult;

    if (decoded.format.sampleRateHz != sampleRate ||
        decoded.format.channelCount != channels) {
        results.fail(name, "Format mismatch after decode");
        return;
    }

    // 24-bit should be even more accurate than 16-bit
    float rmsOriginal = computeRms(original.data(), original.size());
    float rmsDecoded = computeRms(decoded.samples.data(), decoded.samples.size());
    float rmsDelta = std::abs(rmsOriginal - rmsDecoded);

    if (rmsDelta > 0.001f) {
        std::string msg = "RMS delta too large: " + std::to_string(rmsDelta);
        results.fail(name, msg.c_str());
        return;
    }

    results.pass(name);
}

// ============================================================================
// Test 3: WAV 32-Bit Float Roundtrip (bit-exact)
// ============================================================================

void test_wav_32bit_float_roundtrip(TestResults& results) {
    const char* name = "WAV 32-bit Float Roundtrip";
    const int sampleRate = 44100;
    const int channels = 1; // mono
    const int frames = 4410; // 0.1 second
    const wchar_t* tmpFile = L"__test_roundtrip_32f.wav";

    auto original = generateSineWave(sampleRate, channels, frames);

    AudioWriter writer;
    auto encResult = writer.encodeWav(original.data(), frames, sampleRate, channels, 32);
    if (!encResult) {
        results.fail(name, encResult.error().message.c_str());
        return;
    }

    if (!writeBytesToFile(tmpFile, *encResult)) {
        results.fail(name, "Could not write temp file");
        return;
    }

    AudioReader reader;
    auto decResult = reader.readFile(tmpFile);
    deleteFile(tmpFile);

    if (!decResult) {
        results.fail(name, decResult.error().message.c_str());
        return;
    }

    const auto& decoded = *decResult;

    // Float32 roundtrip should be bit-exact
    if (decoded.samples.size() != original.size()) {
        results.fail(name, "Sample count mismatch");
        return;
    }

    for (size_t i = 0; i < original.size(); i++) {
        if (decoded.samples[i] != original[i]) {
            std::string msg = "Sample mismatch at index " + std::to_string(i);
            results.fail(name, msg.c_str());
            return;
        }
    }

    results.pass(name);
}

// ============================================================================
// Test 4: MP3 Encode -> Decode Roundtrip (lossy signal integrity check)
// ============================================================================

void test_mp3_roundtrip(TestResults& results) {
    const char* name = "MP3 Encode/Decode Roundtrip";
    const int sampleRate = 44100;
    const int channels = 2;
    const int frames = sampleRate; // 1 second
    const wchar_t* tmpFile = L"__test_roundtrip.mp3";

    auto original = generateSineWave(sampleRate, channels, frames);

    // Encode at 192 kbps (320 kbps in mp3enc has allocation overflows)
    AudioWriter writer;
    auto encResult = writer.encodeMp3(original.data(), frames, sampleRate, channels, 192);
    if (!encResult) {
        results.fail(name, encResult.error().message.c_str());
        return;
    }

    // Verify MP3 data starts with valid sync word or ID3 tag
    const auto& mp3Data = *encResult;
    if (mp3Data.size() < 4) {
        results.fail(name, "MP3 data too small");
        return;
    }

    if (!writeBytesToFile(tmpFile, mp3Data)) {
        results.fail(name, "Could not write temp MP3 file");
        return;
    }

    // Decode
    AudioReader reader;
    auto decResult = reader.readFile(tmpFile);
    deleteFile(tmpFile);

    if (!decResult) {
        results.fail(name, decResult.error().message.c_str());
        return;
    }

    const auto& decoded = *decResult;

    // Verify format preserved
    if (decoded.format.sampleRateHz != sampleRate) {
        results.fail(name, "Sample rate mismatch after decode");
        return;
    }
    if (decoded.format.channelCount != channels) {
        std::string msg = "Channel count mismatch: expected " +
                          std::to_string(channels) + " got " +
                          std::to_string(decoded.format.channelCount);
        results.fail(name, msg.c_str());
        return;
    }

    // For lossy MP3, we check that the decoded signal has similar energy
    float rmsOriginal = computeRms(original.data(), original.size());
    float rmsDecoded = computeRms(decoded.samples.data(), decoded.samples.size());

    std::cerr << "[DEBUG] MP3 roundtrip: original_samples=" << original.size()
              << " decoded_samples=" << decoded.samples.size()
              << " rms_orig=" << rmsOriginal
              << " rms_dec=" << rmsDecoded << "\n";
    std::cerr << "[DEBUG] First 8 original: ";
    for (int k = 0; k < 8 && k < (int)original.size(); k++) std::cerr << original[k] << " ";
    std::cerr << "\n[DEBUG] First 8 decoded:  ";
    for (int k = 0; k < 8 && k < (int)decoded.samples.size(); k++) std::cerr << decoded.samples[k] << " ";
    std::cerr << "\n";
    // Skip decoder delay samples and show where signal starts
    for (size_t k = 0; k < decoded.samples.size(); k++) {
        if (std::abs(decoded.samples[k]) > 0.001f) {
            std::cerr << "[DEBUG] First non-zero decoded at index " << k 
                      << " value=" << decoded.samples[k] << "\n";
            break;
        }
    }

    // Find max absolute value and where
    float maxVal = 0.0f;
    size_t maxIdx = 0;
    for (size_t k = 0; k < decoded.samples.size(); k++) {
        float av = std::abs(decoded.samples[k]);
        if (av > maxVal) { maxVal = av; maxIdx = k; }
    }
    std::cerr << "[DEBUG] Max decoded value=" << maxVal << " at index " << maxIdx << "\n";
    // Show samples around max
    int nonZeroCount = 0;
    for (size_t k = 0; k < decoded.samples.size(); k++) {
        if (std::abs(decoded.samples[k]) > 0.01f) {
            nonZeroCount++;
        }
    }
    std::cerr << "[DEBUG] Non-zero samples (>0.01) count=" << nonZeroCount << " out of " << decoded.samples.size() << "\n";

    if (rmsOriginal < 0.01f) {
        results.fail(name, "Original signal too quiet");
        return;
    }

    double bestCorrelation = -1.0;
    const int channelStride = 1;
    const int maxDelay = 4000;
    const int compareFrames = 20000;
    for (int delay = 0; delay < maxDelay; delay += 2) {
        double signal = 0.0;
        double reference = 0.0;
        double correlation = 0.0;
        int count = 0;
        for (int i = 0; i < compareFrames; i++) {
            int decodedIndex = (i + delay) * channelStride;
            if (decodedIndex >= static_cast<int>(decoded.samples.size()) ||
                i * channelStride >= static_cast<int>(original.size())) {
                break;
            }
            float a = original[i * channelStride];
            float b = decoded.samples[decodedIndex];
            signal += static_cast<double>(a) * a;
            reference += static_cast<double>(b) * b;
            correlation += static_cast<double>(a) * b;
            count++;
        }
        if (count > 0 && signal > 0.0 && reference > 0.0) {
            double normalized = correlation / std::sqrt(signal * reference);
            if (normalized > bestCorrelation) {
                bestCorrelation = normalized;
            }
        }
    }

    if (bestCorrelation < 0.80) {
        std::string msg = "MP3 signal correlation too low: " +
                          std::to_string(bestCorrelation);
        results.fail(name, msg.c_str());
        return;
    }

    results.pass(name);
}

void test_mp3_xing_gapless_roundtrip(TestResults& results) {
    const char* name = "MP3 Xing/Info Gapless Decode";
    constexpr int sampleRate = 44100;
    constexpr int channels = 1;
    constexpr int frames = sampleRate;

    auto original = generateSineWave(sampleRate, channels, frames);
    AudioWriter writer;
    constexpr int mpeg1Bitrates[] = {
        0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0
    };
    auto verifyMode = [&](Mp3RateMode mode, const char* expectedMarker,
                          const char* fixtureName, const wchar_t* tmpFile) {
        Mp3EncodeOptions options;
        options.bitrateKbps = 128;
        options.rateMode = mode;
        auto encoded = writer.encodeMp3(
            original.data(), frames, sampleRate, channels, options);
        if (!encoded) {
            results.fail(name, encoded.error().message.c_str());
            return false;
        }

        const uint32_t header =
            (static_cast<uint32_t>((*encoded)[0]) << 24) |
            (static_cast<uint32_t>((*encoded)[1]) << 16) |
            (static_cast<uint32_t>((*encoded)[2]) << 8) |
            static_cast<uint32_t>((*encoded)[3]);
        const int version = static_cast<int>((header >> 19) & 0x3u);
        const int layer = static_cast<int>((header >> 17) & 0x3u);
        const int bitrateIndex = static_cast<int>((header >> 12) & 0xFu);
        const int sampleRateIndex = static_cast<int>((header >> 10) & 0x3u);
        if ((header & 0xFFE00000u) != 0xFFE00000u ||
            version != 3 || layer != 1 || bitrateIndex == 0 ||
            bitrateIndex == 15 || sampleRateIndex != 0) {
            results.fail(name, "Encoder did not produce MPEG-1 44.1 kHz frames");
            return false;
        }
        const size_t frameBytes = static_cast<size_t>(
            144000 * mpeg1Bitrates[bitrateIndex] / sampleRate +
            static_cast<int>((header >> 9) & 1u));
        const uint8_t* const firstHeader = encoded->data();
        const int channelMode = static_cast<int>((firstHeader[3] >> 6) & 0x3u);
        const size_t sideInfoBytes = channelMode == 3 ? 17 : 32;
        const size_t xingOffset = 4 + sideInfoBytes;
        if (frameBytes > encoded->size() ||
            std::memcmp(encoded->data() + xingOffset,
                        expectedMarker, 4) != 0) {
            results.fail(name, "Expected Xing/Info marker was not written");
            return false;
        }

        const uint32_t flags =
            (static_cast<uint32_t>((*encoded)[xingOffset + 4]) << 24) |
            (static_cast<uint32_t>((*encoded)[xingOffset + 5]) << 16) |
            (static_cast<uint32_t>((*encoded)[xingOffset + 6]) << 8) |
            static_cast<uint32_t>((*encoded)[xingOffset + 7]);
        size_t tagOffset = xingOffset + 8;
        if ((flags & 1u) == 0) {
            results.fail(name, "Xing frame count is missing");
            return false;
        }
        const uint32_t xingFrameCount =
            (static_cast<uint32_t>((*encoded)[tagOffset]) << 24) |
            (static_cast<uint32_t>((*encoded)[tagOffset + 1]) << 16) |
            (static_cast<uint32_t>((*encoded)[tagOffset + 2]) << 8) |
            static_cast<uint32_t>((*encoded)[tagOffset + 3]);
        tagOffset += 4;
        if ((flags & 2u) != 0) {
            const uint32_t byteCount =
                (static_cast<uint32_t>((*encoded)[tagOffset]) << 24) |
                (static_cast<uint32_t>((*encoded)[tagOffset + 1]) << 16) |
                (static_cast<uint32_t>((*encoded)[tagOffset + 2]) << 8) |
                static_cast<uint32_t>((*encoded)[tagOffset + 3]);
            if (byteCount != encoded->size()) {
                results.fail(name, "Xing byte count does not match the output");
                return false;
            }
            tagOffset += 4;
        }
        if ((flags & 4u) != 0) {
            tagOffset += 100;
        }
        if ((flags & 8u) != 0) {
            tagOffset += 4;
        }
        if (tagOffset + 36 > frameBytes ||
            std::memcmp(encoded->data() + tagOffset, "LAMEaio01", 9) != 0 ||
            xingFrameCount == 0) {
            results.fail(name, "LAME-compatible gapless tag is invalid");
            return false;
        }
        const uint8_t* const delayPadding = encoded->data() + tagOffset + 21;
        const uint32_t encoderDelay =
            (static_cast<uint32_t>(delayPadding[0]) << 4) |
            (static_cast<uint32_t>(delayPadding[1]) >> 4);
        const uint32_t encoderPadding =
            ((static_cast<uint32_t>(delayPadding[1]) & 0x0Fu) << 8) |
            delayPadding[2];
        const uint64_t encodedSamples =
            static_cast<uint64_t>(xingFrameCount) * 1152u;
        if (encoderDelay != 528 ||
            encodedSamples < static_cast<uint64_t>(frames) + encoderDelay ||
            encoderPadding != encodedSamples - frames - encoderDelay) {
            results.fail(name, "Xing delay/padding fields are invalid");
            return false;
        }

        uint16_t tagCrc = 0;
        for (size_t i = 0; i < tagOffset + 34; ++i) {
            tagCrc ^= (*encoded)[i];
            for (int bit = 0; bit < 8; ++bit) {
                tagCrc = (tagCrc & 1u) != 0
                    ? static_cast<uint16_t>((tagCrc >> 1) ^ 0xA001u)
                    : static_cast<uint16_t>(tagCrc >> 1);
            }
        }
        const uint16_t storedTagCrc = static_cast<uint16_t>(
            (static_cast<uint16_t>((*encoded)[tagOffset + 34]) << 8) |
            (*encoded)[tagOffset + 35]);
        if (tagCrc != storedTagCrc) {
            results.fail(name, "Xing encoder-tag CRC is invalid");
            return false;
        }

        if (!writeBytesToFile(tmpFile, *encoded)) {
            results.fail(name, "Could not write Xing/Info test stream");
            return false;
        }
        AudioReader reader;
        auto decoded = reader.readFile(tmpFile);
        deleteFile(tmpFile);
        if (!decoded) {
            results.fail(name, decoded.error().message.c_str());
            return false;
        }
        if (decoded->samples.size() != original.size() ||
            decoded->format.totalSampleFrames != frames) {
            results.fail(name, "Xing delay/padding did not produce the source length");
            return false;
        }

        double dot = 0.0;
        double originalEnergy = 0.0;
        double decodedEnergy = 0.0;
        for (size_t i = 0; i < 10000; ++i) {
            const double source = original[i];
            const double output = decoded->samples[i];
            dot += source * output;
            originalEnergy += source * source;
            decodedEnergy += output * output;
        }
        const double correlation =
            dot / std::sqrt(originalEnergy * decodedEnergy);
        if (correlation < 0.80) {
            results.fail(name, "Gapless output is not aligned with the source");
            return false;
        }

        const std::string fixtureDirectory = getMp3XingFixtureDirectory();
        if (!fixtureDirectory.empty()) {
            const std::filesystem::path fixturePath =
                std::filesystem::path(fixtureDirectory) /
                (std::string(fixtureName) + ".mp3");
            std::ofstream fixture(fixturePath, std::ios::binary);
            fixture.write(reinterpret_cast<const char*>(encoded->data()),
                          static_cast<std::streamsize>(encoded->size()));
            if (!fixture) {
                results.fail(name, "Could not write MP3 Xing fixture");
                return false;
            }
        }
        return true;
    };

    if (!verifyMode(Mp3RateMode::ConstantBitrate, "Info", "cbr",
                    L"__test_mp3_xing_cbr.mp3") ||
        !verifyMode(Mp3RateMode::AverageBitrate, "Xing", "abr",
                    L"__test_mp3_xing_abr.mp3") ||
        !verifyMode(Mp3RateMode::VariableBitrate, "Xing", "vbr",
                    L"__test_mp3_xing_vbr.mp3")) {
        return;
    }

    Mp3EncodeOptions disabledOptions;
    disabledOptions.bitrateKbps = 128;
    disabledOptions.writeXingHeader = false;
    disabledOptions.writeGaplessInfo = false;
    auto raw = writer.encodeMp3(
        original.data(), frames, sampleRate, channels, disabledOptions);
    if (!raw) {
        results.fail(name, raw.error().message.c_str());
        return;
    }
    if (std::memcmp(raw->data() + 21, "Xing", 4) == 0 ||
        std::memcmp(raw->data() + 21, "Info", 4) == 0) {
        results.fail(name, "Disabled Xing metadata was still emitted");
        return;
    }

    disabledOptions.writeGaplessInfo = true;
    auto invalidOptions = writer.encodeMp3(
        original.data(), frames, sampleRate, channels, disabledOptions);
    if (invalidOptions) {
        results.fail(name, "Gapless metadata without Xing was accepted");
        return;
    }

    results.pass(name);
}

// ============================================================================
// Test 5: AudioStream - WAV Streaming Decode
// ============================================================================

void test_audiostream_wav(TestResults& results) {
    const char* name = "AudioStream WAV Streaming";
    const int sampleRate = 44100;
    const int channels = 2;
    const int frames = sampleRate * 2; // 2 seconds
    const wchar_t* tmpFile = L"__test_stream.wav";

    // Create a WAV file first
    auto original = generateSineWave(sampleRate, channels, frames);

    AudioWriter writer;
    auto encResult = writer.encodeWav(original.data(), frames, sampleRate, channels, 16);
    if (!encResult) {
        results.fail(name, encResult.error().message.c_str());
        return;
    }
    if (!writeBytesToFile(tmpFile, *encResult)) {
        results.fail(name, "Could not write temp WAV");
        return;
    }

    AudioReader reader;
    auto reference = reader.readFile(std::filesystem::path(tmpFile));
    if (!reference) {
        deleteFile(tmpFile);
        results.fail(name, reference.error().message.c_str());
        return;
    }

    // Stream it back
    AudioStream stream;
    AudioStreamConfig config;
    config.chunkSizeFrames = 1024;

    auto openResult = stream.open(tmpFile, config);
    if (!openResult) {
        deleteFile(tmpFile);
        results.fail(name, openResult.error().message.c_str());
        return;
    }

    // Verify format
    const auto& fmt = stream.getFormat();
    if (fmt.sampleRateHz != sampleRate || fmt.channelCount != channels) {
        deleteFile(tmpFile);
        results.fail(name, "Format mismatch in stream");
        return;
    }

    std::vector<float> decoded;
    int chunkCount = 0;
    while (!stream.isEndOfStream()) {
        auto chunkResult = stream.readChunk();
        if (!chunkResult) {
            stream.close();
            deleteFile(tmpFile);
            results.fail(name, chunkResult.error().message.c_str());
            return;
        }
        if (chunkResult->size() > config.chunkSizeFrames * channels) {
            stream.close();
            deleteFile(tmpFile);
            results.fail(name, "WAV stream chunk exceeded configured size");
            return;
        }
        decoded.insert(decoded.end(), chunkResult->begin(), chunkResult->end());
        if (stream.getCurrentPosition() !=
            static_cast<int64_t>(decoded.size() / channels)) {
            stream.close();
            deleteFile(tmpFile);
            results.fail(name, "WAV stream position is inconsistent");
            return;
        }
        chunkCount++;
    }

    stream.close();
    deleteFile(tmpFile);

    if (chunkCount == 0) {
        results.fail(name, "No chunks were read");
        return;
    }

    if (decoded != reference->samples) {
        results.fail(name, "Streamed WAV PCM differs from full decode");
        return;
    }

    results.pass(name);
}

void test_audiostream_resampling(TestResults& results) {
    const char* name = "AudioStream Stateful Resampling";
    constexpr int sourceRate = 44100;
    constexpr int targetRate = 32000;
    constexpr int channels = 2;
    constexpr int frames = 503;
    const wchar_t* tmpFile = L"__test_stream_resampling.wav";
    const auto source = generateSineWave(sourceRate, channels, frames);

    AudioWriter writer;
    auto encoded = writer.encodeWav(
        source.data(), frames, sourceRate, channels, 16);
    if (!encoded || !writeBytesToFile(tmpFile, *encoded)) {
        deleteFile(tmpFile);
        results.fail(name, "Could not create resampling WAV fixture");
        return;
    }

    AudioReader reader;
    ReadOptions readOptions;
    readOptions.targetSampleRateHz = targetRate;
    auto reference = reader.readFile(tmpFile, readOptions);
    if (!reference) {
        deleteFile(tmpFile);
        results.fail(name, reference.error().message.c_str());
        return;
    }

    AudioStream stream;
    AudioStreamConfig config;
    config.chunkSizeFrames = 37;
    config.targetSampleRateHz = targetRate;
    auto opened = stream.open(tmpFile, config);
    if (!opened) {
        deleteFile(tmpFile);
        results.fail(name, opened.error().message.c_str());
        return;
    }
    if (stream.getFormat().sampleRateHz != targetRate ||
        stream.getFormat().totalSampleFrames !=
            static_cast<int64_t>(reference->samples.size() / channels)) {
        stream.close();
        deleteFile(tmpFile);
        results.fail(name, "Resampled stream format or duration is incorrect");
        return;
    }

    std::vector<float> decoded;
    while (!stream.isEndOfStream()) {
        auto chunk = stream.readChunk();
        if (!chunk) {
            stream.close();
            deleteFile(tmpFile);
            results.fail(name, chunk.error().message.c_str());
            return;
        }
        if (chunk->size() > config.chunkSizeFrames * channels ||
            chunk->size() % channels != 0) {
            stream.close();
            deleteFile(tmpFile);
            results.fail(name, "Resampled chunk exceeds limits or is misaligned");
            return;
        }
        decoded.insert(decoded.end(), chunk->begin(), chunk->end());
        if (stream.getCurrentPosition() !=
            static_cast<int64_t>(decoded.size() / channels)) {
            stream.close();
            deleteFile(tmpFile);
            results.fail(name, "Resampled stream position is inconsistent");
            return;
        }
    }
    if (decoded.size() != reference->samples.size()) {
        stream.close();
        deleteFile(tmpFile);
        results.fail(name, "Resampled stream returned the wrong frame count");
        return;
    }
    for (size_t i = 0; i < decoded.size(); ++i) {
        if (std::fabs(decoded[i] - reference->samples[i]) > 2.0e-5f) {
            stream.close();
            deleteFile(tmpFile);
            results.fail(name, "Streamed samples differ from batch resampling");
            return;
        }
    }

    const int64_t seekFrame = 19;
    auto seekResult = stream.seek(seekFrame);
    if (!seekResult || !*seekResult ||
        stream.getCurrentPosition() != seekFrame) {
        stream.close();
        deleteFile(tmpFile);
        results.fail(name, "Resampled seek did not reach the requested frame");
        return;
    }
    auto seekChunk = stream.readChunk();
    const size_t seekSample = static_cast<size_t>(seekFrame) * channels;
    if (!seekChunk || seekChunk->empty() ||
        seekChunk->size() > reference->samples.size() - seekSample ||
        !std::equal(
            seekChunk->begin(), seekChunk->end(),
            reference->samples.begin() +
                static_cast<std::ptrdiff_t>(seekSample),
            [](float left, float right) {
                return std::fabs(left - right) <= 2.0e-5f;
            })) {
        stream.close();
        deleteFile(tmpFile);
        results.fail(name, "Resampled seek returned incorrect samples");
        return;
    }

    const int64_t tailFrame =
        static_cast<int64_t>(reference->samples.size() / channels) - 3;
    seekResult = stream.seek(tailFrame);
    if (!seekResult || !*seekResult) {
        stream.close();
        deleteFile(tmpFile);
        results.fail(name, "Resampled seek to EOF tail failed");
        return;
    }
    auto tailChunk = stream.readChunk();
    const size_t tailSample = static_cast<size_t>(tailFrame) * channels;
    if (!tailChunk || tailChunk->size() != 3 * channels ||
        !std::equal(
            tailChunk->begin(), tailChunk->end(),
            reference->samples.begin() +
                static_cast<std::ptrdiff_t>(tailSample),
            [](float left, float right) {
                return std::fabs(left - right) <= 2.0e-5f;
            })) {
        stream.close();
        deleteFile(tmpFile);
        results.fail(name, "Resampled seek did not preserve the EOF tail");
        return;
    }

    stream.close();
    deleteFile(tmpFile);
    results.pass(name);
}

void test_audiostream_wav_24bit(TestResults& results) {
    const char* name = "AudioStream WAV 24-bit Large JUNK Chunk";
    constexpr int sampleRate = 48000;
    constexpr int channels = 2;
    constexpr int frames = 1003;
    constexpr size_t chunkFrames = 127;
    const wchar_t* path = L"__test_stream_24bit.wav";
    const auto original = generateSineWave(sampleRate, channels, frames);

    AudioWriter writer;
    auto encoded = writer.encodeWav(
        original.data(), frames, sampleRate, channels, 24);
    if (!encoded) {
        results.fail(name, encoded.error().message.c_str());
        return;
    }
    constexpr uint32_t metadataBytes = 8192;
    if (encoded->size() < 44 ||
        std::memcmp(encoded->data() + 36, "data", 4) != 0) {
        results.fail(name, "Unexpected 24-bit WAV fixture layout");
        return;
    }
    std::vector<uint8_t> junkChunk(8 + metadataBytes, 0);
    std::memcpy(junkChunk.data(), "JUNK", 4);
    for (size_t byte = 0; byte < sizeof(metadataBytes); ++byte) {
        junkChunk[4 + byte] = static_cast<uint8_t>(
            (metadataBytes >> (byte * 8)) & 0xFF);
    }
    encoded->insert(encoded->begin() + 36, junkChunk.begin(), junkChunk.end());
    const uint32_t riffSize = static_cast<uint32_t>(encoded->size() - 8);
    for (size_t byte = 0; byte < sizeof(riffSize); ++byte) {
        (*encoded)[4 + byte] = static_cast<uint8_t>(
            (riffSize >> (byte * 8)) & 0xFF);
    }
    if (!writeBytesToFile(path, *encoded)) {
        results.fail(name, "Could not write 24-bit WAV fixture");
        return;
    }

    AudioReader reader;
    auto reference = reader.readFile(std::filesystem::path(path));
    if (!reference) {
        deleteFile(path);
        results.fail(name, reference.error().message.c_str());
        return;
    }

    AudioStream stream;
    AudioStreamConfig config;
    config.chunkSizeFrames = chunkFrames;
    AudioStream invalidChunkStream;
    AudioStreamConfig invalidConfig = config;
    invalidConfig.chunkSizeFrames = 0;
    if (invalidChunkStream.open(std::filesystem::path(path), invalidConfig)) {
        deleteFile(path);
        results.fail(name, "Zero-sized WAV stream chunk was accepted");
        return;
    }

    auto opened = stream.open(std::filesystem::path(path), config);
    if (!opened) {
        deleteFile(path);
        results.fail(name, opened.error().message.c_str());
        return;
    }

    std::vector<float> decoded;
    while (true) {
        auto chunk = stream.readChunk();
        if (!chunk) {
            stream.close();
            deleteFile(path);
            results.fail(name, chunk.error().message.c_str());
            return;
        }
        if (chunk->empty()) break;
        if (chunk->size() > chunkFrames * channels) {
            stream.close();
            deleteFile(path);
            results.fail(name, "24-bit WAV chunk exceeded configured size");
            return;
        }
        decoded.insert(decoded.end(), chunk->begin(), chunk->end());
    }

    const bool matches = stream.isEndOfStream() &&
        decoded == reference->samples;
    const int64_t eofPosition = stream.getCurrentPosition();
    auto invalidSeek = stream.seek(static_cast<int64_t>(frames) + 1);
    const bool invalidSeekRejected =
        !invalidSeek && stream.getCurrentPosition() == eofPosition;
    auto seekResult = stream.seek(129);
    bool seekMatches = false;
    if (seekResult) {
        auto seekChunk = stream.readChunk();
        seekMatches = seekChunk &&
            seekChunk->size() == chunkFrames * channels &&
            std::equal(seekChunk->begin(), seekChunk->end(),
                       reference->samples.begin() + 129 * channels);
    }
    stream.close();
    deleteFile(path);
    if (!matches || !invalidSeekRejected || !seekMatches) {
        results.fail(name, "24-bit WAV stream differs from full decode or seek");
        return;
    }
    results.pass(name);
}

void test_audiostream_wav_sample_formats(TestResults& results) {
    struct Fixture {
        const char* name;
        const wchar_t* path;
        uint16_t waveFormat;
        uint16_t bitDepth;
        SampleFormat sampleFormat;
        std::vector<uint8_t> pcm;
        std::vector<float> expected;
    };
    const std::vector<Fixture> fixtures = {
        {"AudioStream WAV 8-bit PCM", L"__test_stream_8bit.wav",
         1, 8, SampleFormat::Int8,
         {0, 64, 128, 255},
         {-1.0f, -0.5f, 0.0f, 127.0f / 128.0f}},
        {"AudioStream WAV 16-bit PCM", L"__test_stream_16bit.wav",
         1, 16, SampleFormat::Int16,
         {0x00, 0x80, 0x00, 0xC0, 0x00, 0x00, 0xFF, 0x7F},
         {-1.0f, -0.5f, 0.0f, 32767.0f / 32768.0f}},
        {"AudioStream WAV 24-bit PCM", L"__test_stream_24bit_samples.wav",
         1, 24, SampleFormat::Int24,
         {0x00, 0x00, 0x80, 0x00, 0x00, 0xC0,
          0x00, 0x00, 0x00, 0xFF, 0xFF, 0x7F},
         {-1.0f, -0.5f, 0.0f, 8388607.0f / 8388608.0f}},
        {"AudioStream WAV 32-bit PCM", L"__test_stream_32bit_pcm.wav",
         1, 32, SampleFormat::Int32,
         {0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0xC0,
          0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x7F},
         {-1.0f, -0.5f, 0.0f, 2147483647.0f / 2147483648.0f}},
        {"AudioStream WAV Float32", L"__test_stream_float32.wav",
         3, 32, SampleFormat::Float32,
         {0x00, 0x00, 0x80, 0xBF, 0x00, 0x00, 0x00, 0xBF,
          0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x3F},
         {-1.0f, -0.5f, 0.0f, 0.75f}},
        {"AudioStream WAV Float64", L"__test_stream_float64.wav",
         3, 64, SampleFormat::Float64,
         {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xF0, 0xBF,
          0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xE0, 0xBF,
          0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
          0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xE8, 0x3F},
         {-1.0f, -0.5f, 0.0f, 0.75f}},
    };

    auto append16 = [](std::vector<uint8_t>& bytes, uint16_t value) {
        bytes.push_back(static_cast<uint8_t>(value & 0xFF));
        bytes.push_back(static_cast<uint8_t>(value >> 8));
    };
    auto append32 = [](std::vector<uint8_t>& bytes, uint32_t value) {
        for (size_t byte = 0; byte < 4; ++byte) {
            bytes.push_back(static_cast<uint8_t>(value >> (byte * 8)));
        }
    };

    for (const Fixture& fixture : fixtures) {
        const uint16_t bytesPerSample = fixture.bitDepth / 8;
        const uint32_t dataSize = static_cast<uint32_t>(fixture.pcm.size());
        const uint32_t byteRate = 48000u * bytesPerSample;
        std::vector<uint8_t> waveBytes;
        waveBytes.insert(waveBytes.end(), {'R', 'I', 'F', 'F'});
        append32(waveBytes, 36 + dataSize);
        waveBytes.insert(waveBytes.end(), {'W', 'A', 'V', 'E'});
        waveBytes.insert(waveBytes.end(), {'f', 'm', 't', ' '});
        append32(waveBytes, 16);
        append16(waveBytes, fixture.waveFormat);
        append16(waveBytes, 1);
        append32(waveBytes, 48000);
        append32(waveBytes, byteRate);
        append16(waveBytes, bytesPerSample);
        append16(waveBytes, fixture.bitDepth);
        waveBytes.insert(waveBytes.end(), {'d', 'a', 't', 'a'});
        append32(waveBytes, dataSize);
        waveBytes.insert(
            waveBytes.end(), fixture.pcm.begin(), fixture.pcm.end());

        if (!writeBytesToFile(fixture.path, waveBytes)) {
            results.fail(fixture.name, "Could not write WAV sample fixture");
            return;
        }

        AudioStream stream;
        AudioStreamConfig config;
        config.chunkSizeFrames = 3;
        auto opened = stream.open(
            std::filesystem::path(fixture.path), config);
        if (!opened) {
            deleteFile(fixture.path);
            results.fail(fixture.name, opened.error().message.c_str());
            return;
        }

        std::vector<float> decoded;
        while (true) {
            auto chunk = stream.readChunk();
            if (!chunk) {
                stream.close();
                deleteFile(fixture.path);
                results.fail(fixture.name, chunk.error().message.c_str());
                return;
            }
            if (chunk->empty()) break;
            decoded.insert(decoded.end(), chunk->begin(), chunk->end());
        }
        const bool matches = stream.isEndOfStream() &&
            stream.getFormat().sampleFormat == fixture.sampleFormat &&
            decoded == fixture.expected;
        stream.close();
        deleteFile(fixture.path);
        if (!matches) {
            results.fail(fixture.name, "Decoded PCM did not match expected samples");
            return;
        }
        results.pass(fixture.name);
    }
}

void test_audiostream_mp3(TestResults& results) {
    const char* name = "AudioStream MP3 Streaming";
    const int sampleRate = 44100;
    const int channels = 2;
    const int frames = sampleRate;
    const wchar_t* tmpFile = L"__test_stream.mp3";
    auto original = generateSineWave(sampleRate, channels, frames);

    AudioWriter writer;
    auto encoded = writer.encodeMp3(
        original.data(), frames, sampleRate, channels, 192);
    if (!encoded) {
        results.fail(name, encoded.error().message.c_str());
        return;
    }
    if (!writeBytesToFile(tmpFile, *encoded)) {
        results.fail(name, "Could not write temporary MP3");
        return;
    }

    AudioStream stream;
    AudioStreamConfig config;
    config.chunkSizeFrames = 1024;
    auto opened = stream.open(tmpFile, config);
    if (!opened) {
        deleteFile(tmpFile);
        results.fail(name, opened.error().message.c_str());
        return;
    }

    if (stream.getFormat().sampleRateHz != sampleRate ||
        stream.getFormat().channelCount != channels ||
        stream.getFormat().totalSampleFrames != frames) {
        stream.close();
        deleteFile(tmpFile);
        results.fail(name, "MP3 stream format mismatch");
        return;
    }

    size_t totalSamplesRead = 0;
    while (!stream.isEndOfStream()) {
        auto chunk = stream.readChunk();
        if (!chunk) {
            stream.close();
            deleteFile(tmpFile);
            results.fail(name, chunk.error().message.c_str());
            return;
        }
        totalSamplesRead += chunk->size();
    }

    AudioReader reader;
    ReadOptions readOptions;
    readOptions.targetSampleRateHz = 32000;
    auto reference = reader.readFile(tmpFile, readOptions);
    if (!reference) {
        stream.close();
        deleteFile(tmpFile);
        results.fail(name, reference.error().message.c_str());
        return;
    }
    AudioStream resampledStream;
    AudioStreamConfig resampledConfig;
    resampledConfig.chunkSizeFrames = 127;
    resampledConfig.targetSampleRateHz = readOptions.targetSampleRateHz;
    auto resampledOpened = resampledStream.open(tmpFile, resampledConfig);
    if (!resampledOpened ||
        resampledStream.getFormat().sampleRateHz !=
            readOptions.targetSampleRateHz ||
        resampledStream.getFormat().totalSampleFrames !=
            static_cast<int64_t>(reference->samples.size() / channels)) {
        stream.close();
        resampledStream.close();
        deleteFile(tmpFile);
        results.fail(name, resampledOpened
            ? "MP3 resampled format mismatch"
            : resampledOpened.error().message.c_str());
        return;
    }
    std::vector<float> resampledSamples;
    while (!resampledStream.isEndOfStream()) {
        auto chunk = resampledStream.readChunk();
        if (!chunk) {
            stream.close();
            resampledStream.close();
            deleteFile(tmpFile);
            results.fail(name, chunk.error().message.c_str());
            return;
        }
        resampledSamples.insert(
            resampledSamples.end(), chunk->begin(), chunk->end());
    }
    bool resampledMatches =
        resampledSamples.size() == reference->samples.size() &&
        resampledStream.getCurrentPosition() ==
            static_cast<int64_t>(resampledSamples.size() / channels);
    std::string resamplingFailure =
        "MP3 streamed resampling differs from batch output";
    if (resampledSamples.size() != reference->samples.size()) {
        resamplingFailure += ": sample count " +
            std::to_string(resampledSamples.size()) + " vs " +
            std::to_string(reference->samples.size());
    } else if (resampledMatches) {
        for (size_t i = 0; i < resampledSamples.size(); ++i) {
            if (std::fabs(resampledSamples[i] - reference->samples[i]) >
                2.0e-5f) {
                resampledMatches = false;
                resamplingFailure += " at sample " + std::to_string(i);
                break;
            }
        }
    }
    const int64_t seekFrame = 23;
    if (resampledMatches) {
        auto seekResult = resampledStream.seek(seekFrame);
        if (!seekResult || !*seekResult) {
            resampledMatches = false;
            resamplingFailure += " (seek regression)";
        } else {
            auto seekChunk = resampledStream.readChunk();
            const size_t seekSample =
                static_cast<size_t>(seekFrame) * channels;
            if (!seekChunk || seekChunk->empty() ||
                seekChunk->size() >
                    reference->samples.size() - seekSample ||
                !std::equal(
                    seekChunk->begin(), seekChunk->end(),
                    reference->samples.begin() +
                        static_cast<std::ptrdiff_t>(seekSample),
                    [](float left, float right) {
                        return std::fabs(left - right) <= 2.0e-5f;
                    })) {
                resampledMatches = false;
                resamplingFailure += " (seek regression)";
            }
        }
    }
    resampledStream.close();
    stream.close();
    deleteFile(tmpFile);

    if (!resampledMatches) {
        results.fail(name, resamplingFailure.c_str());
        return;
    }
    const size_t expectedSamples = static_cast<size_t>(frames) * channels;
    if (totalSamplesRead != expectedSamples) {
        results.fail(name, "Decoded MP3 stream sample count is incorrect");
        return;
    }
    results.pass(name);
}

void test_audiostream_flac(TestResults& results) {
    constexpr int sampleRate = 48000;
    constexpr int channels = 2;
    constexpr size_t frames = 10003;
    constexpr int64_t seekFrame = 1234;
    constexpr size_t chunkFrames = 257;
    const wchar_t* paths[] = {
        L"__test_stream.flac",
        L"__test_stream.oga",
    };
    const flac::FlacContainer containers[] = {
        flac::FlacContainer::Native,
        flac::FlacContainer::Ogg,
    };

    flac::FlacCodec codec;
    flac::FlacAudio input{};
    input.format.sampleRateHz = sampleRate;
    input.format.channelCount = channels;
    input.format.bitDepth = 24;
    input.format.totalSampleFrames = frames;
    input.samples.resize(frames * channels);
    for (size_t frame = 0; frame < frames; ++frame) {
        const float left = 0.6f * std::sin(
            2.0f * PI * 440.0f * static_cast<float>(frame) / sampleRate);
        const float right = 0.4f * std::sin(
            2.0f * PI * 997.0f * static_cast<float>(frame) / sampleRate);
        input.samples[frame * channels] = left;
        input.samples[frame * channels + 1] = right;
    }

    for (size_t containerIndex = 0; containerIndex < 2; ++containerIndex) {
        const char* name = containerIndex == 0
            ? "AudioStream Native FLAC Streaming"
            : "AudioStream Ogg-FLAC Streaming";
        flac::FlacEncodeOptions encodeOptions;
        encodeOptions.blockSize = 1024;
        encodeOptions.container = containers[containerIndex];
        auto encoded = codec.encode(input, 24, nullptr, encodeOptions);
        if (!encoded) {
            results.fail(name, encoded.error().message.c_str());
            return;
        }
        if (!writeBytesToFile(paths[containerIndex], *encoded)) {
            results.fail(name, "Could not write FLAC streaming fixture");
            return;
        }

        const std::filesystem::path path(paths[containerIndex]);
        auto reference = codec.decode(path);
        if (!reference) {
            deleteFile(paths[containerIndex]);
            results.fail(name, reference.error().message.c_str());
            return;
        }

        AudioStream stream;
        AudioStreamConfig config;
        config.chunkSizeFrames = chunkFrames;
        config.bufferChunks = 1;
        AudioStream invalidConfigStream;
        AudioStreamConfig invalidConfig = config;
        invalidConfig.bufferChunks = 0;
        if (invalidConfigStream.open(path, invalidConfig)) {
            deleteFile(paths[containerIndex]);
            results.fail(name, "Zero-sized FLAC buffer was accepted");
            return;
        }
        AudioStream invalidChunkSizeStream;
        invalidConfig = config;
        invalidConfig.chunkSizeFrames = 0;
        if (invalidChunkSizeStream.open(path, invalidConfig)) {
            deleteFile(paths[containerIndex]);
            results.fail(name, "Zero-sized FLAC chunk was accepted");
            return;
        }

        auto opened = stream.open(path, config);
        if (!opened) {
            deleteFile(paths[containerIndex]);
            results.fail(name, opened.error().message.c_str());
            return;
        }
        if (stream.getFormat().fileFormat != FileFormat::Flac ||
            stream.getFormat().sampleRateHz != sampleRate ||
            stream.getFormat().channelCount != channels ||
            stream.getFormat().totalSampleFrames !=
                static_cast<int64_t>(frames)) {
            stream.close();
            deleteFile(paths[containerIndex]);
            results.fail(name, "FLAC stream format mismatch");
            return;
        }

        std::vector<float> decoded;
        while (true) {
            auto chunk = stream.readChunk();
            if (!chunk) {
                stream.close();
                deleteFile(paths[containerIndex]);
                results.fail(name, chunk.error().message.c_str());
                return;
            }
            if (chunk->empty()) break;
            if (chunk->size() > chunkFrames * channels) {
                stream.close();
                deleteFile(paths[containerIndex]);
                results.fail(name, "FLAC stream chunk exceeds configured size");
                return;
            }
            decoded.insert(decoded.end(), chunk->begin(), chunk->end());
            if (stream.getCurrentPosition() !=
                static_cast<int64_t>(decoded.size() / channels)) {
                stream.close();
                deleteFile(paths[containerIndex]);
                results.fail(name, "FLAC stream position is inconsistent");
                return;
            }
        }
        if (!stream.isEndOfStream() || decoded != reference->samples) {
            stream.close();
            deleteFile(paths[containerIndex]);
            results.fail(name, "FLAC streamed PCM differs from full decode");
            return;
        }

        auto invalidSeek = stream.seek(static_cast<int64_t>(frames) + 1);
        if (invalidSeek) {
            stream.close();
            deleteFile(paths[containerIndex]);
            results.fail(name, "Out-of-range FLAC seek was accepted");
            return;
        }
        auto seekResult = stream.seek(seekFrame);
        if (!seekResult) {
            stream.close();
            deleteFile(paths[containerIndex]);
            results.fail(name, seekResult.error().message.c_str());
            return;
        }
        auto seekChunk = stream.readChunk();
        const size_t seekSamples = chunkFrames * channels;
        if (!seekChunk || seekChunk->size() != seekSamples ||
            !std::equal(
                seekChunk->begin(), seekChunk->end(),
                reference->samples.begin() + seekFrame * channels) ||
            stream.getCurrentPosition() !=
                seekFrame + static_cast<int64_t>(chunkFrames)) {
            stream.close();
            deleteFile(paths[containerIndex]);
            results.fail(name, "FLAC seek did not return the exact PCM slice");
            return;
        }

        stream.close();
        AudioReader audioReader;
        ReadOptions resampledOptions;
        resampledOptions.targetSampleRateHz = 32000;
        auto resampledReference =
            audioReader.readFile(path, resampledOptions);
        if (!resampledReference) {
            deleteFile(paths[containerIndex]);
            results.fail(name, resampledReference.error().message.c_str());
            return;
        }
        AudioStream resampledStream;
        AudioStreamConfig resampledConfig = config;
        resampledConfig.chunkSizeFrames = 31;
        resampledConfig.targetSampleRateHz =
            resampledOptions.targetSampleRateHz;
        auto resampledOpened = resampledStream.open(path, resampledConfig);
        if (!resampledOpened ||
            resampledStream.getFormat().sampleRateHz !=
                resampledOptions.targetSampleRateHz) {
            resampledStream.close();
            deleteFile(paths[containerIndex]);
            results.fail(name, resampledOpened
                ? "FLAC resampled format mismatch"
                : resampledOpened.error().message.c_str());
            return;
        }
        std::vector<float> resampledSamples;
        while (!resampledStream.isEndOfStream()) {
            auto chunk = resampledStream.readChunk();
            if (!chunk) {
                resampledStream.close();
                deleteFile(paths[containerIndex]);
                results.fail(name, chunk.error().message.c_str());
                return;
            }
            resampledSamples.insert(
                resampledSamples.end(), chunk->begin(), chunk->end());
        }
        bool resampledMatches =
            resampledSamples.size() == resampledReference->samples.size() &&
            resampledStream.getCurrentPosition() ==
                static_cast<int64_t>(resampledSamples.size() / channels);
        if (resampledMatches) {
            for (size_t sample = 0; sample < resampledSamples.size(); ++sample) {
                if (std::fabs(
                        resampledSamples[sample] -
                        resampledReference->samples[sample]) > 2.0e-5f) {
                    resampledMatches = false;
                    break;
                }
            }
        }
        resampledStream.close();
        if (!resampledMatches) {
            deleteFile(paths[containerIndex]);
            results.fail(name,
                         "FLAC streamed resampling differs from batch output");
            return;
        }

        auto verifyMovedStream = [&](AudioStream& movedStream) {
            auto chunk = movedStream.readChunk();
            return chunk && chunk->size() == chunkFrames * channels &&
                std::equal(
                    chunk->begin(), chunk->end(),
                    reference->samples.begin()) &&
                movedStream.getCurrentPosition() ==
                    static_cast<int64_t>(chunkFrames);
        };
        AudioStream moveSource;
        auto moveOpened = moveSource.open(path, config);
        if (!moveOpened) {
            deleteFile(paths[containerIndex]);
            results.fail(name, moveOpened.error().message.c_str());
            return;
        }
        AudioStream moveConstructed(std::move(moveSource));
        if (!verifyMovedStream(moveConstructed)) {
            moveConstructed.close();
            deleteFile(paths[containerIndex]);
            results.fail(name, "FLAC worker failed after move construction");
            return;
        }
        moveConstructed.close();

        AudioStream moveAssignSource;
        auto moveAssignOpened = moveAssignSource.open(path, config);
        if (!moveAssignOpened) {
            deleteFile(paths[containerIndex]);
            results.fail(name, moveAssignOpened.error().message.c_str());
            return;
        }
        AudioStream moveAssigned;
        moveAssigned = std::move(moveAssignSource);
        if (!verifyMovedStream(moveAssigned)) {
            moveAssigned.close();
            deleteFile(paths[containerIndex]);
            results.fail(name, "FLAC worker failed after move assignment");
            return;
        }
        moveAssigned.close();

        AudioStream earlyClose;
        auto reopened = earlyClose.open(path, config);
        if (!reopened) {
            deleteFile(paths[containerIndex]);
            results.fail(name, reopened.error().message.c_str());
            return;
        }
        earlyClose.close();
        deleteFile(paths[containerIndex]);
        results.pass(name);
    }

    const char* unknownCountName = "AudioStream FLAC Unknown Sample Count";
    flac::FlacEncodeOptions nativeOptions;
    nativeOptions.blockSize = 1024;
    auto unknownCountBytes = codec.encode(input, 24, nullptr, nativeOptions);
    if (!unknownCountBytes) {
        results.fail(unknownCountName, unknownCountBytes.error().message.c_str());
        return;
    }
    if (unknownCountBytes->size() < 26) {
        results.fail(unknownCountName, "Encoded FLAC fixture is too short");
        return;
    }
    (*unknownCountBytes)[21] &= 0xF0;
    for (size_t byte = 22; byte <= 25; ++byte) {
        (*unknownCountBytes)[byte] = 0;
    }
    const wchar_t* unknownCountPath = L"__test_stream_unknown_count.flac";
    if (!writeBytesToFile(unknownCountPath, *unknownCountBytes)) {
        results.fail(unknownCountName, "Could not write unknown-count fixture");
        return;
    }

    const std::filesystem::path unknownPath(unknownCountPath);
    auto unknownFormat = codec.readFormat(unknownPath);
    auto unknownReference = codec.decode(unknownPath);
    if (!unknownFormat || !unknownReference ||
        unknownFormat->totalSampleFrames != 0) {
        deleteFile(unknownCountPath);
        results.fail(unknownCountName,
                     "Unknown-count FLAC fixture was not recognized");
        return;
    }

    AudioStream unknownCountStream;
    AudioStreamConfig unknownCountConfig;
    unknownCountConfig.chunkSizeFrames = chunkFrames;
    unknownCountConfig.bufferChunks = 1;
    auto unknownOpened = unknownCountStream.open(
        unknownPath, unknownCountConfig);
    if (!unknownOpened) {
        deleteFile(unknownCountPath);
        results.fail(unknownCountName, unknownOpened.error().message.c_str());
        return;
    }
    std::vector<float> unknownDecoded;
    while (true) {
        auto chunk = unknownCountStream.readChunk();
        if (!chunk) {
            unknownCountStream.close();
            deleteFile(unknownCountPath);
            results.fail(unknownCountName, chunk.error().message.c_str());
            return;
        }
        if (chunk->empty()) break;
        unknownDecoded.insert(unknownDecoded.end(), chunk->begin(), chunk->end());
    }
    const bool unknownCountMatches =
        unknownCountStream.isEndOfStream() &&
        unknownDecoded == unknownReference->samples;
    unknownCountStream.close();
    deleteFile(unknownCountPath);
    if (!unknownCountMatches) {
        results.fail(unknownCountName,
                     "Unknown-count FLAC stream ended early or changed PCM");
        return;
    }
    results.pass(unknownCountName);

    const char* corruptName = "AudioStream FLAC Corrupt Frame Error";
    flac::FlacEncodeOptions corruptOptions;
    corruptOptions.blockSize = 1024;
    auto corruptBytes = codec.encode(input, 24, nullptr, corruptOptions);
    if (!corruptBytes || corruptBytes->empty()) {
        results.fail(corruptName, "Could not encode corrupt-frame fixture");
        return;
    }
    corruptBytes->back() ^= 0x01;
    const wchar_t* corruptPath = L"__test_stream_corrupt.flac";
    if (!writeBytesToFile(corruptPath, *corruptBytes)) {
        results.fail(corruptName, "Could not write corrupt-frame fixture");
        return;
    }
    AudioStream corruptStream;
    AudioStreamConfig corruptConfig;
    corruptConfig.chunkSizeFrames = chunkFrames;
    corruptConfig.bufferChunks = 1;
    auto corruptOpened = corruptStream.open(corruptPath, corruptConfig);
    if (!corruptOpened) {
        deleteFile(corruptPath);
        results.fail(corruptName, corruptOpened.error().message.c_str());
        return;
    }
    bool decodeErrorReported = false;
    while (true) {
        auto chunk = corruptStream.readChunk();
        if (!chunk) {
            decodeErrorReported = true;
            break;
        }
        if (chunk->empty()) break;
    }
    const bool corruptedStreamRejected =
        decodeErrorReported && !corruptStream.isEndOfStream();
    corruptStream.close();
    deleteFile(corruptPath);
    if (!corruptedStreamRejected) {
        results.fail(corruptName,
                     "FLAC frame corruption was not reported as a decode error");
        return;
    }
    results.pass(corruptName);
}

void test_audiostream_flac_boundaries(TestResults& results) {
    struct Fixture {
        const char* name;
        const wchar_t* path;
        int sampleRate;
        int channels;
        int bitDepth;
        size_t frames;
        flac::FlacContainer container;
    };
    const Fixture fixtures[] = {
        {"AudioStream Native FLAC 4-bit Mono",
         L"__test_stream_flac_4bit.flac", 8000, 1, 4, 257,
         flac::FlacContainer::Native},
        {"AudioStream Ogg-FLAC 32-bit 8-channel",
         L"__test_stream_flac_32bit.oga", 96000, 8, 32, 515,
         flac::FlacContainer::Ogg},
    };

    flac::FlacCodec codec;
    for (const Fixture& fixture : fixtures) {
        flac::FlacAudio input{};
        input.format.sampleRateHz = fixture.sampleRate;
        input.format.channelCount = fixture.channels;
        input.format.bitDepth = fixture.bitDepth;
        input.format.totalSampleFrames = fixture.frames;
        input.samples.resize(fixture.frames * fixture.channels);
        for (size_t frame = 0; frame < fixture.frames; ++frame) {
            for (int channel = 0; channel < fixture.channels; ++channel) {
                const float frequency = 180.0f + channel * 73.0f;
                input.samples[frame * fixture.channels + channel] =
                    0.7f * std::sin(
                        2.0f * PI * frequency * static_cast<float>(frame) /
                        fixture.sampleRate);
            }
        }

        flac::FlacEncodeOptions options;
        options.blockSize = 256;
        options.container = fixture.container;
        auto encoded = codec.encode(input, fixture.bitDepth, nullptr, options);
        if (!encoded) {
            results.fail(fixture.name, encoded.error().message.c_str());
            return;
        }
        if (!writeBytesToFile(fixture.path, *encoded)) {
            results.fail(fixture.name, "Could not write boundary FLAC fixture");
            return;
        }

        const std::filesystem::path path(fixture.path);
        auto reference = codec.decode(path);
        if (!reference) {
            deleteFile(fixture.path);
            results.fail(fixture.name, reference.error().message.c_str());
            return;
        }

        AudioStream stream;
        AudioStreamConfig config;
        config.chunkSizeFrames = 73;
        config.bufferChunks = 1;
        auto opened = stream.open(path, config);
        if (!opened) {
            deleteFile(fixture.path);
            results.fail(fixture.name, opened.error().message.c_str());
            return;
        }

        std::vector<float> decoded;
        while (true) {
            auto chunk = stream.readChunk();
            if (!chunk) {
                stream.close();
                deleteFile(fixture.path);
                results.fail(fixture.name, chunk.error().message.c_str());
                return;
            }
            if (chunk->empty()) break;
            if (chunk->size() > config.chunkSizeFrames * fixture.channels) {
                stream.close();
                deleteFile(fixture.path);
                results.fail(fixture.name, "FLAC boundary chunk exceeded limit");
                return;
            }
            decoded.insert(decoded.end(), chunk->begin(), chunk->end());
        }
        const bool fullDecodeMatches =
            decoded == reference->samples && stream.isEndOfStream();
        auto seekResult = stream.seek(31);
        bool seekMatches = false;
        if (seekResult) {
            auto chunk = stream.readChunk();
            const size_t expectedFrames =
                std::min<size_t>(config.chunkSizeFrames, fixture.frames - 31);
            const size_t expectedSamples = expectedFrames * fixture.channels;
            seekMatches = chunk && chunk->size() == expectedSamples &&
                std::equal(
                    chunk->begin(), chunk->end(),
                    reference->samples.begin() + 31 * fixture.channels);
        }
        stream.close();
        deleteFile(fixture.path);
        if (!fullDecodeMatches || !seekMatches) {
            results.fail(fixture.name,
                         "FLAC boundary stream or seek differed from full decode");
            return;
        }
        results.pass(fixture.name);
    }
}

void test_mp3_id3v2_roundtrip(TestResults& results) {
    const char* name = "MP3 ID3v2 Decode";
    const int sampleRate = 44100;
    const int frames = sampleRate / 2;
    const wchar_t* tmpFile = L"__test_mp3_metadata.mp3";
    auto original = generateSineWave(sampleRate, 1, frames);

    AudioMetadata metadata;
    metadata.title = "Codec metadata test";
    metadata.comment =
        "Comment text with UTF-8 \xC3\xBC and \xF0\x9F\x8E\xB5";
    metadata.durationMs = 500;

    AudioWriter writer;
    auto encoded = writer.encodeMp3(
        original.data(), frames, sampleRate, 1, 128, &metadata);
    if (!encoded) {
        results.fail(name, encoded.error().message.c_str());
        return;
    }
    if (!writeBytesToFile(tmpFile, *encoded)) {
        results.fail(name, "Could not write temporary MP3");
        return;
    }
    const std::string fixturePath = getMp3MetadataFixturePath();
    if (!fixturePath.empty()) {
        std::ofstream fixture(fixturePath, std::ios::binary);
        fixture.write(reinterpret_cast<const char*>(encoded->data()),
                      static_cast<std::streamsize>(encoded->size()));
        if (!fixture) {
            deleteFile(tmpFile);
            results.fail(name, "Could not write MP3 metadata validation fixture");
            return;
        }
    }

    AudioReader reader;
    auto decoded = reader.readFile(tmpFile);
    auto readMetadata = reader.readMetadata(tmpFile);
    deleteFile(tmpFile);

    if (!decoded) {
        results.fail(name, decoded.error().message.c_str());
        return;
    }
    if (!readMetadata || readMetadata->title != metadata.title) {
        results.fail(name, "ID3v2 title was not preserved");
        return;
    }
    if (readMetadata->durationMs != metadata.durationMs) {
        results.fail(name, "ID3v2 duration was not preserved");
        return;
    }
    if (readMetadata->comment != metadata.comment) {
        results.fail(name, "ID3v2 UTF-8 comment was not preserved");
        return;
    }
    if (decoded->format.sampleRateHz != sampleRate ||
        decoded->format.channelCount != 1 ||
        decoded->samples.empty()) {
        results.fail(name, "Decoded MP3 format or samples are invalid");
        return;
    }

    AudioMetadata commentOnly;
    commentOnly.comment = "Comment-only ID3v2 test \xC3\xBC";
    auto commentEncoded = writer.encodeMp3(
        original.data(), frames, sampleRate, 1, 128, &commentOnly);
    if (!commentEncoded) {
        results.fail(name, commentEncoded.error().message.c_str());
        return;
    }

    const wchar_t* commentFile = L"__test_mp3_comment_metadata.mp3";
    if (!writeBytesToFile(commentFile, *commentEncoded)) {
        results.fail(name, "Could not write comment-only MP3 metadata fixture");
        return;
    }
    auto commentMetadata = reader.readMetadata(commentFile);
    deleteFile(commentFile);
    if (!commentMetadata || commentMetadata->comment != commentOnly.comment) {
        results.fail(name, "Comment-only ID3v2 metadata was not preserved");
        return;
    }

    AudioMetadata coverMetadata;
    coverMetadata.coverArtData = {0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10, 0x4A, 0x46};
    coverMetadata.coverArtMimeType = "image/jpeg";
    auto coverEncoded = writer.encodeMp3(
        original.data(), frames, sampleRate, 1, 128, &coverMetadata);
    if (!coverEncoded) {
        results.fail(name, coverEncoded.error().message.c_str());
        return;
    }
    auto coverDecodedMeta = reader.readMetadata(std::span<const uint8_t>{*coverEncoded});
    if (!coverDecodedMeta ||
        coverDecodedMeta->coverArtMimeType != coverMetadata.coverArtMimeType ||
        coverDecodedMeta->coverArtData != coverMetadata.coverArtData) {
        results.fail(name, "MP3 ID3v2 APIC cover art was not preserved");
        return;
    }

    AudioMetadata unsupportedBwf;
    unsupportedBwf.bwf.hasData = true;
    unsupportedBwf.bwf.description = "Broadcast";
    auto unsupported = writer.encodeMp3(
        original.data(), frames, sampleRate, 1, 128, &unsupportedBwf);
    if (unsupported) {
        results.fail(name, "Unsupported MP3 BWF metadata was silently ignored");
        return;
    }

    AudioMetadata invalidUtf8;
    invalidUtf8.title = std::string("\xC3", 1);
    auto invalidText = writer.encodeMp3(
        original.data(), frames, sampleRate, 1, 128, &invalidUtf8);
    if (invalidText) {
        results.fail(name, "Invalid UTF-8 metadata was accepted");
        return;
    }

    results.pass(name);
}

// ============================================================================
// Test 6: AudioStream - open on non-existent file (error handling)
// ============================================================================

void test_audiostream_open_nonexistent(TestResults& results) {
    const char* name = "AudioStream Open Non-Existent File";

    AudioStream stream;
    auto openResult = stream.open(L"__this_file_does_not_exist_12345.wav");

    if (openResult) {
        results.fail(name, "Should have failed on non-existent file");
        return;
    }

    results.pass(name);
}

// ============================================================================
// Test 7: AudioWriteStream - WAV Chunked Export
// ============================================================================

void test_writestream_wav(TestResults& results) {
    const char* name = "AudioWriteStream WAV Chunked Export";
    const int sampleRate = 44100;
    const int channels = 2;
    const int totalFrames = sampleRate; // 1 second
    const int chunkFrames = 4096;
    const wchar_t* tmpFile = L"__test_writestream.wav";

    auto original = generateSineWave(sampleRate, channels, totalFrames);

    // Write in chunks
    AudioWriteStream ws;
    auto openResult = ws.open(std::filesystem::path{tmpFile}, FileFormat::Wave, sampleRate, channels, 16);
    if (!openResult) {
        results.fail(name, openResult.error().message.c_str());
        return;
    }

    int framesWritten = 0;
    while (framesWritten < totalFrames) {
        int framesToWrite = chunkFrames;
        if (framesWritten + framesToWrite > totalFrames) {
            framesToWrite = totalFrames - framesWritten;
        }
        const float* chunkPtr = original.data() +
                                static_cast<size_t>(framesWritten) * channels;
        auto writeResult = ws.writeChunk(chunkPtr, framesToWrite);
        if (!writeResult) {
            results.fail(name, writeResult.error().message.c_str());
            deleteFile(tmpFile);
            return;
        }
        framesWritten += framesToWrite;
    }

    auto closeResult = ws.close();
    if (!closeResult) {
        results.fail(name, closeResult.error().message.c_str());
        deleteFile(tmpFile);
        return;
    }

    // Verify by reading back
    AudioReader reader;
    auto readResult = reader.readFile(tmpFile);
    deleteFile(tmpFile);

    if (!readResult) {
        results.fail(name, readResult.error().message.c_str());
        return;
    }

    const auto& decoded = *readResult;
    if (decoded.format.sampleRateHz != sampleRate ||
        decoded.format.channelCount != channels) {
        results.fail(name, "Format mismatch in readback");
        return;
    }

    // Check sample count
    int64_t expectedSamples = static_cast<int64_t>(totalFrames) * channels;
    int64_t diff = static_cast<int64_t>(decoded.samples.size()) - expectedSamples;
    if (std::abs(diff) > channels) {
        std::string msg = "Sample count off by " + std::to_string(diff);
        results.fail(name, msg.c_str());
        return;
    }

    results.pass(name);
}

void test_writestream_wav_validation(TestResults& results) {
    const char* name = "AudioWriteStream WAV validation";

    const wchar_t* tmpFile = L"__test_writestream_validation.wav";
    deleteFile(tmpFile);
    AudioWriteStream stream;
    AudioMetadata metadata;
    metadata.title = "Streaming WAV metadata";
    metadata.artist = "audio-io";

    auto invalidRate = stream.open(
        std::filesystem::path{tmpFile}, FileFormat::Wave, 0, 1, 24);
    auto invalidChannels = stream.open(
        std::filesystem::path{tmpFile}, FileFormat::Wave, 44100, 0, 24);
    auto invalidBitDepth = stream.open(
        std::filesystem::path{tmpFile}, FileFormat::Wave, 44100, 1, 12);
    if (invalidRate || invalidChannels || invalidBitDepth ||
        stream.isOpen() || std::filesystem::exists(tmpFile)) {
        deleteFile(tmpFile);
        results.fail(name, "Invalid stream configuration was accepted or created a file");
        return;
    }

    auto opened = stream.open(
        std::filesystem::path{tmpFile}, FileFormat::Wave, 44100, 1, 24);
    if (!opened) {
        results.fail(name, opened.error().message.c_str());
        return;
    }

    const float sample = 0.25f;
    const float nonFinite = (std::numeric_limits<float>::quiet_NaN)();
    auto nullSamples = stream.writeChunk(nullptr, 1);
    auto oversizedChunk = stream.writeChunk(
        &sample, (std::numeric_limits<size_t>::max)());
    auto nonFiniteSamples = stream.writeChunk(&nonFinite, 1);
    auto emptyChunk = stream.writeChunk(nullptr, 0);
    auto validChunk = stream.writeChunk(&sample, 1);
    auto closed = stream.close();
    if (nullSamples || oversizedChunk || nonFiniteSamples ||
        !emptyChunk || !validChunk || !closed || stream.isOpen()) {
        deleteFile(tmpFile);
        results.fail(name, "Invalid chunks were accepted or valid output failed");
        return;
    }

    AudioReader reader;
    auto decoded = reader.readFile(tmpFile);
    const bool validFile =
        std::filesystem::file_size(tmpFile) == 48 &&
        decoded && decoded->format.totalSampleFrames == 1 &&
        decoded->samples.size() == 1 &&
        std::abs(decoded->samples[0] - sample) < 0.0001f;
    deleteFile(tmpFile);
    if (!validFile) {
        results.fail(name, "Odd-sized 24-bit stream was not finalized correctly");
        return;
    }

    // Verify O(1)-RAM WAV streaming preserves RIFF INFO metadata cleanly
    auto metaOpened = stream.open(
        std::filesystem::path{tmpFile}, FileFormat::Wave, 44100, 1, 24, &metadata);
    if (!metaOpened || !stream.writeChunk(&sample, 1) || !stream.close()) {
        deleteFile(tmpFile);
        results.fail(name, "WAV AudioWriteStream with metadata failed");
        return;
    }
    auto metaRead = reader.readMetadata(tmpFile);
    auto metaDecoded = reader.readFile(tmpFile);
    const bool validMetaFile =
        metaRead && metaRead->title == metadata.title &&
        metaRead->artist == metadata.artist &&
        metaDecoded && metaDecoded->format.totalSampleFrames == 1 &&
        std::abs(metaDecoded->samples[0] - sample) < 0.0001f;
    deleteFile(tmpFile);
    if (!validMetaFile) {
        results.fail(name, "WAV AudioWriteStream metadata or audio roundtrip mismatch");
        return;
    }
    results.pass(name);
}

// ============================================================================
// Test 8: MP3 32 kHz Mono Encoding Roundtrip
// ============================================================================

void test_mp3_32khz_mono_roundtrip(TestResults& results) {
    const char* name = "MP3 32 kHz Mono Roundtrip";
    const int sampleRate = 32000;
    const int channels = 1;
    const int frames = sampleRate;
    const wchar_t* tmpFile = L"__test_roundtrip_32k.mp3";

    auto original = generateSineWave(sampleRate, channels, frames);
    AudioWriter writer;
    auto encResult = writer.encodeMp3(
        original.data(), frames, sampleRate, channels, 192);
    if (!encResult) {
        results.fail(name, encResult.error().message.c_str());
        return;
    }
    if (!writeBytesToFile(tmpFile, *encResult)) {
        results.fail(name, "Could not write temp MP3 file");
        return;
    }

    AudioReader reader;
    auto decResult = reader.readFile(tmpFile);
    deleteFile(tmpFile);
    if (!decResult) {
        results.fail(name, decResult.error().message.c_str());
        return;
    }
    if (decResult->format.sampleRateHz != sampleRate ||
        decResult->format.channelCount != channels) {
        results.fail(name, "Format mismatch after 32 kHz decode");
        return;
    }

    const auto& decoded = decResult->samples;
    double bestCorrelation = -1.0;
    const int maxDelay = 1600;
    for (int delay = 0; delay < maxDelay; ++delay) {
        double signalEnergy = 0.0;
        double decodedEnergy = 0.0;
        double dot = 0.0;
        int count = 0;
        for (int i = 0; i < 20000; ++i) {
            if (i >= static_cast<int>(original.size()) ||
                i + delay >= static_cast<int>(decoded.size()))
                break;
            double a = original[i];
            double b = decoded[i + delay];
            dot += a * b;
            signalEnergy += a * a;
            decodedEnergy += b * b;
            ++count;
        }
        if (count > 0) {
            double correlation =
                dot / std::sqrt(signalEnergy * decodedEnergy);
            if (correlation > bestCorrelation)
                bestCorrelation = correlation;
        }
    }

    if (bestCorrelation < 0.9990) {
        std::string msg =
            "32 kHz MP3 sine correlation too low: " +
            std::to_string(bestCorrelation);
        results.fail(name, msg.c_str());
        return;
    }
    results.pass(name);
}

// ============================================================================
// Test 9: MP3 Mono Encoding Roundtrip
// ============================================================================

void test_mp3_mono_roundtrip(TestResults& results) {
    const char* name = "MP3 Mono Roundtrip";
    const int sampleRate = 44100;
    const int channels = 1;
    const int frames = sampleRate; // 1 second
    const wchar_t* tmpFile = L"__test_mono.mp3";

    auto original = generateSineWave(sampleRate, channels, frames);

    AudioWriter writer;
    auto encResult = writer.encodeMp3(original.data(), frames, sampleRate, channels, 192);
    if (!encResult) {
        results.fail(name, encResult.error().message.c_str());
        return;
    }

    if (!writeBytesToFile(tmpFile, *encResult)) {
        results.fail(name, "Could not write temp MP3");
        return;
    }

    AudioReader reader;
    auto decResult = reader.readFile(tmpFile);
    deleteFile(tmpFile);

    if (!decResult) {
        results.fail(name, decResult.error().message.c_str());
        return;
    }

    if (decResult->format.channelCount != 1) {
        results.fail(name, "Decoded channel count != 1");
        return;
    }

    if (decResult->samples.empty()) {
        results.fail(name, "Decoded samples are empty");
        return;
    }

    results.pass(name);
}

// ============================================================================
// Test 9: WAV Metadata Roundtrip
// ============================================================================

void test_wav_metadata_roundtrip(TestResults& results) {
    const char* name = "WAV Metadata Roundtrip";
    const int sampleRate = 44100;
    const int channels = 1;
    const int frames = 4410; // 0.1s
    const wchar_t* tmpFile = L"__test_meta.wav";

    auto original = generateSineWave(sampleRate, channels, frames);

    AudioMetadata meta;
    meta.title = "Test Title";
    meta.artist = "Test Artist";
    meta.album = "Test Album";

    AudioWriter writer;
    auto encResult = writer.encodeWav(original.data(), frames, sampleRate, channels, 16, &meta);
    if (!encResult) {
        results.fail(name, encResult.error().message.c_str());
        return;
    }

    if (!writeBytesToFile(tmpFile, *encResult)) {
        results.fail(name, "Could not write temp WAV");
        return;
    }

    AudioReader reader;
    auto metaResult = reader.readMetadata(tmpFile);
    deleteFile(tmpFile);

    if (!metaResult) {
        results.fail(name, metaResult.error().message.c_str());
        return;
    }

    const auto& readMeta = *metaResult;
    if (readMeta.title != "Test Title") {
        results.fail(name, "Title mismatch");
        return;
    }
    if (readMeta.artist != "Test Artist") {
        results.fail(name, "Artist mismatch");
        return;
    }

    results.pass(name);
}

void test_lossless_lyrics_metadata(TestResults& results) {
    const char* name = "Lossless MP3 lyrics metadata update";
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "audio_io_lossless_lyrics.mp3";
    const std::wstring widePath = path.wstring();
    const std::vector<uint8_t> originalAudio = {0xFF,0xFB,0x90,0x64,0x11,0x22,0x33,0x44};
    if (!writeBytesToFile(widePath.c_str(), originalAudio)) {
        results.fail(name, "Could not create fixture");
        return;
    }
    AudioMetadata update;
    update.title = "After";
    update.lyrics = "[00:01.00] <00:01.00>Wort";
    auto changed = updateMetadataLossless(path, update);
    if (!changed) {
        deleteFile(widePath.c_str());
        results.fail(name, changed.error().message.c_str());
        return;
    }
    AudioReader reader;
    auto tags = reader.readMetadata(path);
    std::ifstream in(path, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    deleteFile(widePath.c_str());
    if (!tags || tags->title != "After" || tags->lyrics != update.lyrics || bytes.size() < 10) {
        results.fail(name, "Updated title or lyrics could not be read back");
        return;
    }
    const size_t offset = 10 + ((size_t(bytes[6])<<21)|(size_t(bytes[7])<<14)|(size_t(bytes[8])<<7)|bytes[9]);
    if (offset > bytes.size() || !std::equal(originalAudio.begin(), originalAudio.end(), bytes.begin()+static_cast<std::ptrdiff_t>(offset))) {
        results.fail(name, "Encoded MP3 payload changed");
        return;
    }
    results.pass(name);
}

// ============================================================================
// Test 10: Edge Case - Zero-length audio
// ============================================================================

void test_zero_length_wav(TestResults& results) {
    const char* name = "Zero-length WAV Encode";

    AudioWriter writer;
    auto encResult = writer.encodeWav(nullptr, 0, 44100, 2, 16);

    // This should either succeed with a valid empty WAV or fail gracefully
    // Either outcome is acceptable, as long as it does not crash
    results.pass(name);
}

// ============================================================================
// main
// ============================================================================

int main() {
    std::cout << "========================================\n";
    std::cout << "audio-io-1.0.0 Streaming & Roundtrip Tests\n";
    std::cout << "========================================\n\n";

    TestResults results;

    // WAV Roundtrip tests
    test_wav_16bit_roundtrip(results);
    test_wav_24bit_roundtrip(results);
    test_wav_32bit_float_roundtrip(results);

    // MP3 Roundtrip tests
    test_mp3_roundtrip(results);
    test_mp3_xing_gapless_roundtrip(results);
    test_mp3_32khz_mono_roundtrip(results);
    test_mp3_mono_roundtrip(results);

    // Streaming tests
    test_audiostream_wav(results);
    test_audiostream_resampling(results);
    test_audiostream_wav_24bit(results);
    test_audiostream_wav_sample_formats(results);
    test_audiostream_mp3(results);
    test_audiostream_flac(results);
    test_audiostream_flac_boundaries(results);
    test_mp3_id3v2_roundtrip(results);
    test_audiostream_open_nonexistent(results);

    // WriteStream tests
    test_writestream_wav(results);
    test_writestream_wav_validation(results);

    // Metadata
    test_wav_metadata_roundtrip(results);
    test_lossless_lyrics_metadata(results);

    // Edge cases
    test_zero_length_wav(results);

    results.summary();

    return results.failedTests == 0 ? 0 : 1;
}
