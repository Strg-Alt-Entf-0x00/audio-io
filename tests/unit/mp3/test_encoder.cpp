// test_mp3_encoder.cpp - MP3 encoder tests
// Part of audio-io-1.0.0
// Tests MPEG-1/2/2.5 Layer III encoding functionality

#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <iostream>
#include <filesystem>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <string>

using namespace audio_io;
namespace fs = std::filesystem;

static bool read_optional_environment_variable(
    const char* name, std::string& value) {
#ifdef _WIN32
    char* buffer = nullptr;
    size_t size = 0;
    if (_dupenv_s(&buffer, &size, name) != 0) return false;
    if (buffer) {
        value.assign(buffer);
        std::free(buffer);
    }
#else
    const char* buffer = std::getenv(name);
    if (buffer) value.assign(buffer);
#endif
    return true;
}

static bool prepare_optional_fixture_directory(
    const char* variable, std::string& directory) {
    if (!read_optional_environment_variable(variable, directory)) return false;
    if (directory.empty()) return true;
    std::error_code error;
    fs::create_directories(directory, error);
    return !error;
}

static bool write_fixture_file(
    const fs::path& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream fixture(path, std::ios::binary | std::ios::trunc);
    if (!fixture) return false;
    fixture.write(
        reinterpret_cast<const char*>(bytes.data()),
        static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(fixture);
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

// Test 1: Encode synthetic sine wave to MP3
void test_encode_sine_wave(TestResults& results) {
    // Generate 1 second sine wave at 440 Hz (A4 note)
    const int sampleRate = 44100;
    const int channels = 2;
    const int duration = 1; // seconds
    const int sampleCount = sampleRate * duration * channels;
    
    std::vector<float> samples(sampleCount);
    
    // Generate stereo sine wave
    for (int i = 0; i < sampleRate * duration; i++) {
        float t = static_cast<float>(i) / sampleRate;
        float value = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * t);
        samples[i * 2 + 0] = value; // Left
        samples[i * 2 + 1] = value; // Right
    }
    
    // Encode to MP3
    AudioWriter writer;
    auto encodeResult = writer.encodeMp3(
        samples.data(),
        sampleRate * duration,
        sampleRate,
        channels,
        320 // kbps
    );
    
    if (!encodeResult) {
        results.fail("Encode sine wave to MP3", encodeResult.error().message.c_str());
        return;
    }
    
    const auto& mp3Data = *encodeResult;
    
    // Validate MP3 data
    if (mp3Data.size() < 100) {
        results.fail("Encode sine wave to MP3", "Output too small");
        return;
    }
    
    // Check for MP3 frame sync (0xFFE or 0xFFF in first 12 bits)
    bool hasSync = false;
    for (size_t i = 0; i < std::min<size_t>(mp3Data.size() - 1, 1000); i++) {
        if ((mp3Data[i] == 0xFF) && ((mp3Data[i + 1] & 0xE0) == 0xE0)) {
            hasSync = true;
            break;
        }
    }
    
    if (!hasSync) {
        results.fail("Encode sine wave to MP3", "No valid MP3 frame sync found");
        return;
    }
    
    results.pass("Encode sine wave to MP3");
}

// Test 2: Encode silence
void test_encode_silence(TestResults& results) {
    const int sampleRate = 44100;
    const int channels = 2;
    const int sampleCount = sampleRate * channels; // 1 second
    
    std::vector<float> samples(sampleCount, 0.0f);
    
    AudioWriter writer;
    auto encodeResult = writer.encodeMp3(
        samples.data(),
        sampleRate,
        sampleRate,
        channels,
        192
    );
    
    if (!encodeResult) {
        results.fail("Encode silence to MP3", encodeResult.error().message.c_str());
        return;
    }
    
    const auto& mp3Data = *encodeResult;
    
    if (mp3Data.size() < 50) {
        results.fail("Encode silence to MP3", "Output too small");
        return;
    }
    
    results.pass("Encode silence to MP3");
}

// Test 3: Encode mono audio
void test_encode_mono(TestResults& results) {
    const int sampleRate = 44100;
    const int channels = 1;
    const int sampleCount = sampleRate; // 1 second
    
    std::vector<float> samples(sampleCount);
    
    // Generate mono sine wave
    for (int i = 0; i < sampleCount; i++) {
        float t = static_cast<float>(i) / sampleRate;
        samples[i] = 0.3f * std::sin(2.0f * 3.14159265f * 880.0f * t);
    }
    
    AudioWriter writer;
    auto encodeResult = writer.encodeMp3(
        samples.data(),
        sampleCount,
        sampleRate,
        channels,
        128
    );
    
    if (!encodeResult) {
        results.fail("Encode mono to MP3", encodeResult.error().message.c_str());
        return;
    }
    
    results.pass("Encode mono to MP3");
}

// Test 4: Test different bitrates
void test_various_bitrates(TestResults& results) {
    const int sampleRate = 44100;
    const int channels = 2;
    const int sampleCount = sampleRate * channels;
    
    std::vector<float> samples(sampleCount, 0.1f); // Low amplitude constant
    
    int bitrates[] = {64, 128, 192, 256, 320};
    
    AudioWriter writer;
    for (int bitrate : bitrates) {
        auto encodeResult = writer.encodeMp3(
            samples.data(),
            sampleRate,
            sampleRate,
            channels,
            bitrate
        );
        
        if (!encodeResult) {
            results.fail("Encode various bitrates", 
                        (std::string("Failed at ") + std::to_string(bitrate) + " kbps").c_str());
            return;
        }
    }
    
    results.pass("Encode various bitrates");
}

void test_all_standard_cbr_bit_rates(TestResults& results) {
    const int sampleRates[] = {
        44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000
    };
    const int versions[] = {3, 3, 3, 2, 2, 2, 0, 0, 0};
    const int sampleRateIndices[] = {0, 1, 2, 0, 1, 2, 0, 1, 2};
    const int mpeg1Bitrates[] = {
        32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320
    };
    const int mpeg2Bitrates[] = {
        8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160
    };
    AudioWriter writer;
    std::string fixtureDirectory;
    if (!prepare_optional_fixture_directory(
            "AUDIO_IO_MP3_CBR_FIXTURE_DIR", fixtureDirectory)) {
        results.fail("Encode/decode complete MPEG CBR bitrate tables",
                     "Could not prepare the CBR fixture directory");
        return;
    }

    for (size_t rateIndex = 0; rateIndex < std::size(sampleRates); ++rateIndex) {
        const int sampleRate = sampleRates[rateIndex];
        const size_t frameSamples = sampleRate >= 32000 ? 1152u : 576u;
        const size_t sampleFrameCount = frameSamples * 4;
        const int* bitrates = sampleRate >= 32000
            ? mpeg1Bitrates : mpeg2Bitrates;
        const size_t bitrateCount = sampleRate >= 32000
            ? std::size(mpeg1Bitrates) : std::size(mpeg2Bitrates);

        for (int channels = 1; channels <= 2; ++channels) {
            std::vector<float> samples(sampleFrameCount * channels);
            for (size_t frame = 0; frame < sampleFrameCount; ++frame) {
                const double t = static_cast<double>(frame) / sampleRate;
                const double tone =
                    0.2 * std::sin(2.0 * 3.14159265358979323846 * 440.0 * t) +
                    0.05 * std::sin(2.0 * 3.14159265358979323846 * 1900.0 * t);
                for (int ch = 0; ch < channels; ++ch)
                    samples[frame * channels + ch] =
                        static_cast<float>(tone * (ch == 0 ? 1.0 : 0.7));
            }

            for (size_t bitrateIndex = 0;
                 bitrateIndex < bitrateCount; ++bitrateIndex) {
                auto encoded = writer.encodeMp3(
                    samples.data(), static_cast<int64_t>(sampleFrameCount),
                    sampleRate, channels, bitrates[bitrateIndex]);
                if (!encoded) {
                    const std::string reason =
                        std::to_string(sampleRate) + " Hz, " +
                        std::to_string(channels) + " channels, " +
                        std::to_string(bitrates[bitrateIndex]) + " kbit/s: " +
                        encoded.error().message;
                    results.fail("Encode/decode complete MPEG CBR bitrate tables",
                                 reason.c_str());
                    return;
                }

                size_t audioFrameOffset = 0;
                if (encoded->size() >= 4) {
                    const uint8_t* header = encoded->data();
                    const int version = static_cast<int>((header[1] >> 3) & 0x3u);
                    const int channelMode =
                        static_cast<int>((header[3] >> 6) & 0x3u);
                    const size_t sideInfoBytes = version == 3
                        ? (channelMode == 3 ? 17 : 32)
                        : (channelMode == 3 ? 9 : 17);
                    const size_t xingOffset =
                        4 + ((header[1] & 1u) == 0 ? 2 : 0) +
                        sideInfoBytes;
                    if (xingOffset + 4 <= encoded->size() &&
                        std::memcmp(header + xingOffset, "Info", 4) == 0) {
                        const int index = static_cast<int>(
                            (header[2] >> 4) & 0x0Fu);
                        const int bitrate = index >= 1 && index <= 14
                            ? (version == 3
                                ? mpeg1Bitrates[index - 1]
                                : mpeg2Bitrates[index - 1])
                            : 0;
                        const int coefficient = version == 3 ? 144 : 72;
                        const size_t infoFrameBytes = bitrate == 0 ? 0
                            : static_cast<size_t>(
                                coefficient * bitrate * 1000 / sampleRate +
                                ((header[2] >> 1) & 1u));
                        if (infoFrameBytes > encoded->size()) {
                            results.fail(
                                "Encode/decode complete MPEG CBR bitrate tables",
                                "The Xing/Info frame is truncated");
                            return;
                        }
                        audioFrameOffset = infoFrameBytes;
                    }
                }
                const bool validAudioHeader =
                    encoded->size() - audioFrameOffset >= 4;
                const uint8_t* audioHeader = validAudioHeader
                    ? encoded->data() + audioFrameOffset : nullptr;
                if (!validAudioHeader || audioHeader[0] != 0xFF ||
                    ((audioHeader[1] & 1u) == 0) ||
                    ((audioHeader[1] >> 3) & 0x3) != versions[rateIndex] ||
                    ((audioHeader[2] >> 2) & 0x3) !=
                        sampleRateIndices[rateIndex] ||
                    ((audioHeader[2] >> 4) & 0xF) !=
                        static_cast<int>(bitrateIndex + 1) ||
                    ((audioHeader[3] >> 6) & 0x3) !=
                        (channels == 1 ? 3 : 1)) {
                    results.fail("Encode/decode complete MPEG CBR bitrate tables",
                        "A frame header has incorrect rate, bitrate, or channel mode");
                    return;
                }

                if (!fixtureDirectory.empty()) {
                    const auto fixturePath = fs::path{fixtureDirectory} /
                        ("mp3-cbr-" + std::to_string(sampleRate) + "hz-" +
                         std::to_string(bitrates[bitrateIndex]) + "kbps-" +
                         std::to_string(channels) + "ch.mp3");
                    if (!write_fixture_file(fixturePath, encoded.value())) {
                        results.fail(
                            "Encode/decode complete MPEG CBR bitrate tables",
                            "Could not write a requested CBR fixture");
                        return;
                    }
                }

                const auto tempPath = fs::temp_directory_path() /
                    ("audio-io-mp3-cbr-matrix-" +
                     std::to_string(std::chrono::steady_clock::now()
                         .time_since_epoch().count()) + ".mp3");
                {
                    std::ofstream outputFile(
                        tempPath, std::ios::binary | std::ios::trunc);
                    if (!outputFile) {
                        results.fail("Encode/decode complete MPEG CBR bitrate tables",
                                     "Could not create a temporary MP3 file");
                        return;
                    }
                    outputFile.write(
                        reinterpret_cast<const char*>(encoded->data()),
                        static_cast<std::streamsize>(encoded->size()));
                    if (!outputFile) {
                        outputFile.close();
                        std::error_code removeError;
                        fs::remove(tempPath, removeError);
                        results.fail("Encode/decode complete MPEG CBR bitrate tables",
                                     "Could not write a temporary MP3 file");
                        return;
                    }
                }

                AudioReader reader;
                auto decoded = reader.readFile(tempPath);
                std::error_code removeError;
                fs::remove(tempPath, removeError);
                if (removeError) {
                    results.fail("Encode/decode complete MPEG CBR bitrate tables",
                                 "Could not remove a temporary MP3 file");
                    return;
                }
                if (!decoded || decoded->samples.empty() ||
                    decoded->format.sampleRateHz != sampleRate ||
                    decoded->format.channelCount != channels ||
                    decoded->samples.size() != samples.size()) {
                    const std::string reason = !decoded
                        ? decoded.error().message
                        : "Decoded audio length or format differs from the CBR input";
                    results.fail("Encode/decode complete MPEG CBR bitrate tables",
                                 reason.c_str());
                    return;
                }
                for (float sample : decoded->samples) {
                    if (!std::isfinite(sample)) {
                        results.fail("Encode/decode complete MPEG CBR bitrate tables",
                                     "Decoded audio contains a non-finite sample");
                        return;
                    }
                }
            }
        }
    }

    results.pass("Encode/decode complete MPEG CBR bitrate tables");
}

void test_public_crc_option(TestResults& results) {
    constexpr int sampleRate = 44100;
    constexpr int channels = 2;
    constexpr size_t sampleFrameCount = 1152u * 4;
    std::vector<float> samples(sampleFrameCount * channels);
    for (size_t frame = 0; frame < sampleFrameCount; ++frame) {
        const float tone = static_cast<float>(
            0.2 * std::sin(2.0 * 3.14159265358979323846 * 440.0 *
                           static_cast<double>(frame) / sampleRate));
        samples[frame * channels] = tone;
        samples[frame * channels + 1] = tone * 0.8f;
    }

    Mp3EncodeOptions options;
    options.bitrateKbps = 128;
    options.enableCrc = true;
    AudioWriter writer;
    auto encoded = writer.encodeMp3(
        samples.data(), static_cast<int64_t>(sampleFrameCount),
        sampleRate, channels, options);
    if (!encoded) {
        results.fail("Encode/decode MP3 with public CRC option",
                     encoded.error().message.c_str());
        return;
    }
    if (encoded->size() < 4) {
        results.fail("Encode/decode MP3 with public CRC option",
                     "Encoded MP3 is shorter than its frame header");
        return;
    }
    constexpr size_t sideInfoBytes = 32;
    const size_t xingOffset = 4 + sideInfoBytes;
    const size_t frameSize = static_cast<size_t>(
        144 * options.bitrateKbps * 1000 / sampleRate +
        (((*encoded)[2] >> 1) & 1u));
    if (encoded->size() <= frameSize + 1 ||
        ((*encoded)[1] & 1u) == 0 ||
        std::memcmp(encoded->data() + xingOffset, "Info", 4) != 0 ||
        encoded->data()[frameSize] != 0xFF ||
        (encoded->data()[frameSize + 1] & 1u) != 0) {
        results.fail("Encode/decode MP3 with public CRC option",
                     "Info metadata or CRC-protected audio frame is invalid");
        return;
    }
    std::string fixtureDirectory;
    if (!prepare_optional_fixture_directory(
            "AUDIO_IO_MP3_CBR_FIXTURE_DIR", fixtureDirectory)) {
        results.fail("Encode/decode MP3 with public CRC option",
                     "Could not prepare the CBR fixture directory");
        return;
    }
    if (!fixtureDirectory.empty() &&
        !write_fixture_file(
            fs::path{fixtureDirectory} /
                "mp3-cbr-crc-44100hz-128kbps-2ch.mp3",
            encoded.value())) {
        results.fail("Encode/decode MP3 with public CRC option",
                     "Could not write the requested CRC fixture");
        return;
    }

    const auto tempPath = fs::temp_directory_path() /
        ("audio-io-mp3-public-crc-" +
         std::to_string(std::chrono::steady_clock::now()
             .time_since_epoch().count()) + ".mp3");
    {
        std::ofstream outputFile(tempPath, std::ios::binary | std::ios::trunc);
        if (!outputFile) {
            results.fail("Encode/decode MP3 with public CRC option",
                         "Could not create a temporary MP3 file");
            return;
        }
        outputFile.write(
            reinterpret_cast<const char*>(encoded->data()),
            static_cast<std::streamsize>(encoded->size()));
        if (!outputFile) {
            outputFile.close();
            std::error_code removeError;
            fs::remove(tempPath, removeError);
            results.fail("Encode/decode MP3 with public CRC option",
                         "Could not write a temporary MP3 file");
            return;
        }
    }

    AudioReader reader;
    auto decoded = reader.readFile(tempPath);
    std::error_code removeError;
    fs::remove(tempPath, removeError);
    if (removeError) {
        results.fail("Encode/decode MP3 with public CRC option",
                     "Could not remove a temporary MP3 file");
        return;
    }
    if (!decoded || decoded->samples.empty() ||
        decoded->format.sampleRateHz != sampleRate ||
        decoded->format.channelCount != channels ||
        decoded->samples.size() != samples.size()) {
        const std::string reason = !decoded
            ? decoded.error().message
            : "Decoded audio length or format differs from the CRC input";
        results.fail("Encode/decode MP3 with public CRC option", reason.c_str());
        return;
    }

    Mp3EncodeOptions defaultOptions;
    auto defaultEncoded = writer.encodeMp3(
        samples.data(), static_cast<int64_t>(sampleFrameCount),
        sampleRate, channels, defaultOptions);
    if (!defaultEncoded || defaultEncoded->size() < 4 ||
        (((*defaultEncoded)[2] >> 4) & 0x0F) != 14 ||
        ((*defaultEncoded)[1] & 1u) == 0) {
        results.fail("Encode MP3 with default typed options",
                     "Default options should retain 320 kbit/s CBR without CRC");
        return;
    }

    results.pass("Encode MP3 with default typed options");
    results.pass("Encode/decode MP3 with public CRC option");
}

void test_vbr_encode_decode(TestResults& results) {
    constexpr int sampleRate = 44100;
    constexpr int channels = 2;
    constexpr size_t sampleFrameCount = 1152u * 8;
    const int bitrates[] = {
        32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320
    };
    std::vector<float> samples(sampleFrameCount * channels);
    std::uint32_t randomState = 0x6D2B79F5u;
    for (size_t frame = 0; frame < sampleFrameCount; ++frame) {
        randomState = randomState * 1664525u + 1013904223u;
        const float noise =
            static_cast<float>((randomState >> 8) * (1.0 / 8388608.0) - 1.0);
        const double t = static_cast<double>(frame) / sampleRate;
        const float tone = static_cast<float>(
            0.2 * std::sin(2.0 * 3.14159265358979323846 * 440.0 * t));
        const size_t region = frame / (sampleFrameCount / 4);
        const float sample = region == 0 ? tone
            : region == 1 ? noise * 0.4f
            : region == 2 ? tone * 0.2f : noise * 0.8f;
        samples[frame * channels] = sample;
        samples[frame * channels + 1] = sample * 0.85f;
    }

    AudioWriter writer;
    std::string fixtureDirectory;
    if (!prepare_optional_fixture_directory(
            "AUDIO_IO_MP3_VBR_FIXTURE_DIR", fixtureDirectory)) {
        results.fail("Encode/decode MP3 VBR quality levels",
                     "Could not prepare the VBR fixture directory");
        return;
    }

    size_t encodedSizes[10] = {};
    bool varyingBitrates[10] = {};
    bool sawVariableBitrate = false;
    for (int qualityIndex = 0; qualityIndex < 10; ++qualityIndex) {
        const int quality = qualityIndex;
        Mp3EncodeOptions options;
        options.rateMode = Mp3RateMode::VariableBitrate;
        options.vbrQuality = quality;
        auto encoded = writer.encodeMp3(
            samples.data(), static_cast<int64_t>(sampleFrameCount),
            sampleRate, channels, options);
        if (!encoded) {
            results.fail("Encode/decode MP3 VBR quality levels",
                         encoded.error().message.c_str());
            return;
        }
        encodedSizes[qualityIndex] = encoded->size();

        auto repeated = writer.encodeMp3(
            samples.data(), static_cast<int64_t>(sampleFrameCount),
            sampleRate, channels, options);
        if (!repeated || repeated.value() != encoded.value()) {
            const std::string reason = !repeated
                ? repeated.error().message
                : "Encoding the same VBR quality twice produced different bytes";
            results.fail("Encode/decode MP3 VBR quality levels", reason.c_str());
            return;
        }

        if (!fixtureDirectory.empty() &&
            (quality == 0 || quality == 4 || quality == 9)) {
            const auto fixturePath = fs::path{fixtureDirectory} /
                ("mp3-vbr-q" + std::to_string(quality) +
                 "-44100hz-2ch-complex.mp3");
            if (!write_fixture_file(fixturePath, encoded.value())) {
                results.fail("Encode/decode MP3 VBR quality levels",
                             "Could not write the requested VBR fixture");
                return;
            }
        }

        if (encoded->size() < 4 || (*encoded)[0] != 0xFF) {
            results.fail("Encode/decode MP3 VBR quality levels",
                         "VBR output does not start with an MPEG frame");
            return;
        }

        size_t offset = 0;
        int firstBitrate = -1;
        bool hasVariableBitrate = false;
        while (offset + 4 <= encoded->size()) {
            const std::uint8_t* header = encoded->data() + offset;
            const int bitrateIndex = (header[2] >> 4) & 0x0F;
            if (header[0] != 0xFF || (header[1] & 0xE0) != 0xE0 ||
                ((header[1] >> 3) & 0x3) != 3 ||
                ((header[2] >> 2) & 0x3) != 0 ||
                bitrateIndex < 1 || bitrateIndex > 14) {
                results.fail("Encode/decode MP3 VBR quality levels",
                             "VBR output contains an invalid MPEG-1 frame header");
                return;
            }
            const int bitrate = bitrates[bitrateIndex - 1];
            if (firstBitrate < 0)
                firstBitrate = bitrate;
            else if (bitrate != firstBitrate)
                hasVariableBitrate = true;
            const size_t frameSize = static_cast<size_t>(
                144 * bitrate * 1000 / sampleRate +
                ((header[2] >> 1) & 1));
            if (frameSize < 4 || frameSize > encoded->size() - offset) {
                results.fail("Encode/decode MP3 VBR quality levels",
                             "VBR frame length exceeds the encoded data");
                return;
            }
            offset += frameSize;
        }
        if (offset != encoded->size()) {
            results.fail("Encode/decode MP3 VBR quality levels",
                         "VBR output has trailing bytes outside MPEG frames");
            return;
        }
        varyingBitrates[qualityIndex] = hasVariableBitrate;
        sawVariableBitrate = sawVariableBitrate || hasVariableBitrate;

        const auto tempPath = fs::temp_directory_path() /
            ("audio-io-mp3-vbr-" + std::to_string(quality) + "-" +
             std::to_string(std::chrono::steady_clock::now()
                 .time_since_epoch().count()) + ".mp3");
        {
            std::ofstream outputFile(
                tempPath, std::ios::binary | std::ios::trunc);
            if (!outputFile) {
                results.fail("Encode/decode MP3 VBR quality levels",
                             "Could not create a temporary MP3 file");
                return;
            }
            outputFile.write(
                reinterpret_cast<const char*>(encoded->data()),
                static_cast<std::streamsize>(encoded->size()));
            if (!outputFile) {
                outputFile.close();
                std::error_code removeError;
                fs::remove(tempPath, removeError);
                results.fail("Encode/decode MP3 VBR quality levels",
                             "Could not write a temporary MP3 file");
                return;
            }
        }

        AudioReader reader;
        auto decoded = reader.readFile(tempPath);
        std::error_code removeError;
        fs::remove(tempPath, removeError);
        if (removeError) {
            results.fail("Encode/decode MP3 VBR quality levels",
                         "Could not remove a temporary MP3 file");
            return;
        }
        if (!decoded || decoded->samples.empty() ||
            decoded->format.sampleRateHz != sampleRate ||
            decoded->format.channelCount != channels ||
            decoded->samples.size() != samples.size()) {
            const std::string reason = !decoded
                ? decoded.error().message
                : "Decoded audio length or format differs from the VBR input";
            results.fail("Encode/decode MP3 VBR quality levels", reason.c_str());
            return;
        }
    }

    if (!sawVariableBitrate) {
        results.fail("Encode/decode MP3 VBR quality levels",
                     "The quality sweep did not produce varying frame bitrates");
        return;
    }
    if (!varyingBitrates[9]) {
        results.fail("Encode/decode MP3 VBR quality levels",
                     "The q9 complex fixture did not vary frame bitrates");
        return;
    }
    for (size_t qualityIndex = 1; qualityIndex < std::size(encodedSizes);
         ++qualityIndex) {
        if (encodedSizes[qualityIndex - 1] < encodedSizes[qualityIndex]) {
            const std::string reason =
                "Encoded size increased as VBR quality budget decreased at q" +
                std::to_string(qualityIndex);
            results.fail("Encode/decode MP3 VBR quality levels", reason.c_str());
            return;
        }
    }

    const int sampleRates[] = {
        44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000
    };
    const int versions[] = {3, 3, 3, 2, 2, 2, 0, 0, 0};
    const int sampleRateIndices[] = {0, 1, 2, 0, 1, 2, 0, 1, 2};
    for (size_t rateIndex = 0; rateIndex < std::size(sampleRates); ++rateIndex) {
        const int matrixRate = sampleRates[rateIndex];
        const size_t frameSamples = matrixRate >= 32000 ? 1152u : 576u;
        const size_t matrixSampleCount = frameSamples * 4;
        for (int matrixChannels = 1; matrixChannels <= 2; ++matrixChannels) {
            std::vector<float> matrixSamples(
                matrixSampleCount * matrixChannels);
            for (size_t frame = 0; frame < matrixSampleCount; ++frame) {
                randomState = randomState * 1664525u + 1013904223u;
                const float noise = static_cast<float>(
                    (randomState >> 8) * (1.0 / 8388608.0) - 1.0);
                const double t = static_cast<double>(frame) / matrixRate;
                const float tone = static_cast<float>(
                    0.15 * std::sin(
                        2.0 * 3.14159265358979323846 * 330.0 * t));
                const float sample = frame % (frameSamples * 2) < frameSamples
                    ? tone : noise * 0.25f;
                for (int channel = 0; channel < matrixChannels; ++channel)
                    matrixSamples[frame * matrixChannels + channel] =
                        sample * (channel == 0 ? 1.0f : 0.8f);
            }

            const int matrixQualities[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
            size_t matrixEncodedSizes[10] = {};
            for (size_t qualityIndex = 0;
                 qualityIndex < std::size(matrixQualities); ++qualityIndex) {
                const int matrixQuality = matrixQualities[qualityIndex];
                Mp3EncodeOptions matrixOptions;
                matrixOptions.rateMode = Mp3RateMode::VariableBitrate;
                matrixOptions.vbrQuality = matrixQuality;
                auto matrixEncoded = writer.encodeMp3(
                    matrixSamples.data(),
                    static_cast<int64_t>(matrixSampleCount),
                    matrixRate, matrixChannels, matrixOptions);
                if (!matrixEncoded || matrixEncoded->size() < 4 ||
                    (*matrixEncoded)[0] != 0xFF ||
                    (((*matrixEncoded)[1] >> 3) & 0x3) != versions[rateIndex] ||
                    (((*matrixEncoded)[2] >> 2) & 0x3) !=
                        sampleRateIndices[rateIndex] ||
                    (((*matrixEncoded)[2] >> 4) & 0xF) == 0 ||
                    (((*matrixEncoded)[2] >> 4) & 0xF) == 15 ||
                    (((*matrixEncoded)[3] >> 6) & 0x3) !=
                        (matrixChannels == 1 ? 3 : 1)) {
                    const std::string reason = !matrixEncoded
                        ? matrixEncoded.error().message
                        : "VBR frame header has an invalid rate or channel mode";
                    results.fail("Encode/decode MP3 VBR sample-rate matrix",
                                 reason.c_str());
                    return;
                }
                matrixEncodedSizes[qualityIndex] = matrixEncoded->size();
                if (!fixtureDirectory.empty()) {
                    const auto fixturePath = fs::path{fixtureDirectory} /
                        ("mp3-vbr-q" + std::to_string(matrixQuality) + "-" +
                         std::to_string(matrixRate) + "hz-" +
                         std::to_string(matrixChannels) + "ch.mp3");
                    if (!write_fixture_file(
                            fixturePath, matrixEncoded.value())) {
                        results.fail(
                            "Encode/decode MP3 VBR sample-rate matrix",
                            "Could not write the requested VBR matrix fixture");
                        return;
                    }
                }

                const auto tempPath = fs::temp_directory_path() /
                    ("audio-io-mp3-vbr-matrix-" +
                     std::to_string(matrixRate) + "-" +
                     std::to_string(matrixChannels) + "-" +
                     std::to_string(matrixQuality) + "-" +
                     std::to_string(std::chrono::steady_clock::now()
                         .time_since_epoch().count()) + ".mp3");
                {
                    std::ofstream outputFile(
                        tempPath, std::ios::binary | std::ios::trunc);
                    if (!outputFile) {
                        results.fail(
                            "Encode/decode MP3 VBR sample-rate matrix",
                            "Could not create a temporary MP3 file");
                        return;
                    }
                    outputFile.write(
                        reinterpret_cast<const char*>(matrixEncoded->data()),
                        static_cast<std::streamsize>(matrixEncoded->size()));
                    if (!outputFile) {
                        outputFile.close();
                        std::error_code removeError;
                        fs::remove(tempPath, removeError);
                        results.fail(
                            "Encode/decode MP3 VBR sample-rate matrix",
                            "Could not write a temporary MP3 file");
                        return;
                    }
                }

                AudioReader matrixReader;
                auto matrixDecoded = matrixReader.readFile(tempPath);
                std::error_code removeError;
                fs::remove(tempPath, removeError);
                if (removeError) {
                    results.fail(
                        "Encode/decode MP3 VBR sample-rate matrix",
                        "Could not remove a temporary MP3 file");
                    return;
                }
                if (!matrixDecoded || matrixDecoded->samples.empty() ||
                    matrixDecoded->format.sampleRateHz != matrixRate ||
                    matrixDecoded->format.channelCount != matrixChannels ||
                    matrixDecoded->samples.size() != matrixSamples.size()) {
                    const std::string reason = !matrixDecoded
                        ? matrixDecoded.error().message
                        : "Decoded length or format does not match the VBR input";
                    results.fail(
                        "Encode/decode MP3 VBR sample-rate matrix",
                        reason.c_str());
                    return;
                }
            }
            for (size_t qualityIndex = 1;
                 qualityIndex < std::size(matrixEncodedSizes);
                 ++qualityIndex) {
                if (matrixEncodedSizes[qualityIndex - 1] <
                    matrixEncodedSizes[qualityIndex]) {
                    const std::string reason =
                        "Encoded size increased as VBR quality budget "
                        "decreased at q" + std::to_string(qualityIndex);
                    results.fail(
                        "Encode/decode MP3 VBR sample-rate matrix",
                        reason.c_str());
                    return;
                }
            }
        }
    }

    Mp3EncodeOptions cappedOptions;
    cappedOptions.rateMode = Mp3RateMode::VariableBitrate;
    cappedOptions.bitrateKbps = 128;
    cappedOptions.vbrQuality = 4;
    auto capped = writer.encodeMp3(
        samples.data(), static_cast<int64_t>(sampleFrameCount),
        sampleRate, channels, cappedOptions);
    if (!capped) {
        results.fail("Enforce MP3 VBR maximum bitrate",
                     capped.error().message.c_str());
        return;
    }
    size_t cappedOffset = 0;
    while (cappedOffset + 4 <= capped->size()) {
        const std::uint8_t* header = capped->data() + cappedOffset;
        const int bitrateIndex = (header[2] >> 4) & 0x0F;
        if (header[0] != 0xFF || bitrateIndex < 1 || bitrateIndex > 9) {
            results.fail("Enforce MP3 VBR maximum bitrate",
                         "A VBR frame exceeded the configured 128 kbit/s cap");
            return;
        }
        const int bitrate = bitrates[bitrateIndex - 1];
        const size_t frameSize = static_cast<size_t>(
            144 * bitrate * 1000 / sampleRate + ((header[2] >> 1) & 1));
        if (frameSize < 4 || frameSize > capped->size() - cappedOffset) {
            results.fail("Enforce MP3 VBR maximum bitrate",
                         "Capped VBR frame length exceeds encoded data");
            return;
        }
        cappedOffset += frameSize;
    }
    if (cappedOffset != capped->size()) {
        results.fail("Enforce MP3 VBR maximum bitrate",
                     "Capped VBR output has trailing bytes");
        return;
    }

    Mp3EncodeOptions invalidQuality;
    invalidQuality.rateMode = Mp3RateMode::VariableBitrate;
    invalidQuality.vbrQuality = 10;
    if (writer.encodeMp3(
            samples.data(), static_cast<int64_t>(sampleFrameCount),
            sampleRate, channels, invalidQuality)) {
        results.fail("Reject invalid MP3 VBR quality",
                     "VBR quality 10 should be rejected");
        return;
    }

    std::cout << "[INFO] VBR sizes q0/q4/q9: "
              << encodedSizes[0] << "/" << encodedSizes[4] << "/"
              << encodedSizes[9] << " bytes; varying frames q0/q4/q9: "
              << varyingBitrates[0] << "/" << varyingBitrates[4] << "/"
              << varyingBitrates[9] << '\n';
    results.pass("VBR quality, cap, and all sample rates");
    results.pass("Reject invalid MP3 VBR quality");
}

void test_reuses_inactive_stereo_budget(TestResults& results) {
    constexpr int sampleRate = 48000;
    constexpr int channels = 2;
    constexpr int sampleFrames = sampleRate * 3;
    constexpr double pi = 3.14159265358979323846;
    struct RateModeCase {
        Mp3RateMode mode;
        int bitrateKbps;
        const char* name;
    };
    const RateModeCase rateModes[] = {
        {Mp3RateMode::VariableBitrate, 0, "vbr-q9"},
        {Mp3RateMode::ConstantBitrate, 32, "cbr32"},
        {Mp3RateMode::AverageBitrate, 32, "abr32"}
    };
    std::vector<float> samples(
        static_cast<size_t>(sampleFrames) * channels);
    for (int frame = 0; frame < sampleFrames; ++frame) {
        const double time = static_cast<double>(frame) / sampleRate;
        float value = static_cast<float>(
            0.55 * std::sin(2.0 * pi * 440.0 * time) +
            0.25 * std::sin(2.0 * pi * 997.0 * time) +
            0.12 * std::sin(2.0 * pi * 3300.0 * time));
        if (frame % 12000 < 120) {
            value += static_cast<float>(
                0.55 * std::sin(2.0 * pi * 7000.0 * time));
        }
        value = std::max(-0.95f, std::min(0.95f, value));
        samples[static_cast<size_t>(frame) * channels] = value;
        samples[static_cast<size_t>(frame) * channels + 1] = value;
    }

    AudioWriter writer;
    for (const RateModeCase& rateMode : rateModes) {
        Mp3EncodeOptions options;
        options.rateMode = rateMode.mode;
        options.bitrateKbps = rateMode.bitrateKbps;
        options.vbrQuality = 9;
        auto encoded = writer.encodeMp3(
            samples.data(), sampleFrames, sampleRate, channels, options);
        if (!encoded) {
            const std::string reason =
                std::string(rateMode.name) + ": " + encoded.error().message;
            results.fail("Reuse inactive stereo budget across rate modes",
                         reason.c_str());
            return;
        }

        const auto tempPath = fs::temp_directory_path() /
            ("audio-io-mp3-active-budget-" +
             std::string(rateMode.name) + "-" +
             std::to_string(std::chrono::steady_clock::now()
                 .time_since_epoch().count()) + ".mp3");
        if (!write_fixture_file(tempPath, encoded.value())) {
            std::error_code removeError;
            fs::remove(tempPath, removeError);
            results.fail("Reuse inactive stereo budget across rate modes",
                         "Could not write the temporary MP3 file");
            return;
        }

        AudioReader reader;
        auto decoded = reader.readFile(tempPath);
        std::error_code removeError;
        fs::remove(tempPath, removeError);
        if (removeError) {
            results.fail("Reuse inactive stereo budget across rate modes",
                         "Could not remove the temporary MP3 file");
            return;
        }
        if (!decoded || decoded->format.sampleRateHz != sampleRate ||
            decoded->format.channelCount != channels ||
            decoded->samples.size() != samples.size()) {
            const std::string reason = !decoded
                ? std::string(rateMode.name) + ": " +
                    decoded.error().message
                : std::string(rateMode.name) +
                    ": decoded format or sample count differs from input";
            results.fail("Reuse inactive stereo budget across rate modes",
                         reason.c_str());
            return;
        }

        double signalEnergy = 0.0;
        double errorEnergy = 0.0;
        for (size_t i = 0; i < samples.size(); ++i) {
            const double source = samples[i];
            const double difference = source - decoded->samples[i];
            signalEnergy += source * source;
            errorEnergy += difference * difference;
        }
        const double snrDb = errorEnergy > 0.0
            ? 10.0 * std::log10(signalEnergy / errorEnergy)
            : std::numeric_limits<double>::infinity();
        if (std::isnan(snrDb) || snrDb < 20.0) {
            const std::string reason =
                std::string(rateMode.name) + ": correlated-stereo SNR is " +
                std::to_string(snrDb) + " dB";
            results.fail("Reuse inactive stereo budget across rate modes",
                         reason.c_str());
            return;
        }
    }

    results.pass("Reuse inactive stereo budget across rate modes");
}

void test_abr_encode_decode(TestResults& results) {
    const int sampleRates[] = {
        44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000
    };
    const int versions[] = {3, 3, 3, 2, 2, 2, 0, 0, 0};
    const int sampleRateIndices[] = {0, 1, 2, 0, 1, 2, 0, 1, 2};
    const int mpeg1Bitrates[] = {
        32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320
    };
    const int mpeg2Bitrates[] = {
        8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160
    };

    AudioWriter writer;
    std::string fixtureDirectory;
    if (!prepare_optional_fixture_directory(
            "AUDIO_IO_MP3_ABR_FIXTURE_DIR", fixtureDirectory)) {
        results.fail("Encode/decode MP3 ABR matrix",
                     "Could not prepare the ABR fixture directory");
        return;
    }

    bool sawVariableBitrate = false;
    for (size_t rateIndex = 0;
         rateIndex < sizeof(sampleRates) / sizeof(sampleRates[0]);
         ++rateIndex) {
        const int sampleRate = sampleRates[rateIndex];
        const int targetBitrate = sampleRate >= 32000 ? 120 : 64;
        const size_t samplesPerFrame = sampleRate >= 32000 ? 1152u : 576u;
        const size_t encodedFrameCount = sampleRate == 44100 ? 192u : 12u;
        const size_t sampleFrameCount = samplesPerFrame * encodedFrameCount;

        for (int channels = 1; channels <= 2; ++channels) {
            std::vector<float> samples(sampleFrameCount * channels);
            std::uint32_t randomState = 0xA341316Cu;
            for (size_t frame = 0; frame < sampleFrameCount; ++frame) {
                randomState = randomState * 1664525u + 1013904223u;
                const float noise = static_cast<float>(
                    (randomState >> 8) * (1.0 / 8388608.0) - 1.0);
                const double time = static_cast<double>(frame) / sampleRate;
                const float tone = static_cast<float>(
                    0.12 * std::sin(
                        2.0 * 3.14159265358979323846 * 330.0 * time));
                const size_t segment = frame / (samplesPerFrame * 3);
                const float sample = segment % 2 == 0 ? tone : noise * 0.6f;
                for (int channel = 0; channel < channels; ++channel)
                    samples[frame * channels + channel] =
                        sample * (channel == 0 ? 1.0f : 0.8f);
            }

            Mp3EncodeOptions options;
            options.rateMode = Mp3RateMode::AverageBitrate;
            options.bitrateKbps = targetBitrate;
            options.enableCrc = sampleRate == 44100 && channels == 2;
            auto encoded = writer.encodeMp3(
                samples.data(), static_cast<int64_t>(sampleFrameCount),
                sampleRate, channels, options);
            if (!encoded) {
                results.fail("Encode/decode MP3 ABR matrix",
                             encoded.error().message.c_str());
                return;
            }

            size_t offset = 0;
            size_t frameCount = 0;
            size_t totalFrameBytes = 0;
            int firstBitrate = -1;
            bool rateVaries = false;
            const int* bitrates =
                sampleRate >= 32000 ? mpeg1Bitrates : mpeg2Bitrates;
            const int coefficient = sampleRate >= 32000 ? 144 : 72;
            while (offset + 4 <= encoded->size()) {
                const std::uint8_t* header = encoded->data() + offset;
                const int bitrateIndex = (header[2] >> 4) & 0x0F;
                const int bitrate = bitrateIndex >= 1 && bitrateIndex <= 14
                    ? bitrates[bitrateIndex - 1] : 0;
                const int padding = (header[2] >> 1) & 1;
                const size_t frameSize = bitrate == 0 ? 0 : static_cast<size_t>(
                    coefficient * bitrate * 1000 / sampleRate + padding);
                if (header[0] != 0xFF ||
                    ((header[1] >> 3) & 0x3) != versions[rateIndex] ||
                    ((header[1] >> 1) & 0x3) != 1 ||
                    ((header[2] >> 2) & 0x3) != sampleRateIndices[rateIndex] ||
                    bitrate == 0 || frameSize < 4 ||
                    frameSize > encoded->size() - offset ||
                    ((header[3] >> 6) & 0x3) != (channels == 1 ? 3 : 1)) {
                    results.fail("Encode/decode MP3 ABR matrix",
                                 "ABR output has an invalid or truncated MPEG frame");
                    return;
                }
                const int mpegVersion =
                    static_cast<int>((header[1] >> 3) & 0x3u);
                const bool crcProtected = (header[1] & 1u) == 0;
                const int channelMode =
                    static_cast<int>((header[3] >> 6) & 0x3u);
                const size_t sideInfoBytes = mpegVersion == 3
                    ? (channelMode == 3 ? 17 : 32)
                    : (channelMode == 3 ? 9 : 17);
                const size_t xingOffset =
                    4 + (crcProtected ? 2 : 0) + sideInfoBytes;
                const bool isXingHeaderFrame = offset == 0 &&
                    frameSize >= xingOffset + 4 &&
                    std::memcmp(header + xingOffset, "Xing", 4) == 0;
                if ((isXingHeaderFrame && crcProtected) ||
                    (!isXingHeaderFrame &&
                     crcProtected != options.enableCrc)) {
                    results.fail(
                        "Encode/decode MP3 ABR matrix",
                        "CRC protection does not match the frame role");
                    return;
                }
                if (!isXingHeaderFrame) {
                    if (firstBitrate < 0)
                        firstBitrate = bitrate;
                    else if (bitrate != firstBitrate)
                        rateVaries = true;
                    totalFrameBytes += frameSize;
                    ++frameCount;
                }
                offset += frameSize;
            }
            if (frameCount == 0 || offset != encoded->size()) {
                results.fail("Encode/decode MP3 ABR matrix",
                             "ABR output has no complete frames or trailing data");
                return;
            }

            const double averageBitrate =
                static_cast<double>(totalFrameBytes) * 8.0 * sampleRate /
                (static_cast<double>(frameCount) * samplesPerFrame * 1000.0);
            if (averageBitrate > targetBitrate + 1e-9 ||
                averageBitrate < targetBitrate * 0.8) {
                const std::string reason =
                    "Measured average " + std::to_string(averageBitrate) +
                    " kbit/s is outside the 80%-100% target window (" +
                    std::to_string(targetBitrate) + " kbit/s)";
                results.fail("Enforce MP3 ABR average-rate budget",
                             reason.c_str());
                return;
            }
            if (sampleRate == 44100 && channels == 2)
                sawVariableBitrate = rateVaries;

            fs::path encodedPath;
            const bool keepFixture = !fixtureDirectory.empty();
            if (keepFixture) {
                encodedPath = fs::path{fixtureDirectory} /
                    ("mp3-abr-" + std::to_string(targetBitrate) + "k-" +
                     std::to_string(sampleRate) + "hz-" +
                     std::to_string(channels) + "ch.mp3");
            } else {
                encodedPath = fs::temp_directory_path() /
                    ("audio-io-mp3-abr-" + std::to_string(sampleRate) + "-" +
                     std::to_string(channels) + "-" +
                     std::to_string(std::chrono::steady_clock::now()
                         .time_since_epoch().count()) + ".mp3");
            }
            if (!write_fixture_file(encodedPath, encoded.value())) {
                results.fail("Encode/decode MP3 ABR matrix",
                             "Could not write an ABR validation fixture");
                return;
            }

            AudioReader reader;
            auto decoded = reader.readFile(encodedPath);
            std::error_code removeError;
            if (!keepFixture)
                fs::remove(encodedPath, removeError);
            if (removeError) {
                results.fail("Encode/decode MP3 ABR matrix",
                             "Could not remove a temporary ABR fixture");
                return;
            }
            if (!decoded || decoded->samples.empty() ||
                decoded->format.sampleRateHz != sampleRate ||
                decoded->format.channelCount != channels ||
                decoded->samples.size() != samples.size()) {
                const std::string reason = !decoded
                    ? decoded.error().message
                    : "Decoded ABR length or format does not match the input";
                results.fail("Encode/decode MP3 ABR matrix", reason.c_str());
                return;
            }
        }
    }

    if (!sawVariableBitrate) {
        results.fail("Encode/decode MP3 ABR matrix",
                     "ABR did not vary frame bitrates for the complex signal");
        return;
    }
    std::vector<float> silence(1152, 0.0f);
    Mp3EncodeOptions defaultOptions;
    defaultOptions.rateMode = Mp3RateMode::AverageBitrate;
    auto defaultEncoded = writer.encodeMp3(
        silence.data(), 1152, 44100, 1, defaultOptions);
    if (!defaultEncoded || defaultEncoded->empty()) {
        results.fail("Use default MP3 ABR target",
                     "The default MPEG-1 ABR target was rejected");
        return;
    }

    Mp3EncodeOptions invalidOptions;
    invalidOptions.rateMode = Mp3RateMode::AverageBitrate;
    invalidOptions.bitrateKbps = 31;
    if (writer.encodeMp3(
            silence.data(), 1152, 44100, 1, invalidOptions)) {
        results.fail("Reject out-of-range MP3 ABR target",
                     "An ABR target below the MPEG-1 minimum was accepted");
        return;
    }
    results.pass("ABR average-rate limit, frame variation, and 9-rate/channel matrix");
    results.pass("Use default MP3 ABR target");
    results.pass("Reject out-of-range MP3 ABR target");
}

// Test 5: Test different sample rates
void test_various_sample_rates(TestResults& results) {
    const int channels = 2;
    const int sampleRates[] = {
        44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000
    };
    const int versions[] = {3, 3, 3, 2, 2, 2, 0, 0, 0};
    const int sampleRateIndices[] = {0, 1, 2, 0, 1, 2, 0, 1, 2};
    
    AudioWriter writer;
    for (size_t i = 0; i < std::size(sampleRates); ++i) {
        const int sampleRate = sampleRates[i];
        const int bitrate = sampleRate >= 32000 ? 128 : 64;
        std::vector<float> samples(sampleRate * channels, 0.1f); // 1 second
        
        auto encodeResult = writer.encodeMp3(
            samples.data(),
            sampleRate,
            sampleRate,
            channels,
            bitrate
        );
        
        if (!encodeResult) {
            results.fail("Encode various sample rates", 
                        (std::string("Failed at ") + std::to_string(sampleRate) +
                         " Hz: " + encodeResult.error().message).c_str());
            return;
        }

        const auto& mp3Data = *encodeResult;
        if (mp3Data.size() < 4 || mp3Data[0] != 0xFF ||
            (mp3Data[1] & 0xE0) != 0xE0 ||
            ((mp3Data[1] >> 3) & 0x3) != versions[i] ||
            ((mp3Data[2] >> 2) & 0x3) != sampleRateIndices[i]) {
            results.fail("Encode various sample rates",
                         "Frame header does not match the requested sample rate");
            return;
        }

        auto defaultBitrateResult = writer.encodeMp3(
            samples.data(), sampleRate, sampleRate, channels);
        const int expectedDefaultBitrateIndex =
            sampleRate >= 32000 ? 14 : 12;
        if (!defaultBitrateResult || defaultBitrateResult->size() < 4 ||
            (((*defaultBitrateResult)[2] >> 4) & 0xF) !=
                expectedDefaultBitrateIndex) {
            const std::string reason = !defaultBitrateResult
                ? defaultBitrateResult.error().message
                : "Default CBR bitrate is invalid for the selected MPEG version";
            results.fail("Encode with version-appropriate default bitrate",
                         reason.c_str());
            return;
        }

        if (sampleRate == 8000) {
            AudioData audioData;
            audioData.format.sampleRateHz = sampleRate;
            audioData.format.channelCount = channels;
            audioData.format.sampleFormat = SampleFormat::Float32;
            audioData.format.totalSampleFrames = sampleRate;
            audioData.samples = samples;
            auto audioDataResult = writer.encodeMp3(audioData);
            if (!audioDataResult || audioDataResult->size() < 4 ||
                (((*audioDataResult)[2] >> 4) & 0xF) != 12) {
                results.fail("Encode AudioData with default MP3 bitrate",
                    audioDataResult
                        ? "Default MPEG-2.5 bitrate index is invalid"
                        : audioDataResult.error().message.c_str());
                return;
            }

            const auto defaultFilePath = fs::temp_directory_path() /
                ("audio-io-mp3-default-" +
                 std::to_string(std::chrono::steady_clock::now()
                     .time_since_epoch().count()) + ".mp3");
            auto defaultWriteResult = writer.writeFile(
                defaultFilePath, audioData);
            if (!defaultWriteResult) {
                results.fail("Write low-rate MP3 with default settings",
                    defaultWriteResult.error().message.c_str());
                return;
            }
            AudioReader defaultReader;
            auto defaultFormatResult = defaultReader.readFormat(defaultFilePath);
            std::error_code defaultRemoveError;
            fs::remove(defaultFilePath, defaultRemoveError);
            if (defaultRemoveError) {
                results.fail("Clean up default MP3 test",
                    defaultRemoveError.message().c_str());
                return;
            }
            if (!defaultFormatResult ||
                defaultFormatResult->sampleRateHz != sampleRate ||
                defaultFormatResult->channelCount != channels) {
                const std::string reason = !defaultFormatResult
                    ? defaultFormatResult.error().message
                    : "Default MP3 file has an unexpected format";
                results.fail("Write low-rate MP3 with default settings",
                             reason.c_str());
                return;
            }
        }

        const auto tempPath = fs::temp_directory_path() /
            ("audio-io-mp3-rate-" + std::to_string(sampleRate) + "-" +
             std::to_string(std::chrono::steady_clock::now()
                 .time_since_epoch().count()) + ".mp3");
        auto writeResult = writer.writeToFile(tempPath, mp3Data);
        if (!writeResult) {
            results.fail("Decode various sample rates",
                         writeResult.error().message.c_str());
            return;
        }

        AudioReader reader;
        auto decodeResult = reader.readFile(tempPath);
        std::error_code removeError;
        fs::remove(tempPath, removeError);
        if (removeError) {
            results.fail("Clean up MP3 sample-rate test",
                         removeError.message().c_str());
            return;
        }
        if (!decodeResult ||
            decodeResult->format.sampleRateHz != sampleRate ||
            decodeResult->format.channelCount != channels) {
            const std::string reason = !decodeResult
                ? decodeResult.error().message
                : "Decoded format does not match the encoded sample rate/channels";
            results.fail("Decode various sample rates", reason.c_str());
            return;
        }
    }
    
    results.pass("Encode/decode all standard sample rates");
}

// Test 6: Validate error handling - invalid sample rate
void test_invalid_sample_rate(TestResults& results) {
    std::vector<float> samples(1000, 0.0f);
    
    AudioWriter writer;
    auto encodeResult = writer.encodeMp3(
        samples.data(),
        500,
        12345, // Not a standard MPEG-1/2/2.5 MP3 sample rate
        2,
        192
    );
    
    if (encodeResult) {
        results.fail("Invalid sample rate error handling", "Should have failed");
        return;
    }
    
    results.pass("Invalid sample rate error handling");
}

// Test 7: Validate error handling - invalid channel count
void test_invalid_channels(TestResults& results) {
    std::vector<float> samples(1000, 0.0f);
    
    AudioWriter writer;
    auto encodeResult = writer.encodeMp3(
        samples.data(),
        500,
        44100,
        5, // Invalid (only 1 or 2 supported)
        192
    );
    
    if (encodeResult) {
        results.fail("Invalid channel count error handling", "Should have failed");
        return;
    }
    
    results.pass("Invalid channel count error handling");
}

void test_invalid_null_and_frame_arguments(TestResults& results) {
    AudioWriter writer;

    if (writer.encodeMp3(
            nullptr, 500, 44100, 1, 128)) {
        results.fail("Reject null MP3 PCM",
                     "Null PCM pointer should be rejected");
        return;
    }

    std::vector<float> samples(1000, 0.0f);
    if (writer.encodeMp3(
            samples.data(), -1, 44100, 1, 128)) {
        results.fail("Reject negative MP3 frame count",
                     "Negative frame count should be rejected");
        return;
    }

    if (writer.encodeMp3(
            samples.data(), 500, 44100, 0, 128)) {
        results.fail("Reject zero MP3 channels",
                     "Zero-channel MP3 input should be rejected");
        return;
    }

    results.pass("Reject null PCM, negative frame count, and zero channels");
}

void test_short_block_transient_alignment(TestResults& results) {
    const int sampleRate = 48000;
    const int channels = 2;
    const int sampleFrames = sampleRate * 4;
    const int toneStart = sampleRate / 10;
    const int toneEnd = sampleRate / 2;
    const int transientFrame = 33 * 1152 + 100;
    std::vector<float> samples(
        static_cast<size_t>(sampleFrames) * channels, 0.0f);

    for (int frame = toneStart; frame < toneEnd; ++frame) {
        const double ramp = std::min(
            1.0, std::min(
                static_cast<double>(frame - toneStart) / 512.0,
                static_cast<double>(toneEnd - frame) / 512.0));
        const double time = static_cast<double>(frame) / sampleRate;
        const float tone = static_cast<float>(
            0.04 * ramp * (
                std::sin(2.0 * 3.14159265358979323846 * 443.0 * time) +
                0.5 * std::sin(2.0 * 3.14159265358979323846 * 997.0 * time)));
        samples[frame * channels] = tone;
        samples[frame * channels + 1] = tone;
    }
    samples[transientFrame * channels] = 0.8f;
    samples[transientFrame * channels + 1] = 0.8f;

    AudioWriter writer;
    Mp3EncodeOptions options;
    options.bitrateKbps = 320;
    options.writeXingHeader = false;
    options.writeGaplessInfo = false;
    auto encoded = writer.encodeMp3(
        samples.data(), sampleFrames, sampleRate, channels, options);
    if (!encoded) {
        results.fail("Preserve transient timing in short MP3 blocks",
                     encoded.error().message.c_str());
        return;
    }

    const auto tempPath = fs::temp_directory_path() /
        ("audio-io-mp3-short-transient-" +
         std::to_string(std::chrono::steady_clock::now()
             .time_since_epoch().count()) + ".mp3");
    {
        std::ofstream outputFile(tempPath, std::ios::binary | std::ios::trunc);
        if (!outputFile) {
            results.fail("Preserve transient timing in short MP3 blocks",
                         "Could not create a temporary MP3 file");
            return;
        }
        outputFile.write(
            reinterpret_cast<const char*>(encoded->data()),
            static_cast<std::streamsize>(encoded->size()));
        if (!outputFile) {
            outputFile.close();
            std::error_code removeError;
            fs::remove(tempPath, removeError);
            results.fail("Preserve transient timing in short MP3 blocks",
                         "Could not write the temporary MP3 file");
            return;
        }
    }

    AudioReader reader;
    auto decoded = reader.readFile(tempPath);
    std::error_code removeError;
    fs::remove(tempPath, removeError);
    if (removeError) {
        results.fail("Preserve transient timing in short MP3 blocks",
                     "Could not remove the temporary MP3 file");
        return;
    }
    if (!decoded || decoded->format.sampleRateHz != sampleRate ||
        decoded->format.channelCount != channels ||
        decoded->samples.size() % channels != 0) {
        const std::string reason = !decoded
            ? decoded.error().message
            : "Decoded format does not match the transient input";
        results.fail("Preserve transient timing in short MP3 blocks",
                     reason.c_str());
        return;
    }

    const int toneCompareStart = toneStart + 1024;
    const int toneCompareEnd = toneEnd - 1024;
    double bestCorrelation = -1.0;
    int decoderDelay = 0;
    for (int lag = 900; lag <= 1200; ++lag) {
        const int count = toneCompareEnd - toneCompareStart;
        if (toneCompareEnd + lag >=
            static_cast<int>(decoded->samples.size() / channels))
            continue;
        double sourceMean = 0.0;
        double outputMean = 0.0;
        for (int frame = toneCompareStart; frame < toneCompareEnd; ++frame) {
            sourceMean += samples[frame * channels];
            outputMean += decoded->samples[(frame + lag) * channels];
        }
        sourceMean /= count;
        outputMean /= count;
        double cross = 0.0;
        double sourceEnergy = 0.0;
        double outputEnergy = 0.0;
        for (int frame = toneCompareStart; frame < toneCompareEnd; ++frame) {
            const double source =
                samples[frame * channels] - sourceMean;
            const double output =
                decoded->samples[(frame + lag) * channels] - outputMean;
            cross += source * output;
            sourceEnergy += source * source;
            outputEnergy += output * output;
        }
        const double denominator = std::sqrt(sourceEnergy * outputEnergy);
        const double correlation = denominator > 0.0
            ? cross / denominator : 0.0;
        if (correlation > bestCorrelation) {
            bestCorrelation = correlation;
            decoderDelay = lag;
        }
    }

    const int decodedFrames =
        static_cast<int>(decoded->samples.size() / channels);
    const int expectedPeak = transientFrame + decoderDelay;
    if (expectedPeak >= decodedFrames) {
        results.fail("Preserve transient timing in short MP3 blocks",
                     "Decoded stream ends before the expected transient");
        return;
    }
    const int searchStart = std::max(0, expectedPeak - 64);
    const int searchEnd = std::min(decodedFrames, expectedPeak + 256);
    int decodedPeak = searchStart;
    float peakMagnitude = 0.0f;
    for (int frame = searchStart; frame < searchEnd; ++frame) {
        const float magnitude =
            std::abs(decoded->samples[frame * channels]);
        if (magnitude > peakMagnitude) {
            peakMagnitude = magnitude;
            decodedPeak = frame;
        }
    }
    if (bestCorrelation < 0.8 || peakMagnitude < 0.05f ||
        std::abs(decodedPeak - expectedPeak) > 32) {
        const std::string reason =
            "Transient peak offset after tone alignment: " +
            std::to_string(decodedPeak - expectedPeak) +
            " samples, magnitude " + std::to_string(peakMagnitude);
        results.fail("Preserve transient timing in short MP3 blocks",
                     reason.c_str());
        return;
    }

    results.pass("Preserve transient timing in short MP3 blocks");
}

void test_tail_padding_all_rates_and_channels(TestResults& results) {
    const int sampleRates[] = {
        8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000
    };
    const int channelCounts[] = {1, 2};
    const int delaySamples = 1057;
    const auto runId = std::chrono::steady_clock::now()
        .time_since_epoch().count();
    int caseIndex = 0;

    AudioWriter writer;
    AudioReader reader;
    for (int sampleRate : sampleRates) {
        const int samplesPerFrame = sampleRate >= 32000 ? 1152 : 576;
        const int sampleCounts[] = {
            1,
            samplesPerFrame - 1,
            samplesPerFrame,
            samplesPerFrame + 1,
            2 * samplesPerFrame - 1,
            2 * samplesPerFrame,
            2 * samplesPerFrame + 1
        };
        for (int channels : channelCounts) {
            for (int sampleFrames : sampleCounts) {
                std::vector<float> samples(
                    static_cast<size_t>(sampleFrames) * channels);
                for (int frame = 0; frame < sampleFrames; ++frame) {
                    const double time =
                        static_cast<double>(frame) / sampleRate;
                    const float value = static_cast<float>(
                        0.3 * std::sin(2.0 * 3.14159265358979323846 *
                                       443.0 * time));
                    for (int channel = 0; channel < channels; ++channel) {
                        samples[frame * channels + channel] =
                            value * (channel == 0 ? 1.0f : 0.8f);
                    }
                }

                Mp3EncodeOptions options;
                options.bitrateKbps = 64;
                options.writeXingHeader = false;
                options.writeGaplessInfo = false;
                auto encoded = writer.encodeMp3(
                    samples.data(), sampleFrames, sampleRate,
                    channels, options);
                if (!encoded) {
                    results.fail(
                        "Preserve MP3 tail samples across all rates/channels",
                        encoded.error().message.c_str());
                    return;
                }

                const auto tempPath = fs::temp_directory_path() /
                    ("audio-io-mp3-tail-" + std::to_string(runId) + "-" +
                     std::to_string(caseIndex++) + ".mp3");
                {
                    std::ofstream outputFile(
                        tempPath, std::ios::binary | std::ios::trunc);
                    if (!outputFile) {
                        results.fail(
                            "Preserve MP3 tail samples across all rates/channels",
                            "Could not create a temporary MP3 file");
                        return;
                    }
                    outputFile.write(
                        reinterpret_cast<const char*>(encoded->data()),
                        static_cast<std::streamsize>(encoded->size()));
                    if (!outputFile) {
                        outputFile.close();
                        std::error_code removeError;
                        fs::remove(tempPath, removeError);
                        results.fail(
                            "Preserve MP3 tail samples across all rates/channels",
                            "Could not write the temporary MP3 file");
                        return;
                    }
                }

                auto decoded = reader.readFile(tempPath);
                std::error_code removeError;
                fs::remove(tempPath, removeError);
                if (removeError) {
                    results.fail(
                        "Preserve MP3 tail samples across all rates/channels",
                        "Could not remove the temporary MP3 file");
                    return;
                }
                if (!decoded || decoded->format.sampleRateHz != sampleRate ||
                    decoded->format.channelCount != channels ||
                    decoded->samples.size() % channels != 0) {
                    const std::string reason = !decoded
                        ? decoded.error().message
                        : "Decoded format does not match the MP3 input";
                    results.fail(
                        "Preserve MP3 tail samples across all rates/channels",
                        reason.c_str());
                    return;
                }

                const size_t decodedFrames =
                    decoded->samples.size() / channels;
                const size_t minimumFrames =
                    static_cast<size_t>(sampleFrames + delaySamples);
                if (decodedFrames < minimumFrames) {
                    const std::string reason =
                        "Tail coverage failed at " +
                        std::to_string(sampleRate) + " Hz, " +
                        std::to_string(channels) + " ch, " +
                        std::to_string(sampleFrames) + " input frames: got " +
                        std::to_string(decodedFrames) + ", expected at least " +
                        std::to_string(minimumFrames);
                    results.fail(
                        "Preserve MP3 tail samples across all rates/channels",
                        reason.c_str());
                    return;
                }
            }
        }
    }

    results.pass("Preserve MP3 tail samples across all rates/channels");
}

int main() {
    std::cout << "========================================\n";
    std::cout << "audio-io-1.0.0 MP3 Encoder Tests\n";
    std::cout << "========================================\n\n";
    
    TestResults results;
    
    // Run tests
    test_encode_sine_wave(results);
    test_encode_silence(results);
    test_encode_mono(results);
    test_various_bitrates(results);
    test_all_standard_cbr_bit_rates(results);
    test_public_crc_option(results);
    test_vbr_encode_decode(results);
    test_reuses_inactive_stereo_budget(results);
    test_short_block_transient_alignment(results);
    test_tail_padding_all_rates_and_channels(results);
    test_abr_encode_decode(results);
    test_various_sample_rates(results);
    test_invalid_sample_rate(results);
    test_invalid_channels(results);
    test_invalid_null_and_frame_arguments(results);
    
    // Summary
    results.summary();
    
    return (results.passedTests == results.totalTests) ? 0 : 1;
}
