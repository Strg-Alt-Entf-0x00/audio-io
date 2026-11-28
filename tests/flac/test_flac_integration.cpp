#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"
#include "audio_io/flac.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <string>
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

} // namespace

int main() {
    using namespace audio_io;
    using namespace audio_io::flac;

    bool passed = true;
    FlacCodec codec;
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
    tags.title = "FLAC integration round trip";
    tags.artist = "audio-io test";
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
                              && metadata->year == tags.year
                              && metadata->trackNumber == tags.trackNumber,
                              "common metadata mapping");
        }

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
