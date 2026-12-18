// test_ogg_container.cpp - Unit tests for RFC 3533 Ogg container, Vorbis Comments & lossless tag editing
// Part of audio-io

#include <audio_io/ogg.h>
#include <audio_io/vorbis.h>
#include <audio_io/audio_reader.h>
#include <audio_io/audio_writer.h>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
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

void testCrcAndRoundtripChunking() {
    audio_io::ogg::OggStreamMuxer muxer(0x11223344u);
    std::vector<uint8_t> stream;

    // Packet 0: BOS Vorbis-like packet
    std::vector<uint8_t> bos = {0x01, 'v', 'o', 'r', 'b', 'i', 's', 0, 0, 0, 0};
    // Packet 1: Large multi-page packet (> 70 KB to span multiple Ogg pages)
    std::vector<uint8_t> bigPacket(70000);
    for (size_t i = 0; i < bigPacket.size(); ++i) {
        bigPacket[i] = static_cast<uint8_t>((i * 37u + 13u) & 0xFFu);
    }
    // Packet 2: Small EOS packet (exact multiple of 255 bytes to test zero-length terminating lace)
    std::vector<uint8_t> exact255(510, 0xA5);

    CHECK(muxer.writePacket(bos, 0, true, false, stream).has_value(), "write BOS packet");
    CHECK(muxer.writePacket(bigPacket, 1024, false, false, stream).has_value(), "write 70KB packet");
    CHECK(muxer.writePacket(exact255, 2048, false, true, stream).has_value(), "write 510B EOS packet");

    CHECK(audio_io::ogg::identifyBosCodec(bos) == audio_io::CodecId::Vorbis, "identifyBosCodec Vorbis");
    CHECK(audio_io::ogg::detectOggFileFormat(stream) == audio_io::FileFormat::OggVorbis, "detectOggFileFormat Vorbis");

    // Feed 1 byte at a time into OggStreamDemuxer!
    audio_io::ogg::OggStreamDemuxer demuxer;
    for (size_t i = 0; i < stream.size(); ++i) {
        auto r = demuxer.feed(std::span<const uint8_t>{stream.data() + i, 1});
        CHECK(r.has_value(), "1-byte feed succeeded");
    }

    std::vector<audio_io::ogg::OggPacket> pkts;
    audio_io::ogg::OggPacket p;
    while (demuxer.popPacket(p)) pkts.push_back(std::move(p));

    CHECK(pkts.size() == 3, "expected 3 reconstructed packets");
    if (pkts.size() == 3) {
        CHECK(pkts[0].isBos && !pkts[0].isEos && pkts[0].data == bos, "BOS packet intact");
        CHECK(pkts[1].data == bigPacket && pkts[1].granulePosition == 1024, "70KB multi-page packet intact");
        CHECK(pkts[2].isEos && pkts[2].data == exact255 && pkts[2].granulePosition == 2048, "510B EOS packet intact");
    }
}

void testGarbageResyncAndChainedStreams() {
    // Chain 1 + garbage bytes + Chain 2 (simulating Icecast track switch with packet loss)
    std::vector<uint8_t> combined;
    // Leading garbage
    for (int i = 0; i < 77; ++i) combined.push_back(static_cast<uint8_t>(0xDE ^ i));

    {
        audio_io::ogg::OggStreamMuxer mux1(0xAAAAAAAAu);
        std::vector<uint8_t> bos1 = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2};
        std::vector<uint8_t> dat1 = {1, 2, 3, 4, 5};
        CHECK(mux1.writePacket(bos1, 0, true, false, combined).has_value(), "chain 1 BOS");
        CHECK(mux1.writePacket(dat1, 960, false, true, combined).has_value(), "chain 1 EOS");
    }

    // Mid-stream corruption (false "OggS" followed by garbage)
    combined.insert(combined.end(), {'O', 'g', 'g', 'S', 0xFF, 0xFF, 0x01, 0x02});
    for (int i = 0; i < 40; ++i) combined.push_back(0x55);

    {
        audio_io::ogg::OggStreamMuxer mux2(0xBBBBBBBBu);
        std::vector<uint8_t> bos2 = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2};
        std::vector<uint8_t> dat2 = {9, 8, 7, 6};
        CHECK(mux2.writePacket(bos2, 0, true, false, combined).has_value(), "chain 2 BOS");
        CHECK(mux2.writePacket(dat2, 1920, false, true, combined).has_value(), "chain 2 EOS");
    }

    audio_io::ogg::OggStreamDemuxer demuxer;
    auto fed = demuxer.feed(combined);
    CHECK(fed.has_value(), "resync feed succeeded");
    CHECK(demuxer.resyncBytesSkipped() >= 77 + 48, "skipped leading + mid-stream garbage");

    std::vector<audio_io::ogg::OggPacket> pkts;
    audio_io::ogg::OggPacket p;
    while (demuxer.popPacket(p)) pkts.push_back(std::move(p));

    CHECK(pkts.size() == 4, "recovered all 4 packets across 2 chains");
    if (pkts.size() == 4) {
        CHECK(pkts[0].chainIndex == 0 && pkts[0].serialNumber == 0xAAAAAAAAu, "chain 0 BOS");
        CHECK(pkts[1].chainIndex == 0 && pkts[1].isEos, "chain 0 EOS");
        CHECK(pkts[2].chainIndex == 1 && pkts[2].serialNumber == 0xBBBBBBBBu && pkts[2].isBos, "chain 1 BOS");
        CHECK(pkts[3].chainIndex == 1 && pkts[3].isEos && pkts[3].granulePosition == 1920, "chain 1 EOS");
    }
}

void testVorbisCommentsCoverArtAndUnknownTags() {
    audio_io::AudioMetadata meta;
    meta.title = "Radio Night";
    meta.artist = "SinfonAI Test Band";
    meta.album = "Elite Collection";
    meta.genre = "Synthwave";
    meta.comment = "Lossless metadata test";
    meta.lyrics = "[00:01.25]First line\n[00:05.50]Second line";
    meta.year = 2026;
    meta.trackNumber = 7;
    meta.coverArtMimeType = "image/png";
    meta.coverArtData = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 1, 2, 3, 4, 5, 6, 7};

    std::vector<std::pair<std::string, std::string>> custom = {
        {"REPLAYGAIN_TRACK_GAIN", "-4.52 dB"},
        {"MUSICBRAINZ_TRACKID", "12345678-abcd-ef00-1234-567890abcdef"}
    };

    for (auto framing : {audio_io::ogg::VorbisCommentFraming::Raw,
                         audio_io::ogg::VorbisCommentFraming::Vorbis,
                         audio_io::ogg::VorbisCommentFraming::Opus}) {
        auto built = audio_io::ogg::buildVorbisCommentPacket(meta, framing, "audio-io-test", custom);
        CHECK(built.has_value(), "buildVorbisCommentPacket succeeded");
        if (!built) continue;

        auto parsed = audio_io::ogg::parseVorbisCommentPacket(*built, framing);
        CHECK(parsed.has_value(), "parseVorbisCommentPacket succeeded");
        if (!parsed) continue;

        CHECK(parsed->vendor == "audio-io-test", "vendor roundtrip");
        CHECK(parsed->metadata.title == meta.title, "title roundtrip");
        CHECK(parsed->metadata.artist == meta.artist, "artist roundtrip");
        CHECK(parsed->metadata.album == meta.album, "album roundtrip");
        CHECK(parsed->metadata.genre == meta.genre, "genre roundtrip");
        CHECK(parsed->metadata.comment == meta.comment, "comment roundtrip");
        CHECK(parsed->metadata.lyrics == meta.lyrics, "lyrics roundtrip");
        CHECK(parsed->metadata.syncedLyrics.size() == 2, "LRC synced lyrics auto-parsed");
        CHECK(parsed->metadata.year == 2026, "year roundtrip");
        CHECK(parsed->metadata.trackNumber == 7, "track number roundtrip");
        CHECK(parsed->metadata.coverArtMimeType == "image/png", "cover art MIME roundtrip");
        CHECK(parsed->metadata.coverArtData == meta.coverArtData, "base64 cover art bytes roundtrip");
        CHECK(parsed->unknownComments.size() == 2, "unknown comments preserved");
    }
}

void testLosslessOggMetadataRewriteAndLyricsProtection() {
    // Generate a real Ogg-Vorbis buffer with initial lyrics
    std::vector<float> pcm(44100 * 2, 0.0f);
    for (size_t i = 0; i < 44100; ++i) {
        const float v = 0.25f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 44100.0f);
        pcm[i * 2 + 0] = v;
        pcm[i * 2 + 1] = v;
    }

    audio_io::AudioMetadata initial;
    initial.title = "Original Song";
    initial.artist = "Original Artist";
    initial.lyrics = "Existing precious lyrics";

    audio_io::vorbis::VorbisCodec codec;
    auto oggBytes = codec.encode(pcm.data(), 44100, 44100, 2, {}, &initial);
    CHECK(oggBytes.has_value(), "Vorbis encode for lossless tag rewrite");
    if (!oggBytes) return;

    // 1. Attempt to overwrite lyrics with default protective policy -> MUST FAIL!
    audio_io::AudioMetadata conflicting = initial;
    conflicting.title = "Updated Title";
    conflicting.lyrics = "Overwritten lyrics";
    audio_io::MetadataWritePolicy protectPolicy;
    protectPolicy.protectExistingLyrics = true;
    protectPolicy.allowOverwriteLyrics = false;

    auto blocked = audio_io::ogg::rewriteOggMetadata(*oggBytes, conflicting, protectPolicy);
    CHECK(!blocked.has_value(), "lyrics conflict protection blocked accidental overwrite");

    // 2. Same lyrics, updated title -> MUST SUCCEED!
    audio_io::AudioMetadata safeUpdate = initial;
    safeUpdate.title = "Updated Title Only";
    auto updated = audio_io::ogg::rewriteOggMetadata(*oggBytes, safeUpdate, protectPolicy);
    CHECK(updated.has_value(), "non-conflicting metadata update succeeded");
    if (updated) {
        auto readBack = codec.readMetadata(*updated);
        CHECK(readBack.has_value(), "readMetadata after lossless Ogg rewrite");
        if (readBack) {
            CHECK(readBack->title == "Updated Title Only", "updated title persisted");
            CHECK(readBack->lyrics == "Existing precious lyrics", "original lyrics preserved");
        }
        // Verify audio still decodes cleanly!
        auto dec = codec.decode(*updated);
        CHECK(dec.has_value() && dec->format.totalSampleFrames == 44100,
              "audio frames still decode losslessly after Ogg metadata rewrite");
    }

    // 3. Explicit allowOverwriteLyrics=true -> MUST SUCCEED!
    audio_io::MetadataWritePolicy forcePolicy;
    forcePolicy.protectExistingLyrics = true;
    forcePolicy.allowOverwriteLyrics = true;
    auto forced = audio_io::ogg::rewriteOggMetadata(*oggBytes, conflicting, forcePolicy);
    CHECK(forced.has_value(), "explicit allowOverwriteLyrics succeeded");
    if (forced) {
        auto readBack = codec.readMetadata(*forced);
        CHECK(readBack.has_value() && readBack->lyrics == "Overwritten lyrics",
              "forced lyrics overwrite applied");
    }
}

} // namespace

int main() {
    testCrcAndRoundtripChunking();
    testGarbageResyncAndChainedStreams();
    testVorbisCommentsCoverArtAndUnknownTags();
    testLosslessOggMetadataRewriteAndLyricsProtection();

    if (gFailures == 0) {
        std::cout << "[PASS] All Ogg container tests passed!\n";
        return 0;
    }
    std::cerr << "[FAIL] " << gFailures << " Ogg container test(s) failed.\n";
    return 1;
}
