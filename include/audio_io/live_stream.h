// live_stream.h - Network-free push/pull live audio streaming decoder & encoder
// Part of audio-io
//
// Designed for Internet Radio receivers & broadcasters (Icecast/Shoutcast/HTTP/HLS),
// real-time pipelines, and memory-bounded streaming without seeking.
// Supports:
//   - LiveAudioDecoder: push arbitrary compressed bytes -> pull float PCM + live events
//     (WAV/RF64, MP3, Native FLAC, Ogg-FLAC, Ogg-Vorbis incl. chained radio streams,
//      ADTS-AAC & Ogg-Opus via optional CodecBackendRegistry, plus optional ICY demuxing).
//   - LiveAudioEncoder: push float PCM -> get compressed stream bytes immediately
//     (WAV, MP3 without seekable Xing, Native/Ogg FLAC, Ogg-Vorbis, ADTS-AAC via backend).

#pragma once

#include "audio_io/audio_format.h"
#include "audio_io/audio_metadata.h"
#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"
#include "audio_io/expected.h"
#include "audio_io/export.h"
#include "audio_io/flac.h"
#include "audio_io/vorbis.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace audio_io {

enum class LiveStreamEventType : uint8_t {
    FormatChanged,
    MetadataChanged,
    SyncWarning,
    EndOfStream
};

struct AUDIO_IO_API LiveStreamEvent {
    LiveStreamEventType type = LiveStreamEventType::FormatChanged;
    AudioFormat format;
    AudioMetadata metadata;
    std::string message;
};

struct AUDIO_IO_API LiveDecodeOptions {
    // Optional format hint; Unknown enables automatic container/codec sniffing.
    FileFormat formatHint = FileFormat::Unknown;
    // Optional Shoutcast/Icecast `icy-metaint` interval in bytes (0 = disabled).
    size_t icyMetaInterval = 0;
};

class AUDIO_IO_API LiveAudioDecoder {
public:
    LiveAudioDecoder();
    ~LiveAudioDecoder();

    LiveAudioDecoder(const LiveAudioDecoder&) = delete;
    LiveAudioDecoder& operator=(const LiveAudioDecoder&) = delete;
    LiveAudioDecoder(LiveAudioDecoder&&) noexcept;
    LiveAudioDecoder& operator=(LiveAudioDecoder&&) noexcept;

    // Configure/reset decoder with optional format hint and ICY metadata interval.
    void configure(const LiveDecodeOptions& options = LiveDecodeOptions{});

    // Push arbitrary compressed bytes (from network socket, pipe, or buffer).
    // Returns number of decoded interleaved float sample FRAMES currently queued.
    Expected<size_t, AudioError> pushBytes(std::span<const uint8_t> compressedBytes);

    // Signal end-of-stream and flush any remaining buffered decoder frames.
    Expected<size_t, AudioError> finish();

    // Pull decoded interleaved normalized float PCM into caller's buffer.
    // Returns number of sample frames copied (up to `maxSampleFrames`).
    size_t pullPcm(float* outInterleavedPcm, size_t maxSampleFrames);

    // Convenience: drain all currently available decoded float samples.
    std::vector<float> drainPcm();

    // Number of decoded sample frames currently available to pull.
    size_t availableFrames() const noexcept;

    // Pop the next stream event (FormatChanged, MetadataChanged, SyncWarning, EndOfStream).
    bool popEvent(LiveStreamEvent& outEvent);
    bool hasEvents() const noexcept;

    const AudioFormat& format() const noexcept;
    const AudioMetadata& metadata() const noexcept;
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

struct AUDIO_IO_API LiveEncodeOptions {
    FileFormat format = FileFormat::OggVorbis;
    int sampleRateHz = 48000;
    int channelCount = 2;

    // WAV / FLAC integer bit depth (16, 24, or 32 for WAV float).
    int bitDepth = 16;

    // MP3 options (Xing header is automatically disabled for live non-seekable streams).
    Mp3EncodeOptions mp3;

    // FLAC options (Native or Ogg container).
    flac::FlacEncodeOptions flac;

    // Vorbis options (quality -0.1..1.0 or targetBitrateKbps).
    vorbis::VorbisEncodeOptions vorbis;

    // AAC-ADTS options (requires a registered AAC encoder backend, e.g., WMF/AudioToolbox).
    int aacBitrateKbps = 128;

    // Optional initial stream metadata (embedded in ID3v2 / Vorbis comment / FLAC comment).
    AudioMetadata metadata;
    bool hasMetadata = false;
};

class AUDIO_IO_API LiveAudioEncoder {
public:
    LiveAudioEncoder();
    ~LiveAudioEncoder();

    LiveAudioEncoder(const LiveAudioEncoder&) = delete;
    LiveAudioEncoder& operator=(const LiveAudioEncoder&) = delete;
    LiveAudioEncoder(LiveAudioEncoder&&) noexcept;
    LiveAudioEncoder& operator=(LiveAudioEncoder&&) noexcept;

    // Open encoder and return any initial stream header bytes (e.g. Ogg headers,
    // FLAC header, WAV header, or ID3v2 header).
    Expected<std::vector<uint8_t>, AudioError> open(const LiveEncodeOptions& options);

    // Encode a chunk of interleaved normalized float PCM and return ready-to-send bytes.
    Expected<std::vector<uint8_t>, AudioError> encodePcm(
        const float* interleavedPcm,
        size_t sampleFrameCount);

    // Flush remaining frames and emit EOS marker where applicable.
    Expected<std::vector<uint8_t>, AudioError> finish();

    bool isOpen() const noexcept;
    void reset();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace audio_io
