// vorbis.h - Native clean-room Xiph Vorbis I decoder and encoder API
// Part of audio-io
// Implements full Vorbis I specification (Floor 0/1, Residue 0/1/2, channel
// coupling, arbitrary block sizes 64..8192, 1-8 channels) and Ogg-Vorbis I/O.

#pragma once

#include "audio_io/audio_format.h"
#include "audio_io/audio_metadata.h"
#include "audio_io/audio_reader.h"
#include "audio_io/expected.h"
#include "audio_io/export.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <vector>

namespace audio_io::vorbis {

struct AUDIO_IO_API VorbisEncodeOptions {
    // Standard Vorbis quality scale: -0.1 (lowest bitrate) to 1.0 (highest quality).
    // Default 0.5 corresponds roughly to ~160 kbps stereo.
    float quality = 0.5f;

    // Optional nominal bitrate target in kbps (0 = use quality directly).
    int targetBitrateKbps = 0;

    // Ogg logical bitstream serial number (0 = auto-generate deterministic/unique).
    uint32_t serialNumber = 0x564F5242u; // "VORB"

    // Enable stereo polar channel coupling (recommended for stereo streams).
    bool enableCoupling = true;
};

// Packet-level streaming Vorbis I decoder.
// Feed the 3 header packets (ID, Comment, Setup) followed by audio packets.
class AUDIO_IO_API VorbisPacketDecoder {
public:
    VorbisPacketDecoder();
    ~VorbisPacketDecoder();

    VorbisPacketDecoder(const VorbisPacketDecoder&) = delete;
    VorbisPacketDecoder& operator=(const VorbisPacketDecoder&) = delete;
    VorbisPacketDecoder(VorbisPacketDecoder&&) noexcept;
    VorbisPacketDecoder& operator=(VorbisPacketDecoder&&) noexcept;

    // Process one Vorbis header packet (packet index 0 = ID, 1 = Comment, 2 = Setup).
    Expected<bool, AudioError> decodeHeaderPacket(std::span<const uint8_t> packet);

    // True once all 3 header packets have been parsed and audio decoding is ready.
    bool headersComplete() const noexcept;

    // Decode one Vorbis audio packet into interleaved normalized float PCM
    // ordered in standard SMPTE/WAVE speaker order.
    Expected<std::vector<float>, AudioError> decodeAudioPacket(std::span<const uint8_t> packet);

    // Reset overlap state (e.g. after seeking) while keeping parsed headers.
    void resetSynthesis();

    // Full reset (clears headers too, ready for a new chained logical bitstream).
    void resetAll();

    const AudioFormat& format() const noexcept;
    const AudioMetadata& metadata() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Incremental streaming Ogg-Vorbis encoder.
class AUDIO_IO_API VorbisStreamEncoder {
public:
    VorbisStreamEncoder();
    ~VorbisStreamEncoder();

    VorbisStreamEncoder(const VorbisStreamEncoder&) = delete;
    VorbisStreamEncoder& operator=(const VorbisStreamEncoder&) = delete;
    VorbisStreamEncoder(VorbisStreamEncoder&&) noexcept;
    VorbisStreamEncoder& operator=(VorbisStreamEncoder&&) noexcept;

    // Initialize encoder and return the initial Ogg-Vorbis header pages
    // (ID, Comment, Setup) ready to write to file or send over a live stream.
    Expected<std::vector<uint8_t>, AudioError> open(
        int sampleRateHz,
        int channelCount,
        const VorbisEncodeOptions& options = VorbisEncodeOptions{},
        const AudioMetadata* metadata = nullptr);

    // Encode a chunk of interleaved normalized float PCM into Ogg-Vorbis pages.
    Expected<std::vector<uint8_t>, AudioError> encodeChunk(
        const float* interleavedPcm,
        size_t sampleFrameCount);

    // Finalize the stream, flush tail samples, and emit the EOS Ogg page.
    Expected<std::vector<uint8_t>, AudioError> finish();

    void reset();
    bool isOpen() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// High-level convenience codec wrapper for Ogg-Vorbis files and memory buffers.
class AUDIO_IO_API VorbisCodec {
public:
    Expected<AudioData, AudioError> decode(const std::filesystem::path& filePath) const;
    Expected<AudioData, AudioError> decode(std::span<const uint8_t> oggBytes) const;

    Expected<AudioFormat, AudioError> readFormat(const std::filesystem::path& filePath) const;
    Expected<AudioFormat, AudioError> readFormat(std::span<const uint8_t> oggBytes) const;

    Expected<AudioMetadata, AudioError> readMetadata(const std::filesystem::path& filePath) const;
    Expected<AudioMetadata, AudioError> readMetadata(std::span<const uint8_t> oggBytes) const;

    Expected<std::vector<uint8_t>, AudioError> encode(
        const float* interleavedPcm,
        int64_t sampleFrameCount,
        int sampleRateHz,
        int channelCount,
        const VorbisEncodeOptions& options = VorbisEncodeOptions{},
        const AudioMetadata* metadata = nullptr) const;
};

} // namespace audio_io::vorbis
