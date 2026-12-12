// containers.h - Clean-room ADTS framer, ISO-BMFF (MP4/M4A) container, and ICY metadata demuxer
// Part of audio-io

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
#include <vector>

namespace audio_io::containers {

// ============================================================================
// MPEG-2 / MPEG-4 ADTS (Audio Data Transport Stream) Framer
// Used by AAC / HE-AAC Internet Radio streams (Shoutcast / Icecast / HLS).
// ============================================================================

struct AUDIO_IO_API AdtsHeader {
    uint8_t mpegVersion = 0;         // 0 = MPEG-4, 1 = MPEG-2
    uint8_t audioObjectType = 2;     // 1 = Main, 2 = AAC-LC, 3 = SSR, 4 = LTP
    int sampleRateHz = 44100;
    int channelCount = 2;
    uint8_t samplingFreqIndex = 4;   // ISO 14496-3 index 0..12
    uint8_t channelConfig = 2;       // ISO 14496-3 channel_configuration 0..7
    bool protectionAbsent = true;    // true => 7-byte header, false => 9-byte header with CRC
    uint16_t frameLength = 0;        // total frame bytes including header
    uint8_t headerLength = 7;
    uint8_t rawDataBlocks = 1;       // number_of_raw_data_blocks_in_frame + 1
};

struct AUDIO_IO_API AdtsFrame {
    AdtsHeader header;
    std::vector<uint8_t> rawAacPayload; // ADTS header stripped (ready for raw AAC decoder)
    std::vector<uint8_t> fullFrame;     // Full ADTS frame including header
};

// Parse a single 7- or 9-byte ADTS header starting at `bytes[0]`.
AUDIO_IO_API Expected<AdtsHeader, AudioError> parseAdtsHeader(std::span<const uint8_t> bytes);

// Build a 2-byte ISO 14496-3 AudioSpecificConfig for AAC-LC/Main/LTP from header fields.
AUDIO_IO_API std::vector<uint8_t> buildAacAudioSpecificConfig(
    uint8_t audioObjectType,
    int sampleRateHz,
    int channelCount);

// Build a 7-byte ADTS header (protection_absent = 1) for a raw AAC access unit.
AUDIO_IO_API Expected<std::vector<uint8_t>, AudioError> buildAdtsHeader(
    uint8_t audioObjectType,
    int sampleRateHz,
    int channelCount,
    size_t rawPayloadSize);

// Push-based ADTS stream framer with 12-bit syncword (0xFFF) resynchronization
// and double-frame validation for live radio streams.
class AUDIO_IO_API AdtsStreamFramer {
public:
    AdtsStreamFramer() = default;

    // Feed arbitrary bytes; returns number of complete ADTS frames extracted.
    Expected<size_t, AudioError> feed(std::span<const uint8_t> bytes);

    bool hasFrame() const noexcept { return !frames_.empty(); }
    bool popFrame(AdtsFrame& outFrame);
    uint64_t resyncBytesSkipped() const noexcept { return resyncBytesSkipped_; }
    void reset();

private:
    std::vector<uint8_t> buffer_;
    size_t readOffset_ = 0;
    std::deque<AdtsFrame> frames_;
    uint64_t resyncBytesSkipped_ = 0;
};

// ============================================================================
// ISO-BMFF (MP4 / M4A) Clean-Room Audio Container Demuxer & Muxer
// Supports AAC (mp4a/esds), ALAC (alac), Opus (Opus/dOps), FLAC (fLaC/dfLa),
// MP3 (mp4a/0x6B), fragmented MP4 (moof/traf/trun), and iTunes ilst metadata.
// ============================================================================

struct AUDIO_IO_API Mp4AudioTrackInfo {
    uint32_t trackId = 0;
    CodecId codec = CodecId::Unknown;
    std::string fourcc;
    int sampleRateHz = 0;
    int channelCount = 0;
    int bitDepth = 0;
    uint32_t timescale = 0;
    uint64_t durationTicks = 0;
    int bitrateKbps = 0;
    std::vector<uint8_t> extradata; // AudioSpecificConfig / alac magic cookie / dOps / dfLa
};

struct AUDIO_IO_API Mp4SamplePacket {
    std::vector<uint8_t> data;
    uint64_t dts = 0;
    uint32_t duration = 0;
};

struct AUDIO_IO_API Mp4DemuxResult {
    Mp4AudioTrackInfo track;
    AudioMetadata metadata;
    std::vector<Mp4SamplePacket> packets;
};

// Fast check whether a buffer starts with a valid ISO-BMFF `ftyp` box.
AUDIO_IO_API bool isMp4Container(std::span<const uint8_t> bytes) noexcept;

// Demux audio track metadata, codec config, and all access units from an MP4/M4A buffer.
AUDIO_IO_API Expected<Mp4DemuxResult, AudioError> demuxMp4Audio(std::span<const uint8_t> bytes);

// Lightweight metadata & track format inspection without copying packet payloads.
AUDIO_IO_API Expected<Mp4AudioTrackInfo, AudioError> readMp4TrackInfo(std::span<const uint8_t> bytes);
AUDIO_IO_API Expected<AudioMetadata, AudioError> readMp4Metadata(std::span<const uint8_t> bytes);

// Mux raw audio access units (e.g. AAC-LC frames from a codec backend) + iTunes metadata
// into a standard fast-start (`ftyp` + `moov` + `mdat`) M4A file buffer.
AUDIO_IO_API Expected<std::vector<uint8_t>, AudioError> muxMp4Audio(
    const Mp4AudioTrackInfo& trackInfo,
    const std::vector<Mp4SamplePacket>& packets,
    const AudioMetadata* metadata = nullptr);

// ============================================================================
// Network-Free Shoutcast / Icecast ICY In-Band Metadata Demuxer
// Splits raw HTTP stream bytes interleaved at `icy-metaint` byte intervals
// into pure audio bytes + parsed `StreamTitle` / `StreamUrl` events.
// ============================================================================

struct AUDIO_IO_API IcyMetadataEvent {
    std::string rawText;
    std::string streamTitle;
    std::string streamUrl;
    std::string artist; // Split from "Artist - Title" if present
    std::string title;
};

class AUDIO_IO_API IcyMetadataDemuxer {
public:
    explicit IcyMetadataDemuxer(size_t metaintBytes = 0);

    // Configure/reset `icy-metaint` interval (0 = pass-through, no ICY metadata interleaved).
    void reset(size_t metaintBytes);
    size_t metaintBytes() const noexcept { return metaint_; }

    // Process incoming raw socket bytes:
    //   - appends pure audio bytes to `outAudioBytes`
    //   - pushes any newly received ICY metadata blocks into `outEvents`
    void process(
        std::span<const uint8_t> incomingBytes,
        std::vector<uint8_t>& outAudioBytes,
        std::vector<IcyMetadataEvent>& outEvents);

private:
    enum class State : uint8_t { Audio, MetaLength, MetaPayload };

    size_t metaint_ = 0;
    State state_ = State::Audio;
    size_t remainingAudio_ = 0;
    size_t remainingMeta_ = 0;
    std::string currentMeta_;
};

} // namespace audio_io::containers
