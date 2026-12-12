// ogg.h - Clean-room RFC 3533 Ogg container demuxer, muxer, and metadata tools
// Part of audio-io
// Supports Ogg-FLAC, Ogg-Vorbis, Ogg-Opus, chained live radio streams,
// multiplexed streams, capture-pattern resynchronization, and lossless tag edits.

#pragma once

#include "audio_io/audio_format.h"
#include "audio_io/audio_metadata.h"
#include "audio_io/audio_reader.h"
#include "audio_io/expected.h"
#include "audio_io/export.h"

#include <cstdint>
#include <deque>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace audio_io::ogg {

// Compute the normative RFC 3533 MSB-first CRC-32 (polynomial 0x04C11DB7) over
// a complete Ogg page, treating header bytes [22..25] as zero.
AUDIO_IO_API uint32_t computePageCrc(std::span<const uint8_t> pageBytes) noexcept;

// Identify the codec carried in a Beginning-Of-Stream (BOS) packet.
AUDIO_IO_API CodecId identifyBosCodec(std::span<const uint8_t> bosPacket) noexcept;

// Sniff an Ogg buffer (first page) and return the mapped FileFormat
// (Flac for Ogg-FLAC, OggVorbis for Vorbis, OggOpus for Opus, or Unknown).
AUDIO_IO_API FileFormat detectOggFileFormat(std::span<const uint8_t> bytes) noexcept;

struct AUDIO_IO_API OggPacket {
    std::vector<uint8_t> data;
    uint32_t serialNumber = 0;
    uint32_t chainIndex = 0;
    uint64_t granulePosition = ~uint64_t{0}; // ~0ULL = unspecified on this packet
    uint64_t packetNumber = 0;
    CodecId codec = CodecId::Unknown;
    bool isBos = false;
    bool isEos = false;
};

// Incremental push-based RFC 3533 Ogg demuxer.
// Handles arbitrary byte chunk boundaries, capture-pattern resync on damaged
// streams, multiplexed logical bitstreams, and chained Icecast radio streams.
class AUDIO_IO_API OggStreamDemuxer {
public:
    OggStreamDemuxer() = default;

    // Feed arbitrary compressed bytes into the demuxer.
    // Returns number of newly completed packets available via popPacket().
    Expected<size_t, AudioError> feed(std::span<const uint8_t> bytes);

    // Inspect / consume reconstructed logical packets in stream order.
    bool hasPacket() const noexcept { return !packets_.empty(); }
    size_t pendingPacketCount() const noexcept { return packets_.size(); }
    bool popPacket(OggPacket& outPacket);

    // Diagnostics for live radio streams (corrupted bytes skipped during resync).
    uint64_t resyncBytesSkipped() const noexcept { return resyncBytesSkipped_; }
    uint32_t currentChainIndex() const noexcept { return chainIndex_; }

    // Reset all internal state.
    void reset();

private:
    struct LogicalStream {
        uint32_t serial = 0;
        uint32_t chainIndex = 0;
        uint32_t expectedSequence = 0;
        uint64_t packetCount = 0;
        CodecId codec = CodecId::Unknown;
        bool seenBos = false;
        bool seenEos = false;
        std::vector<uint8_t> partialPacket;
    };

    std::vector<uint8_t> buffer_;
    size_t readOffset_ = 0;
    std::unordered_map<uint32_t, LogicalStream> streams_;
    std::deque<OggPacket> packets_;
    uint32_t chainIndex_ = 0;
    bool anyActiveStreamEnded_ = false;
    uint64_t resyncBytesSkipped_ = 0;
};

// Incremental streaming RFC 3533 Ogg muxer.
// Emits compliant Ogg pages immediately without requiring seeking.
class AUDIO_IO_API OggStreamMuxer {
public:
    explicit OggStreamMuxer(uint32_t serialNumber = 0x41494F31u);

    // Start a new logical bitstream (or a new chained segment with a new serial).
    void beginStream(uint32_t serialNumber);

    // Packetize one logical packet into one or more Ogg pages.
    // Appends resulting page bytes to `outBytes`.
    Expected<bool, AudioError> writePacket(
        std::span<const uint8_t> packet,
        uint64_t granulePosition,
        bool bos,
        bool eos,
        std::vector<uint8_t>& outBytes);

    uint32_t serialNumber() const noexcept { return serialNumber_; }
    uint32_t nextPageSequence() const noexcept { return pageSequence_; }

private:
    uint32_t serialNumber_ = 0x41494F31u;
    uint32_t pageSequence_ = 0;
};

// Vorbis Comment framing flavor inside Ogg packets.
enum class VorbisCommentFraming : uint8_t {
    Raw,     // Raw Vorbis Comment payload (FLAC metadata block 4)
    Vorbis,  // "\x03vorbis" prefix + trailing 0x01 framing byte
    Opus     // "OpusTags" prefix, no trailing framing byte
};

struct AUDIO_IO_API ParsedVorbisComments {
    std::string vendor;
    AudioMetadata metadata;
    std::vector<std::pair<std::string, std::string>> unknownComments;
};

// Parse a Vorbis-Comment packet (Vorbis, Opus, or Raw) including base64
// METADATA_BLOCK_PICTURE cover art and unknown tag preservation.
AUDIO_IO_API Expected<ParsedVorbisComments, AudioError> parseVorbisCommentPacket(
    std::span<const uint8_t> packet,
    VorbisCommentFraming framing);

// Build a Vorbis-Comment packet preserving optional unknown comments and
// encoding cover art as base64 METADATA_BLOCK_PICTURE.
AUDIO_IO_API Expected<std::vector<uint8_t>, AudioError> buildVorbisCommentPacket(
    const AudioMetadata& metadata,
    VorbisCommentFraming framing,
    const std::string& vendor = "audio-io",
    const std::vector<std::pair<std::string, std::string>>& unknownComments = {});

// Losslessly rewrite the metadata comment packet of a single-stream Ogg-Vorbis
// or Ogg-Opus file buffer without re-encoding audio frames.
AUDIO_IO_API Expected<std::vector<uint8_t>, AudioError> rewriteOggMetadata(
    std::span<const uint8_t> oggBytes,
    const AudioMetadata& metadata,
    const MetadataWritePolicy& policy = MetadataWritePolicy{});

} // namespace audio_io::ogg
