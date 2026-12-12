// test_adts_mp4_backend.cpp - ADTS framer, ISO-BMFF MP4/M4A demux/mux, and ICodecBackend registry tests
// Part of audio-io

#include <audio_io/containers.h>
#include <audio_io/codec_backend.h>
#include <audio_io/audio_reader.h>
#include <audio_io/audio_writer.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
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

bool hasFfmpeg() {
    return std::system("ffmpeg -version > /dev/null 2>&1") == 0;
}

std::vector<uint8_t> readFileBytes(const std::filesystem::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {});
}

// Deterministic mock AAC packet decoder to test AudioReader + CodecBackendRegistry dispatch
class MockAacDecoder final : public audio_io::IAudioPacketDecoder {
public:
    audio_io::Expected<bool, audio_io::AudioError> initialize(
        const audio_io::PacketDecoderConfig& cfg) override {
        fmt_.sampleRateHz = cfg.sampleRateHz > 0 ? cfg.sampleRateHz : 44100;
        fmt_.channelCount = cfg.channelCount > 0 ? cfg.channelCount : 2;
        fmt_.sampleFormat = audio_io::SampleFormat::Float32;
        fmt_.codecId = audio_io::CodecId::Aac;
        packetsSeen_ = 0;
        return true;
    }

    audio_io::Expected<std::vector<float>, audio_io::AudioError> decodePacket(
        std::span<const uint8_t> packet) override {
        ++packetsSeen_;
        const size_t ch = static_cast<size_t>(fmt_.channelCount);
        std::vector<float> out(1024 * ch, 0.0f);
        const float val = packet.empty() ? 0.0f : static_cast<float>(packet[0]) / 255.0f * 0.5f;
        for (size_t i = 0; i < out.size(); ++i) out[i] = val;
        return out;
    }

    audio_io::Expected<std::vector<float>, audio_io::AudioError> flush() override {
        return std::vector<float>{};
    }

    void reset() override { packetsSeen_ = 0; }
    audio_io::AudioFormat outputFormat() const override { return fmt_; }

private:
    audio_io::AudioFormat fmt_{};
    size_t packetsSeen_ = 0;
};

class MockAacBackend final : public audio_io::ICodecBackend {
public:
    std::string name() const override { return "MockAacTestBackend"; }
    int priority() const override { return 50; }
    bool supportsDecode(audio_io::CodecId codec) const override {
        return codec == audio_io::CodecId::Aac;
    }
    bool supportsEncode(audio_io::CodecId) const override { return false; }
    std::unique_ptr<audio_io::IAudioPacketDecoder> createDecoder(audio_io::CodecId codec) const override {
        if (codec == audio_io::CodecId::Aac) return std::make_unique<MockAacDecoder>();
        return nullptr;
    }
    std::unique_ptr<audio_io::IAudioPacketEncoder> createEncoder(audio_io::CodecId) const override {
        return nullptr;
    }
};

void testAdtsHeaderAndResync() {
    auto hdr = audio_io::containers::buildAdtsHeader(2, 48000, 2, 128);
    CHECK(hdr.has_value() && hdr->size() == 7, "buildAdtsHeader produced 7 bytes");
    if (!hdr) return;

    auto parsed = audio_io::containers::parseAdtsHeader(*hdr);
    CHECK(parsed.has_value(), "parseAdtsHeader succeeded");
    if (parsed) {
        CHECK(parsed->audioObjectType == 2, "ADTS AAC-LC object type");
        CHECK(parsed->sampleRateHz == 48000, "ADTS 48kHz");
        CHECK(parsed->channelCount == 2, "ADTS stereo");
        CHECK(parsed->frameLength == 135, "ADTS frameLength == 7 + 128");
    }

    auto asc = audio_io::containers::buildAacAudioSpecificConfig(2, 48000, 2);
    CHECK(asc.size() == 2, "AudioSpecificConfig is 2 bytes");
    // AOT=2 (00010), freqIdx=3 (0011), ch=2 (0010) -> 00010_001 1_0010_000 = 0x11 0x90
    CHECK(asc[0] == 0x11 && asc[1] == 0x90, "AudioSpecificConfig bit-exact 0x11 0x90");

    // Test ADTS framer resync with leading garbage + 3 frames fed in 5-byte chunks
    std::vector<uint8_t> stream(29, 0x33);
    for (int f = 0; f < 3; ++f) {
        std::vector<uint8_t> payload(64 + static_cast<size_t>(f) * 16, static_cast<uint8_t>(0x40 + f));
        auto h = audio_io::containers::buildAdtsHeader(2, 44100, 2, payload.size());
        stream.insert(stream.end(), h->begin(), h->end());
        stream.insert(stream.end(), payload.begin(), payload.end());
    }

    audio_io::containers::AdtsStreamFramer framer;
    for (size_t off = 0; off < stream.size(); off += 5) {
        const size_t n = std::min<size_t>(5, stream.size() - off);
        auto res = framer.feed(std::span<const uint8_t>{stream.data() + off, n});
        CHECK(res.has_value(), "ADTS chunk feed");
    }
    CHECK(framer.resyncBytesSkipped() == 29, "ADTS resync skipped exact 29 garbage bytes");

    std::vector<audio_io::containers::AdtsFrame> frames;
    audio_io::containers::AdtsFrame fr;
    while (framer.popFrame(fr)) frames.push_back(std::move(fr));
    CHECK(frames.size() == 3, "extracted all 3 ADTS frames");
    if (frames.size() == 3) {
        CHECK(frames[0].rawAacPayload.size() == 64 && frames[0].rawAacPayload[0] == 0x40, "frame 0 payload");
        CHECK(frames[2].rawAacPayload.size() == 96 && frames[2].rawAacPayload[0] == 0x42, "frame 2 payload");
    }
}

void testFfmpegAacAndMp4DemuxMuxAndBackend() {
    if (!hasFfmpeg()) {
        std::cout << "  [SKIP] ffmpeg not available in PATH.\n";
        return;
    }

    const std::filesystem::path tmpDir = std::filesystem::temp_directory_path() / "audio_io_containers_test";
    std::filesystem::create_directories(tmpDir);

    const auto srcWav = tmpDir / "src.wav";
    const auto aacPath = tmpDir / "test.aac";
    const auto m4aPath = tmpDir / "test.m4a";
    const auto remuxPath = tmpDir / "remuxed.m4a";

    // Create 0.5s stereo 44.1kHz WAV
    audio_io::AudioData wav;
    wav.format.sampleRateHz = 44100;
    wav.format.channelCount = 2;
    wav.format.totalSampleFrames = 22050;
    wav.samples.resize(22050 * 2);
    for (size_t i = 0; i < 22050; ++i) {
        const float v = 0.4f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 44100.0f);
        wav.samples[i * 2 + 0] = v;
        wav.samples[i * 2 + 1] = v;
    }
    audio_io::AudioWriter writer;
    CHECK(writer.writeFile(srcWav, wav, 16).has_value(), "write WAV for FFmpeg AAC/M4A");

    // Generate ADTS .aac and tagged .m4a via FFmpeg
    const std::string aacCmd =
        "ffmpeg -y -v error -i \"" + srcWav.string() + "\" -c:a aac -b:a 128k \"" + aacPath.string() + "\"";
    const std::string m4aCmd =
        "ffmpeg -y -v error -i \"" + srcWav.string() +
        "\" -c:a aac -b:a 128k -metadata title=\"M4A Track\" -metadata artist=\"M4A Artist\" "
        "-metadata album=\"M4A Album\" -metadata date=\"2026\" -metadata track=\"3\" "
        "\"" + m4aPath.string() + "\"";
    CHECK(std::system(aacCmd.c_str()) == 0, "ffmpeg ADTS AAC encode");
    CHECK(std::system(m4aCmd.c_str()) == 0, "ffmpeg M4A encode");

    audio_io::AudioReader reader;
    const auto aacBytes = readFileBytes(aacPath);
    const auto m4aBytes = readFileBytes(m4aPath);
    CHECK(audio_io::AudioReader::detectFormat(aacBytes) == audio_io::FileFormat::AacAdts, "detectFormat ADTS");
    CHECK(audio_io::AudioReader::detectFormat(m4aBytes) == audio_io::FileFormat::M4a, "detectFormat M4A");

    auto aacFmt = reader.readFormat(aacPath);
    CHECK(aacFmt.has_value(), "readFormat ADTS");
    if (aacFmt) {
        CHECK(aacFmt->sampleRateHz == 44100 && aacFmt->channelCount == 2, "ADTS format 44100Hz 2ch");
    }

    auto m4aFmt = reader.readFormat(m4aPath);
    CHECK(m4aFmt.has_value(), "readFormat M4A");
    if (m4aFmt) {
        CHECK(m4aFmt->codecId == audio_io::CodecId::Aac, "M4A codec is AAC");
        CHECK(m4aFmt->sampleRateHz == 44100 && m4aFmt->channelCount == 2, "M4A format 44100Hz 2ch");
    }

    auto m4aMeta = reader.readMetadata(m4aPath);
    CHECK(m4aMeta.has_value(), "readMetadata M4A");
    if (m4aMeta) {
        CHECK(m4aMeta->title == "M4A Track", "M4A title parsed");
        CHECK(m4aMeta->artist == "M4A Artist", "M4A artist parsed");
        CHECK(m4aMeta->album == "M4A Album", "M4A album parsed");
        CHECK(m4aMeta->year == 2026, "M4A year parsed");
        CHECK(m4aMeta->trackNumber == 3, "M4A track number parsed");
    }

    // Demux M4A and remux with our clean-room muxMp4Audio -> verify with FFmpeg!
    auto demuxed = audio_io::containers::demuxMp4Audio(m4aBytes);
    CHECK(demuxed.has_value() && !demuxed->packets.empty(), "demuxMp4Audio extracted AAC packets");
    if (demuxed) {
        audio_io::AudioMetadata newTags = demuxed->metadata;
        newTags.title = "Remuxed by audio-io";
        newTags.lyrics = "Remuxed lyrics line";
        auto remuxed = audio_io::containers::muxMp4Audio(demuxed->track, demuxed->packets, &newTags);
        CHECK(remuxed.has_value(), "muxMp4Audio succeeded");
        if (remuxed) {
            CHECK(writer.writeToFile(remuxPath, *remuxed).has_value(), "write remuxed M4A");
            const std::string checkCmd =
                "ffmpeg -v error -i \"" + remuxPath.string() + "\" -f null -";
            CHECK(std::system(checkCmd.c_str()) == 0, "ffmpeg verified our remuxed M4A with zero errors");

            auto remuxMeta = reader.readMetadata(remuxPath);
            CHECK(remuxMeta.has_value() && remuxMeta->title == "Remuxed by audio-io" &&
                  remuxMeta->lyrics == "Remuxed lyrics line",
                  "remuxed M4A metadata & lyrics verified");
        }
    }

    // Test CodecBackendRegistry integration with AudioReader
    auto& reg = audio_io::CodecBackendRegistry::instance();
    CHECK(!reg.hasDecoder(audio_io::CodecId::Aac), "no AAC backend initially");
    auto noBackendErr = reader.readFile(m4aPath);
    CHECK(!noBackendErr.has_value(), "readFile M4A fails gracefully without AAC backend");

    reg.registerBackend(std::make_shared<MockAacBackend>());
    CHECK(reg.hasDecoder(audio_io::CodecId::Aac), "MockAacBackend registered");

    auto decM4a = reader.readFile(m4aPath);
    CHECK(decM4a.has_value() && !decM4a->samples.empty(), "AudioReader decoded M4A via ICodecBackend");

    auto decAac = reader.readFile(aacPath);
    CHECK(decAac.has_value() && !decAac->samples.empty(), "AudioReader decoded ADTS AAC via ICodecBackend");

    reg.unregisterBackend("MockAacTestBackend");
    CHECK(!reg.hasDecoder(audio_io::CodecId::Aac), "MockAacBackend cleanly unregistered");

    std::filesystem::remove_all(tmpDir);
}

} // namespace

int main() {
    testAdtsHeaderAndResync();
    testFfmpegAacAndMp4DemuxMuxAndBackend();

    if (gFailures == 0) {
        std::cout << "[PASS] All ADTS, MP4/M4A, and CodecBackend tests passed!\n";
        return 0;
    }
    std::cerr << "[FAIL] " << gFailures << " container/backend test(s) failed.\n";
    return 1;
}
