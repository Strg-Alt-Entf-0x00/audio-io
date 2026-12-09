#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"
#include "audio_io/flac.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

bool require(bool condition, const char* message) {
    if (!condition) std::cerr << "FAIL: " << message << '\n';
    return condition;
}

bool samePcm(const audio_io::flac::FlacPcmAudio& left,
             const audio_io::flac::FlacPcmAudio& right) {
    return left.format.sampleRateHz == right.format.sampleRateHz
        && left.format.channelCount == right.format.channelCount
        && left.format.bitDepth == right.format.bitDepth
        && left.format.totalSampleFrames == right.format.totalSampleFrames
        && left.samples == right.samples;
}

bool verifyInvalidUtf8VorbisCommentRecovery() {
    using namespace audio_io;
    using namespace audio_io::flac;

    FlacPcmAudio source;
    source.format.sampleRateHz = 48000;
    source.format.channelCount = 1;
    source.format.bitDepth = 16;
    source.format.totalSampleFrames = 32;
    source.samples.resize(32);
    for (size_t i = 0; i < source.samples.size(); ++i) {
        source.samples[i] = static_cast<int32_t>(i * 257) - 4096;
    }

    FlacMetadata tags;
    tags.comment = "legacy \xC2\xA9";
    FlacCodec codec;
    auto encoded = codec.encodePcm(source, &tags);
    if (!encoded) return false;

    auto& bytes = *encoded;
    if (bytes.size() < 8 || std::memcmp(bytes.data(), "fLaC", 4) != 0) {
        return false;
    }
    auto readLe32 = [&](size_t offset, uint32_t& value) {
        if (offset > bytes.size() || bytes.size() - offset < 4) return false;
        value = static_cast<uint32_t>(bytes[offset])
            | (static_cast<uint32_t>(bytes[offset + 1]) << 8)
            | (static_cast<uint32_t>(bytes[offset + 2]) << 16)
            | (static_cast<uint32_t>(bytes[offset + 3]) << 24);
        return true;
    };

    size_t blockOffset = 4;
    bool lastBlock = false;
    bool corruptedComment = false;
    while (!lastBlock) {
        if (blockOffset > bytes.size() || bytes.size() - blockOffset < 4) {
            return false;
        }
        const uint8_t header = bytes[blockOffset];
        lastBlock = (header & 0x80) != 0;
        const uint8_t blockType = header & 0x7F;
        const size_t blockLength = (static_cast<size_t>(bytes[blockOffset + 1]) << 16)
            | (static_cast<size_t>(bytes[blockOffset + 2]) << 8)
            | bytes[blockOffset + 3];
        const size_t dataOffset = blockOffset + 4;
        if (blockLength > bytes.size() - dataOffset) return false;

        if (blockType == 4) {
            size_t cursor = dataOffset;
            uint32_t vendorLength = 0;
            if (!readLe32(cursor, vendorLength)) return false;
            cursor += 4;
            const size_t blockEnd = dataOffset + blockLength;
            if (cursor > blockEnd || vendorLength > blockEnd - cursor) return false;
            cursor += vendorLength;
            uint32_t commentCount = 0;
            if (!readLe32(cursor, commentCount)) return false;
            cursor += 4;

            for (uint32_t i = 0; i < commentCount; ++i) {
                uint32_t commentLength = 0;
                if (!readLe32(cursor, commentLength)) return false;
                cursor += 4;
                if (cursor > blockEnd || commentLength > blockEnd - cursor) return false;
                constexpr std::string_view kLegacyCopyright = "legacy \xC2\xA9";
                const std::string_view entry(
                    reinterpret_cast<const char*>(bytes.data() + cursor),
                    commentLength);
                const size_t valueOffset = entry.find(kLegacyCopyright);
                if (entry.starts_with("COMMENT=")
                    && valueOffset != std::string_view::npos) {
                    const size_t copyrightOffset = cursor + valueOffset + 7;
                    bytes[copyrightOffset] = 0xA9;
                    bytes[copyrightOffset + 1] = ' ';
                    corruptedComment = true;
                    break;
                }
                cursor += commentLength;
            }
            if (corruptedComment) break;
        }

        blockOffset = dataOffset + blockLength;
    }
    if (!corruptedComment) return false;

    AudioReader reader;
    auto metadata = reader.readMetadata(std::span<const uint8_t>(bytes));
    auto decoded = reader.readMemory(std::span<const uint8_t>(bytes));
    return metadata && metadata->comment == "legacy \xEF\xBF\xBD "
        && decoded && decoded->samples.size() == source.samples.size();
}

bool readOptionalFixtureDirectory(const char* variableName,
                                 std::string& directory) {
#ifdef _WIN32
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, variableName) != 0) {
        return false;
    }
    if (value) {
        directory.assign(value, length == 0 ? 0 : length - 1);
        std::free(value);
    }
#else
    const char* value = std::getenv(variableName);
    if (value) directory.assign(value);
#endif
    return true;
}

bool writeOptionalBoundaryFixture(const std::vector<uint8_t>& encoded,
                                 const std::string& filename) {
    std::string fixtureDirectory;
    if (!readOptionalFixtureDirectory(
            "AUDIO_IO_FLAC_BOUNDARY_FIXTURE_DIR", fixtureDirectory)) {
        std::cerr << "Could not read FLAC boundary fixture environment variable\n";
        return false;
    }
    if (fixtureDirectory.empty()) return true;

    std::error_code directoryError;
    const std::filesystem::path directory(fixtureDirectory);
    std::filesystem::create_directories(directory, directoryError);
    if (directoryError) {
        std::cerr << "Could not create FLAC boundary fixture directory: "
                  << directoryError.message() << '\n';
        return false;
    }

    std::ofstream output(
        directory / filename, std::ios::binary | std::ios::trunc);
    if (!output) {
        std::cerr << "Could not create FLAC boundary fixture: "
                  << filename << '\n';
        return false;
    }
    output.write(
        reinterpret_cast<const char*>(encoded.data()),
        static_cast<std::streamsize>(encoded.size()));
    if (!output) {
        std::cerr << "Could not write FLAC boundary fixture: "
                  << filename << '\n';
        return false;
    }
    return true;
}

bool copyOptionalInteropFixture(const std::filesystem::path& source,
                               const char* variableName,
                               const char* filename) {
    std::string fixtureDirectory;
    if (!readOptionalFixtureDirectory(variableName, fixtureDirectory)) {
        std::cerr << "Could not read FLAC interop fixture environment variable\n";
        return false;
    }
    if (fixtureDirectory.empty()) return true;

    std::error_code errorCode;
    const std::filesystem::path directory(fixtureDirectory);
    std::filesystem::create_directories(directory, errorCode);
    if (errorCode) {
        std::cerr << "Could not create FLAC interop fixture directory: "
                  << errorCode.message() << '\n';
        return false;
    }

    std::filesystem::copy_file(
        source, directory / filename,
        std::filesystem::copy_options::overwrite_existing, errorCode);
    if (errorCode) {
        std::cerr << "Could not copy FLAC interop fixture " << filename
                  << ": " << errorCode.message() << '\n';
        return false;
    }
    return true;
}

bool verifyExternalMetadataInputs() {
    std::string fixtureDirectory;
    if (!readOptionalFixtureDirectory(
            "AUDIO_IO_FLAC_EXTERNAL_INPUT_DIR", fixtureDirectory)) {
        std::cerr << "Could not read external FLAC metadata fixture directory\n";
        return false;
    }
    if (fixtureDirectory.empty()) return true;

    constexpr const char* filenames[] = {
        "ffmpeg-metadata-native.flac",
        "ffmpeg-metadata-ogg.oga",
    };
    constexpr const char* expectedTitle =
        "FLAC metadata " "\xC3\x9C" "berpr" "\xC3\xBC" "fung";
    constexpr const char* expectedComment =
        "UTF-8 " "\xC3\xA4" " and " "\xF0\x9F\x8E\xB5";

    audio_io::AudioReader reader;
    for (const char* filename : filenames) {
        const std::filesystem::path path =
            std::filesystem::path(fixtureDirectory) / filename;
        auto metadata = reader.readMetadata(path);
        if (!metadata || metadata->title != expectedTitle
            || metadata->artist != "audio-io test"
            || metadata->album != "Interoperability"
            || metadata->genre != "Test"
            || metadata->comment != expectedComment
            || metadata->year != 2026
            || metadata->trackNumber != 3) {
            std::cerr << "External FLAC metadata mapping failed for "
                      << filename << '\n';
            return false;
        }

        auto format = reader.readFormat(path);
        if (!format || format->sampleRateHz != 48000
            || format->channelCount != 2 || format->bitDepth != 16
            || format->totalSampleFrames != 512) {
            std::cerr << "External FLAC format metadata failed for "
                      << filename << '\n';
            return false;
        }

        auto decoded = reader.readFile(path);
        if (!decoded || decoded->samples.size() != 1024) {
            std::cerr << "External FLAC audio decode failed for "
                      << filename << '\n';
            return false;
        }
        for (const float sample : decoded->samples) {
            if (sample != 0.0f) {
                std::cerr << "External FLAC PCM mismatch for "
                          << filename << '\n';
                return false;
            }
        }
    }
    return true;
}

bool verifyRateChannelMatrix(audio_io::flac::FlacCodec& codec) {
    constexpr int sampleRates[] = {
        8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000,
        64000, 88200, 96000, 176400, 192000
    };
    constexpr uint64_t frameCount = 32;

    for (int bitDepth = 4; bitDepth <= 32; ++bitDepth) {
        const uint64_t sampleRange = uint64_t{1} << bitDepth;
        const int64_t sampleScale = int64_t{1} << (bitDepth - 1);
        for (const int sampleRate : sampleRates) {
            for (int channels = 1; channels <= 8; ++channels) {
                audio_io::flac::FlacPcmAudio source;
                source.format.sampleRateHz = sampleRate;
                source.format.channelCount = channels;
                source.format.bitDepth = bitDepth;
                source.format.totalSampleFrames = frameCount;
                source.samples.resize(
                    static_cast<size_t>(frameCount) * channels);
                for (size_t i = 0; i < source.samples.size(); ++i) {
                    const uint64_t value =
                        (static_cast<uint64_t>(i) * 7919) % sampleRange;
                    source.samples[i] = static_cast<int32_t>(
                        static_cast<int64_t>(value) - sampleScale);
                }
                source.samples[0] = static_cast<int32_t>(-sampleScale);
                source.samples[1] = static_cast<int32_t>(sampleScale - 1);

                for (const auto container : {
                         audio_io::flac::FlacContainer::Native,
                         audio_io::flac::FlacContainer::Ogg}) {
                    audio_io::flac::FlacEncodeOptions options;
                    options.threadCount = 1;
                    options.blockSize = static_cast<uint32_t>(frameCount);
                    options.container = container;
                    auto encoded = codec.encodePcm(source, nullptr, options);
                    if (!encoded) {
                        std::cerr << "FLAC matrix encode failed at "
                                  << sampleRate << " Hz, " << channels
                                  << " channels, " << bitDepth << " bits.\n";
                        return false;
                    }
                    auto decoded = codec.decodePcm(
                        std::span<const uint8_t>(encoded.value()));
                    if (!decoded || !samePcm(source, decoded.value())) {
                        std::cerr << "FLAC matrix roundtrip failed at "
                                  << sampleRate << " Hz, " << channels
                                  << " channels, " << bitDepth << " bits.\n";
                        return false;
                    }
                }
            }
        }
    }

    return true;
}

bool verifyBoundaryMatrix(audio_io::flac::FlacCodec& codec) {
    constexpr int sampleRates[] = {1, 1048575};
    constexpr int channelCounts[] = {1, 8};
    constexpr int bitDepths[] = {4, 32};
    constexpr uint64_t frameCount = 32;

    for (const int sampleRate : sampleRates) {
        for (const int channels : channelCounts) {
            for (const int bitDepth : bitDepths) {
                const uint64_t sampleRange = uint64_t{1} << bitDepth;
                const int64_t sampleScale = int64_t{1} << (bitDepth - 1);
                audio_io::flac::FlacPcmAudio source;
                source.format.sampleRateHz = sampleRate;
                source.format.channelCount = channels;
                source.format.bitDepth = bitDepth;
                source.format.totalSampleFrames = frameCount;
                source.samples.resize(
                    static_cast<size_t>(frameCount) * channels);
                for (uint64_t frame = 0; frame < frameCount; ++frame) {
                    for (int channel = 0; channel < channels; ++channel) {
                        const uint64_t value =
                            (frame * 7919 + channel * 104729) % sampleRange;
                        source.samples[
                            static_cast<size_t>(frame) * channels + channel] =
                            static_cast<int32_t>(
                                static_cast<int64_t>(value) - sampleScale);
                    }
                }
                source.samples[0] = static_cast<int32_t>(-sampleScale);
                source.samples[1] = static_cast<int32_t>(sampleScale - 1);

                for (const auto container : {
                         audio_io::flac::FlacContainer::Native,
                         audio_io::flac::FlacContainer::Ogg}) {
                    audio_io::flac::FlacEncodeOptions options;
                    options.threadCount = 1;
                    options.blockSize = static_cast<uint32_t>(frameCount);
                    options.container = container;
                    auto encoded = codec.encodePcm(source, nullptr, options);
                    if (!encoded) {
                        std::cerr << "FLAC boundary encode failed at "
                                  << sampleRate << " Hz, " << channels
                                  << " channels, " << bitDepth << " bits.\n";
                        return false;
                    }
                    auto decoded = codec.decodePcm(
                        std::span<const uint8_t>(encoded.value()));
                    if (!decoded || !samePcm(source, decoded.value())) {
                        std::cerr << "FLAC boundary roundtrip failed at "
                                  << sampleRate << " Hz, " << channels
                                  << " channels, " << bitDepth << " bits.\n";
                        return false;
                    }

                    const std::string containerName =
                        container == audio_io::flac::FlacContainer::Native
                            ? "native" : "ogg";
                    const std::string extension =
                        container == audio_io::flac::FlacContainer::Native
                            ? ".flac" : ".oga";
                    const std::string filename =
                        "flac-boundary-" + std::to_string(sampleRate) +
                        "hz-" + std::to_string(channels) + "ch-" +
                        std::to_string(bitDepth) + "bit-" + containerName +
                        extension;
                    if (!writeOptionalBoundaryFixture(
                            encoded.value(), filename)) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

} // namespace

int main() {
    using namespace audio_io;
    using namespace audio_io::flac;

    bool passed = true;
    FlacCodec codec;
    passed &= require(verifyInvalidUtf8VorbisCommentRecovery(),
                      "invalid UTF-8 FLAC comments recover without losing audio");
    passed &= require(verifyExternalMetadataInputs(),
                      "external FLAC metadata is readable through the public API");
    passed &= require(verifyRateChannelMatrix(codec),
                      "all standard FLAC rate/channel/bit-depth combinations roundtrip");
    passed &= require(verifyBoundaryMatrix(codec),
                      "FLAC minimum/maximum rate, channel, and bit-depth boundaries roundtrip");
    FlacPcmAudio source;
    source.format.sampleRateHz = 96000;
    source.format.channelCount = 2;
    source.format.bitDepth = 20;
    source.format.totalSampleFrames = 1024;
    source.samples.resize(2048);
    for (size_t i = 0; i < source.samples.size(); ++i) {
        const int32_t value = static_cast<int32_t>((i * 7919) % 1048576);
        source.samples[i] = value - 524288;
    }

    auto native = codec.encodePcm(source);
    passed &= require(native.has_value(), "native FLAC encode");
    if (!native) return 1;
    auto nativeDecoded = codec.decodePcm(*native);
    passed &= require(nativeDecoded.has_value(), "native FLAC decode");
    if (nativeDecoded) {
        passed &= require(samePcm(source, *nativeDecoded),
                          "native integer PCM is bit-exact");
    }

    FlacEncodeOptions oggOptions;
    oggOptions.container = FlacContainer::Ogg;
    auto ogg = codec.encodePcm(source, nullptr, oggOptions);
    passed &= require(ogg.has_value(), "Ogg-FLAC encode");
    if (!ogg) return 1;
    auto oggDecoded = codec.decodePcm(*ogg);
    passed &= require(oggDecoded.has_value(), "Ogg-FLAC decode");
    if (oggDecoded) {
        passed &= require(samePcm(source, *oggDecoded),
                          "Ogg-FLAC integer PCM is bit-exact");
    }

    AudioData floatAudio;
    floatAudio.format.sampleRateHz = 48000;
    floatAudio.format.channelCount = 2;
    floatAudio.format.sampleFormat = SampleFormat::Float32;
    floatAudio.format.fileFormat = FileFormat::Unknown;
    floatAudio.format.bitDepth = 0;
    floatAudio.format.bitrateKbps = 0;
    floatAudio.format.isVbr = false;
    floatAudio.format.totalSampleFrames = 512;
    floatAudio.samples.resize(1024);
    for (size_t i = 0; i < floatAudio.samples.size(); ++i) {
        floatAudio.samples[i] = static_cast<float>(
            0.7 * std::sin(static_cast<double>(i) * 0.031));
    }

    AudioMetadata tags;
    tags.title = "FLAC metadata " "\xC3\x9C" "berpr" "\xC3\xBC" "fung";
    tags.artist = "audio-io test";
    tags.album = "Interoperability";
    tags.genre = "Test";
    tags.comment = "UTF-8 " "\xC3\xA4" " and " "\xF0\x9F\x8E\xB5";
    tags.year = 2026;
    tags.trackNumber = 3;

    const auto suffix = std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count());
    const auto directory = std::filesystem::temp_directory_path();
    const auto nativePath = directory / ("audio-io-flac-" + suffix + ".flac");
    const auto oggPath = directory / ("audio-io-flac-" + suffix + ".oga");

    AudioWriter writer;
    auto nativeWrite = writer.writeFile(nativePath, floatAudio, &tags);
    passed &= require(nativeWrite.has_value(), "generic native FLAC write");
    if (nativeWrite) {
        AudioReader reader;
        auto format = reader.readFormat(nativePath);
        passed &= require(format.has_value(), "generic FLAC format read");
        if (format) {
            passed &= require(format->fileFormat == FileFormat::Flac
                              && format->bitDepth == 16
                              && format->sampleRateHz == 48000
                              && format->channelCount == 2,
                              "generic FLAC format fields");
        }

        auto metadata = reader.readMetadata(nativePath);
        passed &= require(metadata.has_value(), "generic FLAC metadata read");
        if (metadata) {
            passed &= require(metadata->title == tags.title
                              && metadata->artist == tags.artist
                              && metadata->album == tags.album
                              && metadata->genre == tags.genre
                              && metadata->comment == tags.comment
                              && metadata->year == tags.year
                              && metadata->trackNumber == tags.trackNumber,
                              "common metadata mapping");
        }
        passed &= require(
            copyOptionalInteropFixture(
                nativePath, "AUDIO_IO_FLAC_METADATA_FIXTURE_DIR",
                "flac-metadata-native.flac"),
            "optional native FLAC metadata fixture export");

        auto decoded = reader.readFile(nativePath);
        passed &= require(decoded.has_value(), "generic FLAC audio read");
        if (decoded) {
            passed &= require(decoded->samples.size() == floatAudio.samples.size(),
                              "generic FLAC decoded sample count");
            if (decoded->samples.size() == floatAudio.samples.size()) {
                for (size_t i = 0; i < decoded->samples.size(); ++i) {
                    if (std::abs(decoded->samples[i] - floatAudio.samples[i])
                        > 1.0f / 32768.0f) {
                        passed &= require(false, "generic FLAC float quantization");
                        break;
                    }
                }
            }
        }
    }

    auto oggWrite = writer.writeFile(oggPath, floatAudio, 24, &tags);
    passed &= require(oggWrite.has_value(), "generic Ogg-FLAC write");
    if (oggWrite) {
        AudioReader reader;
        auto metadata = reader.readMetadata(oggPath);
        passed &= require(metadata.has_value(), "generic Ogg-FLAC metadata read");
        if (metadata) {
            passed &= require(metadata->title == tags.title
                              && metadata->artist == tags.artist
                              && metadata->album == tags.album
                              && metadata->genre == tags.genre
                              && metadata->comment == tags.comment
                              && metadata->year == tags.year
                              && metadata->trackNumber == tags.trackNumber,
                              "generic Ogg-FLAC metadata mapping");
        }
        passed &= require(
            copyOptionalInteropFixture(
                oggPath, "AUDIO_IO_FLAC_METADATA_FIXTURE_DIR",
                "flac-metadata-ogg.oga"),
            "optional Ogg-FLAC metadata fixture export");

        auto decoded = reader.readFile(oggPath);
        passed &= require(decoded.has_value(), "generic Ogg-FLAC read");
        if (decoded) {
            passed &= require(decoded->format.fileFormat == FileFormat::Flac
                              && decoded->format.bitDepth == 24
                              && decoded->samples.size() == floatAudio.samples.size(),
                              "generic Ogg-FLAC format and sample count");
        }
    }

    AudioMetadata unsupported;
    unsupported.bwf.hasData = true;
    auto unsupportedResult = writer.encodeFlac(floatAudio, 16, &unsupported);
    passed &= require(!unsupportedResult,
                      "unsupported BWF metadata is reported, not dropped");

    std::error_code ignored;
    std::filesystem::remove(nativePath, ignored);
    std::filesystem::remove(oggPath, ignored);
    if (!passed) return 1;
    std::cout << "FLAC integration tests passed\n";
    return 0;
}
