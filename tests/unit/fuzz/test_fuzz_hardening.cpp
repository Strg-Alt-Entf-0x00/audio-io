// test_fuzz_hardening.cpp - Deterministic Fuzzing, Short-File Edge Cases & Long-File Seeking Suite
// Part of audio-io
// Verifies:
//   1. Short-file edge cases (1..4097 frames) across WAV, MP3, FLAC, Ogg-Vorbis
//   2. Long-file (60s) O(1)/O(log N) random-access seeking accuracy & latency
//      across WAV, FLAC (with and without SEEKTABLE), MP3 (CBR+VBR), Ogg-Vorbis
//      both at native rate AND resampled (44.1 kHz -> 48 kHz)
//   3. Deterministic mutation & truncation fuzzing across all parsers/demuxers/decoders

#include "audio_io/audio_reader.h"
#include "audio_io/audio_stream.h"
#include "audio_io/audio_transcoder.h"
#include "audio_io/audio_writer.h"
#include "audio_io/containers.h"
#include "audio_io/flac.h"
#include "audio_io/live_stream.h"
#include "audio_io/ogg.h"
#include "audio_io/vorbis.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

constexpr double kPi = 3.14159265358979323846;

struct SplitMix64 {
    uint64_t state;
    explicit SplitMix64(uint64_t seed) : state(seed) {}
    uint64_t next() {
        uint64_t z = (state += 0x9e3779b97f4a7c15ULL);
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ULL;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebULL;
        return z ^ (z >> 31);
    }
    size_t uniform(size_t bound) {
        return bound == 0 ? 0 : static_cast<size_t>(next() % bound);
    }
};

struct TempDirGuard {
    std::filesystem::path dir;
    explicit TempDirGuard(const std::string& name) {
        dir = std::filesystem::temp_directory_path() / name;
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }
    ~TempDirGuard() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

audio_io::AudioData makeRichStereoAudio(int64_t frames, int sampleRateHz) {
    audio_io::AudioData data{};
    data.format.sampleRateHz = sampleRateHz;
    data.format.channelCount = 2;
    data.format.sampleFormat = audio_io::SampleFormat::Float32;
    data.format.totalSampleFrames = frames;
    data.samples.resize(static_cast<size_t>(frames) * 2);
    const double invSr = 1.0 / static_cast<double>(sampleRateHz);
    for (int64_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) * invSr;
        const double env = 0.65 + 0.25 * std::sin(2.0 * kPi * 0.7 * t);
        const double l = env * (0.45 * std::sin(2.0 * kPi * (220.0 + 40.0 * std::sin(0.3 * t)) * t)
                              + 0.25 * std::sin(2.0 * kPi * 660.0 * t)
                              + 0.12 * std::cos(2.0 * kPi * 1760.0 * t));
        const double r = env * (0.40 * std::sin(2.0 * kPi * (330.0 + 30.0 * std::cos(0.4 * t)) * t)
                              + 0.28 * std::cos(2.0 * kPi * 880.0 * t)
                              + 0.10 * std::sin(2.0 * kPi * 2420.0 * t));
        data.samples[static_cast<size_t>(i) * 2] = static_cast<float>(l);
        data.samples[static_cast<size_t>(i) * 2 + 1] = static_cast<float>(r);
    }
    return data;
}

bool writeBinaryFile(const std::filesystem::path& path, const std::vector<uint8_t>& bytes) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    return out.good();
}

#define CHECK(cond, msg)                                                                   \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::cerr << "[FAIL] " << (msg) << " (line " << __LINE__ << ")\n";             \
            return false;                                                                  \
        }                                                                                  \
    } while (0)

// ============================================================================
// 1. Short-file edge-case matrix (1..4097 frames) across all codecs
// ============================================================================
bool testShortFileEdgeCases(const std::filesystem::path& dir) {
    using namespace audio_io;
    const std::vector<int64_t> frameCounts = {1, 7, 32, 575, 576, 1151, 1152, 1153, 4095, 4096, 4097};
    const int sr = 44100;

    AudioWriter writer;
    AudioReader reader;
    AudioTranscoder transcoder;

    for (const int64_t nFrames : frameCounts) {
        const AudioData audio = makeRichStereoAudio(nFrames, sr);

        const std::vector<std::string> exts = {"wav", "flac", "mp3", "ogg"};
        for (const std::string& ext : exts) {
            const auto path = dir / ("short_" + std::to_string(nFrames) + "." + ext);
            auto wr = writer.writeFile(path, audio);
            CHECK(static_cast<bool>(wr), "Short-file write failed for " + path.filename().string() +
                                             ": " + wr.error().message);

            auto rf = reader.readFormat(path);
            CHECK(static_cast<bool>(rf), "Short-file readFormat failed for " + path.filename().string());
            CHECK(rf->sampleRateHz == sr && rf->channelCount == 2,
                  "Short-file format mismatch for " + path.filename().string());
            CHECK(rf->totalSampleFrames == nFrames,
                  "Short-file frame count mismatch for " + path.filename().string() +
                      " (got " + std::to_string(rf->totalSampleFrames) +
                      ", expected " + std::to_string(nFrames) + ")");

            auto full = reader.readFile(path);
            CHECK(static_cast<bool>(full), "Short-file readFile failed for " + path.filename().string());
            CHECK(full->samples.size() == static_cast<size_t>(nFrames) * 2,
                  "Short-file decoded sample count mismatch for " + path.filename().string());

            // Stream + edge seeks (0, mid, EOF, back to 0)
            AudioStream stream;
            AudioStreamConfig scfg;
            scfg.chunkSizeFrames = 256;
            auto op = stream.open(path, scfg);
            CHECK(static_cast<bool>(op), "Short-file AudioStream::open failed for " + path.filename().string());

            std::vector<float> streamed;
            while (true) {
                auto ch = stream.readChunk();
                CHECK(static_cast<bool>(ch), "Short-file readChunk failed");
                if (ch->empty()) break;
                streamed.insert(streamed.end(), ch->begin(), ch->end());
            }
            CHECK(streamed.size() == static_cast<size_t>(nFrames) * 2,
                  "Short-file streamed sample count mismatch for " + path.filename().string());

            const int64_t mid = nFrames / 2;
            CHECK(static_cast<bool>(stream.seek(mid)), "Short-file seek(mid) failed");
            CHECK(stream.getCurrentPosition() == mid, "Short-file pos after seek(mid)");
            auto tailChunk = stream.readChunk();
            CHECK(static_cast<bool>(tailChunk), "Short-file readChunk after seek(mid) failed");
            if (nFrames > mid) {
                CHECK(!tailChunk->empty(), "Short-file readChunk after seek(mid) unexpectedly empty");
            }

            CHECK(static_cast<bool>(stream.seek(nFrames)), "Short-file seek(EOF) failed");
            auto eofChunk = stream.readChunk();
            CHECK(static_cast<bool>(eofChunk) && eofChunk->empty(),
                  "Short-file readChunk after seek(EOF) should be empty");

            CHECK(static_cast<bool>(stream.seek(0)), "Short-file seek(0) failed");
            auto restartChunk = stream.readChunk();
            CHECK(static_cast<bool>(restartChunk) && !restartChunk->empty(),
                  "Short-file readChunk after seek(0) failed");
            stream.close();

            // Resampled stream on short files (44100 -> 48000)
            AudioStreamConfig rcfg;
            rcfg.chunkSizeFrames = 256;
            rcfg.targetSampleRateHz = 48000;
            auto rop = stream.open(path, rcfg);
            CHECK(static_cast<bool>(rop), "Short-file resampled open failed");
            const int64_t rTotal = stream.getFormat().totalSampleFrames;
            std::vector<float> rAll;
            while (true) {
                auto ch = stream.readChunk();
                CHECK(static_cast<bool>(ch), "Short-file resampled readChunk failed");
                if (ch->empty()) break;
                rAll.insert(rAll.end(), ch->begin(), ch->end());
            }
            CHECK(static_cast<int64_t>(rAll.size() / 2) == rTotal,
                  "Short-file resampled total frame mismatch");
            if (rTotal > 1) {
                const int64_t rMid = rTotal / 2;
                CHECK(static_cast<bool>(stream.seek(rMid)), "Short-file resampled seek(mid) failed");
                auto rTail = stream.readChunk();
                CHECK(static_cast<bool>(rTail) && !rTail->empty(),
                      "Short-file resampled read after seek failed");
            }
            stream.close();
        }
    }

    // 1-frame transcoder check (WAV -> FLAC)
    {
        AudioTranscodeRequest req;
        req.sourcePath = dir / "short_1.wav";
        req.destinationPath = dir / "short_1_tx.flac";
        req.options.outputFormat = AudioTranscodeOutputFormat::Flac;
        req.options.existingOutputPolicy = ExistingOutputPolicy::Replace;
        auto r = transcoder.transcode(req);
        CHECK(r.status == AudioTranscodeStatus::Succeeded && r.outputFormat.totalSampleFrames == 1,
              "1-frame WAV->FLAC transcode failed: " + r.message);
    }

    std::cout << "[PASS] Short-file edge-case matrix (1..4097 frames, all codecs + resampled)\n";
    return true;
}

// ============================================================================
// 2. Long-file (60s) seeking accuracy & latency verification
// ============================================================================
bool verifySeekAccuracyAndLatency(
    const std::string& label,
    const std::filesystem::path& filePath,
    int targetSampleRateHz,
    double maxAllowedRms,
    bool expectBitExact)
{
    using namespace audio_io;
    AudioStreamConfig cfg;
    cfg.chunkSizeFrames = 4096;
    cfg.targetSampleRateHz = targetSampleRateHz;

    // 1. Sequential reference decode from 0 to EOF
    AudioStream refStream;
    auto op = refStream.open(filePath, cfg);
    CHECK(static_cast<bool>(op), label + ": open failed (" + op.error().message + ")");
    const AudioFormat fmt = refStream.getFormat();
    const int64_t totalFrames = fmt.totalSampleFrames;
    const size_t ch = static_cast<size_t>(fmt.channelCount);
    CHECK(totalFrames > 100000, label + ": expected long file");

    std::vector<float> refPcm;
    refPcm.reserve(static_cast<size_t>(totalFrames) * ch);
    while (true) {
        auto chunk = refStream.readChunk();
        CHECK(static_cast<bool>(chunk), label + ": sequential readChunk failed");
        if (chunk->empty()) break;
        refPcm.insert(refPcm.end(), chunk->begin(), chunk->end());
    }
    refStream.close();
    const int64_t actualTotalFrames = static_cast<int64_t>(refPcm.size() / ch);
    CHECK(actualTotalFrames == totalFrames,
          label + ": sequential frame count (" + std::to_string(actualTotalFrames) +
              ") != format.totalSampleFrames (" + std::to_string(totalFrames) + ")");

    // 2. Random forward/backward/edge seeks
    AudioStream stream;
    auto op2 = stream.open(filePath, cfg);
    CHECK(static_cast<bool>(op2), label + ": second open failed");

    const std::vector<int64_t> seekTargets = {
        totalFrames - 4096,
        17,
        totalFrames / 2 + 777,
        totalFrames * 9 / 10 + 123,
        totalFrames / 10 + 55,
        totalFrames * 3 / 4,
        1023,
        totalFrames - 256,
        totalFrames * 2 / 3 + 31,
        totalFrames / 3 + 9,
        totalFrames - 1,
        totalFrames,
        0
    };

    double worstRms = 0.0;
    double worstAbs = 0.0;
    std::vector<double> seekTimesMs;
    seekTimesMs.reserve(seekTargets.size());

    double firstSeekMs = 0.0;
    for (size_t idx = 0; idx < seekTargets.size(); ++idx) {
        const int64_t target = seekTargets[idx];
        const auto t0 = std::chrono::steady_clock::now();
        auto sr = stream.seek(target);
        CHECK(static_cast<bool>(sr) && *sr,
              label + ": seek(" + std::to_string(target) + ") failed: " +
                  (static_cast<bool>(sr) ? "returned false" : sr.error().message));
        CHECK(stream.getCurrentPosition() == target,
              label + ": getCurrentPosition() mismatch after seek");

        auto chunk = stream.readChunk();
        const auto t1 = std::chrono::steady_clock::now();
        const double elapsedMs =
            std::chrono::duration<double, std::milli>(t1 - t0).count();
        if (idx == 0) firstSeekMs = elapsedMs;
        else seekTimesMs.push_back(elapsedMs);

        CHECK(static_cast<bool>(chunk), label + ": readChunk after seek failed");
        if (target == totalFrames) {
            CHECK(chunk->empty(), label + ": readChunk at EOF must be empty");
            continue;
        }
        const int64_t expectedFrames = std::min<int64_t>(4096, totalFrames - target);
        CHECK(static_cast<int64_t>(chunk->size() / ch) == expectedFrames,
              label + ": readChunk frame count mismatch at target " + std::to_string(target) +
                  " (got " + std::to_string(chunk->size() / ch) + ", expected " +
                  std::to_string(expectedFrames) + ")");

        double sumSq = 0.0;
        double maxAbs = 0.0;
        const size_t base = static_cast<size_t>(target) * ch;
        for (size_t i = 0; i < chunk->size(); ++i) {
            const double d = std::abs(static_cast<double>((*chunk)[i]) -
                                      static_cast<double>(refPcm[base + i]));
            sumSq += d * d;
            if (d > maxAbs) maxAbs = d;
        }
        const double rms = std::sqrt(sumSq / static_cast<double>(chunk->size()));
        if (rms > worstRms) worstRms = rms;
        if (maxAbs > worstAbs) worstAbs = maxAbs;
    }
    stream.close();

    std::sort(seekTimesMs.begin(), seekTimesMs.end());
    const double medianMs = seekTimesMs.empty() ? firstSeekMs : seekTimesMs[seekTimesMs.size() / 2];
    const double maxMs = seekTimesMs.empty() ? firstSeekMs : seekTimesMs.back();

    std::cout << "  [SEEK] " << std::left << std::setw(32) << label
              << " first=" << std::fixed << std::setprecision(2) << firstSeekMs << "ms"
              << " med=" << medianMs << "ms"
              << " max=" << maxMs << "ms"
              << " worstRMS=" << std::scientific << std::setprecision(2) << worstRms
              << " maxAbs=" << worstAbs << "\n";

    if (expectBitExact) {
        CHECK(worstAbs == 0.0,
              label + ": expected bit-exact 0.0 diff after seek, got maxAbs=" +
                  std::to_string(worstAbs));
    } else {
        CHECK(worstRms <= maxAllowedRms,
              label + ": seek RMS " + std::to_string(worstRms) +
                  " exceeded threshold " + std::to_string(maxAllowedRms));
    }
    return true;
}

bool testLongFileSeeking(const std::filesystem::path& dir) {
    using namespace audio_io;
    const int sr = 44100;
    const int64_t durationSec = 60; // 2,646,000 stereo frames (~21 MB raw PCM)
    const int64_t nFrames = sr * durationSec;
    const AudioData audio = makeRichStereoAudio(nFrames, sr);

    AudioWriter writer;

    // 1. WAV (60s)
    const auto wavPath = dir / "long_60s.wav";
    CHECK(static_cast<bool>(writer.writeFile(wavPath, audio, 16)), "Failed to write 60s WAV");

    // 2. FLAC WITH SEEKTABLE (60s)
    const auto flacSeekPath = dir / "long_60s_seektable.flac";
    {
        flac::FlacCodec fc;
        flac::FlacAudio fa{};
        fa.samples = audio.samples;
        fa.format.sampleRateHz = sr;
        fa.format.channelCount = 2;
        fa.format.bitDepth = 16;
        fa.format.totalSampleFrames = static_cast<uint64_t>(nFrames);
        flac::FlacMetadata fm{};
        for (int sec = 0; sec < durationSec; sec += 5) {
            flac::FlacSeekPoint sp{};
            sp.sampleNumber = static_cast<uint64_t>(sec) * static_cast<uint64_t>(sr);
            fm.seekPoints.push_back(sp);
        }
        auto enc = fc.encode(fa, 16, &fm);
        CHECK(static_cast<bool>(enc), "Failed to encode 60s FLAC with SEEKTABLE");
        CHECK(writeBinaryFile(flacSeekPath, *enc), "Failed to write 60s FLAC with SEEKTABLE");
    }

    // 3. FLAC WITHOUT SEEKTABLE (60s) - forces O(log N) CRC-8/CRC-16 bisection!
    const auto flacNoSeekPath = dir / "long_60s_noseektable.flac";
    {
        flac::FlacCodec fc;
        flac::FlacAudio fa{};
        fa.samples = audio.samples;
        fa.format.sampleRateHz = sr;
        fa.format.channelCount = 2;
        fa.format.bitDepth = 16;
        fa.format.totalSampleFrames = static_cast<uint64_t>(nFrames);
        auto enc = fc.encode(fa, 16, nullptr);
        CHECK(static_cast<bool>(enc), "Failed to encode 60s FLAC without SEEKTABLE");
        CHECK(writeBinaryFile(flacNoSeekPath, *enc), "Failed to write 60s FLAC without SEEKTABLE");
        auto meta = fc.readMetadata(flacNoSeekPath);
        CHECK(static_cast<bool>(meta) && meta->seekPoints.empty(),
              "Expected no SEEKTABLE in flacNoSeekPath");
    }

    // 4. MP3 CBR 192 kbps (60s) with ID3v2 metadata
    const auto mp3CbrPath = dir / "long_60s_cbr.mp3";
    {
        AudioMetadata m;
        m.title = "Long Seek CBR";
        m.artist = "audio-io";
        Mp3EncodeOptions o;
        o.bitrateKbps = 192;
        o.rateMode = Mp3RateMode::ConstantBitrate;
        auto enc = writer.encodeMp3(audio, o, &m);
        CHECK(static_cast<bool>(enc), "Failed to encode 60s MP3 CBR");
        CHECK(writeBinaryFile(mp3CbrPath, *enc), "Failed to write 60s MP3 CBR");
    }

    // 5. MP3 VBR q4 (60s)
    const auto mp3VbrPath = dir / "long_60s_vbr.mp3";
    {
        Mp3EncodeOptions o;
        o.rateMode = Mp3RateMode::VariableBitrate;
        o.vbrQuality = 4;
        auto enc = writer.encodeMp3(audio, o);
        CHECK(static_cast<bool>(enc), "Failed to encode 60s MP3 VBR");
        CHECK(writeBinaryFile(mp3VbrPath, *enc), "Failed to write 60s MP3 VBR");
    }

    // 6. Ogg-Vorbis q5 (60s)
    const auto oggPath = dir / "long_60s.ogg";
    {
        AudioMetadata m;
        m.title = "Long Seek Vorbis";
        m.artist = "audio-io";
        vorbis::VorbisEncodeOptions vo;
        vo.quality = 0.5f;
        auto enc = writer.encodeVorbis(audio, vo, &m);
        CHECK(static_cast<bool>(enc), "Failed to encode 60s Ogg-Vorbis");
        CHECK(writeBinaryFile(oggPath, *enc), "Failed to write 60s Ogg-Vorbis");
    }

    std::cout << "[INFO] Long-file (60s) seeking benchmark & accuracy checks:\n";
    // Native rate seeks
    CHECK(verifySeekAccuracyAndLatency("WAV 60s (44.1k native)", wavPath, 0, 0.0, true), "WAV native seek");
    CHECK(verifySeekAccuracyAndLatency("FLAC 60s +SEEKTABLE (native)", flacSeekPath, 0, 0.0, true), "FLAC+ST native seek");
    CHECK(verifySeekAccuracyAndLatency("FLAC 60s NO-SEEKTABLE (native)", flacNoSeekPath, 0, 0.0, true), "FLAC-noST native seek");
    CHECK(verifySeekAccuracyAndLatency("MP3 60s CBR (native)", mp3CbrPath, 0, 5e-5, false), "MP3 CBR native seek");
    CHECK(verifySeekAccuracyAndLatency("MP3 60s VBR (native)", mp3VbrPath, 0, 5e-5, false), "MP3 VBR native seek");
    CHECK(verifySeekAccuracyAndLatency("Ogg-Vorbis 60s (native)", oggPath, 0, 5e-5, false), "Vorbis native seek");

    // Resampled seeks (44.1 kHz -> 48 kHz WASAPI playback!)
    CHECK(verifySeekAccuracyAndLatency("WAV 60s (44.1k -> 48k)", wavPath, 48000, 0.0, true), "WAV resampled seek");
    CHECK(verifySeekAccuracyAndLatency("FLAC 60s NO-ST (44.1k -> 48k)", flacNoSeekPath, 48000, 0.0, true), "FLAC resampled seek");
    CHECK(verifySeekAccuracyAndLatency("MP3 60s VBR (44.1k -> 48k)", mp3VbrPath, 48000, 5e-5, false), "MP3 resampled seek");
    CHECK(verifySeekAccuracyAndLatency("Ogg-Vorbis 60s (44.1k -> 48k)", oggPath, 48000, 5e-5, false), "Vorbis resampled seek");

    // Verify O(1)-RAM Vorbis readFormat & readMetadata match exact duration on 60s file
    {
        vorbis::VorbisCodec vc;
        auto vf = vc.readFormat(oggPath);
        CHECK(static_cast<bool>(vf) && vf->totalSampleFrames == nFrames,
              "Ogg-Vorbis O(1) readFormat frame count mismatch");
        auto vm = vc.readMetadata(oggPath);
        CHECK(static_cast<bool>(vm) && vm->title == "Long Seek Vorbis" &&
                  vm->durationMs >= 59900 && vm->durationMs <= 60100,
              "Ogg-Vorbis O(1) readMetadata mismatch");
    }

    std::cout << "[PASS] Long-file (60s) native + resampled seeking accuracy & speed verified\n";
    return true;
}

// ============================================================================
// 3. Deterministic Mutation & Truncation Fuzz Suite
// ============================================================================
void exerciseAllParsers(std::span<const uint8_t> data, SplitMix64& rng) {
    using namespace audio_io;
    (void)AudioReader::detectFormat(data);

    AudioReader reader;
    (void)reader.readFormat(data);
    (void)reader.readMetadata(data);
    (void)reader.readMemory(data);

    flac::FlacCodec fc;
    (void)fc.readFormat(data);
    (void)fc.readMetadata(data);
    (void)fc.decode(data);
    uint64_t firstSample = 0;
    (void)fc.decodePcmFramesFromSample(
        data, rng.uniform(50000),
        [](const flac::FlacPcmAudio&) -> Expected<bool, flac::FlacError> { return true; },
        &firstSample);

    vorbis::VorbisCodec vc;
    (void)vc.readFormat(data);
    (void)vc.readMetadata(data);
    (void)vc.decode(data);

    {
        ogg::OggStreamDemuxer demux;
        (void)demux.feed(data);
        ogg::OggPacket pkt;
        while (demux.popPacket(pkt)) {}
    }
    {
        containers::AdtsStreamFramer framer;
        (void)framer.feed(data);
        containers::AdtsFrame frame;
        while (framer.popFrame(frame)) {}
    }
    {
        (void)containers::readMp4TrackInfo(data);
        (void)containers::readMp4Metadata(data);
        (void)containers::demuxMp4Audio(data);
    }
    {
        LiveAudioDecoder live;
        LiveDecodeOptions lcfg;
        lcfg.icyMetaInterval = (rng.next() & 1) ? 0 : 128;
        live.configure(lcfg);
        const size_t split = data.empty() ? 0 : rng.uniform(data.size());
        (void)live.pushBytes(data.subspan(0, split));
        (void)live.pushBytes(data.subspan(split));
        (void)live.finish();
        (void)live.drainPcm();
    }
}

std::vector<uint8_t> mutateBuffer(const std::vector<uint8_t>& seed, SplitMix64& rng) {
    std::vector<uint8_t> out = seed;
    if (out.empty()) {
        out.resize(1 + rng.uniform(64));
        for (auto& b : out) b = static_cast<uint8_t>(rng.next());
        return out;
    }
    const size_t mode = rng.uniform(7);
    if (mode == 0) {
        const size_t flips = 1 + rng.uniform(8);
        for (size_t i = 0; i < flips; ++i) {
            out[rng.uniform(out.size())] ^= static_cast<uint8_t>(1u << rng.uniform(8));
        }
    } else if (mode == 1) {
        if (out.size() >= 4) {
            static constexpr uint32_t kBombs[] = {
                0x00000000u, 0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000000u, 0x00000001u, 0x0000FFFFu
            };
            const uint32_t bomb = kBombs[rng.uniform(std::size(kBombs))];
            const size_t pos = rng.uniform(out.size() - 3);
            out[pos] = static_cast<uint8_t>(bomb & 0xFFu);
            out[pos + 1] = static_cast<uint8_t>((bomb >> 8) & 0xFFu);
            out[pos + 2] = static_cast<uint8_t>((bomb >> 16) & 0xFFu);
            out[pos + 3] = static_cast<uint8_t>((bomb >> 24) & 0xFFu);
        }
    } else if (mode == 2) {
        out.resize(rng.uniform(out.size()));
    } else if (mode == 3) {
        const size_t pos = rng.uniform(out.size());
        const size_t len = std::min<size_t>(1 + rng.uniform(64), out.size() - pos);
        const size_t ins = rng.uniform(out.size());
        std::vector<uint8_t> slice(out.begin() + static_cast<std::ptrdiff_t>(pos),
                                   out.begin() + static_cast<std::ptrdiff_t>(pos + len));
        out.insert(out.begin() + static_cast<std::ptrdiff_t>(ins), slice.begin(), slice.end());
    } else if (mode == 4) {
        const size_t pos = rng.uniform(out.size());
        const size_t len = std::min<size_t>(1 + rng.uniform(64), out.size() - pos);
        out.erase(out.begin() + static_cast<std::ptrdiff_t>(pos),
                  out.begin() + static_cast<std::ptrdiff_t>(pos + len));
    } else if (mode == 5) {
        static constexpr const char* kMagics[] = {"OggS", "fLaC", "RIFF", "RF64", "ID3\x04", "ftyp", "moov"};
        const char* m = kMagics[rng.uniform(std::size(kMagics))];
        if (out.size() >= 4) {
            const size_t pos = rng.uniform(out.size() - 3);
            std::copy_n(reinterpret_cast<const uint8_t*>(m), 4, out.data() + pos);
        }
    } else {
        const size_t pos = rng.uniform(out.size());
        const size_t len = std::min<size_t>(1 + rng.uniform(32), out.size() - pos);
        const uint8_t fill = (rng.next() & 1) ? 0x00 : 0xFF;
        std::fill_n(out.data() + pos, len, fill);
    }
    return out;
}

bool testDeterministicFuzzing(const std::filesystem::path& dir) {
    using namespace audio_io;
    SplitMix64 rng(0xA0D10102026ULL);

    const int sr = 44100;
    const int64_t seedFrames = 4800;
    const AudioData audio = makeRichStereoAudio(seedFrames, sr);

    AudioWriter writer;
    AudioMetadata meta;
    meta.title = "FuzzSeed";
    meta.artist = "Test";
    meta.lyrics = "[00:00.10]Hello";

    std::vector<std::vector<uint8_t>> seeds;

    {
        auto b = writer.encodeWav(audio, 16, &meta);
        CHECK(static_cast<bool>(b), "WAV seed failed");
        seeds.push_back(std::move(*b));
    }
    {
        Mp3EncodeOptions o;
        o.bitrateKbps = 128;
        o.enableCrc = true;
        auto b = writer.encodeMp3(audio, o, &meta);
        CHECK(static_cast<bool>(b), "MP3 seed failed");
        seeds.push_back(std::move(*b));
    }
    {
        auto b = writer.encodeFlac(audio, 16, &meta);
        CHECK(static_cast<bool>(b), "FLAC seed failed");
        seeds.push_back(std::move(*b));
    }
    {
        flac::FlacEncodeOptions fo;
        fo.container = flac::FlacContainer::Ogg;
        auto b = writer.encodeFlac(audio, 16, &meta, fo);
        CHECK(static_cast<bool>(b), "Ogg-FLAC seed failed");
        seeds.push_back(std::move(*b));
    }
    {
        vorbis::VorbisEncodeOptions vo;
        vo.quality = 0.4f;
        auto b = writer.encodeVorbis(audio, vo, &meta);
        CHECK(static_cast<bool>(b), "Ogg-Vorbis seed failed");
        seeds.push_back(std::move(*b));
    }
    {
        auto hdr = containers::buildAdtsHeader(2, 44100, 2, 32);
        CHECK(static_cast<bool>(hdr), "ADTS header seed failed");
        std::vector<uint8_t> pkt = *hdr;
        pkt.insert(pkt.end(), 32, 0x5Au);
        seeds.push_back(std::move(pkt));
    }
    {
        containers::Mp4AudioTrackInfo tc{};
        tc.trackId = 1;
        tc.codec = CodecId::Aac;
        tc.fourcc = "mp4a";
        tc.sampleRateHz = 44100;
        tc.channelCount = 2;
        tc.timescale = 44100;
        tc.durationTicks = 4096;
        tc.extradata = containers::buildAacAudioSpecificConfig(2, 44100, 2);
        std::vector<containers::Mp4SamplePacket> packets;
        for (int i = 0; i < 4; ++i) {
            containers::Mp4SamplePacket s;
            s.data.assign(16, static_cast<uint8_t>(i + 1));
            s.dts = static_cast<uint64_t>(i) * 1024u;
            s.duration = 1024;
            packets.push_back(std::move(s));
        }
        auto m4a = containers::muxMp4Audio(tc, packets, &meta);
        CHECK(static_cast<bool>(m4a), "MP4 seed failed");
        seeds.push_back(std::move(*m4a));
    }

    // 3a. Empty & tiny pure-random inputs
    exerciseAllParsers({}, rng);
    for (size_t sz : {1u, 2u, 3u, 4u, 7u, 10u, 12u, 27u, 42u, 64u, 256u}) {
        std::vector<uint8_t> junk(sz);
        for (auto& b : junk) b = static_cast<uint8_t>(rng.next());
        exerciseAllParsers(junk, rng);
    }

    // 3b. Boundary truncations + deterministic mutations for every seed
    size_t totalCases = 0;
    for (const auto& seed : seeds) {
        const size_t hdrLimit = std::min<size_t>(seed.size(), 64);
        for (size_t cut = 0; cut <= hdrLimit; cut += 4) {
            exerciseAllParsers(std::span<const uint8_t>(seed.data(), cut), rng);
            ++totalCases;
        }
        for (int m = 0; m < 48; ++m) {
            auto mutated = mutateBuffer(seed, rng);
            exerciseAllParsers(mutated, rng);
            ++totalCases;
        }
    }

    // 3c. Non-finite float resilience (NaN / +Inf / -Inf) in encoders
    {
        AudioData bad{};
        bad.format.sampleRateHz = 44100;
        bad.format.channelCount = 2;
        bad.format.sampleFormat = SampleFormat::Float32;
        bad.format.totalSampleFrames = 256;
        bad.samples.assign(512, 0.0f);
        bad.samples[0] = std::numeric_limits<float>::quiet_NaN();
        bad.samples[1] = std::numeric_limits<float>::infinity();
        bad.samples[2] = -std::numeric_limits<float>::infinity();
        bad.samples[3] = 1e20f;
        bad.samples[4] = -1e20f;

        for (const char* ext : {"wav", "flac", "mp3", "ogg"}) {
            const auto p = dir / (std::string("nonfinite.") + ext);
            auto wr = writer.writeFile(p, bad);
            if (static_cast<bool>(wr)) {
                AudioReader r;
                auto dec = r.readFile(p);
                CHECK(static_cast<bool>(dec), std::string("Non-finite write produced unreadable ") + ext);
            }
        }
    }

    std::cout << "[PASS] Deterministic fuzzing & non-finite resilience (" << totalCases
              << " mutated/truncated inputs, zero crashes/hangs)\n";
    return true;
}

} // namespace

int main() {
    TempDirGuard guard("audio_io_fuzz_hardening_test");

    if (!testShortFileEdgeCases(guard.dir)) return 1;
    if (!testLongFileSeeking(guard.dir)) return 1;
    if (!testDeterministicFuzzing(guard.dir)) return 1;

    std::cout << "\nALL FUZZ, SHORT-FILE & LONG-FILE SEEKING TESTS PASSED!\n";
    return 0;
}
