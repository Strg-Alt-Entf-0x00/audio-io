#pragma once

#include "audio_io/expected.h"
#include "audio_io/export.h"
#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace audio_io::flac {

inline constexpr uint32_t kFlacMinimumBlockSize = 16;
inline constexpr uint32_t kFlacDefaultBlockSize = 4608;
inline constexpr uint32_t kFlacMaximumBlockSize = 65535;

struct FlacError {
    std::string message;
    int systemErrorCode = 0;
};

struct FlacFormat {
    int sampleRateHz = 0;
    int channelCount = 0;
    int bitDepth = 0;
    uint64_t totalSampleFrames = 0;
};

struct FlacAudio {
    std::vector<float> samples; // Interleaved normalized samples in [-1, 1].
    FlacFormat format;
};

struct FlacPcmAudio {
    // Interleaved signed PCM, right-aligned in int32_t and within bitDepth range.
    std::vector<int32_t> samples;
    FlacFormat format;
};

struct FlacMetadataBlock {
    uint8_t type = 0;
    std::vector<uint8_t> data;
};

struct FlacVorbisComment {
    std::string name;
    std::string value;
};

inline constexpr uint64_t kFlacSeekPointPlaceholder = ~uint64_t{0};

struct FlacSeekPoint {
    uint64_t sampleNumber = 0;
    uint64_t streamOffset = 0;
    uint16_t frameSamples = 0;
};

enum class FlacContainer : uint8_t {
    Native, // Native FLAC bitstream.
    Ogg     // Ogg-FLAC mapping.
};

struct FlacMetadata {
    std::string title;
    std::string artist;
    std::string album;
    std::string genre;
    std::string comment;
    std::string lyrics;
    int year = 0;
    int trackNumber = 0;
    int64_t durationMs = 0;
    std::vector<uint8_t> coverArtData;
    std::string coverArtMimeType;
    // Raw PICTURE blocks take precedence over the cover-art convenience fields.
    std::vector<FlacMetadataBlock> pictureBlocks;
    std::vector<FlacSeekPoint> seekPoints;
    std::vector<FlacMetadataBlock> opaqueBlocks;
    std::string vorbisVendor = "audio-io FLAC";
    std::vector<FlacVorbisComment> additionalComments;
};

inline constexpr int kFlacMinCompressionLevel = 0;
inline constexpr int kFlacDefaultCompressionLevel = 5;
inline constexpr int kFlacMaxCompressionLevel = 8;

struct FlacEncodeOptions {
    unsigned threadCount = 0;
    uint32_t blockSize = kFlacDefaultBlockSize;
    FlacContainer container = FlacContainer::Native;
    int compressionLevel = kFlacDefaultCompressionLevel;
};

using FlacPcmFrameCallback =
    std::function<Expected<bool, FlacError>(const FlacPcmAudio&)>;

class AUDIO_IO_API FlacCodec {
public:
    Expected<std::vector<uint8_t>, FlacError> encode(
        const FlacAudio& audio,
        int bitDepth = 16,
        const FlacMetadata* metadata = nullptr,
        FlacEncodeOptions options = {}) const;

    Expected<std::vector<uint8_t>, FlacError> encodePcm(
        const FlacPcmAudio& audio,
        const FlacMetadata* metadata = nullptr,
        FlacEncodeOptions options = {}) const;

    Expected<FlacAudio, FlacError> decode(
        const std::filesystem::path& filePath) const;

    Expected<FlacPcmAudio, FlacError> decodePcm(
        const std::filesystem::path& filePath) const;
    Expected<FlacAudio, FlacError> decode(
        std::span<const uint8_t> flacBytes) const;
    Expected<FlacPcmAudio, FlacError> decodePcm(
        std::span<const uint8_t> flacBytes) const;

    // Called per frame after CRC and sample-range checks; samples holds one frame.
    // False aborts; STREAMINFO PCM MD5 is checked after the final callback.
    Expected<FlacFormat, FlacError> decodePcmFrames(
        const std::filesystem::path& filePath,
        const FlacPcmFrameCallback& callback) const;
    Expected<FlacFormat, FlacError> decodePcmFrames(
        std::span<const uint8_t> flacBytes,
        const FlacPcmFrameCallback& callback) const;

    // Fast random-access streaming decode starting at or immediately before
    // `startSampleFrame` using SEEKTABLE and/or O(log N) byte-range bisection
    // with CRC-8 and CRC-16 frame verification. Writes the exact first sample
    // frame index emitted to `outFirstFrameSample` (always <= startSampleFrame).
    Expected<FlacFormat, FlacError> decodePcmFramesFromSample(
        const std::filesystem::path& filePath,
        uint64_t startSampleFrame,
        const FlacPcmFrameCallback& callback,
        uint64_t* outFirstFrameSample = nullptr) const;
    Expected<FlacFormat, FlacError> decodePcmFramesFromSample(
        std::span<const uint8_t> flacBytes,
        uint64_t startSampleFrame,
        const FlacPcmFrameCallback& callback,
        uint64_t* outFirstFrameSample = nullptr) const;

    Expected<FlacFormat, FlacError> readFormat(
        const std::filesystem::path& filePath) const;

    Expected<FlacMetadata, FlacError> readMetadata(
        const std::filesystem::path& filePath) const;
    Expected<FlacFormat, FlacError> readFormat(
        std::span<const uint8_t> flacBytes) const;
    Expected<FlacMetadata, FlacError> readMetadata(
        std::span<const uint8_t> flacBytes) const;

    // Decode one or more standalone FLAC audio frames given a 42-byte "fLaC"+STREAMINFO
    // prefix, allowing arbitrary starting frame/sample numbers (for mid-stream live
    // radio tuning, Ogg-FLAC packet streaming, and seek recovery).
    Expected<FlacAudio, FlacError> decodeLiveFrames(
        std::span<const uint8_t> streamInfoPrefix,
        std::span<const uint8_t> frameBytes) const;

    Expected<bool, FlacError> writeFile(
        const std::filesystem::path& filePath,
        const std::vector<uint8_t>& bytes) const;
};

// True O(1)-RAM incremental streaming FLAC encoder (Native FLAC and Ogg-FLAC).
// Encodes and emits FLAC frames immediately as PCM chunks arrive, tracks running
// PCM MD5 & frame size bounds, and produces the exact 34-byte STREAMINFO payload
// on finish() for seekable file headers (write at byte offset 8 in Native FLAC).
class AUDIO_IO_API FlacStreamEncoder {
public:
    FlacStreamEncoder();
    ~FlacStreamEncoder();

    FlacStreamEncoder(const FlacStreamEncoder&) = delete;
    FlacStreamEncoder& operator=(const FlacStreamEncoder&) = delete;
    FlacStreamEncoder(FlacStreamEncoder&&) noexcept;
    FlacStreamEncoder& operator=(FlacStreamEncoder&&) noexcept;

    Expected<std::vector<uint8_t>, FlacError> open(
        int sampleRateHz,
        int channelCount,
        int bitDepth = 16,
        const FlacMetadata* metadata = nullptr,
        FlacEncodeOptions options = {});

    Expected<std::vector<uint8_t>, FlacError> encodeFloatChunk(
        const float* interleavedPcm,
        size_t sampleFrameCount);

    Expected<std::vector<uint8_t>, FlacError> encodePcmChunk(
        const int32_t* interleavedPcm,
        size_t sampleFrameCount);

    Expected<std::vector<uint8_t>, FlacError> finish();

    // Finalized 34-byte STREAMINFO payload (valid after finish()).
    // In Native FLAC files, write these 34 bytes at file offset 8 to patch
    // exact totalSampleFrames, min/max frame size, and PCM MD5.
    std::array<uint8_t, 34> patchedStreamInfo() const noexcept;
    uint64_t totalSampleFrames() const noexcept;
    bool isOpen() const noexcept;
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace audio_io::flac
