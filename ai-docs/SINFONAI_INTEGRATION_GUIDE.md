# SinfonAI Integration Guide (`audio-io` v1.1.0)

Copy-paste-ready, compile-verified C++20 integration patterns for **SinfonAI** covering:
1. Internet Radio Receiver (`LiveAudioDecoder` + Shoutcast/Icecast ICY + Chained Ogg)
2. Internet Radio Broadcaster (`LiveAudioEncoder` for Ogg-Vorbis / MP3 / FLAC / WAV)
3. O(1)-RAM Batch File Conversion (`AudioStream` -> `AudioWriteStream`)
4. Lyrics-Safe Lossless Metadata Editing (`MetadataWritePolicy`, ID3v2 `SYLT` + `USLT`, LRC `[mm:ss.xx]`, VorbisComment)

---

## 1. Optional OS / Custom Codec Backend Discovery

When built on Windows with `-DAUDIO_IO_ENABLE_WMF=ON`, `CodecBackendRegistry::instance()` automatically registers the Windows Media Foundation MFT backend (AAC/HE-AAC/WMA). Custom backends (such as optional BSD-3 `libopus` or macOS AudioToolbox) can be registered once at startup:

```cpp
#include "audio_io/codec_backend.h"
#include <iostream>

void logAvailableOptionalBackends() {
    auto& reg = audio_io::CodecBackendRegistry::instance();
    for (const auto& name : reg.registeredBackendNames()) {
        std::cout << "[audio-io] Optional backend active: " << name << "\n";
    }
    // Native codecs (WAV/RF64, MP3, FLAC/Ogg-FLAC, Ogg-Vorbis) are ALWAYS active
    // and take priority over optional backends.
}
```

---

## 2. Internet Radio Receiver (`LiveAudioDecoder` + ICY + Chained Ogg)

Feed raw TCP/HTTP response body bytes directly from your HTTP client (`libcurl`, WinHTTP, Boost.Beast, Qt) into `LiveAudioDecoder`:

```cpp
#include "audio_io/live_stream.h"
#include <iostream>
#include <span>

void receiveRadioStream(size_t icyMetaintHeaderValue,
                        audio_io::FileFormat formatHint = audio_io::FileFormat::Unknown) {
    audio_io::LiveAudioDecoder radio;

    // 1. Optional hints from HTTP response headers ("icy-metaint", "Content-Type").
    //    With FileFormat::Unknown, LiveAudioDecoder auto-sniffs Ogg, FLAC, MP3, ADTS, WAV!
    audio_io::LiveDecodeOptions opts;
    opts.formatHint = formatHint;
    opts.icyMetaInterval = icyMetaintHeaderValue; // 0 if station has no ICY metadata
    radio.configure(opts);

    // 2. Call for every incoming HTTP body chunk from your network socket:
    auto onHttpBodyChunk = [&](std::span<const uint8_t> networkBytes) {
        auto queued = radio.pushBytes(networkBytes);
        if (!queued) {
            std::cerr << "[Radio] Stream error: " << queued.error().message << "\n";
            return;
        }

        // Drain real-time events (FormatChanged, ICY / Chained-Ogg MetadataChanged, SyncWarning)
        audio_io::LiveStreamEvent ev;
        while (radio.popEvent(ev)) {
            if (ev.type == audio_io::LiveStreamEventType::FormatChanged) {
                std::cout << "[Radio] Format: " << ev.format.sampleRateHz << " Hz, "
                          << ev.format.channelCount << " ch\n";
                // Reconfigure SinfonAI output device / resampler here
            } else if (ev.type == audio_io::LiveStreamEventType::MetadataChanged) {
                std::cout << "[Radio] Now Playing: "
                          << ev.metadata.artist << " - " << ev.metadata.title << "\n";
            }
        }

        // Pull newly decoded interleaved Float32 PCM into your playback ring buffer
        std::vector<float> pcm = radio.drainPcm();
        if (!pcm.empty()) {
            // pushToPlaybackRingBuffer(pcm.data(), pcm.size());
        }
    };
    (void)onHttpBodyChunk;
}
```

---

## 3. Internet Radio Broadcaster (`LiveAudioEncoder`)

Broadcast live PCM audio to an Icecast / Shoutcast mountpoint in **Ogg-Vorbis**, **MP3**, **Ogg-FLAC**, **Native FLAC**, or **WAV**:

```cpp
#include "audio_io/live_stream.h"
#include <cstdint>

void runBroadcast() {
    audio_io::LiveAudioEncoder tx;
    audio_io::LiveEncodeOptions opts;
    opts.format = audio_io::FileFormat::OggVorbis; // or Mp3 / Flac / Wave
    opts.sampleRateHz = 48000;
    opts.channelCount = 2;
    opts.vorbis.quality = 0.6f; // ~155 kbps stereo clean-room Vorbis
    opts.vorbis.serialNumber = 0x53494E01u;
    opts.metadata.artist = "SinfonAI Radio";
    opts.metadata.title = "Live Broadcast";
    opts.hasMetadata = true;

    auto headerBytes = tx.open(opts);
    if (headerBytes && !headerBytes->empty()) {
        // sendOverIcecastSocket(*headerBytes);
    }

    // For each live captured PCM block (interleaved float32):
    auto onCapturedPcm = [&](const float* interleavedPcm, size_t frameCount) {
        auto encodedChunk = tx.encodePcm(interleavedPcm, frameCount);
        if (encodedChunk && !encodedChunk->empty()) {
            // sendOverIcecastSocket(*encodedChunk);
        }
    };

    // Seamless track change in an Icecast Ogg-Vorbis stream (chained logical bitstream):
    auto switchTrack = [&](const std::string& artist, const std::string& title) {
        if (auto eos = tx.finish(); eos && !eos->empty()) {
            // sendOverIcecastSocket(*eos);
        }
        opts.vorbis.serialNumber += 1u; // RFC 3533 requires a fresh serial per chained segment
        opts.metadata.artist = artist;
        opts.metadata.title = title;
        if (auto nextHdr = tx.open(opts); nextHdr && !nextHdr->empty()) {
            // sendOverIcecastSocket(*nextHdr);
        }
    };

    (void)onCapturedPcm;
    (void)switchTrack;
}
```

---

## 4. O(1)-RAM File Conversion (`AudioStream` -> `AudioWriteStream`)

Convert arbitrarily large multi-hour audio files (WAV, FLAC, Ogg-FLAC, MP3, Ogg-Vorbis) with **constant memory usage**:

```cpp
#include "audio_io/audio_stream.h"
#include "audio_io/audio_writer.h"

bool convertStreaming(const std::filesystem::path& srcPath,
                      const std::filesystem::path& dstPath,
                      audio_io::FileFormat dstFormat,
                      int bitDepthOrBitrate) {
    audio_io::AudioStream in;
    audio_io::AudioStreamConfig inCfg;
    inCfg.chunkSizeFrames = 8192;
    if (!in.open(srcPath, inCfg)) return false;

    const auto fmt = in.getFormat();
    audio_io::AudioWriteStream out;
    if (!out.open(dstPath, dstFormat, fmt.sampleRateHz, fmt.channelCount, bitDepthOrBitrate)) {
        return false;
    }

    while (!in.isEndOfStream()) {
        auto chunk = in.readChunk();
        if (!chunk || chunk->empty()) break;
        const size_t frames = chunk->size() / static_cast<size_t>(fmt.channelCount);
        if (!out.writeChunk(chunk->data(), frames)) return false;
    }
    return out.close().has_value();
}
```

---

## 5. Lyrics-Safe Lossless Metadata Editing (`MetadataWritePolicy` + `SYLT` / LRC)

Protect user-curated tags and synced lyrics from accidental overwrite while writing both ID3v2 `SYLT` (binary synced lyrics) and `USLT` / Vorbis `LYRICS` (LRC format):

```cpp
#include "audio_io/audio_metadata.h"
#include "audio_io/audio_reader.h"
#include "audio_io/audio_writer.h"

bool tagTrackWithSyncedLyrics(const std::filesystem::path& filePath,
                              const std::string& lrcText,
                              bool allowOverwriteExistingLyrics = false) {
    audio_io::AudioReader reader;
    auto existing = reader.readMetadata(filePath);
    if (!existing) return false;

    audio_io::AudioMetadata updated = *existing;
    updated.syncedLyrics = audio_io::parseLrcLyrics(lrcText);
    updated.lyrics = audio_io::formatLrcLyrics(updated.syncedLyrics);

    audio_io::MetadataWritePolicy policy;
    policy.protectExistingLyrics = true;
    policy.allowOverwriteLyrics = allowOverwriteExistingLyrics;
    policy.preserveUnknownTags = true;

    // Lossless container metadata rewrite (zero audio re-encoding!)
    // Works on MP3 (ID3v2 + SYLT), FLAC, WAV (RIFF INFO), Ogg-Vorbis, and Ogg-Opus:
    auto res = audio_io::updateMetadataLossless(filePath, updated, policy);
    return res.has_value() && *res;
}
```
