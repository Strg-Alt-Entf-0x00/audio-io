#include "audio_io/flac.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <cmath>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <utility>

using namespace audio_io;
using namespace audio_io::flac;

bool readFirstFrameHeader(const std::vector<uint8_t>& bytes, size_t& offset) {
    if (bytes.size() < 4 || std::memcmp(bytes.data(), "fLaC", 4) != 0) return false;
    offset = 4;
    bool lastBlock = false;
    while (!lastBlock) {
        if (offset > bytes.size() || bytes.size() - offset < 4) return false;
        const uint8_t header = bytes[offset];
        lastBlock = (header & 0x80) != 0;
        const uint32_t length = (static_cast<uint32_t>(bytes[offset + 1]) << 16)
            | (static_cast<uint32_t>(bytes[offset + 2]) << 8)
            | bytes[offset + 3];
        offset += 4;
        if (length > bytes.size() - offset) return false;
        offset += length;
    }
    return bytes.size() - offset >= 4;
}

bool readStreamInfoMd5(const std::vector<uint8_t>& bytes,
                       std::array<uint8_t, 16>& digest) {
    if (bytes.size() < 42 || std::memcmp(bytes.data(), "fLaC", 4) != 0
        || (bytes[4] & 0x7F) != 0 || bytes[5] != 0 || bytes[6] != 0
        || bytes[7] != 34) {
        return false;
    }
    std::copy_n(bytes.begin() + 26, digest.size(), digest.begin());
    return true;
}

std::vector<uint8_t> makeTestCueSheet(bool isCompactDisc = false) {
    std::vector<uint8_t> block(480, 0);
    block[395] = 2;
    block[404] = 1;
    block[431] = 1;
    block[440] = 1;
    block[452] = 255;
    if (isCompactDisc) {
        for (size_t i = 0; i < 13; ++i) {
            block[i] = static_cast<uint8_t>('0' + (i % 10));
        }
        constexpr uint64_t leadIn = 88200;
        for (size_t i = 0; i < 8; ++i) {
            block[128 + i] = static_cast<uint8_t>(leadIn >> (56 - i * 8));
        }
        block[136] = 0x80;
        block[452] = 170;
    }
    return block;
}

uint8_t testCrc8(const uint8_t* data, size_t size) {
    uint8_t crc = 0;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80) != 0
                ? static_cast<uint8_t>((crc << 1) ^ 0x07)
                : static_cast<uint8_t>(crc << 1);
        }
    }
    return crc;
}

uint16_t testCrc16(const uint8_t* data, size_t size) {
    uint16_t crc = 0;
    for (size_t i = 0; i < size; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x8000) != 0
                ? static_cast<uint16_t>((crc << 1) ^ 0x8005)
                : static_cast<uint16_t>(crc << 1);
        }
    }
    return crc;
}

uint32_t testOggCrc(const std::vector<uint8_t>& page) {
    uint32_t crc = 0;
    for (size_t i = 0; i < page.size(); ++i) {
        const uint8_t byte = i >= 22 && i < 26 ? 0 : page[i];
        crc ^= static_cast<uint32_t>(byte) << 24;
        for (unsigned bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x80000000U) != 0
                ? (crc << 1) ^ 0x04C11DB7U : crc << 1;
        }
    }
    return crc;
}

void appendTestLe32(std::vector<uint8_t>& bytes, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) {
        bytes.push_back(static_cast<uint8_t>(value >> (i * 8)));
    }
}

void appendTestLe64(std::vector<uint8_t>& bytes, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) {
        bytes.push_back(static_cast<uint8_t>(value >> (i * 8)));
    }
}

std::vector<uint8_t> makeOggPage(
    uint32_t serial, uint32_t sequence, uint8_t flags,
    uint64_t granulePosition,
    const std::vector<std::vector<uint8_t>>& packets,
    bool finalPacketContinues = false) {
    std::vector<uint8_t> page{'O', 'g', 'g', 'S', 0, flags};
    appendTestLe64(page, granulePosition);
    appendTestLe32(page, serial);
    appendTestLe32(page, sequence);
    appendTestLe32(page, 0);
    std::vector<uint8_t> segments;
    std::vector<uint8_t> body;
    for (size_t packetIndex = 0; packetIndex < packets.size(); ++packetIndex) {
        const std::vector<uint8_t>& packet = packets[packetIndex];
        size_t remaining = packet.size();
        while (remaining >= 255) {
            segments.push_back(255);
            remaining -= 255;
        }
        if (!finalPacketContinues || packetIndex + 1 != packets.size()) {
            segments.push_back(static_cast<uint8_t>(remaining));
        } else {
            assert(remaining == 0);
        }
        body.insert(body.end(), packet.begin(), packet.end());
    }
    assert(segments.size() <= 255);
    page.push_back(static_cast<uint8_t>(segments.size()));
    page.insert(page.end(), segments.begin(), segments.end());
    page.insert(page.end(), body.begin(), body.end());
    const uint32_t crc = testOggCrc(page);
    for (unsigned i = 0; i < 4; ++i) {
        page[22 + i] = static_cast<uint8_t>(crc >> (i * 8));
    }
    return page;
}

std::vector<uint8_t> makeOggPage(uint32_t serial, uint32_t sequence,
                                 uint8_t flags, uint64_t granulePosition,
                                 const std::vector<uint8_t>& packet) {
    return makeOggPage(serial, sequence, flags, granulePosition,
                       std::vector<std::vector<uint8_t>>{packet});
}

class TestBitWriter {
public:
    void write(uint64_t value, unsigned count) {
        for (unsigned bit = 0; bit < count; ++bit) {
            if (bitOffset_ == 0) bytes_.push_back(0);
            const unsigned sourceShift = count - bit - 1;
            const uint8_t nextBit = static_cast<uint8_t>((value >> sourceShift) & 1);
            bytes_.back() |= static_cast<uint8_t>(nextBit << (7 - bitOffset_));
            bitOffset_ = (bitOffset_ + 1) & 7;
        }
    }

    const std::vector<uint8_t>& bytes() const { return bytes_; }

private:
    std::vector<uint8_t> bytes_;
    unsigned bitOffset_ = 0;
};

std::string readTestEnvironment(const char* name) {
#ifdef _MSC_VER
    char* value = nullptr;
    size_t length = 0;
    if (_dupenv_s(&value, &length, name) != 0 || value == nullptr) return {};
    std::string result(value, length == 0 ? 0 : length - 1);
    std::free(value);
    return result;
#else
    const char* value = std::getenv(name);
    return value == nullptr ? std::string{} : std::string(value);
#endif
}

std::vector<uint8_t> readTestFile(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) return {};
    const std::streamoff length = input.tellg();
    if (length < 0) return {};
    std::vector<uint8_t> bytes(static_cast<size_t>(length));
    input.seekg(0);
    if (!bytes.empty()
        && !input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(length))) {
        return {};
    }
    return bytes;
}

void setStreamInfoSampleCount(std::vector<uint8_t>& bytes, uint64_t sampleCount) {
    uint64_t fields = 0;
    for (size_t i = 0; i < 8; ++i) fields = (fields << 8) | bytes[18 + i];
    fields = (fields & ~uint64_t{0xFFFFFFFFF}) | sampleCount;
    for (size_t i = 0; i < 8; ++i) {
        bytes[18 + i] = static_cast<uint8_t>(fields >> (56 - i * 8));
    }
}

int main(int argc, char** argv) {
    FlacCodec codec;
    const std::string pcmFixtureDirectorySetting =
        readTestEnvironment("AUDIO_IO_FLAC_PCM_FIXTURE_DIR");
    const std::string oggFixturePathSetting =
        readTestEnvironment("AUDIO_IO_FLAC_OGG_FIXTURE");
    const std::string oggSplitFixturePathSetting =
        readTestEnvironment("AUDIO_IO_FLAC_OGG_SPLIT_FIXTURE");
    const std::string ogg32ChannelFixturePathSetting =
        readTestEnvironment("AUDIO_IO_FLAC_OGG_32CH_FIXTURE");
    const std::string sineFixturePathSetting =
        readTestEnvironment("AUDIO_IO_FLAC_SINE24_FIXTURE");
    const std::string sineSourcePathSetting =
        readTestEnvironment("AUDIO_IO_FLAC_SINE24_SOURCE");
    const std::string sineFloatPathSetting =
        readTestEnvironment("AUDIO_IO_FLAC_SINE24_FLOAT");
    size_t mutationCount = 2048;
    const std::string mutationCountSetting =
        readTestEnvironment("AUDIO_IO_FLAC_MUTATION_COUNT");
    if (!mutationCountSetting.empty()) {
        uint64_t parsedCount = 0;
        const auto result = std::from_chars(
            mutationCountSetting.data(),
            mutationCountSetting.data() + mutationCountSetting.size(),
            parsedCount);
        if (result.ec != std::errc{}
            || result.ptr != mutationCountSetting.data() + mutationCountSetting.size()
            || parsedCount == 0 || parsedCount > 1000000) {
            std::cerr << "AUDIO_IO_FLAC_MUTATION_COUNT must be between 1 and 1000000\n";
            return 1;
        }
        mutationCount = static_cast<size_t>(parsedCount);
    }
    if (!pcmFixtureDirectorySetting.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(pcmFixtureDirectorySetting, ec);
        if (ec) {
            std::cerr << "Could not create PCM fixture directory: "
                      << ec.message() << '\n';
            return 1;
        }
    }
    const auto timestamp = std::chrono::steady_clock::now().time_since_epoch().count();
    std::filesystem::path testDirectory;
    for (uint32_t suffix = 0;; ++suffix) {
        const auto candidate = std::filesystem::temp_directory_path()
            / ("audio-io-flac-test-" + std::to_string(timestamp)
               + "-" + std::to_string(suffix));
        std::error_code ec;
        if (std::filesystem::create_directory(candidate, ec)) {
            testDirectory = candidate;
            break;
        }
        if (ec) {
            std::cerr << "Could not create temporary test directory: "
                      << ec.message() << '\n';
            return 1;
        }
    }
    auto temporaryPath = [&](const std::string& stem) {
        return testDirectory / (stem + ".flac");
    };

    const auto missingPath = temporaryPath("missing");
    const auto missingDecode = codec.decodePcmFrames(missingPath, {});
    assert(!missingDecode.has_value());
    assert(missingDecode.error().message == "Unable to open FLAC file");
    assert(missingDecode.error().systemErrorCode != 0);
    const auto emptyPath = temporaryPath("empty");
    assert(codec.writeFile(emptyPath, {}).has_value());
    const auto emptyDecode = codec.decodePcmFrames(emptyPath, {});
    assert(!emptyDecode.has_value());
    assert(emptyDecode.error().message
           == "Not a native FLAC stream (missing fLaC marker)");

    auto verifyPcmMd5 = [&](int bitDepth, std::vector<int32_t> samples,
                            const std::array<uint8_t, 16>& expected,
                            const std::string& stem) {
        FlacPcmAudio pcm{};
        pcm.format.sampleRateHz = 44100;
        pcm.format.channelCount = 1;
        pcm.format.bitDepth = bitDepth;
        pcm.format.totalSampleFrames = samples.size();
        pcm.samples = std::move(samples);
        auto encodedPcm = codec.encodePcm(pcm);
        assert(encodedPcm.has_value());
        std::array<uint8_t, 16> actual{};
        assert(readStreamInfoMd5(encodedPcm.value(), actual));
        assert(actual == expected);

        const auto validPath = temporaryPath(stem);
        assert(codec.writeFile(validPath, encodedPcm.value()).has_value());
        auto decodedPcm = codec.decodePcm(validPath);
        assert(decodedPcm.has_value());
        assert(decodedPcm.value().samples == pcm.samples);

        auto corrupted = encodedPcm.value();
        corrupted[26] ^= 1;
        const auto corruptedPath = temporaryPath(stem + "-bad-md5");
        assert(codec.writeFile(corruptedPath, corrupted).has_value());
        assert(!codec.decodePcm(corruptedPath).has_value());
        size_t emittedFrames = 0;
        const auto streamedCorrupt = codec.decodePcmFrames(
            corruptedPath, [&emittedFrames](const FlacPcmAudio&)
                -> Expected<bool, FlacError> {
                ++emittedFrames;
                return true;
            });
        assert(!streamedCorrupt.has_value());
        assert(streamedCorrupt.error().message == "FLAC PCM MD5 signature mismatch");
        assert(emittedFrames == 1);
    };

    verifyPcmMd5(16, {0, 1, -1, 32767, -32768},
        {0x42, 0x5C, 0xB6, 0xAB, 0x3E, 0x66, 0xAF, 0x90,
         0x91, 0x6C, 0x89, 0x75, 0xC7, 0xAE, 0x6D, 0x46},
        "md5-16");
    verifyPcmMd5(12, {0, 2047, -2048},
        {0xFF, 0x4C, 0x30, 0x66, 0x3C, 0x34, 0x44, 0x34,
         0x76, 0x70, 0x9B, 0xBB, 0xD6, 0x49, 0x3D, 0x89},
        "md5-12");
    verifyPcmMd5(4, {7, -8, -1},
        {0x3B, 0x06, 0xC4, 0x29, 0xF1, 0x40, 0x4A, 0x5F,
         0x20, 0xFD, 0x2E, 0xD1, 0x77, 0x4E, 0x92, 0xED},
        "md5-4");

    FlacAudio source{};
    source.format.sampleRateHz = 44100;
    source.format.channelCount = 2;
    source.format.totalSampleFrames = 5000;
    source.samples.resize(10000);
    for (size_t frame = 0; frame < 5000; ++frame) {
        source.samples[frame * 2] = static_cast<float>(
            std::sin(frame * 0.013) * 0.8);
        source.samples[frame * 2 + 1] = static_cast<float>(
            std::cos(frame * 0.017) * 0.7);
    }

    FlacMetadata tags;
    tags.title = "Experimental round trip";
    tags.artist = "audio-io";
    tags.year = 2026;
    tags.trackNumber = 3;
    tags.coverArtData = {0, 1, 2, 255};
    tags.coverArtMimeType = "application/octet-stream";
    tags.vorbisVendor = "independent-reference encoder";
    tags.additionalComments = {
        {"ALBUMARTIST", "audio-io Ensemble"},
        {"MOOD", "energetic"},
        {"ARTIST", "audio-io featuring guest"},
        {"DATE", "2026-03-19"},
        {"TRACKNUMBER", "03/12"},
    };
    tags.opaqueBlocks = {
        {1, {0, 0, 0, 0}},
        {2, {'A', 'U', 'D', '0', 0x10, 0x20}},
        {5, makeTestCueSheet()},
        {7, {}},
        {42, {0, 1, 2, 255}},
    };

    auto encoded = codec.encode(source, 16, &tags);
    assert(encoded.has_value());
    assert(encoded.value().size() > 42);
    assert(encoded.value()[0] == 'f' && encoded.value()[1] == 'L'
           && encoded.value()[2] == 'a' && encoded.value()[3] == 'C');
    const std::span<const uint8_t> encodedView(encoded.value());
    const auto memoryFormat = codec.readFormat(encodedView);
    const auto memoryMetadata = codec.readMetadata(encodedView);
    const auto memoryPcm = codec.decodePcm(encodedView);
    assert(memoryFormat.has_value());
    assert(memoryFormat.value().totalSampleFrames == 5000);
    assert(memoryMetadata.has_value());
    assert(memoryMetadata.value().title == tags.title);
    assert(memoryPcm.has_value());
    assert(memoryPcm.value().format.totalSampleFrames == 5000);
    FlacPcmAudio oggSource{};
    oggSource.format.sampleRateHz = 44100;
    oggSource.format.channelCount = 1;
    oggSource.format.bitDepth = 16;
    oggSource.samples = {0, 100, -100, 200, -200, 300, -300, 400,
                         -400, 500, -500, 600, -600, 700, -700, 800,
                         -800, 900, -900, 1000, -1000, 1100, -1100,
                         1200, -1200, 1300, -1300, 1400, -1400, 1500,
                         -1500, 1600};
    auto oggNative = codec.encodePcm(oggSource);
    assert(oggNative.has_value());
    size_t oggAudioOffset = 0;
    assert(readFirstFrameHeader(oggNative.value(), oggAudioOffset));
    std::vector<uint8_t> oggIdentification{
        0x7F, 'F', 'L', 'A', 'C', 1, 0, 0, 0,
        'f', 'L', 'a', 'C'
    };
    oggIdentification.insert(
        oggIdentification.end(), oggNative.value().begin() + 4,
        oggNative.value().begin() + static_cast<std::ptrdiff_t>(oggAudioOffset));
    std::vector<uint8_t> oggStream = makeOggPage(
        0x12345678, 0, 0x02, 0, oggIdentification);
    const std::vector<uint8_t> oggAudioPacket(
        oggNative.value().begin() + static_cast<std::ptrdiff_t>(oggAudioOffset),
        oggNative.value().end());
    const std::vector<uint8_t> oggAudioPage = makeOggPage(
        0x12345678, 1, 0x04, oggSource.samples.size() - 1, oggAudioPacket);
    oggStream.insert(oggStream.end(), oggAudioPage.begin(), oggAudioPage.end());
    const auto oggView = std::span<const uint8_t>(oggStream);
    const auto oggFormat = codec.readFormat(oggView);
    const auto oggMetadata = codec.readMetadata(oggView);
    const auto oggDecoded = codec.decodePcm(oggView);
    assert(oggFormat.has_value());
    assert(oggFormat.value().sampleRateHz == oggSource.format.sampleRateHz);
    assert(oggFormat.value().totalSampleFrames == oggSource.samples.size());
    assert(oggMetadata.has_value());
    assert(oggDecoded.has_value());
    assert(oggDecoded.value().samples == oggSource.samples);
    const auto oggPath = temporaryPath("ogg");
    assert(codec.writeFile(oggPath, oggStream).has_value());
    const auto oggPathDecoded = codec.decodePcm(oggPath);
    const auto oggPathFormat = codec.readFormat(oggPath);
    const auto oggPathMetadata = codec.readMetadata(oggPath);
    assert(oggPathDecoded.has_value());
    assert(oggPathDecoded.value().samples == oggSource.samples);
    assert(oggPathFormat.has_value());
    assert(oggPathMetadata.has_value());
    FlacMetadata oggTags{};
    oggTags.title = "Ogg header packet";
    oggTags.seekPoints = {{0, 0, 0}, {16, 0, 0}};
    FlacEncodeOptions oggEncodeOptions{};
    oggEncodeOptions.threadCount = 2;
    oggEncodeOptions.blockSize = 16;
    oggEncodeOptions.container = FlacContainer::Ogg;
    auto oggEncoded = codec.encodePcm(
        oggSource, &oggTags, oggEncodeOptions);
    assert(oggEncoded.has_value());
    assert(oggEncoded.value().size() >= 79);
    assert(std::memcmp(oggEncoded.value().data(), "OggS", 4) == 0);
    assert(oggEncoded.value()[5] == 0x02);
    assert(oggEncoded.value()[26] == 1);
    assert(oggEncoded.value()[27] == 51);
    FlacEncodeOptions serialOggOptions = oggEncodeOptions;
    serialOggOptions.threadCount = 1;
    const auto serialOggEncoded = codec.encodePcm(
        oggSource, &oggTags, serialOggOptions);
    assert(serialOggEncoded.has_value());
    assert(serialOggEncoded.value() == oggEncoded.value());
    const auto oggEncodedMetadata = codec.readMetadata(
        std::span<const uint8_t>(oggEncoded.value()));
    const auto oggEncodedDecoded = codec.decodePcm(
        std::span<const uint8_t>(oggEncoded.value()));
    assert(oggEncodedMetadata.has_value());
    assert(oggEncodedMetadata.value().title == oggTags.title);
    assert(oggEncodedMetadata.value().seekPoints.size() == 2);
    assert(oggEncodedDecoded.has_value());
    assert(oggEncodedDecoded.value().samples == oggSource.samples);
    if (!oggFixturePathSetting.empty()) {
        const std::filesystem::path oggFixturePath(oggFixturePathSetting);
        const auto writtenOgg = codec.writeFile(oggFixturePath, oggEncoded.value());
        if (!writtenOgg) {
            std::cerr << "Could not write Ogg-FLAC fixture: "
                      << writtenOgg.error().message << '\n';
            return 1;
        }
        std::filesystem::path pcmFixturePath = oggFixturePath;
        pcmFixturePath += ".s16le";
        std::ofstream pcmOutput(pcmFixturePath, std::ios::binary | std::ios::trunc);
        if (!pcmOutput) {
            std::cerr << "Could not write Ogg-FLAC PCM reference\n";
            return 1;
        }
        for (int32_t sample : oggSource.samples) {
            const uint16_t value = static_cast<uint16_t>(sample);
            const char bytes[2] = {
                static_cast<char>(value), static_cast<char>(value >> 8)
            };
            pcmOutput.write(bytes, sizeof(bytes));
        }
        if (!pcmOutput) {
            std::cerr << "Failed writing Ogg-FLAC PCM reference\n";
            return 1;
        }
    }
    FlacMetadata oggCommentsOnly = oggTags;
    oggCommentsOnly.seekPoints.clear();
    auto oggNativeWithComments = codec.encodePcm(oggSource, &oggCommentsOnly);
    assert(oggNativeWithComments.has_value());
    size_t commentedAudioOffset = 0;
    assert(readFirstFrameHeader(oggNativeWithComments.value(), commentedAudioOffset));
    const size_t commentPacketLength =
        4 + (static_cast<size_t>(oggNativeWithComments.value()[43]) << 16)
        + (static_cast<size_t>(oggNativeWithComments.value()[44]) << 8)
        + oggNativeWithComments.value()[45];
    assert(commentPacketLength + 42 == commentedAudioOffset);
    std::vector<uint8_t> commentedIdentification{
        0x7F, 'F', 'L', 'A', 'C', 1, 0, 0, 1,
        'f', 'L', 'a', 'C'
    };
    commentedIdentification.insert(
        commentedIdentification.end(), oggNativeWithComments.value().begin() + 4,
        oggNativeWithComments.value().begin() + 42);
    std::vector<uint8_t> oggWithComment = makeOggPage(
        0x12345678, 0, 0x02, 0, commentedIdentification);
    const std::vector<uint8_t> commentPacket(
        oggNativeWithComments.value().begin() + 42,
        oggNativeWithComments.value().begin()
            + static_cast<std::ptrdiff_t>(commentedAudioOffset));
    const std::vector<uint8_t> commentedAudioPacket(
        oggNativeWithComments.value().begin()
            + static_cast<std::ptrdiff_t>(commentedAudioOffset),
        oggNativeWithComments.value().end());
    const std::vector<uint8_t> headersAndAudioPage = makeOggPage(
        0x12345678, 1, 0x04, oggSource.samples.size() - 1,
        std::vector<std::vector<uint8_t>>{commentPacket, commentedAudioPacket});
    std::vector<uint8_t> invalidSharedHeaderAudio = makeOggPage(
        0x12345678, 0, 0x02, 0, commentedIdentification);
    invalidSharedHeaderAudio.insert(
        invalidSharedHeaderAudio.end(),
        headersAndAudioPage.begin(), headersAndAudioPage.end());
    assert(!codec.readMetadata(invalidSharedHeaderAudio).has_value());
    const std::vector<uint8_t> metadataOnlyPage = makeOggPage(
        0x12345678, 1, 0, 0, commentPacket);
    const std::vector<uint8_t> audioOnlyPage = makeOggPage(
        0x12345678, 2, 0x04, oggSource.samples.size() - 1,
        commentedAudioPacket);
    oggWithComment.insert(
        oggWithComment.end(), metadataOnlyPage.begin(), metadataOnlyPage.end());
    oggWithComment.insert(
        oggWithComment.end(), audioOnlyPage.begin(), audioOnlyPage.end());
    const auto oggCommentMetadata = codec.readMetadata(
        std::span<const uint8_t>(oggWithComment));
    const auto oggCommentDecoded = codec.decodePcm(
        std::span<const uint8_t>(oggWithComment));
    assert(oggCommentMetadata.has_value());
    assert(oggCommentMetadata.value().title == oggTags.title);
    assert(oggCommentDecoded.has_value());
    assert(oggCommentDecoded.value().samples == oggSource.samples);
    std::vector<uint8_t> corruptOgg = oggStream;
    corruptOgg.back() ^= 1;
    assert(!codec.decodePcm(corruptOgg).has_value());
    assert(!codec.readMetadata(corruptOgg).has_value());
    const std::vector<uint8_t> sequenceGapPage = makeOggPage(
        0x12345678, 2, 0x04, oggSource.samples.size() - 1, oggAudioPacket);
    std::vector<uint8_t> sequenceGapOgg = makeOggPage(
        0x12345678, 0, 0x02, 0, oggIdentification);
    sequenceGapOgg.insert(
        sequenceGapOgg.end(), sequenceGapPage.begin(), sequenceGapPage.end());
    assert(!codec.readFormat(sequenceGapOgg).has_value());
    FlacPcmAudio splitSource{};
    splitSource.format.sampleRateHz = 48000;
    splitSource.format.channelCount = 1;
    splitSource.format.bitDepth = 16;
    splitSource.samples.resize(1024);
    std::mt19937 oggRandom(0x0A661A5U);
    std::uniform_int_distribution<int32_t> oggSample(-32768, 32767);
    for (int32_t& sample : splitSource.samples) sample = oggSample(oggRandom);
    FlacEncodeOptions splitOptions{};
    splitOptions.threadCount = 1;
    splitOptions.blockSize = static_cast<uint32_t>(splitSource.samples.size());
    auto splitNative = codec.encodePcm(splitSource, nullptr, splitOptions);
    assert(splitNative.has_value());
    size_t splitFrameOffset = 0;
    assert(readFirstFrameHeader(splitNative.value(), splitFrameOffset));
    std::vector<uint8_t> splitIdentification{
        0x7F, 'F', 'L', 'A', 'C', 1, 0, 0, 0,
        'f', 'L', 'a', 'C'
    };
    splitIdentification.insert(
        splitIdentification.end(), splitNative.value().begin() + 4,
        splitNative.value().begin() + static_cast<std::ptrdiff_t>(splitFrameOffset));
    const std::vector<uint8_t> splitAudioPacket(
        splitNative.value().begin() + static_cast<std::ptrdiff_t>(splitFrameOffset),
        splitNative.value().end());
    const size_t splitOffset = (splitAudioPacket.size() / 510) * 255;
    assert(splitOffset != 0 && splitOffset < splitAudioPacket.size());
    const std::vector<uint8_t> firstAudioFragment(
        splitAudioPacket.begin(),
        splitAudioPacket.begin() + static_cast<std::ptrdiff_t>(splitOffset));
    const std::vector<uint8_t> finalAudioFragment(
        splitAudioPacket.begin() + static_cast<std::ptrdiff_t>(splitOffset),
        splitAudioPacket.end());
    std::vector<uint8_t> splitOgg = makeOggPage(
        0x87654321, 0, 0x02, 0, splitIdentification);
    const std::vector<uint8_t> partialAudioPage = makeOggPage(
        0x87654321, 1, 0, std::numeric_limits<uint64_t>::max(),
        std::vector<std::vector<uint8_t>>{firstAudioFragment}, true);
    const std::vector<uint8_t> continuedAudioPage = makeOggPage(
        0x87654321, 2, 0x05, splitSource.samples.size() - 1,
        finalAudioFragment);
    splitOgg.insert(
        splitOgg.end(), partialAudioPage.begin(), partialAudioPage.end());
    splitOgg.insert(
        splitOgg.end(), continuedAudioPage.begin(), continuedAudioPage.end());
    const auto splitDecoded = codec.decodePcm(std::span<const uint8_t>(splitOgg));
    assert(splitDecoded.has_value());
    assert(splitDecoded.value().samples == splitSource.samples);
    const std::vector<uint8_t> missingContinuationFlag = makeOggPage(
        0x87654321, 2, 0x04, splitSource.samples.size() - 1,
        finalAudioFragment);
    std::vector<uint8_t> malformedContinuation = makeOggPage(
        0x87654321, 0, 0x02, 0, splitIdentification);
    malformedContinuation.insert(
        malformedContinuation.end(), partialAudioPage.begin(),
        partialAudioPage.end());
    malformedContinuation.insert(
        malformedContinuation.end(), missingContinuationFlag.begin(),
        missingContinuationFlag.end());
    assert(!codec.readFormat(malformedContinuation).has_value());
    FlacPcmAudio pageSplitSource{};
    pageSplitSource.format.sampleRateHz = 48000;
    pageSplitSource.format.channelCount = 1;
    pageSplitSource.format.bitDepth = 16;
    pageSplitSource.samples.resize(kFlacMaximumBlockSize);
    std::uniform_int_distribution<int32_t> pageSplitSample(-32768, 32767);
    for (int32_t& sample : pageSplitSource.samples) {
        sample = pageSplitSample(oggRandom);
    }
    FlacEncodeOptions pageSplitOptions{};
    pageSplitOptions.threadCount = 1;
    pageSplitOptions.blockSize = kFlacMaximumBlockSize;
    pageSplitOptions.container = FlacContainer::Ogg;
    auto pageSplitOgg = codec.encodePcm(
        pageSplitSource, nullptr, pageSplitOptions);
    assert(pageSplitOgg.has_value());
    size_t pageSplitOffset = 0;
    size_t pageSplitPageCount = 0;
    while (pageSplitOffset < pageSplitOgg.value().size()) {
        assert(pageSplitOgg.value().size() - pageSplitOffset >= 27);
        const size_t segmentCount = pageSplitOgg.value()[pageSplitOffset + 26];
        assert(pageSplitOgg.value().size() - pageSplitOffset >= 27 + segmentCount);
        size_t bodySize = 0;
        for (size_t segment = 0; segment < segmentCount; ++segment) {
            bodySize += pageSplitOgg.value()[pageSplitOffset + 27 + segment];
        }
        const size_t pageSize = 27 + segmentCount + bodySize;
        assert(pageSize <= pageSplitOgg.value().size() - pageSplitOffset);
        pageSplitOffset += pageSize;
        ++pageSplitPageCount;
    }
    assert(pageSplitPageCount >= 3);
    auto pageSplitDecoded = codec.decodePcm(
        std::span<const uint8_t>(pageSplitOgg.value()));
    assert(pageSplitDecoded.has_value());
    assert(pageSplitDecoded.value().samples == pageSplitSource.samples);
    auto pageSplitMetadataRead = codec.readMetadata(
        std::span<const uint8_t>(pageSplitOgg.value()));
    assert(pageSplitMetadataRead.has_value());
    assert(
        pageSplitMetadataRead.value().vorbisVendor
        == "audio-io FLAC");
    if (!oggSplitFixturePathSetting.empty()) {
        const std::filesystem::path fixturePath(oggSplitFixturePathSetting);
        const auto writtenOgg = codec.writeFile(fixturePath, pageSplitOgg.value());
        if (!writtenOgg) {
            std::cerr << "Could not write split-page Ogg-FLAC fixture: "
                      << writtenOgg.error().message << '\n';
            return 1;
        }
        std::filesystem::path pcmFixturePath = fixturePath;
        pcmFixturePath += ".s16le";
        std::ofstream pcmOutput(pcmFixturePath, std::ios::binary | std::ios::trunc);
        if (!pcmOutput) {
            std::cerr << "Could not write split-page Ogg-FLAC PCM reference\n";
            return 1;
        }
        for (int32_t sample : pageSplitSource.samples) {
            const uint16_t value = static_cast<uint16_t>(sample);
            const char bytes[2] = {
                static_cast<char>(value), static_cast<char>(value >> 8)
            };
            pcmOutput.write(bytes, sizeof(bytes));
        }
        if (!pcmOutput) {
            std::cerr << "Failed writing split-page Ogg-FLAC PCM reference\n";
            return 1;
        }
    }
    size_t firstFrameOffset = 0;
    assert(readFirstFrameHeader(encoded.value(), firstFrameOffset));
    assert((encoded.value()[firstFrameOffset + 2] & 0x0F) == 9);
    assert(((encoded.value()[firstFrameOffset + 3] >> 1) & 0x07) == 4);
    auto invalidTextTags = tags;
    invalidTextTags.title = "\xC0\xAF";
    assert(!codec.encode(source, 16, &invalidTextTags).has_value());
    auto invalidUnknownBlock = tags;
    invalidUnknownBlock.opaqueBlocks.push_back({127, {1}});
    assert(!codec.encode(source, 16, &invalidUnknownBlock).has_value());
    auto invalidComment = tags;
    invalidComment.additionalComments.push_back({"BAD=KEY", "value"});
    assert(!codec.encode(source, 16, &invalidComment).has_value());
    auto invalidApplicationBlock = tags;
    invalidApplicationBlock.opaqueBlocks.push_back({2, {1, 2, 3}});
    assert(!codec.encode(source, 16, &invalidApplicationBlock).has_value());
    auto invalidPaddingBlock = tags;
    invalidPaddingBlock.opaqueBlocks[0].data[0] = 1;
    assert(!codec.encode(source, 16, &invalidPaddingBlock).has_value());
    auto invalidCueSheetBlock = tags;
    invalidCueSheetBlock.opaqueBlocks[2].data[137] = 1;
    assert(!codec.encode(source, 16, &invalidCueSheetBlock).has_value());
    auto excessiveVorbisComments = tags;
    excessiveVorbisComments.additionalComments.resize(
        65537, FlacVorbisComment{"X", ""});
    assert(!codec.encode(source, 16, &excessiveVorbisComments).has_value());
    auto excessiveUnknownBlocks = tags;
    excessiveUnknownBlocks.opaqueBlocks.resize(4097, FlacMetadataBlock{7, {}});
    assert(!codec.encode(source, 16, &excessiveUnknownBlocks).has_value());
    auto invalidPictureBlock = tags;
    invalidPictureBlock.pictureBlocks.push_back({6, {1, 2, 3}});
    assert(!codec.encode(source, 16, &invalidPictureBlock).has_value());
    auto invalidSamples = source;
    invalidSamples.samples[0] = std::numeric_limits<float>::quiet_NaN();
    assert(!codec.encode(invalidSamples, 16).has_value());
    auto invalidChannels = source;
    invalidChannels.format.channelCount = 0;
    assert(!codec.encode(invalidChannels, 16).has_value());
    auto unalignedSamples = source;
    unalignedSamples.samples.pop_back();
    assert(!codec.encode(unalignedSamples, 16).has_value());
    FlacPcmAudio invalidPcm{};
    invalidPcm.format.sampleRateHz = 44100;
    invalidPcm.format.channelCount = 1;
    invalidPcm.format.bitDepth = 4;
    invalidPcm.samples = {8};
    assert(!codec.encodePcm(invalidPcm).has_value());

    FlacPcmAudio constantPcm{};
    constantPcm.format.sampleRateHz = 44100;
    constantPcm.format.channelCount = 1;
    constantPcm.format.bitDepth = 16;
    constantPcm.format.totalSampleFrames = 512;
    constantPcm.samples.resize(512, 0);
    auto encodedConstant = codec.encodePcm(constantPcm);
    assert(encodedConstant.has_value());
    auto invalidWastedBits = encodedConstant.value();
    size_t constantFrameOffset = 0;
    assert(readFirstFrameHeader(invalidWastedBits, constantFrameOffset));
    assert(invalidWastedBits.size() >= constantFrameOffset + 11);
    invalidWastedBits[constantFrameOffset + 8] = 1;
    invalidWastedBits.insert(
        invalidWastedBits.begin()
            + static_cast<std::ptrdiff_t>(constantFrameOffset + 9),
        {0, 1});
    const uint16_t invalidWastedFrameCrc = testCrc16(
        invalidWastedBits.data() + constantFrameOffset,
        invalidWastedBits.size() - constantFrameOffset - 2);
    invalidWastedBits[invalidWastedBits.size() - 2] =
        static_cast<uint8_t>(invalidWastedFrameCrc >> 8);
    invalidWastedBits.back() = static_cast<uint8_t>(invalidWastedFrameCrc);
    const auto invalidWastedBitsPath = temporaryPath("invalid-wasted-bits");
    assert(codec.writeFile(invalidWastedBitsPath, invalidWastedBits).has_value());
    const auto invalidWastedBitsDecoded = codec.decodePcm(invalidWastedBitsPath);
    assert(!invalidWastedBitsDecoded.has_value());
    assert(invalidWastedBitsDecoded.error().message == "Invalid FLAC wasted-bits count");
    std::filesystem::remove(invalidWastedBitsPath);

    FlacPcmAudio stereoBoundary{};
    stereoBoundary.format.sampleRateHz = 48000;
    stereoBoundary.format.channelCount = 2;
    stereoBoundary.format.bitDepth = 16;
    stereoBoundary.format.totalSampleFrames = 16;
    stereoBoundary.samples.reserve(32);
    for (size_t frame = 0; frame < 16; ++frame) {
        stereoBoundary.samples.push_back(32767);
        stereoBoundary.samples.push_back(-32768);
    }
    auto encodedStereoBoundary = codec.encodePcm(stereoBoundary);
    assert(encodedStereoBoundary.has_value());
    auto invalidStereoOutput = encodedStereoBoundary.value();
    size_t stereoFrameOffset = 0;
    assert(readFirstFrameHeader(invalidStereoOutput, stereoFrameOffset));
    assert(invalidStereoOutput.size() - stereoFrameOffset == 16);
    assert((invalidStereoOutput[stereoFrameOffset + 3] >> 4) == 1);
    invalidStereoOutput[stereoFrameOffset + 3] = static_cast<uint8_t>(
        (invalidStereoOutput[stereoFrameOffset + 3] & 0x0F) | (8 << 4));
    invalidStereoOutput[stereoFrameOffset + 7] = testCrc8(
        invalidStereoOutput.data() + stereoFrameOffset, 7);
    const uint16_t stereoFrameCrc = testCrc16(
        invalidStereoOutput.data() + stereoFrameOffset, 14);
    invalidStereoOutput[stereoFrameOffset + 14] =
        static_cast<uint8_t>(stereoFrameCrc >> 8);
    invalidStereoOutput[stereoFrameOffset + 15] =
        static_cast<uint8_t>(stereoFrameCrc);
    std::fill(invalidStereoOutput.begin() + 26,
              invalidStereoOutput.begin() + 42, uint8_t{0});
    const auto invalidStereoPath = temporaryPath("out-of-range-stereo");
    assert(codec.writeFile(invalidStereoPath, invalidStereoOutput).has_value());
    assert(!codec.decodePcm(invalidStereoPath).has_value());

    FlacPcmAudio overflowLpcSource{};
    overflowLpcSource.format.sampleRateHz = 44100;
    overflowLpcSource.format.channelCount = 1;
    overflowLpcSource.format.bitDepth = 16;
    overflowLpcSource.format.totalSampleFrames = 16;
    overflowLpcSource.samples.assign(16, 0);
    auto overflowLpcBase = codec.encodePcm(overflowLpcSource);
    assert(overflowLpcBase.has_value());
    size_t overflowLpcFrameOffset = 0;
    assert(readFirstFrameHeader(overflowLpcBase.value(), overflowLpcFrameOffset));
    const uint8_t overflowLpcBlockCode =
        overflowLpcBase.value()[overflowLpcFrameOffset + 2] >> 4;
    assert(overflowLpcBlockCode == 6 || overflowLpcBlockCode == 7);
    const size_t overflowLpcHeaderCrcOffset =
        overflowLpcBlockCode == 7 ? 7 : 6;
    std::vector<uint8_t> overflowLpcStream(
        overflowLpcBase.value().begin(),
        overflowLpcBase.value().begin()
            + static_cast<std::ptrdiff_t>(
                overflowLpcFrameOffset + overflowLpcHeaderCrcOffset + 1));
    TestBitWriter maliciousLpcSubframe;
    maliciousLpcSubframe.write(32 << 1, 8);
    maliciousLpcSubframe.write(1, 16);
    maliciousLpcSubframe.write(14, 4);
    maliciousLpcSubframe.write(0, 5);
    maliciousLpcSubframe.write(0x3FFF, 15);
    maliciousLpcSubframe.write(0, 2);
    maliciousLpcSubframe.write(0, 4);
    maliciousLpcSubframe.write(15, 4);
    maliciousLpcSubframe.write(0, 5);
    overflowLpcStream.insert(
        overflowLpcStream.end(), maliciousLpcSubframe.bytes().begin(),
        maliciousLpcSubframe.bytes().end());
    const uint16_t overflowLpcCrc = testCrc16(
        overflowLpcStream.data() + overflowLpcFrameOffset,
        overflowLpcStream.size() - overflowLpcFrameOffset);
    overflowLpcStream.push_back(static_cast<uint8_t>(overflowLpcCrc >> 8));
    overflowLpcStream.push_back(static_cast<uint8_t>(overflowLpcCrc));
    const auto overflowLpcPath = temporaryPath("out-of-range-lpc-prediction");
    assert(codec.writeFile(overflowLpcPath, overflowLpcStream).has_value());
    assert(!codec.decodePcm(overflowLpcPath).has_value());
    std::filesystem::remove(overflowLpcPath);

    FlacPcmAudio legacyVariableSource{};
    legacyVariableSource.format.sampleRateHz = 44100;
    legacyVariableSource.format.channelCount = 1;
    legacyVariableSource.format.bitDepth = 16;
    legacyVariableSource.format.totalSampleFrames = 33;
    legacyVariableSource.samples.assign(33, 0);
    auto legacyVariableBase = codec.encodePcm(legacyVariableSource);
    assert(legacyVariableBase.has_value());
    auto makeVariableBlockStream = [&](uint8_t blockingStrategy) {
        std::vector<uint8_t> stream(
            legacyVariableBase.value().begin(),
            legacyVariableBase.value().begin() + 42);
        stream[8] = 0;
        stream[9] = 16;
        stream[10] = 0;
        stream[11] = 17;
        std::fill(stream.begin() + 26, stream.begin() + 42, uint8_t{0});
        auto appendVariableFrame =
            [&stream, blockingStrategy](uint8_t blockSize, uint8_t sampleNumber) {
                TestBitWriter header;
                header.write(0x3FFE, 14);
                header.write(0, 1);
                header.write(blockingStrategy, 1);
                header.write(6, 4);
                header.write(9, 4);
                header.write(0, 4);
                header.write(4, 3);
                header.write(0, 1);
                header.write(sampleNumber, 8);
                header.write(static_cast<uint64_t>(blockSize - 1), 8);
                std::vector<uint8_t> frame = header.bytes();
                frame.push_back(testCrc8(frame.data(), frame.size()));
                TestBitWriter subframe;
                subframe.write(0, 8);
                subframe.write(0, 16);
                frame.insert(
                    frame.end(), subframe.bytes().begin(), subframe.bytes().end());
                const uint16_t frameCrc = testCrc16(frame.data(), frame.size());
                frame.push_back(static_cast<uint8_t>(frameCrc >> 8));
                frame.push_back(static_cast<uint8_t>(frameCrc));
                stream.insert(stream.end(), frame.begin(), frame.end());
            };
        appendVariableFrame(16, 0);
        appendVariableFrame(17, 16);
        return stream;
    };
    for (const uint8_t blockingStrategy : {uint8_t{0}, uint8_t{1}}) {
        const auto variablePath = temporaryPath(
            blockingStrategy == 0 ? "legacy-variable-blocking"
                                  : "variable-blocking");
        const auto variableStream = makeVariableBlockStream(blockingStrategy);
        assert(codec.writeFile(variablePath, variableStream).has_value());
        const auto decodedVariable = codec.decodePcm(variablePath);
        assert(decodedVariable.has_value());
        assert(decodedVariable.value().samples == legacyVariableSource.samples);
        std::filesystem::remove(variablePath);
    }

    FlacPcmAudio smallBlocks{};
    smallBlocks.format.sampleRateHz = 44100;
    smallBlocks.format.channelCount = 1;
    smallBlocks.format.bitDepth = 16;
    smallBlocks.format.totalSampleFrames = 33;
    smallBlocks.samples.assign(33, 0);
    FlacEncodeOptions smallBlockOptions{};
    smallBlockOptions.threadCount = 1;
    smallBlockOptions.blockSize = 16;
    const auto smallBlockEncoding =
        codec.encodePcm(smallBlocks, nullptr, smallBlockOptions);
    assert(smallBlockEncoding.has_value());
    const auto smallBlockPath = temporaryPath("small-encode-blocks");
    assert(codec.writeFile(smallBlockPath, smallBlockEncoding.value()).has_value());
    const auto smallBlockFormat = codec.readFormat(smallBlockPath);
    const auto smallBlockDecoded = codec.decodePcm(smallBlockPath);
    assert(smallBlockFormat.has_value());
    assert(smallBlockFormat.value().totalSampleFrames == 33);
    assert(smallBlockDecoded.has_value());
    assert(smallBlockDecoded.value().samples == smallBlocks.samples);
    std::filesystem::remove(smallBlockPath);

    FlacPcmAudio maximumBlockPcm{};
    maximumBlockPcm.format.sampleRateHz = 48000;
    maximumBlockPcm.format.channelCount = 1;
    maximumBlockPcm.format.bitDepth = 16;
    maximumBlockPcm.format.totalSampleFrames = 65536;
    maximumBlockPcm.samples.resize(65536);
    for (size_t frame = 0; frame < maximumBlockPcm.samples.size(); ++frame) {
        maximumBlockPcm.samples[frame] =
            static_cast<int32_t>(frame % 101) - 50;
    }
    FlacMetadata maximumBlockMetadata;
    maximumBlockMetadata.seekPoints = {{0, 0, 0}, {65535, 0, 0}};
    FlacEncodeOptions maximumBlockOptions{};
    maximumBlockOptions.threadCount = 1;
    maximumBlockOptions.blockSize = kFlacMaximumBlockSize;
    const auto maximumBlockEncoding = codec.encodePcm(
        maximumBlockPcm, &maximumBlockMetadata, maximumBlockOptions);
    assert(maximumBlockEncoding.has_value());
    const bool preserveMaximumBlockFixture =
        !pcmFixtureDirectorySetting.empty();
    const auto maximumBlockPath = preserveMaximumBlockFixture
        ? std::filesystem::path(pcmFixtureDirectorySetting)
            / "block-size-65535.flac"
        : temporaryPath("maximum-encode-block");
    assert(codec.writeFile(maximumBlockPath, maximumBlockEncoding.value()).has_value());
    const auto maximumBlockFormat = codec.readFormat(maximumBlockPath);
    const auto maximumBlockMetadataRead = codec.readMetadata(maximumBlockPath);
    const auto maximumBlockDecoded = codec.decodePcm(maximumBlockPath);
    assert(maximumBlockFormat.has_value());
    assert(maximumBlockFormat.value().totalSampleFrames == 65536);
    assert(maximumBlockMetadataRead.has_value());
    assert(maximumBlockMetadataRead.value().seekPoints.size() == 2);
    assert(maximumBlockMetadataRead.value().seekPoints[0].frameSamples == 65535);
    assert(maximumBlockMetadataRead.value().seekPoints[1].sampleNumber == 65535);
    assert(maximumBlockMetadataRead.value().seekPoints[1].frameSamples == 1);
    assert(maximumBlockDecoded.has_value());
    assert(maximumBlockDecoded.value().samples == maximumBlockPcm.samples);
    if (preserveMaximumBlockFixture) {
        std::ofstream sourceFile(
            std::filesystem::path(pcmFixtureDirectorySetting)
                / "block-size-65535.s32le",
            std::ios::binary | std::ios::trunc);
        assert(sourceFile.good());
        for (int32_t sample : maximumBlockPcm.samples) {
            const uint32_t bits = static_cast<uint32_t>(sample) << 16;
            const std::array<uint8_t, 4> bytes{
                static_cast<uint8_t>(bits), static_cast<uint8_t>(bits >> 8),
                static_cast<uint8_t>(bits >> 16), static_cast<uint8_t>(bits >> 24)
            };
            sourceFile.write(
                reinterpret_cast<const char*>(bytes.data()), bytes.size());
        }
        assert(sourceFile.good());
    } else {
        std::filesystem::remove(maximumBlockPath);
    }

    FlacPcmAudio parallelPcm{};
    parallelPcm.format.sampleRateHz = 48000;
    parallelPcm.format.channelCount = 1;
    parallelPcm.format.bitDepth = 16;
    parallelPcm.format.totalSampleFrames = 16 * 4608;
    parallelPcm.samples.reserve(
        static_cast<size_t>(parallelPcm.format.totalSampleFrames));
    for (uint64_t frame = 0; frame < parallelPcm.format.totalSampleFrames; ++frame) {
        parallelPcm.samples.push_back(static_cast<int32_t>(
            std::round(24000.0 * std::sin(static_cast<double>(frame) * 0.037))));
    }
    const auto serialEncoding = codec.encodePcm(
        parallelPcm, nullptr, FlacEncodeOptions{1});
    const auto parallelEncoding = codec.encodePcm(
        parallelPcm, nullptr, FlacEncodeOptions{4});
    const auto automaticEncoding = codec.encodePcm(parallelPcm);
    assert(serialEncoding.has_value());
    assert(parallelEncoding.has_value());
    assert(automaticEncoding.has_value());
    assert(serialEncoding.value() == parallelEncoding.value());
    assert(serialEncoding.value() == automaticEncoding.value());
    const auto parallelPath = temporaryPath("parallel-encode");
    assert(codec.writeFile(parallelPath, parallelEncoding.value()).has_value());
    const auto parallelDecoded = codec.decodePcm(parallelPath);
    assert(parallelDecoded.has_value());
    assert(parallelDecoded.value().samples == parallelPcm.samples);
    assert(!codec.encodePcm(parallelPcm, nullptr, FlacEncodeOptions{33}).has_value());
    FlacEncodeOptions invalidBlockSizeOptions{};
    invalidBlockSizeOptions.blockSize = 15;
    assert(!codec.encodePcm(
        parallelPcm, nullptr, invalidBlockSizeOptions).has_value());
    invalidBlockSizeOptions.blockSize = 65536;
    assert(!codec.encodePcm(
        parallelPcm, nullptr, invalidBlockSizeOptions).has_value());

    const auto path = argc > 1 ? std::filesystem::path(argv[1])
        : temporaryPath("roundtrip-16");
    auto written = codec.writeFile(path, encoded.value());
    assert(written.has_value());

    auto format = codec.readFormat(path);
    assert(format.has_value());
    assert(format.value().sampleRateHz == 44100);
    assert(format.value().channelCount == 2);
    assert(format.value().totalSampleFrames == 5000);
    assert(format.value().bitDepth == 16);

    auto readTags = codec.readMetadata(path);
    assert(readTags.has_value());
    assert(readTags.value().title == tags.title);
    assert(readTags.value().artist == tags.artist);
    assert(readTags.value().year == tags.year);
    assert(readTags.value().trackNumber == tags.trackNumber);
    assert(readTags.value().coverArtData == tags.coverArtData);
    assert(readTags.value().coverArtMimeType == tags.coverArtMimeType);
    assert(readTags.value().pictureBlocks.size() == 1);
    assert(readTags.value().pictureBlocks[0].type == 6);
    assert(readTags.value().vorbisVendor == tags.vorbisVendor);
    assert(readTags.value().additionalComments.size() == tags.additionalComments.size());
    for (size_t i = 0; i < tags.additionalComments.size(); ++i) {
        assert(readTags.value().additionalComments[i].name
               == tags.additionalComments[i].name);
        assert(readTags.value().additionalComments[i].value
               == tags.additionalComments[i].value);
    }
    assert(readTags.value().opaqueBlocks.size() == tags.opaqueBlocks.size());
    for (size_t i = 0; i < tags.opaqueBlocks.size(); ++i) {
        assert(readTags.value().opaqueBlocks[i].type == tags.opaqueBlocks[i].type);
        assert(readTags.value().opaqueBlocks[i].data == tags.opaqueBlocks[i].data);
    }
    auto malformedApplication = encoded.value();
    size_t metadataOffset = 4;
    bool foundApplication = false;
    while (metadataOffset + 4 <= firstFrameOffset) {
        const uint8_t type = malformedApplication[metadataOffset] & 0x7F;
        const uint32_t length =
            (static_cast<uint32_t>(malformedApplication[metadataOffset + 1]) << 16)
            | (static_cast<uint32_t>(malformedApplication[metadataOffset + 2]) << 8)
            | malformedApplication[metadataOffset + 3];
        assert(length <= firstFrameOffset - metadataOffset - 4);
        if (type == 2) {
            malformedApplication[metadataOffset + 1] = 0;
            malformedApplication[metadataOffset + 2] = 0;
            malformedApplication[metadataOffset + 3] = 3;
            foundApplication = true;
            break;
        }
        metadataOffset += 4 + length;
    }
    assert(foundApplication);
    const auto malformedApplicationPath = temporaryPath("malformed-application");
    assert(codec.writeFile(malformedApplicationPath, malformedApplication).has_value());
    assert(!codec.readMetadata(malformedApplicationPath).has_value());
    std::filesystem::remove(malformedApplicationPath);
    auto malformedPadding = encoded.value();
    metadataOffset = 4;
    bool foundPadding = false;
    while (metadataOffset + 4 <= firstFrameOffset) {
        const uint8_t type = malformedPadding[metadataOffset] & 0x7F;
        const uint32_t length =
            (static_cast<uint32_t>(malformedPadding[metadataOffset + 1]) << 16)
            | (static_cast<uint32_t>(malformedPadding[metadataOffset + 2]) << 8)
            | malformedPadding[metadataOffset + 3];
        assert(length <= firstFrameOffset - metadataOffset - 4);
        if (type == 1) {
            assert(length > 0);
            malformedPadding[metadataOffset + 4] = 1;
            foundPadding = true;
            break;
        }
        metadataOffset += 4 + length;
    }
    assert(foundPadding);
    const auto malformedPaddingPath = temporaryPath("malformed-padding");
    assert(codec.writeFile(malformedPaddingPath, malformedPadding).has_value());
    assert(!codec.readMetadata(malformedPaddingPath).has_value());
    std::filesystem::remove(malformedPaddingPath);
    auto malformedCueSheet = encoded.value();
    metadataOffset = 4;
    bool foundCueSheet = false;
    while (metadataOffset + 4 <= firstFrameOffset) {
        const uint8_t type = malformedCueSheet[metadataOffset] & 0x7F;
        const uint32_t length =
            (static_cast<uint32_t>(malformedCueSheet[metadataOffset + 1]) << 16)
            | (static_cast<uint32_t>(malformedCueSheet[metadataOffset + 2]) << 8)
            | malformedCueSheet[metadataOffset + 3];
        assert(length <= firstFrameOffset - metadataOffset - 4);
        if (type == 5) {
            assert(length >= 396);
            malformedCueSheet[metadataOffset + 4 + 137] = 1;
            foundCueSheet = true;
            break;
        }
        metadataOffset += 4 + length;
    }
    assert(foundCueSheet);
    const auto malformedCueSheetPath = temporaryPath("malformed-cuesheet");
    assert(codec.writeFile(malformedCueSheetPath, malformedCueSheet).has_value());
    assert(!codec.readMetadata(malformedCueSheetPath).has_value());
    std::filesystem::remove(malformedCueSheetPath);

    std::vector<uint8_t> excessiveMetadataBlocks(
        encoded.value().begin(), encoded.value().begin() + 42);
    for (size_t i = 0; i < 4097; ++i) {
        excessiveMetadataBlocks.push_back(static_cast<uint8_t>(
            7 | (i == 4096 ? 0x80 : 0)));
        excessiveMetadataBlocks.insert(excessiveMetadataBlocks.end(), 3, 0);
    }
    const auto excessiveMetadataPath = temporaryPath("excessive-metadata-blocks");
    assert(codec.writeFile(excessiveMetadataPath, excessiveMetadataBlocks).has_value());
    assert(!codec.readMetadata(excessiveMetadataPath).has_value());
    std::filesystem::remove(excessiveMetadataPath);

    constexpr uint32_t excessiveVorbisCommentCount = 65537;
    constexpr uint32_t shortCommentEntrySize = 6;
    const uint32_t vorbisCommentLength = 8
        + excessiveVorbisCommentCount * shortCommentEntrySize;
    std::vector<uint8_t> excessiveVorbisCommentFile(
        encoded.value().begin(), encoded.value().begin() + 42);
    excessiveVorbisCommentFile[4] &= 0x7F;
    excessiveVorbisCommentFile.push_back(0x84);
    excessiveVorbisCommentFile.push_back(
        static_cast<uint8_t>(vorbisCommentLength >> 16));
    excessiveVorbisCommentFile.push_back(
        static_cast<uint8_t>(vorbisCommentLength >> 8));
    excessiveVorbisCommentFile.push_back(
        static_cast<uint8_t>(vorbisCommentLength));
    auto appendLe32Test = [&excessiveVorbisCommentFile](uint32_t value) {
        excessiveVorbisCommentFile.push_back(static_cast<uint8_t>(value));
        excessiveVorbisCommentFile.push_back(static_cast<uint8_t>(value >> 8));
        excessiveVorbisCommentFile.push_back(static_cast<uint8_t>(value >> 16));
        excessiveVorbisCommentFile.push_back(static_cast<uint8_t>(value >> 24));
    };
    appendLe32Test(0);
    appendLe32Test(excessiveVorbisCommentCount);
    for (uint32_t i = 0; i < excessiveVorbisCommentCount; ++i) {
        appendLe32Test(2);
        excessiveVorbisCommentFile.push_back('X');
        excessiveVorbisCommentFile.push_back('=');
    }
    const auto excessiveVorbisCommentsPath =
        temporaryPath("excessive-vorbis-comments");
    assert(codec.writeFile(excessiveVorbisCommentsPath, excessiveVorbisCommentFile)
               .has_value());
    assert(!codec.readMetadata(excessiveVorbisCommentsPath).has_value());
    std::filesystem::remove(excessiveVorbisCommentsPath);

    auto reencodedMetadata = codec.encode(source, 16, &readTags.value());
    assert(reencodedMetadata.has_value());
    const auto reencodedMetadataPath = temporaryPath("metadata-roundtrip");
    assert(codec.writeFile(reencodedMetadataPath, reencodedMetadata.value()).has_value());
    auto rereadMetadata = codec.readMetadata(reencodedMetadataPath);
    assert(rereadMetadata.has_value());
    assert(rereadMetadata.value().pictureBlocks.size()
           == readTags.value().pictureBlocks.size());
    for (size_t i = 0; i < readTags.value().pictureBlocks.size(); ++i) {
        assert(rereadMetadata.value().pictureBlocks[i].type
               == readTags.value().pictureBlocks[i].type);
        assert(rereadMetadata.value().pictureBlocks[i].data
               == readTags.value().pictureBlocks[i].data);
    }
    assert(rereadMetadata.value().opaqueBlocks.size() == tags.opaqueBlocks.size());
    for (size_t i = 0; i < tags.opaqueBlocks.size(); ++i) {
        assert(rereadMetadata.value().opaqueBlocks[i].type == tags.opaqueBlocks[i].type);
        assert(rereadMetadata.value().opaqueBlocks[i].data == tags.opaqueBlocks[i].data);
    }
    assert(rereadMetadata.value().vorbisVendor == tags.vorbisVendor);
    assert(rereadMetadata.value().additionalComments.size()
           == tags.additionalComments.size());
    for (size_t i = 0; i < tags.additionalComments.size(); ++i) {
        assert(rereadMetadata.value().additionalComments[i].name
               == tags.additionalComments[i].name);
        assert(rereadMetadata.value().additionalComments[i].value
               == tags.additionalComments[i].value);
    }
    auto multiplePictures = readTags.value();
    auto invalidPictureType = multiplePictures;
    invalidPictureType.pictureBlocks.front().data[3] = 21;
    assert(!codec.encode(source, 16, &invalidPictureType).has_value());
    auto excessivePictures = multiplePictures;
    excessivePictures.pictureBlocks.resize(
        4097, multiplePictures.pictureBlocks.front());
    assert(!codec.encode(source, 16, &excessivePictures).has_value());
    auto duplicateIconPictures = multiplePictures;
    duplicateIconPictures.pictureBlocks.front().data[3] = 1;
    auto duplicateIcon = duplicateIconPictures.pictureBlocks.front();
    duplicateIconPictures.pictureBlocks.push_back(std::move(duplicateIcon));
    assert(!codec.encode(source, 16, &duplicateIconPictures).has_value());
    auto otherPicture = multiplePictures.pictureBlocks.front();
    otherPicture.data[3] = 4;
    multiplePictures.pictureBlocks.push_back(std::move(otherPicture));
    auto encodedMultiplePictures = codec.encode(source, 16, &multiplePictures);
    assert(encodedMultiplePictures.has_value());
    const auto multiplePicturesPath = temporaryPath("multiple-pictures");
    assert(codec.writeFile(multiplePicturesPath, encodedMultiplePictures.value()).has_value());
    auto rereadMultiplePictures = codec.readMetadata(multiplePicturesPath);
    assert(rereadMultiplePictures.has_value());
    assert(rereadMultiplePictures.value().pictureBlocks.size()
           == multiplePictures.pictureBlocks.size());
    for (size_t i = 0; i < multiplePictures.pictureBlocks.size(); ++i) {
        assert(rereadMultiplePictures.value().pictureBlocks[i].type
               == multiplePictures.pictureBlocks[i].type);
        assert(rereadMultiplePictures.value().pictureBlocks[i].data
               == multiplePictures.pictureBlocks[i].data);
    }
    std::filesystem::remove(multiplePicturesPath);
    FlacMetadata compactDiscCueSheet;
    compactDiscCueSheet.opaqueBlocks.push_back({5, makeTestCueSheet(true)});
    auto encodedCompactDiscCueSheet =
        codec.encode(source, 16, &compactDiscCueSheet);
    assert(encodedCompactDiscCueSheet.has_value());
    const auto compactDiscCueSheetPath = temporaryPath("compact-disc-cuesheet");
    assert(codec.writeFile(compactDiscCueSheetPath,
                           encodedCompactDiscCueSheet.value()).has_value());
    auto rereadCompactDiscCueSheet =
        codec.readMetadata(compactDiscCueSheetPath);
    assert(rereadCompactDiscCueSheet.has_value());
    assert(rereadCompactDiscCueSheet.value().opaqueBlocks.size() == 1);
    assert(rereadCompactDiscCueSheet.value().opaqueBlocks[0].data
           == compactDiscCueSheet.opaqueBlocks[0].data);
    std::filesystem::remove(compactDiscCueSheetPath);

    FlacMetadata seekMetadata;
    seekMetadata.seekPoints = {
        {0, 0, 4608},
        {100, 123, 32},
        {4999, 456, 1},
        {kFlacSeekPointPlaceholder, 0, 0},
    };
    auto encodedSeekTable = codec.encode(source, 16, &seekMetadata);
    assert(encodedSeekTable.has_value());
    const auto seekTablePath = temporaryPath("seek-table");
    assert(codec.writeFile(seekTablePath, encodedSeekTable.value()).has_value());
    auto rereadSeekMetadata = codec.readMetadata(seekTablePath);
    assert(rereadSeekMetadata.has_value());
    const auto& seekPoints = rereadSeekMetadata.value().seekPoints;
    assert(seekPoints.size() == 3);
    assert(seekPoints[0].sampleNumber == 0);
    assert(seekPoints[0].streamOffset == 0);
    assert(seekPoints[0].frameSamples == 4608);
    assert(seekPoints[1].sampleNumber == 4608);
    assert(seekPoints[1].streamOffset > 0);
    assert(seekPoints[1].frameSamples == 392);
    assert(seekPoints[2].sampleNumber == kFlacSeekPointPlaceholder);
    auto malformedSeekTable = encodedSeekTable.value();
    size_t seekFrameOffset = 0;
    assert(readFirstFrameHeader(malformedSeekTable, seekFrameOffset));
    metadataOffset = 4;
    bool foundSeekTableBlock = false;
    while (metadataOffset + 4 <= seekFrameOffset) {
        const uint8_t type = malformedSeekTable[metadataOffset] & 0x7F;
        const uint32_t length =
            (static_cast<uint32_t>(malformedSeekTable[metadataOffset + 1]) << 16)
            | (static_cast<uint32_t>(malformedSeekTable[metadataOffset + 2]) << 8)
            | malformedSeekTable[metadataOffset + 3];
        assert(length <= seekFrameOffset - metadataOffset - 4);
        if (type == 3) {
            assert(length >= 36);
            for (size_t byte = 0; byte < 8; ++byte) {
                malformedSeekTable[metadataOffset + 4 + byte] =
                    static_cast<uint8_t>(uint64_t{4608} >> (56 - byte * 8));
            }
            foundSeekTableBlock = true;
            break;
        }
        metadataOffset += 4 + length;
    }
    assert(foundSeekTableBlock);
    const auto malformedSeekTablePath = temporaryPath("malformed-seek-table");
    assert(codec.writeFile(malformedSeekTablePath, malformedSeekTable).has_value());
    assert(!codec.readMetadata(malformedSeekTablePath).has_value());
    std::filesystem::remove(malformedSeekTablePath);
    auto reencodedSeekTable = codec.encode(source, 16, &rereadSeekMetadata.value());
    assert(reencodedSeekTable.has_value());
    const auto reencodedSeekTablePath = temporaryPath("seek-table-roundtrip");
    assert(codec.writeFile(reencodedSeekTablePath,
                           reencodedSeekTable.value()).has_value());
    auto rereadReencodedSeekTable = codec.readMetadata(reencodedSeekTablePath);
    assert(rereadReencodedSeekTable.has_value());
    assert(rereadReencodedSeekTable.value().seekPoints.size() == seekPoints.size());
    for (size_t i = 0; i < seekPoints.size(); ++i) {
        assert(rereadReencodedSeekTable.value().seekPoints[i].sampleNumber
               == seekPoints[i].sampleNumber);
        assert(rereadReencodedSeekTable.value().seekPoints[i].streamOffset
               == seekPoints[i].streamOffset);
        assert(rereadReencodedSeekTable.value().seekPoints[i].frameSamples
               == seekPoints[i].frameSamples);
    }
    std::filesystem::remove(seekTablePath);
    std::filesystem::remove(reencodedSeekTablePath);
    auto invalidSeekOrder = seekMetadata;
    invalidSeekOrder.seekPoints = {{100, 0, 1}, {0, 0, 1}};
    assert(!codec.encode(source, 16, &invalidSeekOrder).has_value());
    auto invalidSeekPlaceholder = seekMetadata;
    invalidSeekPlaceholder.seekPoints = {
        {kFlacSeekPointPlaceholder, 0, 0}, {0, 0, 1}
    };
    assert(!codec.encode(source, 16, &invalidSeekPlaceholder).has_value());

    std::vector<int32_t> streamedSamples;
    uint64_t streamedFrames = 0;
    size_t streamedChunkCount = 0;
    const auto streamedFormat = codec.decodePcmFrames(
        path, [&](const FlacPcmAudio& chunk) -> Expected<bool, FlacError> {
            assert(chunk.format.sampleRateHz == 44100);
            assert(chunk.format.channelCount == 2);
            assert(chunk.format.bitDepth == 16);
            assert(chunk.format.totalSampleFrames == 5000);
            assert(!chunk.samples.empty());
            assert(chunk.samples.size() % 2 == 0);
            streamedFrames += chunk.samples.size() / 2;
            ++streamedChunkCount;
            streamedSamples.insert(
                streamedSamples.end(), chunk.samples.begin(), chunk.samples.end());
            return true;
        });
    assert(streamedFormat.has_value());
    assert(streamedFormat.value().totalSampleFrames == 5000);
    assert(streamedFrames == 5000);
    assert(streamedChunkCount == 2);
    auto pcmDecoded = codec.decodePcm(path);
    assert(pcmDecoded.has_value());
    assert(streamedSamples == pcmDecoded.value().samples);
    const auto stoppedDecode = codec.decodePcmFrames(
        path, [](const FlacPcmAudio&) -> Expected<bool, FlacError> {
            return false;
        });
    assert(!stoppedDecode.has_value());
    assert(stoppedDecode.error().message == "FLAC frame callback stopped decoding");
    const auto failedConsumerDecode = codec.decodePcmFrames(
        path, [](const FlacPcmAudio&) -> Expected<bool, FlacError> {
            return makeUnexpected(FlacError{"PCM consumer failed", 7});
        });
    assert(!failedConsumerDecode.has_value());
    assert(failedConsumerDecode.error().message == "PCM consumer failed");
    assert(failedConsumerDecode.error().systemErrorCode == 7);

    auto decoded = codec.decode(path);
    if (!decoded) {
        std::cerr << "Decode failed: " << decoded.error().message << '\n';
        return 1;
    }
    assert(decoded.has_value());
    assert(decoded.value().samples.size() == source.samples.size());
    for (size_t i = 0; i < source.samples.size(); ++i) {
        assert(std::abs(decoded.value().samples[i] - source.samples[i]) <= 1.0f / 32768.0f);
    }

    auto unknownCount = encoded.value();
    setStreamInfoSampleCount(unknownCount, 0);
    const auto unknownCountPath = temporaryPath("unknown-count");
    assert(codec.writeFile(unknownCountPath, unknownCount).has_value());
    auto decodedUnknownCount = codec.decode(unknownCountPath);
    std::filesystem::remove(unknownCountPath);
    assert(decodedUnknownCount.has_value());
    assert(decodedUnknownCount.value().format.totalSampleFrames == 5000);

    auto incorrectCount = encoded.value();
    setStreamInfoSampleCount(incorrectCount, 4096);
    const auto incorrectCountPath = temporaryPath("incorrect-count");
    assert(codec.writeFile(incorrectCountPath, incorrectCount).has_value());
    assert(!codec.decode(incorrectCountPath).has_value());
    std::filesystem::remove(incorrectCountPath);

    auto excessiveCount = encoded.value();
    setStreamInfoSampleCount(excessiveCount, 0xFFFFFFFFFULL);
    const auto excessiveCountPath = temporaryPath("excessive-count");
    assert(codec.writeFile(excessiveCountPath, excessiveCount).has_value());
    const auto excessiveDecode = codec.decodePcm(excessiveCountPath);
    assert(!excessiveDecode.has_value());
    assert(excessiveDecode.error().message
           == "Non-final FLAC frame is smaller than STREAMINFO minimum");
    std::filesystem::remove(excessiveCountPath);

    auto corrupted = encoded.value();
    corrupted.back() ^= 1;
    const auto corruptedPath = temporaryPath("corrupt");
    assert(codec.writeFile(corruptedPath, corrupted).has_value());
    assert(!codec.decode(corruptedPath).has_value());
    std::filesystem::remove(corruptedPath);

    const auto malformedPath = temporaryPath("malformed");
    uint32_t mutationState = 0x6D2B79F5;
    auto nextMutationValue = [&] {
        mutationState ^= mutationState << 13;
        mutationState ^= mutationState >> 17;
        mutationState ^= mutationState << 5;
        return mutationState;
    };
    for (size_t iteration = 0; iteration < mutationCount; ++iteration) {
        auto malformed = encoded.value();
        if (iteration < 64) {
            malformed.resize(iteration * encoded.value().size() / 64);
        } else {
            const size_t offset = nextMutationValue() % malformed.size();
            switch ((iteration - 64) % 4) {
            case 0: {
                const uint8_t bit = static_cast<uint8_t>(
                    1u << (nextMutationValue() & 7));
                malformed[offset] ^= bit;
                break;
            }
            case 1:
                malformed[offset] = static_cast<uint8_t>(nextMutationValue());
                break;
            case 2: {
                const size_t maxDelete = std::min<size_t>(
                    16, malformed.size() - offset);
                const size_t deleteCount = 1 + nextMutationValue() % maxDelete;
                malformed.erase(
                    malformed.begin() + static_cast<std::ptrdiff_t>(offset),
                    malformed.begin()
                        + static_cast<std::ptrdiff_t>(offset + deleteCount));
                break;
            }
            default: {
                const size_t insertCount = 1 + nextMutationValue() % 8;
                std::vector<uint8_t> inserted(insertCount);
                for (uint8_t& byte : inserted) {
                    byte = static_cast<uint8_t>(nextMutationValue());
                }
                malformed.insert(
                    malformed.begin() + static_cast<std::ptrdiff_t>(offset),
                    inserted.begin(), inserted.end());
                break;
            }
            }
        }
        assert(codec.writeFile(malformedPath, malformed).has_value());
        auto malformedDecode = codec.decode(malformedPath);
        if (malformedDecode) {
            assert(malformedDecode.value().format.channelCount >= 1);
            assert(malformedDecode.value().format.channelCount <= 8);
            assert(malformedDecode.value().samples.size()
                   % static_cast<size_t>(malformedDecode.value().format.channelCount) == 0);
        }
    }
    std::filesystem::remove(malformedPath);

    for (size_t iteration = 0; iteration < mutationCount; ++iteration) {
        const std::vector<uint8_t>& seed =
            iteration % 2 == 0 ? splitOgg : oggEncoded.value();
        auto malformed = seed;
        if (iteration < 64) {
            malformed.resize(iteration * seed.size() / 64);
        } else {
            const size_t offset = nextMutationValue() % malformed.size();
            switch ((iteration - 64) % 4) {
            case 0:
                malformed[offset] ^= static_cast<uint8_t>(
                    1u << (nextMutationValue() & 7));
                break;
            case 1:
                malformed[offset] = static_cast<uint8_t>(nextMutationValue());
                break;
            case 2: {
                const size_t maxDelete = std::min<size_t>(
                    16, malformed.size() - offset);
                const size_t deleteCount = 1 + nextMutationValue() % maxDelete;
                malformed.erase(
                    malformed.begin() + static_cast<std::ptrdiff_t>(offset),
                    malformed.begin()
                        + static_cast<std::ptrdiff_t>(offset + deleteCount));
                break;
            }
            default: {
                const size_t insertCount = 1 + nextMutationValue() % 8;
                std::vector<uint8_t> inserted(insertCount);
                for (uint8_t& byte : inserted) {
                    byte = static_cast<uint8_t>(nextMutationValue());
                }
                malformed.insert(
                    malformed.begin() + static_cast<std::ptrdiff_t>(offset),
                    inserted.begin(), inserted.end());
                break;
            }
            }
        }
        const auto malformedResult = codec.decodePcm(
            std::span<const uint8_t>(malformed));
        if (malformedResult) {
            assert(malformedResult.value().format.channelCount >= 1);
            assert(malformedResult.value().format.channelCount <= 8);
            assert(malformedResult.value().samples.size()
                   % static_cast<size_t>(
                       malformedResult.value().format.channelCount) == 0);
        }
    }

    FlacAudio mono24{};
    mono24.format.sampleRateHz = 48000;
    mono24.format.channelCount = 1;
    mono24.format.totalSampleFrames = 64;
    mono24.samples.resize(64);
    for (size_t i = 0; i < mono24.samples.size(); ++i) {
        mono24.samples[i] = static_cast<float>(
            std::sin(i * 0.11) * 0.95);
    }
    FlacMetadata noTags;
    auto encoded24 = codec.encode(mono24, 24, &noTags);
    assert(encoded24.has_value());
    const auto path24 = argc > 3 ? std::filesystem::path(argv[3])
        : temporaryPath("roundtrip-24");
    assert(codec.writeFile(path24, encoded24.value()).has_value());
    auto decoded24 = codec.decode(path24);
    assert(decoded24.has_value());
    assert(decoded24.value().format.bitDepth == 24);
    assert(decoded24.value().format.channelCount == 1);
    for (size_t i = 0; i < mono24.samples.size(); ++i) {
        assert(std::abs(decoded24.value().samples[i] - mono24.samples[i])
               <= 1.0f / 8388608.0f);
    }
    if (argc <= 3) std::filesystem::remove(path24);

    const std::array<std::pair<int, uint8_t>, 6> uncommonRates{{
        {1, uint8_t{13}},
        {123000, uint8_t{12}}, {12345, uint8_t{13}},
        {100010, uint8_t{14}}, {123457, uint8_t{0}},
        {1048575, uint8_t{0}}
    }};
    for (const auto& rate : uncommonRates) {
        FlacAudio rateAudio = mono24;
        rateAudio.format.sampleRateHz = rate.first;
        auto rateEncoded = codec.encode(rateAudio, 16);
        assert(rateEncoded.has_value());
        assert(readFirstFrameHeader(rateEncoded.value(), firstFrameOffset));
        assert((rateEncoded.value()[firstFrameOffset + 2] & 0x0F) == rate.second);
        const auto ratePath = temporaryPath("rate-" + std::to_string(rate.first));
        assert(codec.writeFile(ratePath, rateEncoded.value()).has_value());
        auto rateDecoded = codec.decode(ratePath);
        std::filesystem::remove(ratePath);
        assert(rateDecoded.has_value());
        assert(rateDecoded.value().format.sampleRateHz == rate.first);
    }

    FlacAudio correlated{};
    correlated.format.sampleRateHz = 44100;
    correlated.format.channelCount = 2;
    correlated.format.totalSampleFrames = 257;
    correlated.samples.resize(514);
    for (size_t frame = 0; frame < 257; ++frame) {
        const float sample = static_cast<float>(std::sin(frame * 0.07) * 0.6);
        correlated.samples[frame * 2] = sample;
        correlated.samples[frame * 2 + 1] = sample;
    }
    auto encodedCorrelated = codec.encode(correlated, 16);
    assert(encodedCorrelated.has_value());
    assert(readFirstFrameHeader(encodedCorrelated.value(), firstFrameOffset));
    const uint8_t assignment = encodedCorrelated.value()[firstFrameOffset + 3] >> 4;
    assert(assignment >= 8 && assignment <= 10);
    const auto correlatedPath = temporaryPath("correlated-stereo");
    assert(codec.writeFile(correlatedPath, encodedCorrelated.value()).has_value());
    auto decodedCorrelated = codec.decode(correlatedPath);
    std::filesystem::remove(correlatedPath);
    assert(decodedCorrelated.has_value());
    for (size_t i = 0; i < correlated.samples.size(); ++i) {
        assert(std::abs(decodedCorrelated.value().samples[i] - correlated.samples[i])
               <= 1.0f / 32768.0f);
    }

    auto verifyStereoEncoding = [&](const FlacAudio& stereo) {
        auto stereoEncoded = codec.encode(stereo, 16);
        assert(stereoEncoded.has_value());
        assert(readFirstFrameHeader(stereoEncoded.value(), firstFrameOffset));
        const uint8_t actualAssignment =
            stereoEncoded.value()[firstFrameOffset + 3] >> 4;
        assert(actualAssignment <= 10);
        const auto stereoPath = temporaryPath(
            "stereo-assignment-" + std::to_string(actualAssignment));
        assert(codec.writeFile(stereoPath, stereoEncoded.value()).has_value());
        auto stereoDecoded = codec.decode(stereoPath);
        std::filesystem::remove(stereoPath);
        assert(stereoDecoded.has_value());
        for (size_t i = 0; i < stereo.samples.size(); ++i) {
            assert(std::abs(stereoDecoded.value().samples[i] - stereo.samples[i])
                   <= 1.0f / 32768.0f);
        }
    };

    FlacAudio leftSide{};
    leftSide.format.sampleRateHz = 44100;
    leftSide.format.channelCount = 2;
    leftSide.format.totalSampleFrames = 257;
    leftSide.samples.resize(514);
    FlacAudio sideRight = leftSide;
    FlacAudio midSide = leftSide;
    for (size_t frame = 0; frame < 257; ++frame) {
        const float base = static_cast<float>(std::sin(frame * 0.07) * 0.6);
        const float noise = static_cast<float>(std::sin(frame * 0.71) * 0.1);
        leftSide.samples[frame * 2] = base;
        leftSide.samples[frame * 2 + 1] = base + noise;
        sideRight.samples[frame * 2] = base + noise;
        sideRight.samples[frame * 2 + 1] = base;
        const float midBase = static_cast<float>(std::sin(frame * 0.013) * 0.4);
        const float detail = static_cast<float>(std::sin(frame * 0.71) * 0.001);
        midSide.samples[frame * 2] = midBase + detail;
        midSide.samples[frame * 2 + 1] = midBase - detail;
    }
    verifyStereoEncoding(leftSide);
    verifyStereoEncoding(sideRight);
    verifyStereoEncoding(midSide);

    FlacAudio multichannel{};
    multichannel.format.sampleRateHz = 32000;
    multichannel.format.channelCount = 8;
    multichannel.format.totalSampleFrames = 9;
    multichannel.samples.resize(72);
    for (size_t frame = 0; frame < 9; ++frame) {
        for (size_t channel = 0; channel < 8; ++channel) {
            multichannel.samples[frame * 8 + channel] = static_cast<float>(
                static_cast<int>((frame * 31 + channel * 17) % 97) / 48.0 - 1.0);
        }
    }
    auto encodedMultichannel = codec.encode(multichannel, 24);
    assert(encodedMultichannel.has_value());
    const auto multichannelPath = temporaryPath("multichannel");
    assert(codec.writeFile(multichannelPath, encodedMultichannel.value()).has_value());
    auto decodedMultichannel = codec.decode(multichannelPath);
    std::filesystem::remove(multichannelPath);
    assert(decodedMultichannel.has_value());
    assert(decodedMultichannel.value().format.channelCount == 8);
    assert(decodedMultichannel.value().format.totalSampleFrames == 9);
    for (size_t i = 0; i < multichannel.samples.size(); ++i) {
        assert(std::abs(decodedMultichannel.value().samples[i] - multichannel.samples[i])
               <= 1.0f / 8388608.0f);
    }

    FlacAudio randomMultichannel{};
    randomMultichannel.format.sampleRateHz = 96000;
    randomMultichannel.format.channelCount = 8;
    randomMultichannel.format.totalSampleFrames = 513;
    randomMultichannel.samples.resize(513 * 8);
    std::mt19937 randomEngine(0x5EED);
    std::uniform_int_distribution<int32_t> randomPcm(-8388608, 8388607);
    for (float& sample : randomMultichannel.samples) {
        sample = static_cast<float>(randomPcm(randomEngine)) / 8388608.0f;
    }
    auto encodedRandom = codec.encode(randomMultichannel, 24);
    assert(encodedRandom.has_value());
    const auto randomPath = temporaryPath("random-multichannel");
    assert(codec.writeFile(randomPath, encodedRandom.value()).has_value());
    auto decodedRandom = codec.decode(randomPath);
    std::filesystem::remove(randomPath);
    assert(decodedRandom.has_value());
    assert(decodedRandom.value().format.channelCount == 8);
    assert(decodedRandom.value().format.totalSampleFrames == 513);
    assert(decodedRandom.value().samples == randomMultichannel.samples);

    for (int bitDepth = 4; bitDepth <= 32; ++bitDepth) {
        FlacPcmAudio integerAudio{};
        integerAudio.format.sampleRateHz = 96000;
        integerAudio.format.channelCount = bitDepth == 32
            ? 8 : 1 + ((bitDepth - 4) % 8);
        integerAudio.format.bitDepth = bitDepth;
        integerAudio.format.totalSampleFrames = 513;
        integerAudio.samples.resize(
            513 * static_cast<size_t>(integerAudio.format.channelCount));
        const int64_t scale = int64_t{1} << (bitDepth - 1);
        std::uniform_int_distribution<int32_t> pcmDistribution(
            static_cast<int32_t>(-scale), static_cast<int32_t>(scale - 1));
        for (int32_t& sample : integerAudio.samples) {
            sample = pcmDistribution(randomEngine);
        }
        integerAudio.samples[0] = static_cast<int32_t>(-scale);
        integerAudio.samples[1] = static_cast<int32_t>(scale - 1);
        const bool preservePcmFixture = !pcmFixtureDirectorySetting.empty();
        FlacMetadata fixtureMetadata;
        if (preservePcmFixture) {
            fixtureMetadata.seekPoints.push_back(
                {0, 0, static_cast<uint16_t>(integerAudio.format.totalSampleFrames)});
        }
        const auto integerPath = preservePcmFixture
            ? std::filesystem::path(pcmFixtureDirectorySetting)
                / ("depth-" + std::to_string(bitDepth) + ".flac")
            : temporaryPath("integer-" + std::to_string(bitDepth));
        auto encodedInteger = codec.encodePcm(
            integerAudio, preservePcmFixture ? &fixtureMetadata : nullptr);
        assert(encodedInteger.has_value());
        assert(codec.writeFile(integerPath, encodedInteger.value()).has_value());
        if (preservePcmFixture) {
            std::ofstream sourceFile(
                std::filesystem::path(pcmFixtureDirectorySetting)
                    / ("depth-" + std::to_string(bitDepth) + ".s32le"),
                std::ios::binary | std::ios::trunc);
            assert(sourceFile.good());
            for (int32_t sample : integerAudio.samples) {
                const uint32_t bits = static_cast<uint32_t>(sample)
                    << (32 - bitDepth);
                const std::array<uint8_t, 4> bytes{
                    static_cast<uint8_t>(bits), static_cast<uint8_t>(bits >> 8),
                    static_cast<uint8_t>(bits >> 16), static_cast<uint8_t>(bits >> 24)
                };
                sourceFile.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            }
            assert(sourceFile.good());
        }
        auto decodedInteger = codec.decodePcm(integerPath);
        if (!decodedInteger) {
            std::cerr << "Integer PCM decode failed at " << bitDepth << " bits: "
                      << decodedInteger.error().message << '\n';
        }
        assert(decodedInteger.has_value());
        assert(decodedInteger.value().format.bitDepth == bitDepth);
        assert(decodedInteger.value().samples == integerAudio.samples);
        FlacEncodeOptions oggIntegerOptions{};
        oggIntegerOptions.threadCount = 1;
        oggIntegerOptions.container = FlacContainer::Ogg;
        auto encodedOggInteger = codec.encodePcm(
            integerAudio, nullptr, oggIntegerOptions);
        assert(encodedOggInteger.has_value());
        auto decodedOggInteger = codec.decodePcm(
            std::span<const uint8_t>(encodedOggInteger.value()));
        assert(decodedOggInteger.has_value());
        assert(decodedOggInteger.value().format.bitDepth == bitDepth);
        assert(decodedOggInteger.value().format.channelCount
            == integerAudio.format.channelCount);
        assert(decodedOggInteger.value().samples == integerAudio.samples);
        if (bitDepth == 32 && !ogg32ChannelFixturePathSetting.empty()) {
            const std::filesystem::path fixturePath(
                ogg32ChannelFixturePathSetting);
            const auto writtenOgg = codec.writeFile(
                fixturePath, encodedOggInteger.value());
            if (!writtenOgg) {
                std::cerr << "Could not write 32-bit/8-channel Ogg-FLAC fixture: "
                          << writtenOgg.error().message << '\n';
                return 1;
            }
            std::filesystem::path pcmFixturePath = fixturePath;
            pcmFixturePath += ".s32le";
            std::ofstream pcmOutput(
                pcmFixturePath, std::ios::binary | std::ios::trunc);
            if (!pcmOutput) {
                std::cerr << "Could not write 32-bit/8-channel Ogg-FLAC PCM reference\n";
                return 1;
            }
            for (int32_t sample : integerAudio.samples) {
                const uint32_t bits = static_cast<uint32_t>(sample);
                const std::array<uint8_t, 4> bytes{
                    static_cast<uint8_t>(bits), static_cast<uint8_t>(bits >> 8),
                    static_cast<uint8_t>(bits >> 16), static_cast<uint8_t>(bits >> 24)
                };
                pcmOutput.write(
                    reinterpret_cast<const char*>(bytes.data()),
                    static_cast<std::streamsize>(bytes.size()));
            }
            if (!pcmOutput) {
                std::cerr << "Failed writing 32-bit/8-channel Ogg-FLAC PCM reference\n";
                return 1;
            }
        }
        if (bitDepth == 32) {
            auto explicit32BitDepth = encodedInteger.value();
            size_t frameOffset = 0;
            assert(readFirstFrameHeader(explicit32BitDepth, frameOffset));
            assert(((explicit32BitDepth[frameOffset + 3] >> 1) & 0x07) == 0);
            explicit32BitDepth[frameOffset + 3] = static_cast<uint8_t>(
                (explicit32BitDepth[frameOffset + 3] & 0xF1) | (7 << 1));
            constexpr size_t headerCrcOffset = 7;
            explicit32BitDepth[frameOffset + headerCrcOffset] = testCrc8(
                explicit32BitDepth.data() + frameOffset, headerCrcOffset);
            const uint16_t frameCrc = testCrc16(
                explicit32BitDepth.data() + frameOffset,
                explicit32BitDepth.size() - frameOffset - 2);
            explicit32BitDepth[explicit32BitDepth.size() - 2] =
                static_cast<uint8_t>(frameCrc >> 8);
            explicit32BitDepth.back() = static_cast<uint8_t>(frameCrc);
            const auto explicit32BitDepthPath = temporaryPath("explicit-32-bit-depth");
            assert(codec.writeFile(explicit32BitDepthPath, explicit32BitDepth).has_value());
            const auto decodedExplicit32BitDepth =
                codec.decodePcm(explicit32BitDepthPath);
            assert(decodedExplicit32BitDepth.has_value());
            assert(decodedExplicit32BitDepth.value().samples == integerAudio.samples);
            std::filesystem::remove(explicit32BitDepthPath);
        }
        if (!preservePcmFixture) {
            std::filesystem::remove(integerPath);
        }
    }

    FlacAudio sine{};
    sine.format.sampleRateHz = 48000;
    sine.format.channelCount = 1;
    sine.format.totalSampleFrames = 48000;
    sine.samples.resize(48000);
    for (size_t frame = 0; frame < sine.samples.size(); ++frame) {
        sine.samples[frame] = static_cast<float>(
            0.9 * std::sin(2.0 * 3.14159265358979323846 * 440.0 * frame / 48000));
    }
    auto encodedSine = codec.encode(sine, 24);
    assert(encodedSine.has_value());
    const bool preserveSineFixture = !sineFixturePathSetting.empty();
    const auto sinePath = preserveSineFixture
        ? std::filesystem::path(sineFixturePathSetting) : temporaryPath("single-sine");
    assert(codec.writeFile(sinePath, encodedSine.value()).has_value());
    auto decodedSine = codec.decodePcm(sinePath);
    assert(decodedSine.has_value());
    assert(decodedSine.value().samples.size() == sine.samples.size());
    constexpr int64_t sineScale = int64_t{1} << 23;
    for (size_t frame = 0; frame < sine.samples.size(); ++frame) {
        const auto expected = static_cast<int32_t>(std::clamp(
            std::round(static_cast<double>(sine.samples[frame]) * sineScale),
            static_cast<double>(-sineScale), static_cast<double>(sineScale - 1)));
        assert(decodedSine.value().samples[frame] == expected);
    }
    if (preserveSineFixture && !sineSourcePathSetting.empty()) {
        std::ofstream sourceFile(sineSourcePathSetting, std::ios::binary | std::ios::trunc);
        assert(sourceFile.good());
        for (int32_t sample : decodedSine.value().samples) {
            const uint32_t bits = static_cast<uint32_t>(sample);
            const std::array<uint8_t, 3> bytes{
                static_cast<uint8_t>(bits), static_cast<uint8_t>(bits >> 8),
                static_cast<uint8_t>(bits >> 16)
            };
            sourceFile.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        }
        assert(sourceFile.good());
    }
    if (preserveSineFixture && !sineFloatPathSetting.empty()) {
        std::ofstream sourceFile(sineFloatPathSetting, std::ios::binary | std::ios::trunc);
        assert(sourceFile.good());
        sourceFile.write(reinterpret_cast<const char*>(sine.samples.data()),
                         static_cast<std::streamsize>(
                             sine.samples.size() * sizeof(sine.samples.front())));
        assert(sourceFile.good());
    }
    if (!preserveSineFixture) std::filesystem::remove(sinePath);

    FlacAudio silence{};
    silence.format.sampleRateHz = 44100;
    silence.format.channelCount = 1;
    silence.samples.assign(1024, 0.125f);
    auto encodedSilence = codec.encode(silence, 16);
    assert(encodedSilence.has_value());
    assert(encodedSilence.value().size() < 1024);

    if (argc > 2) {
        auto externalDecoded = codec.decode(argv[2]);
        if (!externalDecoded) {
            std::cerr << "External FLAC decode failed: "
                      << externalDecoded.error().message << '\n';
            return 1;
        }
        assert(externalDecoded.has_value());
        assert(externalDecoded.value().format.totalSampleFrames == 5000);
        assert(externalDecoded.value().samples.size() == decoded.value().samples.size());
        for (size_t i = 0; i < decoded.value().samples.size(); ++i) {
            assert(std::abs(externalDecoded.value().samples[i] - decoded.value().samples[i])
                   <= 1.0f / 32768.0f);
        }
    }
    if (argc > 4) {
        auto external24 = codec.decode(argv[4]);
        if (!external24) {
            std::cerr << "External 24-bit FLAC decode failed: "
                      << external24.error().message << '\n';
            return 1;
        }
        assert(external24.value().format.totalSampleFrames == 64);
        assert(external24.value().format.channelCount == 1);
        assert(external24.value().format.bitDepth == 24);
        assert(external24.value().samples.size() == decoded24.value().samples.size());
        for (size_t i = 0; i < decoded24.value().samples.size(); ++i) {
            assert(std::abs(external24.value().samples[i] - decoded24.value().samples[i])
                   <= 1.0f / 8388608.0f);
        }
    }
    if (argc > 2) {
        const auto externalBytes = readTestFile(argv[2]);
        size_t externalFrameOffset = 0;
        assert(!externalBytes.empty());
        assert(readFirstFrameHeader(externalBytes, externalFrameOffset));
        assert((externalBytes[externalFrameOffset + 3] >> 4) == 10);
    }

    auto verifyExternalStereo = [&](int argument, const FlacAudio& expected,
                                    uint8_t expectedAssignment) {
        if (argc <= argument) return;
        const auto externalPath = std::filesystem::path(argv[argument]);
        const auto externalBytes = readTestFile(externalPath);
        size_t externalFrameOffset = 0;
        assert(!externalBytes.empty());
        assert(readFirstFrameHeader(externalBytes, externalFrameOffset));
        assert((externalBytes[externalFrameOffset + 3] >> 4) == expectedAssignment);
        auto externalDecoded = codec.decode(externalPath);
        if (!externalDecoded) {
            std::cerr << "External stereo FLAC decode failed: "
                      << externalDecoded.error().message << '\n';
            std::abort();
        }
        assert(externalDecoded.value().format.totalSampleFrames
               == expected.format.totalSampleFrames);
        assert(externalDecoded.value().samples.size() == expected.samples.size());
        for (size_t i = 0; i < expected.samples.size(); ++i) {
            assert(std::abs(externalDecoded.value().samples[i] - expected.samples[i])
                   <= 1.0f / 32768.0f);
        }
    };

    FlacAudio expectedLeftSide{};
    expectedLeftSide.format.sampleRateHz = 44100;
    expectedLeftSide.format.channelCount = 2;
    expectedLeftSide.format.totalSampleFrames = 5000;
    expectedLeftSide.samples.resize(10000);
    FlacAudio expectedSideRight = expectedLeftSide;
    for (size_t frame = 0; frame < 5000; ++frame) {
        const float base = static_cast<float>(std::sin(frame * 0.07) * 0.6);
        const float detail = static_cast<float>(std::sin(frame * 0.71) * 0.02);
        expectedLeftSide.samples[frame * 2] = base;
        expectedLeftSide.samples[frame * 2 + 1] = base + detail;
        expectedSideRight.samples[frame * 2] = static_cast<float>(
            std::sin(frame * 0.07) * 0.6 + std::sin(frame * 0.71) * 0.02);
        expectedSideRight.samples[frame * 2 + 1] = base;
    }
    verifyExternalStereo(5, expectedLeftSide, 8);
    verifyExternalStereo(6, expectedSideRight, 9);

    std::filesystem::remove_all(testDirectory);
    std::cout << "FLAC codec tests passed\n";
    return 0;
}
