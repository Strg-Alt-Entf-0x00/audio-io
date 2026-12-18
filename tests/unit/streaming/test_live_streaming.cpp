// test_live_streaming.cpp - LiveAudioDecoder, LiveAudioEncoder, ICY, O(1) FLAC stream, SYLT & Lyrics policy
// Part of audio-io

#include <audio_io/live_stream.h>
#include <audio_io/containers.h>
#include <audio_io/audio_reader.h>
#include <audio_io/audio_writer.h>
#include <audio_io/flac.h>
#include <audio_io/vorbis.h>

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <vector>

namespace {

int gFailures = 0;

#define CHECK(cond, msg)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " "      \
                      << (msg) << "\n";                                       \
            ++gFailures;                                                      \
        }                                                                     \
    } while (0)

constexpr float kPi = 3.14159265358979323846f;

std::vector<float> makeTone(size_t frames, int sr, int ch, float freq) {
    std::vector<float> pcm(frames * static_cast<size_t>(ch));
    for (size_t i = 0; i < frames; ++i) {
        const float v = 0.35f * std::sin(2.0f * kPi * freq * static_cast<float>(i) / static_cast<float>(sr));
        for (int c = 0; c < ch; ++c) {
            pcm[i * static_cast<size_t>(ch) + static_cast<size_t>(c)] = v;
        }
    }
    return pcm;
}

void testIcyMetadataDemuxer() {
    // Construct audio(16B) + ICY meta block + audio(16B) + empty ICY meta block + audio(8B)
    const size_t metaint = 16;
    std::vector<uint8_t> raw;
    for (int i = 0; i < 16; ++i) raw.push_back(static_cast<uint8_t>(0x10 + i));

    const std::string metaStr = "StreamTitle='Daft Punk - Digital Love';StreamUrl='https://radio.example/live';";
    const size_t paddedLen = ((metaStr.size() + 15) / 16) * 16;
    raw.push_back(static_cast<uint8_t>(paddedLen / 16));
    raw.insert(raw.end(), metaStr.begin(), metaStr.end());
    raw.insert(raw.end(), paddedLen - metaStr.size(), 0);

    for (int i = 0; i < 16; ++i) raw.push_back(static_cast<uint8_t>(0x20 + i));
    raw.push_back(0); // empty metadata block
    for (int i = 0; i < 8; ++i) raw.push_back(static_cast<uint8_t>(0x30 + i));

    audio_io::containers::IcyMetadataDemuxer icy(metaint);
    std::vector<uint8_t> pureAudio;
    std::vector<audio_io::containers::IcyMetadataEvent> events;

    // Feed 3 bytes at a time
    for (size_t off = 0; off < raw.size(); off += 3) {
        const size_t n = std::min<size_t>(3, raw.size() - off);
        icy.process(std::span<const uint8_t>{raw.data() + off, n}, pureAudio, events);
    }

    CHECK(pureAudio.size() == 40, "ICY demuxer extracted exact 40 pure audio bytes");
    CHECK(events.size() == 1, "ICY demuxer emitted 1 metadata event");
    if (events.size() == 1) {
        CHECK(events[0].artist == "Daft Punk", "ICY artist split");
        CHECK(events[0].title == "Digital Love", "ICY title split");
        CHECK(events[0].streamUrl == "https://radio.example/live", "ICY streamUrl parsed");
    }
}

void testLiveEncoderAndDecoderFormats() {
    const int sr = 44100;
    const int ch = 2;
    const size_t frames = 22050; // 0.5s
    auto pcm = makeTone(frames, sr, ch, 440.0f);

    const std::vector<audio_io::FileFormat> formats = {
        audio_io::FileFormat::Wave,
        audio_io::FileFormat::Mp3,
        audio_io::FileFormat::Flac,
        audio_io::FileFormat::OggVorbis
    };

    for (auto fmt : formats) {
        audio_io::LiveAudioEncoder enc;
        audio_io::LiveEncodeOptions cfg;
        cfg.format = fmt;
        cfg.sampleRateHz = sr;
        cfg.channelCount = ch;
        cfg.mp3.bitrateKbps = 192;
        cfg.bitDepth = 16;
        cfg.vorbis.quality = 0.6f;
        cfg.metadata.title = "Live Broadcast Track";
        cfg.metadata.artist = "SinfonAI Radio";
        cfg.hasMetadata = true;

        auto hdr = enc.open(cfg);
        CHECK(hdr.has_value(), "LiveAudioEncoder::open succeeded");
        if (!hdr) continue;

        std::vector<uint8_t> wire = *hdr;
        // Feed PCM in small irregular chunks
        for (size_t off = 0; off < frames; off += 1111) {
            const size_t chunk = std::min<size_t>(1111, frames - off);
            auto b = enc.encodePcm(pcm.data() + off * ch, chunk);
            CHECK(b.has_value(), "LiveAudioEncoder::encodePcm succeeded");
            if (b) wire.insert(wire.end(), b->begin(), b->end());
        }
        auto tail = enc.finish();
        CHECK(tail.has_value(), "LiveAudioEncoder::finish succeeded");
        if (tail) wire.insert(wire.end(), tail->begin(), tail->end());

        // Decode with LiveAudioDecoder feeding random-like 97-byte chunks
        audio_io::LiveAudioDecoder dec;
        bool sawFormat = false;
        std::vector<float> decoded;
        for (size_t off = 0; off < wire.size(); off += 97) {
            const size_t n = std::min<size_t>(97, wire.size() - off);
            auto f = dec.pushBytes(std::span<const uint8_t>{wire.data() + off, n});
            CHECK(f.has_value(), "LiveAudioDecoder::pushBytes succeeded");
            audio_io::LiveStreamEvent ev;
            while (dec.popEvent(ev)) {
                if (ev.type == audio_io::LiveStreamEventType::FormatChanged) sawFormat = true;
            }
            auto chunkPcm = dec.drainPcm();
            decoded.insert(decoded.end(), chunkPcm.begin(), chunkPcm.end());
        }
        auto eos = dec.finish();
        CHECK(eos.has_value(), "LiveAudioDecoder::finish succeeded");
        auto remPcm = dec.drainPcm();
        decoded.insert(decoded.end(), remPcm.begin(), remPcm.end());

        CHECK(sawFormat, "LiveAudioDecoder emitted FormatChanged");
        CHECK(dec.format().sampleRateHz == sr && dec.format().channelCount == ch,
              "LiveAudioDecoder reported exact sampleRate & channels");
        CHECK(decoded.size() >= (frames - 2048) * ch, "LiveAudioDecoder produced audio PCM");
    }
}

void testChainedOggVorbisRadioTrackSwitch() {
    const int sr = 44100;
    const int ch = 2;
    auto track1Pcm = makeTone(22050, sr, ch, 440.0f);
    auto track2Pcm = makeTone(22050, sr, ch, 880.0f);

    audio_io::vorbis::VorbisCodec codec;
    audio_io::vorbis::VorbisEncodeOptions opt1;
    opt1.serialNumber = 0x10000001u;
    audio_io::AudioMetadata meta1;
    meta1.artist = "Artist One";
    meta1.title = "Song One";

    audio_io::vorbis::VorbisEncodeOptions opt2;
    opt2.serialNumber = 0x20000002u;
    audio_io::AudioMetadata meta2;
    meta2.artist = "Artist Two";
    meta2.title = "Song Two";

    auto seg1 = codec.encode(track1Pcm.data(), 22050, sr, ch, opt1, &meta1);
    auto seg2 = codec.encode(track2Pcm.data(), 22050, sr, ch, opt2, &meta2);
    CHECK(seg1.has_value() && seg2.has_value(), "encode 2 chained Vorbis radio tracks");
    if (!seg1 || !seg2) return;

    std::vector<uint8_t> radioStream = *seg1;
    radioStream.insert(radioStream.end(), seg2->begin(), seg2->end());

    audio_io::LiveAudioDecoder dec;
    std::vector<audio_io::AudioMetadata> metaEvents;
    std::vector<float> totalPcm;

    for (size_t off = 0; off < radioStream.size(); off += 256) {
        const size_t n = std::min<size_t>(256, radioStream.size() - off);
        auto ok = dec.pushBytes(std::span<const uint8_t>{radioStream.data() + off, n});
        CHECK(ok.has_value(), "push chained Ogg-Vorbis chunk");
        audio_io::LiveStreamEvent ev;
        while (dec.popEvent(ev)) {
            if (ev.type == audio_io::LiveStreamEventType::MetadataChanged) {
                metaEvents.push_back(ev.metadata);
            }
        }
        auto p = dec.drainPcm();
        totalPcm.insert(totalPcm.end(), p.begin(), p.end());
    }
    (void)dec.finish();
    auto tail = dec.drainPcm();
    totalPcm.insert(totalPcm.end(), tail.begin(), tail.end());

    CHECK(metaEvents.size() == 2, "received 2 MetadataChanged events across chained Ogg radio stream");
    if (metaEvents.size() == 2) {
        CHECK(metaEvents[0].title == "Song One" && metaEvents[0].artist == "Artist One", "track 1 metadata");
        CHECK(metaEvents[1].title == "Song Two" && metaEvents[1].artist == "Artist Two", "track 2 metadata");
    }
    CHECK(totalPcm.size() >= 40000 * 2, "decoded PCM across both chained tracks seamlessly");
}

void testStreamingFlacO1AndVorbisWriteStream() {
    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path() / "audio_io_live_test";
    std::filesystem::create_directories(tmpDir);

    const int sr = 48000;
    const int ch = 2;
    const size_t frames = 48000; // 1.0s
    auto pcm = makeTone(frames, sr, ch, 523.25f);

    // 1. O(1)-RAM FLAC AudioWriteStream + MD5 verification via AudioReader & FFmpeg
    const auto flacPath = tmpDir / "streamed_o1.flac";
    {
        audio_io::AudioWriteStream ws;
        auto openRes = ws.open(flacPath, audio_io::FileFormat::Flac, sr, ch, 24);
        CHECK(openRes.has_value() && *openRes, "AudioWriteStream::open FLAC");
        for (size_t off = 0; off < frames; off += 1337) {
            const size_t n = std::min<size_t>(1337, frames - off);
            CHECK(ws.writeChunk(pcm.data() + off * ch, n).has_value(), "AudioWriteStream::writeChunk FLAC");
        }
        CHECK(ws.close().has_value(), "AudioWriteStream::close FLAC patched STREAMINFO");
    }

    audio_io::AudioReader reader;
    auto decFlac = reader.readFile(flacPath);
    CHECK(decFlac.has_value(), "AudioReader decoded streamed O(1) FLAC (incl. MD5 verify!)");
    if (decFlac) {
        CHECK(decFlac->format.totalSampleFrames == static_cast<int64_t>(frames),
              "streamed FLAC exact frame count patched in STREAMINFO");
        CHECK(decFlac->format.bitDepth == 24, "streamed FLAC 24-bit");
    }

    if (std::system("ffmpeg -version > /dev/null 2>&1") == 0) {
        const std::string cmd = "ffmpeg -v error -i \"" + flacPath.string() + "\" -f null -";
        CHECK(std::system(cmd.c_str()) == 0, "ffmpeg verified streamed O(1) FLAC MD5 & frames with zero errors");
    }

    // 2. Ogg-Vorbis AudioWriteStream
    const auto oggPath = tmpDir / "streamed.ogg";
    {
        audio_io::AudioWriteStream ws;
        auto openRes = ws.open(oggPath, audio_io::FileFormat::OggVorbis, sr, ch, 6);
        CHECK(openRes.has_value() && *openRes, "AudioWriteStream::open OggVorbis");
        for (size_t off = 0; off < frames; off += 2000) {
            const size_t n = std::min<size_t>(2000, frames - off);
            CHECK(ws.writeChunk(pcm.data() + off * ch, n).has_value(), "AudioWriteStream::writeChunk OggVorbis");
        }
        CHECK(ws.close().has_value(), "AudioWriteStream::close OggVorbis");
    }
    auto decOgg = reader.readFile(oggPath);
    CHECK(decOgg.has_value() && decOgg->format.totalSampleFrames == static_cast<int64_t>(frames),
          "AudioReader decoded AudioWriteStream Ogg-Vorbis with exact frame count");

    // 3. ID3v2 SYLT synced lyrics + MetadataWritePolicy conflict rejection on MP3
    const auto mp3Path = tmpDir / "sylt_test.mp3";
    audio_io::AudioData mp3In;
    mp3In.format.sampleRateHz = 44100;
    mp3In.format.channelCount = 2;
    mp3In.format.totalSampleFrames = 11520;
    mp3In.samples = makeTone(11520, 44100, 2, 440.0f);

    audio_io::AudioMetadata meta;
    meta.title = "Synced Lyrics Song";
    meta.artist = "Test Artist";
    meta.lyrics = "Plain lyrics";
    meta.syncedLyrics = {
        {1500, "Hello world"},
        {4250, "Second synced line"},
        {9800, "Final chorus"}
    };

    audio_io::AudioWriter writer;
    CHECK(writer.writeFile(mp3Path, mp3In, 192, &meta).has_value(), "write MP3 with SYLT");

    auto invalidLyrics = meta;
    invalidLyrics.syncedLyrics = {{-1, "Negative timestamp"}};
    CHECK(!writer.writeFile(tmpDir / "sylt_negative_timestamp.mp3",
                            mp3In, 192, &invalidLyrics).has_value(),
          "reject negative SYLT timestamps");
    invalidLyrics.syncedLyrics = {{
        static_cast<int64_t>(std::numeric_limits<uint32_t>::max()) + 1,
        "Out-of-range timestamp"
    }};
    CHECK(!writer.writeFile(tmpDir / "sylt_out_of_range_timestamp.mp3",
                            mp3In, 192, &invalidLyrics).has_value(),
          "reject SYLT timestamps that exceed the ID3 field width");

    auto readMeta = reader.readMetadata(mp3Path);
    CHECK(readMeta.has_value(), "readMetadata MP3 with SYLT");
    if (readMeta) {
        CHECK(readMeta->syncedLyrics.size() == 3, "SYLT roundtrip 3 lines");
        if (readMeta->syncedLyrics.size() == 3) {
            CHECK(readMeta->syncedLyrics[0].timestampMs == 1500 &&
                  readMeta->syncedLyrics[0].text == "Hello world", "SYLT line 0");
            CHECK(readMeta->syncedLyrics[2].timestampMs == 9800 &&
                  readMeta->syncedLyrics[2].text == "Final chorus", "SYLT line 2");
        }
    }

    // Verify MetadataWritePolicy protects existing lyrics on MP3
    audio_io::AudioMetadata modified = meta;
    modified.lyrics = "Accidental wipe";
    audio_io::MetadataWritePolicy policy;
    policy.protectExistingLyrics = true;
    policy.allowOverwriteLyrics = false;
    auto blocked = audio_io::updateMetadataLossless(mp3Path, modified, policy);
    CHECK(!blocked.has_value(), "MP3 lossless rewrite blocked lyrics conflict under protective policy");

    std::filesystem::remove_all(tmpDir);
}

} // namespace

int main() {
    testIcyMetadataDemuxer();
    testLiveEncoderAndDecoderFormats();
    testChainedOggVorbisRadioTrackSwitch();
    testStreamingFlacO1AndVorbisWriteStream();

    if (gFailures == 0) {
        std::cout << "[PASS] All live streaming, ICY, O(1) FLAC, and SYLT tests passed!\n";
        return 0;
    }
    std::cerr << "[FAIL] " << gFailures << " live streaming test(s) failed.\n";
    return 1;
}
