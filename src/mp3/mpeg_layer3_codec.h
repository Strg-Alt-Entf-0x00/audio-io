#pragma once

#include "audio_io/audio_reader.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace audio_io::mp3 {

enum class Mp3RateControlMode {
    ConstantBitrate,
    AverageBitrate,
    VariableBitrate
};

class Mp3Decoder {
public:
    Mp3Decoder();
    ~Mp3Decoder();

    Mp3Decoder(const Mp3Decoder&) = delete;
    Mp3Decoder& operator=(const Mp3Decoder&) = delete;
    Mp3Decoder(Mp3Decoder&&) noexcept;
    Mp3Decoder& operator=(Mp3Decoder&&) noexcept;

    Expected<std::vector<float>, AudioError> decode(
        const uint8_t* bytes,
        size_t byteCount);
    Expected<std::vector<float>, AudioError> finish();
    void reset();
    void resetForSeek();

    int channelCount() const;
    int sampleRateHz() const;
    bool gaplessInfoReady() const;
    size_t leadingTrimFrames() const;
    size_t trailingTrimFrames() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct Mp3SeekEntry {
    uint64_t byteOffset = 0;
    int64_t rawSampleStart = 0;
};

struct Mp3SeekIndex {
    std::vector<Mp3SeekEntry> frames;
    size_t leadingTrimFrames = 0;
    size_t trailingTrimFrames = 0;
    int64_t totalRawSamples = 0;
    int64_t totalPlayableSamples = 0;
    AudioFormat format{};
};

// Incremental chunked MP3 encoder for streaming output (AudioWriteStream).
class Mp3StreamEncoder {
public:
    Mp3StreamEncoder();
    ~Mp3StreamEncoder();

    Mp3StreamEncoder(const Mp3StreamEncoder&) = delete;
    Mp3StreamEncoder& operator=(const Mp3StreamEncoder&) = delete;
    Mp3StreamEncoder(Mp3StreamEncoder&&) noexcept;
    Mp3StreamEncoder& operator=(Mp3StreamEncoder&&) noexcept;

    Expected<bool, AudioError> open(
        int sampleRateHz,
        int channelCount,
        int bitrateKbps,
        bool enableCrc = false,
        Mp3RateControlMode rateMode = Mp3RateControlMode::ConstantBitrate,
        int vbrQuality = 4);

    // Reserve size in bytes for the leading Xing/Info+gapless frame (written as
    // zeroed placeholder on stream open, then patched with buildXingFrame() on close).
    size_t xingPlaceholderBytes() const;

    Expected<std::vector<uint8_t>, AudioError> encodeChunk(
        const float* pcmSamples,
        size_t sampleFrameCount);

    Expected<std::vector<uint8_t>, AudioError> flush();

    // Build finalized Xing/Info+gapless header frame of size xingPlaceholderBytes()
    // after flush() completes.
    Expected<std::vector<uint8_t>, AudioError> buildXingFrame(bool writeGaplessInfo = true) const;

    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class Mp3Codec {
public:
    Expected<std::vector<uint8_t>, AudioError> encode(
        const float* pcmSamples,
        int64_t sampleFrameCount,
        int sampleRateHz,
        int channelCount,
        int bitrateKbps,
        bool enableCrc = false,
        Mp3RateControlMode rateMode = Mp3RateControlMode::ConstantBitrate,
        int vbrQuality = 4,
        bool writeXingHeader = true,
        bool writeGaplessInfo = true) const;

    Expected<AudioData, AudioError> decode(
        const std::filesystem::path& filePath) const;

    Expected<AudioData, AudioError> decode(
        std::span<const uint8_t> bytes) const;

    Expected<AudioFormat, AudioError> readFormat(
        const std::filesystem::path& filePath) const;

    Expected<AudioFormat, AudioError> readFormat(
        std::span<const uint8_t> bytes) const;

    Expected<Mp3SeekIndex, AudioError> buildSeekIndex(
        const std::filesystem::path& filePath) const;
};

} // namespace audio_io::mp3
