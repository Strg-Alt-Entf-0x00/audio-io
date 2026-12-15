#include "mp3/mpeg_layer3_codec.h"

#include "mpeg_layer3.h"
#include "common/mpeg_layer3_crc.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <iterator>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>

namespace audio_io::mp3 {
namespace {

constexpr size_t kPcmPerFrame = 2304;
constexpr size_t kMaxEncodedChunkBytes = 8192;
constexpr int kMpeg1Bitrates[] = {
    32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320
};
constexpr int kMpeg2Bitrates[] = {
    8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160
};
constexpr int64_t kGaplessDecoderDelaySamples = 529;

struct MpegFrameHeader {
    size_t frameBytes;
    int sampleRateHz;
    int channelCount;
    int bitrateKbps;
    int samplesPerChannel;
};

Expected<std::vector<uint8_t>, AudioError> readFileBytes(
    const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return makeUnexpected(AudioError{"Could not open MP3 file", 0});
    }

    const std::streamoff length = file.tellg();
    if (length <= 0) {
        return makeUnexpected(AudioError{"MP3 file is empty or unreadable", 0});
    }

    const auto fileLength = static_cast<uintmax_t>(length);
    std::vector<uint8_t> bytes;
    if (fileLength > bytes.max_size() ||
        fileLength > static_cast<uintmax_t>(std::numeric_limits<std::streamsize>::max())) {
        return makeUnexpected(AudioError{"MP3 file is too large to read", 0});
    }

    bytes.resize(static_cast<size_t>(fileLength));
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    if (!file || static_cast<size_t>(file.gcount()) != bytes.size()) {
        return makeUnexpected(AudioError{"Could not read the complete MP3 file", 0});
    }
    return bytes;
}

bool skipId3v2(std::span<const uint8_t> bytes, size_t& offset)
{
    offset = 0;
    if (bytes.size() < 3 ||
        bytes[0] != 'I' || bytes[1] != 'D' || bytes[2] != '3') {
        return true;
    }
    if (bytes.size() < 10) {
        return false;
    }

    size_t tagBytes = 0;
    for (size_t i = 6; i < 10; ++i) {
        if ((bytes[i] & 0x80) != 0) {
            return false;
        }
        tagBytes = (tagBytes << 7) | bytes[i];
    }

    const size_t footerBytes =
        bytes[3] == 4 && (bytes[5] & 0x10) != 0 ? 10 : 0;
    if (tagBytes > bytes.size() - 10 ||
        footerBytes > bytes.size() - 10 - tagBytes) {
        return false;
    }
    offset = 10 + tagBytes + footerBytes;
    return true;
}

bool parseFrameHeader(const uint8_t* data, size_t length, MpegFrameHeader& out)
{
    if (!data || length < 4) {
        return false;
    }
    const uint32_t header =
        (static_cast<uint32_t>(data[0]) << 24) |
        (static_cast<uint32_t>(data[1]) << 16) |
        (static_cast<uint32_t>(data[2]) << 8) |
        static_cast<uint32_t>(data[3]);

    if ((header & 0xFFE00000u) != 0xFFE00000u) {
        return false;
    }

    const int version = static_cast<int>((header >> 19) & 0x3u);
    const int layer = static_cast<int>((header >> 17) & 0x3u);
    const int bitrateIndex = static_cast<int>((header >> 12) & 0xFu);
    const int sampleRateIndex = static_cast<int>((header >> 10) & 0x3u);
    if (version == 1 || layer != 1 || bitrateIndex == 0 ||
        bitrateIndex == 15 || sampleRateIndex == 3) {
        return false;
    }

    constexpr int baseSampleRates[] = {44100, 48000, 32000};
    int sampleRate = baseSampleRates[sampleRateIndex];
    if (version == 2) {
        sampleRate /= 2;
    } else if (version == 0) {
        sampleRate /= 4;
    }

    int bitrate = 0;
    int samplesPerChannel = 1152;
    int coefficient = 144000;
    if (version == 3) {
        bitrate = kMpeg1Bitrates[bitrateIndex - 1];
    } else {
        constexpr int mpeg2Bitrates[] = {
            8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160
        };
        bitrate = mpeg2Bitrates[bitrateIndex - 1];
        samplesPerChannel = 576;
        coefficient = 72000;
    }

    const int padding = static_cast<int>((header >> 9) & 1u);
    const size_t frameBytes = static_cast<size_t>(
        coefficient * bitrate / sampleRate + padding);
    if (frameBytes < 4) {
        return false;
    }

    const int channelMode = static_cast<int>((header >> 6) & 0x3u);
    out = {
        frameBytes,
        sampleRate,
        channelMode == 3 ? 1 : 2,
        bitrate,
        samplesPerChannel
    };
    return true;
}

struct StreamInfo {
    int sampleRateHz = 0;
    int channelCount = 0;
    int bitrateKbps = 0;
    int64_t totalSampleFrames = 0;
    int64_t xingFrameSamples = 0;
    int64_t encoderDelaySamples = 0;
    int64_t encoderPaddingSamples = 0;
    bool hasGaplessInfo = false;
    bool isVbr = false;
};

uint32_t readBigEndian32(const uint8_t* bytes)
{
    return (static_cast<uint32_t>(bytes[0]) << 24) |
           (static_cast<uint32_t>(bytes[1]) << 16) |
           (static_cast<uint32_t>(bytes[2]) << 8) |
           static_cast<uint32_t>(bytes[3]);
}

void writeBigEndian32(uint8_t* bytes, uint32_t value)
{
    bytes[0] = static_cast<uint8_t>(value >> 24);
    bytes[1] = static_cast<uint8_t>(value >> 16);
    bytes[2] = static_cast<uint8_t>(value >> 8);
    bytes[3] = static_cast<uint8_t>(value);
}

uint16_t crc16A001(const uint8_t* bytes, size_t byteCount)
{
    uint16_t crc = 0;
    for (size_t i = 0; i < byteCount; ++i) {
        crc ^= bytes[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc & 1u) != 0
                ? static_cast<uint16_t>((crc >> 1) ^ 0xA001u)
                : static_cast<uint16_t>(crc >> 1);
        }
    }
    return crc;
}

Expected<bool, AudioError> inspectXingHeader(
    const uint8_t* bytes,
    size_t byteCount,
    size_t frameOffset,
    const MpegFrameHeader& frame,
    StreamInfo& info)
{
    (void)byteCount;
    const uint8_t* const header = bytes + frameOffset;
    const int version = static_cast<int>((header[1] >> 3) & 0x3u);
    const int channelMode = static_cast<int>((header[3] >> 6) & 0x3u);
    const size_t crcBytes = (header[1] & 1u) == 0 ? 2 : 0;
    const size_t sideInfoBytes = version == 3
        ? (channelMode == 3 ? 17 : 32)
        : (channelMode == 3 ? 9 : 17);
    const size_t frameEnd = frameOffset + frame.frameBytes;
    size_t cursor = frameOffset + 4 + crcBytes + sideInfoBytes;
    if (cursor > frameEnd || frameEnd - cursor < 8) {
        return false;
    }

    const bool isXing =
        std::memcmp(bytes + cursor, "Xing", 4) == 0;
    const bool isInfo =
        std::memcmp(bytes + cursor, "Info", 4) == 0;
    if (!isXing && !isInfo) {
        return false;
    }

    cursor += 4;
    const uint32_t flags = readBigEndian32(bytes + cursor);
    cursor += 4;

    constexpr uint32_t kFramesFlag = 0x1;
    constexpr uint32_t kBytesFlag = 0x2;
    constexpr uint32_t kTocFlag = 0x4;
    constexpr uint32_t kQualityFlag = 0x8;
    const uint32_t optionalFieldSizes[] = {
        (flags & kFramesFlag) != 0 ? 4u : 0u,
        (flags & kBytesFlag) != 0 ? 4u : 0u,
        (flags & kTocFlag) != 0 ? 100u : 0u,
        (flags & kQualityFlag) != 0 ? 4u : 0u
    };
    for (uint32_t fieldSize : optionalFieldSizes) {
        if (fieldSize > frameEnd - cursor) {
            return makeUnexpected(AudioError{"Truncated Xing/Info header", 0});
        }
        cursor += fieldSize;
    }

    if (frameEnd - cursor < 4) {
        return true;
    }
    const bool hasLameTag =
        std::memcmp(bytes + cursor, "LAME", 4) == 0;
    const bool hasLavcTag =
        std::memcmp(bytes + cursor, "Lavc", 4) == 0;
    if (!hasLameTag && !hasLavcTag) {
        return true;
    }
    if (frameEnd - cursor < 24) {
        return makeUnexpected(AudioError{"Truncated Xing encoder tag", 0});
    }

    const uint8_t* const delayPadding = bytes + cursor + 21;
    info.encoderDelaySamples =
        (static_cast<int64_t>(delayPadding[0]) << 4) |
        (static_cast<int64_t>(delayPadding[1]) >> 4);
    info.encoderPaddingSamples =
        (static_cast<int64_t>(delayPadding[1] & 0x0Fu) << 8) |
        static_cast<int64_t>(delayPadding[2]);
    info.hasGaplessInfo = true;
    return true;
}

Expected<StreamInfo, AudioError> inspectFrames(std::span<const uint8_t> bytes)
{
    size_t offset = 0;
    if (!skipId3v2(bytes, offset)) {
        return makeUnexpected(AudioError{"Invalid or truncated ID3v2 tag", 0});
    }

    StreamInfo info;
    int firstBitrate = 0;
    int64_t bitrateSum = 0;
    int64_t frameCount = 0;

    while (offset + 4 <= bytes.size()) {
        MpegFrameHeader header{};
        if (!parseFrameHeader(bytes.data() + offset, bytes.size() - offset, header)) {
            ++offset;
            continue;
        }
        if (header.frameBytes > bytes.size() - offset) {
            break;
        }

        if (frameCount == 0) {
            info.sampleRateHz = header.sampleRateHz;
            info.channelCount = header.channelCount;
            firstBitrate = header.bitrateKbps;
            auto xingResult = inspectXingHeader(
                bytes.data(), bytes.size(), offset, header, info);
            if (!xingResult) {
                return makeUnexpected(xingResult.error());
            }
            if (*xingResult) {
                info.xingFrameSamples = header.samplesPerChannel;
            }
        } else if (header.sampleRateHz != info.sampleRateHz ||
                   header.channelCount != info.channelCount) {
            return makeUnexpected(AudioError{
                "MP3 stream changes sample rate or channel count between frames", 0});
        }
        if (header.bitrateKbps != firstBitrate) {
            info.isVbr = true;
        }

        if (frameCount > (std::numeric_limits<int64_t>::max() /
                          header.samplesPerChannel)) {
            return makeUnexpected(AudioError{"MP3 sample count overflow", 0});
        }
        info.totalSampleFrames += header.samplesPerChannel;
        bitrateSum += header.bitrateKbps;
        ++frameCount;
        offset += header.frameBytes;
    }

    if (frameCount == 0) {
        return makeUnexpected(AudioError{"No valid MPEG Layer III frames found", 0});
    }
    int64_t totalTrim = info.xingFrameSamples;
    if (info.hasGaplessInfo) {
        totalTrim += info.encoderDelaySamples +
                     kGaplessDecoderDelaySamples;
        if (info.encoderPaddingSamples > kGaplessDecoderDelaySamples) {
            totalTrim += info.encoderPaddingSamples -
                         kGaplessDecoderDelaySamples;
        }
    }
    if (totalTrim > info.totalSampleFrames) {
        return makeUnexpected(AudioError{"Invalid Xing/Info sample counts", 0});
    }
    info.totalSampleFrames -= totalTrim;
    info.bitrateKbps = static_cast<int>(
        (bitrateSum + frameCount / 2) / frameCount);
    return info;
}

Expected<std::vector<uint8_t>, AudioError> addXingInfoHeader(
    const std::vector<uint8_t>& audioFrames,
    int64_t sourceSampleFrames,
    Mp3RateControlMode rateMode,
    bool writeGaplessInfo)
{
    MpegFrameHeader firstFrame{};
    if (!parseFrameHeader(audioFrames.data(), audioFrames.size(), firstFrame) ||
        firstFrame.frameBytes > audioFrames.size()) {
        return makeUnexpected(AudioError{
            "MP3 encoder output does not start with a complete frame", 0});
    }

    auto streamInfoResult = inspectFrames(audioFrames);
    if (!streamInfoResult) {
        return makeUnexpected(streamInfoResult.error());
    }
    const StreamInfo& streamInfo = *streamInfoResult;
    if (streamInfo.totalSampleFrames <= 0 ||
        streamInfo.totalSampleFrames % firstFrame.samplesPerChannel != 0) {
        return makeUnexpected(AudioError{
            "MP3 encoder output has an inconsistent frame count", 0});
    }

    const uint64_t audioFrameCount = static_cast<uint64_t>(
        streamInfo.totalSampleFrames / firstFrame.samplesPerChannel);
    if (audioFrameCount == 0 ||
        audioFrameCount > std::numeric_limits<uint32_t>::max()) {
        return makeUnexpected(AudioError{
            "MP3 frame count cannot be represented in Xing metadata", 0});
    }
    const uint8_t* const firstHeader = audioFrames.data();
    const int version = static_cast<int>((firstHeader[1] >> 3) & 0x3u);
    const int channelMode = static_cast<int>((firstHeader[3] >> 6) & 0x3u);
    const size_t sideInfoBytes = version == 3
        ? (channelMode == 3 ? 17 : 32)
        : (channelMode == 3 ? 9 : 17);
    const size_t xingOffset = 4 + sideInfoBytes;
    constexpr size_t kXingFieldsBytes = 8;
    constexpr size_t kFrameCountBytes = 4;
    constexpr size_t kLameTagBytes = 36;
    const size_t tagBytes = writeGaplessInfo ? kLameTagBytes : 0;
    const size_t minimumFrameBytes =
        xingOffset + kXingFieldsBytes + kFrameCountBytes + tagBytes;
    const size_t bitrateCount =
        version == 3 ? std::size(kMpeg1Bitrates) : std::size(kMpeg2Bitrates);
    const int firstBitrateIndex = static_cast<int>((firstHeader[2] >> 4) & 0x0Fu);
    MpegFrameHeader xingHeader{};
    uint8_t xingHeaderBytes[4];
    bool foundXingFrameSize = false;
    for (int bitrateIndex = firstBitrateIndex;
         bitrateIndex <= static_cast<int>(bitrateCount);
         ++bitrateIndex) {
        std::copy_n(firstHeader, 4, xingHeaderBytes);
        // Keep metadata unprotected so decoders find it after side information.
        xingHeaderBytes[1] |= 1u;
        xingHeaderBytes[2] = static_cast<uint8_t>(
            (xingHeaderBytes[2] & 0x0Fu) |
            (static_cast<uint8_t>(bitrateIndex) << 4));
        if (parseFrameHeader(xingHeaderBytes, sizeof(xingHeaderBytes),
                             xingHeader) &&
            xingHeader.frameBytes >= minimumFrameBytes) {
            foundXingFrameSize = true;
            break;
        }
    }
    if (!foundXingFrameSize) {
        return makeUnexpected(AudioError{
            "MP3 stream cannot fit the requested Xing/gapless metadata", 0});
    }
    if (xingHeader.frameBytes >
        audioFrames.max_size() - audioFrames.size()) {
        return makeUnexpected(AudioError{"MP3 output size overflow", 0});
    }
    const size_t streamBytes = audioFrames.size() + xingHeader.frameBytes;
    const bool streamSizeFits = streamBytes <=
        static_cast<size_t>(std::numeric_limits<uint32_t>::max());

    size_t fieldsOffset = xingOffset + kXingFieldsBytes +
                          kFrameCountBytes;
    const bool includeByteCount = streamSizeFits &&
        xingHeader.frameBytes - fieldsOffset >= 4 + tagBytes;
    if (includeByteCount) {
        fieldsOffset += 4;
    }
    const bool includeToc = includeByteCount &&
        xingHeader.frameBytes - fieldsOffset >= 100 + tagBytes;
    if (includeToc) {
        fieldsOffset += 100;
    }
    const size_t tagOffset = fieldsOffset;
    if (writeGaplessInfo &&
        xingHeader.frameBytes - tagOffset < kLameTagBytes) {
        return makeUnexpected(AudioError{
            "First MP3 frame cannot hold the gapless encoder tag", 0});
    }

    uint64_t encoderPadding = 0;
    constexpr uint64_t encoderDelay =
        MPEG_LAYER3_ENCODER_OUTPUT_DELAY_SAMPLES -
        kGaplessDecoderDelaySamples;
    if (writeGaplessInfo) {
        if (sourceSampleFrames <= 0 ||
            static_cast<uint64_t>(sourceSampleFrames) >
                static_cast<uint64_t>(streamInfo.totalSampleFrames) ||
            encoderDelay > static_cast<uint64_t>(streamInfo.totalSampleFrames) -
                               static_cast<uint64_t>(sourceSampleFrames)) {
            return makeUnexpected(AudioError{
                "MP3 encoder delay/padding exceeds the encoded sample count", 0});
        }
        encoderPadding =
            static_cast<uint64_t>(streamInfo.totalSampleFrames) -
            static_cast<uint64_t>(sourceSampleFrames) - encoderDelay;
        if (encoderPadding > 0x0FFFu) {
            return makeUnexpected(AudioError{
                "MP3 encoder padding cannot be represented in Xing metadata", 0});
        }
    }

    std::vector<uint8_t> xingFrame(xingHeader.frameBytes, 0);
    std::copy_n(xingHeaderBytes, 4, xingFrame.begin());
    const char* const marker =
        rateMode == Mp3RateControlMode::ConstantBitrate ? "Info" : "Xing";
    std::copy_n(marker, 4, xingFrame.begin() + xingOffset);

    uint32_t flags = 0x1u;
    if (includeByteCount) {
        flags |= 0x2u;
    }
    if (includeToc) {
        flags |= 0x4u;
    }
    writeBigEndian32(xingFrame.data() + xingOffset + 4, flags);
    writeBigEndian32(xingFrame.data() + xingOffset + 8,
                     static_cast<uint32_t>(audioFrameCount));
    size_t cursor = xingOffset + 12;
    if (includeByteCount) {
        writeBigEndian32(xingFrame.data() + cursor,
                         static_cast<uint32_t>(streamBytes));
        cursor += 4;
    }
    if (includeToc) {
        size_t audioOffset = 0;
        uint64_t audioFrameIndex = 0;
        for (size_t i = 0; i < 100; ++i) {
            const uint64_t targetFrame = i * audioFrameCount / 100;
            while (audioFrameIndex < targetFrame) {
                MpegFrameHeader frame{};
                if (!parseFrameHeader(
                        audioFrames.data() + audioOffset,
                        audioFrames.size() - audioOffset,
                        frame) ||
                    frame.frameBytes > audioFrames.size() - audioOffset) {
                    return makeUnexpected(AudioError{
                        "Could not build Xing seek table from MP3 frames", 0});
                }
                audioOffset += frame.frameBytes;
                ++audioFrameIndex;
            }
            const uint64_t tocValue =
                static_cast<uint64_t>(audioOffset) * 256u / streamBytes;
            xingFrame[cursor + i] = static_cast<uint8_t>(
                std::min<uint64_t>(tocValue, 255u));
        }
        cursor += 100;
    }

    if (writeGaplessInfo) {
        std::copy_n("LAMEaio01", 9, xingFrame.begin() + cursor);
        const uint32_t musicLength = streamSizeFits
            ? static_cast<uint32_t>(streamBytes) : 0;
        writeBigEndian32(xingFrame.data() + cursor + 28, musicLength);
        const uint8_t delayPadding[3] = {
            static_cast<uint8_t>(encoderDelay >> 4),
            static_cast<uint8_t>(((encoderDelay & 0x0Fu) << 4) |
                                 (encoderPadding >> 8)),
            static_cast<uint8_t>(encoderPadding)
        };
        std::copy_n(delayPadding, 3, xingFrame.begin() + cursor + 21);
        const size_t tagCrcOffset = cursor + 34;
        const uint16_t tagCrc = crc16A001(xingFrame.data(), tagCrcOffset);
        xingFrame[tagCrcOffset] = static_cast<uint8_t>(tagCrc >> 8);
        xingFrame[tagCrcOffset + 1] = static_cast<uint8_t>(tagCrc);
    }

    std::vector<uint8_t> result;
    if (xingFrame.size() > result.max_size() - audioFrames.size()) {
        return makeUnexpected(AudioError{"MP3 output size overflow", 0});
    }
    result.reserve(audioFrames.size() + xingFrame.size());
    result.insert(result.end(), xingFrame.begin(), xingFrame.end());
    result.insert(result.end(), audioFrames.begin(), audioFrames.end());
    return result;
}

AudioFormat makeAudioFormat(const StreamInfo& info)
{
    AudioFormat format{};
    format.sampleRateHz = info.sampleRateHz;
    format.channelCount = info.channelCount;
    format.sampleFormat = SampleFormat::Float32;
    format.fileFormat = FileFormat::Mp3;
    format.bitDepth = 0;
    format.bitrateKbps = info.bitrateKbps;
    format.isVbr = info.isVbr;
    format.totalSampleFrames = info.totalSampleFrames;
    return format;
}

} // namespace

struct Mp3Decoder::Impl {
    mpeg_layer3_decoder* decoder = mpeg_layer3_decoder_create();
    std::vector<uint8_t> pending;
    int channels = 0;
    int sampleRate = 0;
    bool prefixHandled = false;
    bool gaplessInfoReady = false;
    size_t leadingTrimFrames = 0;
    size_t trailingTrimFrames = 0;

    ~Impl()
    {
        mpeg_layer3_decoder_destroy(decoder);
    }
};

Mp3Decoder::Mp3Decoder()
    : impl_(std::make_unique<Impl>())
{
}

Mp3Decoder::~Mp3Decoder() = default;
Mp3Decoder::Mp3Decoder(Mp3Decoder&&) noexcept = default;
Mp3Decoder& Mp3Decoder::operator=(Mp3Decoder&&) noexcept = default;

Expected<std::vector<float>, AudioError> Mp3Decoder::decode(
    const uint8_t* bytes,
    size_t byteCount)
{
    if (!impl_ || !impl_->decoder) {
        return makeUnexpected(AudioError{"Could not initialize MP3 decoder", 0});
    }
    if (byteCount > 0 && !bytes) {
        return makeUnexpected(AudioError{"MP3 input buffer is null", 0});
    }
    if (byteCount == 0) {
        return std::vector<float>{};
    }
    if (byteCount > impl_->pending.max_size() - impl_->pending.size()) {
        return makeUnexpected(AudioError{"MP3 input buffer size overflow", 0});
    }

    const bool usingPending = !impl_->pending.empty();
    if (usingPending) {
        impl_->pending.insert(impl_->pending.end(), bytes, bytes + byteCount);
    }
    const uint8_t* const buf = usingPending ? impl_->pending.data() : bytes;
    const size_t bufSize = usingPending ? impl_->pending.size() : byteCount;

    std::vector<float> output;
    size_t offset = 0;

    if (!impl_->prefixHandled) {
        if (bufSize >= 3 &&
            buf[0] == 'I' && buf[1] == 'D' && buf[2] == '3') {
            if (bufSize < 10) {
                if (!usingPending) {
                    impl_->pending.assign(buf, buf + bufSize);
                }
                return output;
            }
            size_t tagBytes = 0;
            for (size_t i = 6; i < 10; ++i) {
                if ((buf[i] & 0x80) != 0) {
                    return makeUnexpected(AudioError{"Invalid ID3v2 header", 0});
                }
                tagBytes = (tagBytes << 7) | buf[i];
            }
            const size_t footerBytes =
                buf[3] == 4 && (buf[5] & 0x10) != 0 ? 10 : 0;
            if (tagBytes > impl_->pending.max_size() - 10 - footerBytes) {
                return makeUnexpected(AudioError{"ID3v2 tag size overflow", 0});
            }
            const size_t tagEnd = 10 + tagBytes + footerBytes;
            if (bufSize < tagEnd) {
                if (!usingPending) {
                    impl_->pending.assign(buf, buf + bufSize);
                }
                return output;
            }
            offset = tagEnd;
        } else if (bufSize < 3 &&
                   (buf[0] == 'I' ||
                    (bufSize == 2 && buf[0] == 'I' && buf[1] == 'D'))) {
            if (!usingPending) {
                impl_->pending.assign(buf, buf + bufSize);
            }
            return output;
        }
        impl_->prefixHandled = true;
    }

    float framePcm[kPcmPerFrame];
    bool reservedOutput = false;
    while (offset < bufSize) {
        MpegFrameHeader frameHeader{};
        while (offset + 4 <= bufSize &&
               !parseFrameHeader(
                   buf + offset,
                   bufSize - offset,
                   frameHeader)) {
            ++offset;
        }
        if (offset + 4 > bufSize) {
            offset = bufSize > 3 ? bufSize - 3 : offset;
            break;
        }
        if (frameHeader.frameBytes > bufSize - offset) {
            break;
        }

        if (!impl_->gaplessInfoReady) {
            StreamInfo info{};
            auto xingResult = inspectXingHeader(
                buf, bufSize, offset, frameHeader, info);
            if (!xingResult) return makeUnexpected(xingResult.error());
            if (*xingResult) {
                info.xingFrameSamples = frameHeader.samplesPerChannel;
                impl_->leadingTrimFrames =
                    static_cast<size_t>(info.xingFrameSamples);
                if (info.hasGaplessInfo) {
                    impl_->leadingTrimFrames +=
                        static_cast<size_t>(info.encoderDelaySamples) +
                        static_cast<size_t>(kGaplessDecoderDelaySamples);
                    if (info.encoderPaddingSamples >
                        kGaplessDecoderDelaySamples) {
                        impl_->trailingTrimFrames =
                            static_cast<size_t>(
                                info.encoderPaddingSamples -
                                kGaplessDecoderDelaySamples);
                    }
                }
            }
            impl_->gaplessInfoReady = true;
        }

        if (!reservedOutput && bufSize - offset >= 1024) {
            size_t estimatedFrames = 0;
            /* Check if the Xing/Info frame carries an exact frame count */
            {
                const uint8_t* const hdr = buf + offset;
                const int ver = static_cast<int>((hdr[1] >> 3) & 0x3u);
                const int chMode = static_cast<int>((hdr[3] >> 6) & 0x3u);
                const size_t crcB = (hdr[1] & 1u) == 0 ? 2 : 0;
                const size_t siB = ver == 3
                    ? (chMode == 3 ? 17 : 32)
                    : (chMode == 3 ? 9 : 17);
                const size_t xPos = offset + 4 + crcB + siB;
                if (xPos + 12 <= offset + frameHeader.frameBytes &&
                    (std::memcmp(buf + xPos, "Xing", 4) == 0 ||
                     std::memcmp(buf + xPos, "Info", 4) == 0)) {
                    const uint32_t xFlags = readBigEndian32(buf + xPos + 4);
                    if ((xFlags & 0x1u) != 0u) {
                        estimatedFrames =
                            static_cast<size_t>(readBigEndian32(buf + xPos + 8)) + 2;
                    }
                }
            }
            if (estimatedFrames == 0) {
                const size_t estFrameBytes = std::max<size_t>(frameHeader.frameBytes, 64);
                estimatedFrames = (bufSize - offset) / estFrameBytes + 4;
            }
            const size_t samplesPerFrame = static_cast<size_t>(
                frameHeader.samplesPerChannel * frameHeader.channelCount);
            if (samplesPerFrame > 0 &&
                estimatedFrames <= output.max_size() / samplesPerFrame) {
                output.reserve(estimatedFrames * samplesPerFrame);
            }
            reservedOutput = true;
        }

        size_t consumed = 0;
        int channels = 0;
        int sampleRate = 0;
        const size_t available = bufSize - offset;
        const int decoded = mpeg_layer3_decoder_decode(
            impl_->decoder,
            buf + offset, available,
            &consumed,
            framePcm,
            &channels,
            &sampleRate);

        if (decoded > 0) {
            if (consumed == 0 || consumed > available ||
                channels < 1 || channels > 2 ||
                sampleRate <= 0 ||
                decoded > static_cast<int>(kPcmPerFrame / channels)) {
                return makeUnexpected(AudioError{
                    "MP3 decoder returned invalid frame dimensions", 0});
            }
            if (impl_->channels != 0 &&
                (channels != impl_->channels || sampleRate != impl_->sampleRate)) {
                return makeUnexpected(AudioError{
                    "MP3 stream changes format while decoding", 0});
            }
            impl_->channels = channels;
            impl_->sampleRate = sampleRate;
            output.insert(output.end(), framePcm,
                          framePcm + static_cast<size_t>(decoded * channels));
            offset += consumed;
            continue;
        }

        if (decoded == 0) {
            if (consumed > 0) {
                if (consumed > available) {
                    return makeUnexpected(AudioError{
                        "MP3 decoder consumed beyond the available frame", 0});
                }
                offset += consumed;
                continue;
            }
            return makeUnexpected(AudioError{
                "MP3 decoder could not decode a complete frame", 0});
        }

        return makeUnexpected(AudioError{
            "MP3 decoder failed with error " + std::to_string(decoded), 0});
    }

    if (usingPending) {
        if (offset > 0) {
            impl_->pending.erase(
                impl_->pending.begin(), impl_->pending.begin() + offset);
        }
    } else if (offset < bufSize) {
        impl_->pending.assign(buf + offset, buf + bufSize);
    }
    return output;
}

Expected<std::vector<float>, AudioError> Mp3Decoder::finish()
{
    if (!impl_) {
        return makeUnexpected(AudioError{"MP3 decoder was moved from", 0});
    }
    if (!impl_->prefixHandled && impl_->pending.size() >= 3 &&
        impl_->pending[0] == 'I' && impl_->pending[1] == 'D' &&
        impl_->pending[2] == '3') {
        return makeUnexpected(AudioError{"Truncated ID3v2 tag at end of input", 0});
    }
    if (!impl_->pending.empty()) {
        MpegFrameHeader header{};
        if (parseFrameHeader(impl_->pending.data(), impl_->pending.size(), header) ||
            (impl_->pending.size() >= 2 &&
             impl_->pending[0] == 0xFF &&
             (impl_->pending[1] & 0xE0) == 0xE0)) {
            return makeUnexpected(AudioError{"Truncated MP3 frame at end of input", 0});
        }
        impl_->pending.clear();
    }
    return std::vector<float>{};
}

void Mp3Decoder::reset()
{
    if (!impl_) {
        return;
    }
    mpeg_layer3_decoder_reset(impl_->decoder);
    impl_->pending.clear();
    impl_->channels = 0;
    impl_->sampleRate = 0;
    impl_->prefixHandled = false;
    impl_->gaplessInfoReady = false;
    impl_->leadingTrimFrames = 0;
    impl_->trailingTrimFrames = 0;
}

void Mp3Decoder::resetForSeek()
{
    if (!impl_) {
        return;
    }
    mpeg_layer3_decoder_reset(impl_->decoder);
    impl_->pending.clear();
    impl_->prefixHandled = true;
    impl_->gaplessInfoReady = true;
}

int Mp3Decoder::channelCount() const
{
    return impl_ ? impl_->channels : 0;
}

int Mp3Decoder::sampleRateHz() const
{
    return impl_ ? impl_->sampleRate : 0;
}

bool Mp3Decoder::gaplessInfoReady() const
{
    return impl_ && impl_->gaplessInfoReady;
}

size_t Mp3Decoder::leadingTrimFrames() const
{
    return impl_ ? impl_->leadingTrimFrames : 0;
}

size_t Mp3Decoder::trailingTrimFrames() const
{
    return impl_ ? impl_->trailingTrimFrames : 0;
}

struct Mp3StreamEncoder::Impl {
    mpeg_layer3_encoder* encoder = nullptr;
    int sampleRateHz = 0;
    int channelCount = 0;
    int samplesPerFrame = 1152;
    Mp3RateControlMode rateMode = Mp3RateControlMode::ConstantBitrate;
    uint8_t xingHeaderBytes[4] = {};
    size_t xingFrameBytes = 0;
    size_t sideInfoBytes = 0;
    uint64_t totalInputFrames = 0;
    uint64_t audioFrameCount = 0;
    uint64_t audioByteCount = 0;
    std::vector<float> clampBuf;
    std::vector<uint8_t> encodeBuf;
    std::vector<uint8_t> frameParseTail;

    ~Impl()
    {
        if (encoder) {
            mpeg_layer3_encoder_destroy(encoder);
            encoder = nullptr;
        }
    }

    void countFrames(const uint8_t* data, size_t size)
    {
        if (size == 0) return;
        audioByteCount += size;
        const uint8_t* ptr = data;
        size_t avail = size;
        if (!frameParseTail.empty()) {
            frameParseTail.insert(frameParseTail.end(), data, data + size);
            ptr = frameParseTail.data();
            avail = frameParseTail.size();
        }
        size_t off = 0;
        while (off + 4 <= avail) {
            MpegFrameHeader hdr{};
            if (!parseFrameHeader(ptr + off, avail - off, hdr)) {
                ++off;
                continue;
            }
            if (hdr.frameBytes > avail - off) break;
            ++audioFrameCount;
            off += hdr.frameBytes;
        }
        if (!frameParseTail.empty()) {
            if (off > 0) {
                frameParseTail.erase(frameParseTail.begin(),
                                     frameParseTail.begin() + static_cast<std::ptrdiff_t>(off));
            }
        } else if (off < avail) {
            frameParseTail.assign(ptr + off, ptr + avail);
        }
    }
};

Mp3StreamEncoder::Mp3StreamEncoder()
    : impl_(std::make_unique<Impl>())
{
}

Mp3StreamEncoder::~Mp3StreamEncoder() = default;
Mp3StreamEncoder::Mp3StreamEncoder(Mp3StreamEncoder&&) noexcept = default;
Mp3StreamEncoder& Mp3StreamEncoder::operator=(Mp3StreamEncoder&&) noexcept = default;

Expected<bool, AudioError> Mp3StreamEncoder::open(
    int sampleRateHz,
    int channelCount,
    int bitrateKbps,
    bool enableCrc,
    Mp3RateControlMode rateMode,
    int vbrQuality)
{
    if (!impl_) impl_ = std::make_unique<Impl>();
    reset();

    constexpr int mpeg1SampleRates[] = {32000, 44100, 48000};
    constexpr int mpeg2SampleRates[] = {8000, 11025, 12000, 16000, 22050, 24000};
    const bool mpeg1 = sampleRateHz >= 32000;
    const bool sampleRateSupported = mpeg1
        ? std::find(std::begin(mpeg1SampleRates), std::end(mpeg1SampleRates), sampleRateHz) != std::end(mpeg1SampleRates)
        : std::find(std::begin(mpeg2SampleRates), std::end(mpeg2SampleRates), sampleRateHz) != std::end(mpeg2SampleRates);
    if (!sampleRateSupported) {
        return makeUnexpected(AudioError{"MP3 encoding supports standard MPEG-1/2/2.5 sample rates", 0});
    }
    if (channelCount != 1 && channelCount != 2) {
        return makeUnexpected(AudioError{"MP3 encoding supports mono or stereo", 0});
    }
    if (rateMode == Mp3RateControlMode::VariableBitrate && (vbrQuality < 0 || vbrQuality > 9)) {
        return makeUnexpected(AudioError{"MP3 VBR quality must be between 0 and 9", 0});
    }
    const int* bitrateBegin = mpeg1 ? std::begin(kMpeg1Bitrates) : std::begin(kMpeg2Bitrates);
    const int* bitrateEnd = mpeg1 ? std::end(kMpeg1Bitrates) : std::end(kMpeg2Bitrates);
    const int minimumBitrate = mpeg1 ? 32 : 8;
    const int maximumBitrate = mpeg1 ? 320 : 160;
    if (rateMode == Mp3RateControlMode::VariableBitrate && bitrateKbps == 0) {
        bitrateKbps = mpeg1 ? 192 : 128;
    }
    const bool validBitrate = rateMode == Mp3RateControlMode::AverageBitrate
        ? bitrateKbps >= minimumBitrate && bitrateKbps <= maximumBitrate
        : (rateMode == Mp3RateControlMode::VariableBitrate ||
           std::find(bitrateBegin, bitrateEnd, bitrateKbps) != bitrateEnd);
    if (!validBitrate) {
        return makeUnexpected(AudioError{"Unsupported MP3 bitrate for the selected MPEG version", 0});
    }

    mpeg_layer3_encoder_config config{};
    config.sample_rate = sampleRateHz;
    config.channels = channelCount;
    switch (rateMode) {
        case Mp3RateControlMode::ConstantBitrate: config.rate_mode = MPEG_LAYER3_RATE_MODE_CBR; break;
        case Mp3RateControlMode::AverageBitrate:  config.rate_mode = MPEG_LAYER3_RATE_MODE_ABR; break;
        case Mp3RateControlMode::VariableBitrate: config.rate_mode = MPEG_LAYER3_RATE_MODE_VBR; break;
        default: return makeUnexpected(AudioError{"Unsupported MP3 rate mode", 0});
    }
    config.bitrate_kbps = bitrateKbps;
    config.vbr_quality = vbrQuality;
    config.channel_mode_hint = channelCount == 1 ? MPEG_LAYER3_CHANNEL_MONO : MPEG_LAYER3_CHANNEL_JOINT_STEREO;
    config.pcm_format = MPEG_LAYER3_PCM_FORMAT_FLOAT32;
    config.enable_crc = enableCrc ? 1 : 0;
    config.enable_xing_header = 0;
    config.enable_gapless_info = 0;
    config.simd_override = -1;

    impl_->encoder = mpeg_layer3_encoder_create(&config);
    if (!impl_->encoder) {
        return makeUnexpected(AudioError{"MP3 encoder rejected the requested configuration", 0});
    }

    impl_->sampleRateHz = sampleRateHz;
    impl_->channelCount = channelCount;
    impl_->rateMode = rateMode;
    impl_->samplesPerFrame = mpeg1 ? 1152 : 576;

    // Precompute the exact leading Xing/Info+gapless frame header & size
    const int versionBits = mpeg1 ? 3 : (sampleRateHz >= 16000 ? 2 : 0);
    int srIndex = 0;
    if (sampleRateHz == 44100 || sampleRateHz == 22050 || sampleRateHz == 11025) srIndex = 0;
    else if (sampleRateHz == 48000 || sampleRateHz == 24000 || sampleRateHz == 12000) srIndex = 1;
    else srIndex = 2;
    const int channelModeBits = channelCount == 1 ? 3 : 1;
    impl_->sideInfoBytes = versionBits == 3
        ? (channelCount == 1 ? 17 : 32)
        : (channelCount == 1 ? 9 : 17);
    const size_t minBytes = 4 + impl_->sideInfoBytes + 8 + 4 + 4 + 36;
    const size_t bitrateCount = mpeg1 ? std::size(kMpeg1Bitrates) : std::size(kMpeg2Bitrates);

    int startBrIdx = 1;
    for (size_t i = 0; i < bitrateCount; ++i) {
        if (bitrateBegin[i] >= bitrateKbps) {
            startBrIdx = static_cast<int>(i + 1);
            break;
        }
    }
    impl_->xingFrameBytes = 0;
    for (int brIdx = startBrIdx; brIdx <= static_cast<int>(bitrateCount); ++brIdx) {
        uint8_t hdr[4] = {
            0xFFu,
            static_cast<uint8_t>(0xE0u | (versionBits << 3) | (1u << 1) | 1u),
            static_cast<uint8_t>((brIdx << 4) | (srIndex << 2)),
            static_cast<uint8_t>(channelModeBits << 6)
        };
        MpegFrameHeader parsed{};
        if (parseFrameHeader(hdr, sizeof(hdr), parsed) && parsed.frameBytes >= minBytes) {
            std::copy_n(hdr, 4, impl_->xingHeaderBytes);
            impl_->xingFrameBytes = parsed.frameBytes;
            break;
        }
    }
    return true;
}

size_t Mp3StreamEncoder::xingPlaceholderBytes() const
{
    return impl_ ? impl_->xingFrameBytes : 0;
}

Expected<std::vector<uint8_t>, AudioError> Mp3StreamEncoder::encodeChunk(
    const float* pcmSamples,
    size_t sampleFrameCount)
{
    if (!impl_ || !impl_->encoder) {
        return makeUnexpected(AudioError{"MP3 stream encoder is not open", 0});
    }
    if (sampleFrameCount == 0) {
        return std::vector<uint8_t>{};
    }
    if (!pcmSamples) {
        return makeUnexpected(AudioError{"MP3 encoder input samples are null", 0});
    }
    const size_t channels = static_cast<size_t>(impl_->channelCount);
    if (sampleFrameCount > std::numeric_limits<size_t>::max() / channels) {
        return makeUnexpected(AudioError{"MP3 stream chunk size overflow", 0});
    }
    const size_t totalValues = sampleFrameCount * channels;
    impl_->clampBuf.resize(totalValues);
    for (size_t i = 0; i < totalValues; ++i) {
        const float sample = pcmSamples[i];
        if (!std::isfinite(sample)) {
            return makeUnexpected(AudioError{"PCM input contains a non-finite value", 0});
        }
        impl_->clampBuf[i] = std::clamp(sample, -1.0f, 1.0f);
    }

    const size_t neededOut = std::max<size_t>(
        (sampleFrameCount / 576 + 8) * 1536, kMaxEncodedChunkBytes);
    if (impl_->encodeBuf.size() < neededOut) {
        impl_->encodeBuf.resize(neededOut);
    }

    const size_t written = mpeg_layer3_encoder_encode(
        impl_->encoder,
        impl_->clampBuf.data(),
        sampleFrameCount,
        impl_->encodeBuf.data(),
        impl_->encodeBuf.size());
    if (written == static_cast<size_t>(-1)) {
        return makeUnexpected(AudioError{"MP3 encoder failed to encode chunk", 0});
    }

    impl_->totalInputFrames += sampleFrameCount;
    impl_->countFrames(impl_->encodeBuf.data(), written);
    return std::vector<uint8_t>(impl_->encodeBuf.begin(),
                                impl_->encodeBuf.begin() + static_cast<std::ptrdiff_t>(written));
}

Expected<std::vector<uint8_t>, AudioError> Mp3StreamEncoder::flush()
{
    if (!impl_ || !impl_->encoder) {
        return makeUnexpected(AudioError{"MP3 stream encoder is not open", 0});
    }
    if (impl_->encodeBuf.size() < kMaxEncodedChunkBytes) {
        impl_->encodeBuf.resize(kMaxEncodedChunkBytes);
    }
    const size_t flushed = mpeg_layer3_encoder_flush(
        impl_->encoder,
        impl_->encodeBuf.data(),
        impl_->encodeBuf.size());
    if (flushed == static_cast<size_t>(-1)) {
        return makeUnexpected(AudioError{"MP3 encoder failed to flush final frame", 0});
    }
    impl_->countFrames(impl_->encodeBuf.data(), flushed);
    return std::vector<uint8_t>(impl_->encodeBuf.begin(),
                                impl_->encodeBuf.begin() + static_cast<std::ptrdiff_t>(flushed));
}

Expected<std::vector<uint8_t>, AudioError> Mp3StreamEncoder::buildXingFrame(bool writeGaplessInfo) const
{
    if (!impl_ || impl_->xingFrameBytes == 0) {
        return std::vector<uint8_t>{};
    }
    std::vector<uint8_t> frame(impl_->xingFrameBytes, 0);
    std::copy_n(impl_->xingHeaderBytes, 4, frame.begin());
    const size_t xingOffset = 4 + impl_->sideInfoBytes;
    const char* const marker =
        impl_->rateMode == Mp3RateControlMode::ConstantBitrate ? "Info" : "Xing";
    std::copy_n(marker, 4, frame.begin() + static_cast<std::ptrdiff_t>(xingOffset));

    const uint64_t totalStreamBytes = impl_->audioByteCount + impl_->xingFrameBytes;
    const bool streamFits32 = totalStreamBytes <= std::numeric_limits<uint32_t>::max();
    uint32_t flags = 0x1u | (streamFits32 ? 0x2u : 0u);
    writeBigEndian32(frame.data() + xingOffset + 4, flags);
    writeBigEndian32(frame.data() + xingOffset + 8,
                     static_cast<uint32_t>(std::min<uint64_t>(
                         impl_->audioFrameCount, std::numeric_limits<uint32_t>::max())));
    size_t cursor = xingOffset + 12;
    if (streamFits32) {
        writeBigEndian32(frame.data() + cursor, static_cast<uint32_t>(totalStreamBytes));
        cursor += 4;
    }

    const uint64_t totalEncodedSamples =
        impl_->audioFrameCount * static_cast<uint64_t>(impl_->samplesPerFrame);
    constexpr uint64_t encoderDelay =
        MPEG_LAYER3_ENCODER_OUTPUT_DELAY_SAMPLES - kGaplessDecoderDelaySamples;
    if (writeGaplessInfo &&
        impl_->totalInputFrames > 0 &&
        totalEncodedSamples >= impl_->totalInputFrames + encoderDelay &&
        impl_->xingFrameBytes - cursor >= 36) {
        const uint64_t encoderPadding =
            totalEncodedSamples - impl_->totalInputFrames - encoderDelay;
        if (encoderPadding <= 0x0FFFu) {
            std::copy_n("LAMEaio01", 9, frame.begin() + static_cast<std::ptrdiff_t>(cursor));
            writeBigEndian32(frame.data() + cursor + 28,
                             streamFits32 ? static_cast<uint32_t>(totalStreamBytes) : 0u);
            frame[cursor + 21] = static_cast<uint8_t>(encoderDelay >> 4);
            frame[cursor + 22] = static_cast<uint8_t>(
                ((encoderDelay & 0x0Fu) << 4) | (encoderPadding >> 8));
            frame[cursor + 23] = static_cast<uint8_t>(encoderPadding);
            const size_t tagCrcOffset = cursor + 34;
            const uint16_t tagCrc = crc16A001(frame.data(), tagCrcOffset);
            frame[tagCrcOffset] = static_cast<uint8_t>(tagCrc >> 8);
            frame[tagCrcOffset + 1] = static_cast<uint8_t>(tagCrc);
        }
    }
    return frame;
}

void Mp3StreamEncoder::reset()
{
    if (!impl_) return;
    if (impl_->encoder) {
        mpeg_layer3_encoder_destroy(impl_->encoder);
        impl_->encoder = nullptr;
    }
    impl_->sampleRateHz = 0;
    impl_->channelCount = 0;
    impl_->xingFrameBytes = 0;
    impl_->sideInfoBytes = 0;
    impl_->totalInputFrames = 0;
    impl_->audioFrameCount = 0;
    impl_->audioByteCount = 0;
    impl_->frameParseTail.clear();
}

Expected<std::vector<uint8_t>, AudioError> Mp3Codec::encode(
    const float* pcmSamples,
    int64_t sampleFrameCount,
    int sampleRateHz,
    int channelCount,
    int bitrateKbps,
    bool enableCrc,
    Mp3RateControlMode rateMode,
    int vbrQuality,
    bool writeXingHeader,
    bool writeGaplessInfo) const
{
    if (!pcmSamples || sampleFrameCount <= 0) {
        return makeUnexpected(AudioError{"MP3 encoder requires non-empty PCM input", 0});
    }
    if (writeGaplessInfo && !writeXingHeader) {
        return makeUnexpected(AudioError{
            "MP3 gapless metadata requires a Xing/Info header", 0});
    }
    constexpr int mpeg1SampleRates[] = {32000, 44100, 48000};
    constexpr int mpeg2SampleRates[] = {
        8000, 11025, 12000, 16000, 22050, 24000
    };
    const bool mpeg1 = sampleRateHz >= 32000;
    const bool sampleRateSupported = mpeg1
        ? std::find(std::begin(mpeg1SampleRates), std::end(mpeg1SampleRates),
                    sampleRateHz) != std::end(mpeg1SampleRates)
        : std::find(std::begin(mpeg2SampleRates), std::end(mpeg2SampleRates),
                    sampleRateHz) != std::end(mpeg2SampleRates);
    if (!sampleRateSupported) {
        return makeUnexpected(AudioError{
            "MP3 encoding supports standard MPEG-1/2/2.5 sample rates", 0});
    }
    if (channelCount != 1 && channelCount != 2) {
        return makeUnexpected(AudioError{"MP3 encoding supports mono or stereo", 0});
    }
    if (rateMode == Mp3RateControlMode::VariableBitrate &&
        (vbrQuality < 0 || vbrQuality > 9)) {
        return makeUnexpected(AudioError{
            "MP3 VBR quality must be between 0 and 9", 0});
    }
    const int* bitrateBegin = mpeg1
        ? std::begin(kMpeg1Bitrates) : std::begin(kMpeg2Bitrates);
    const int* bitrateEnd = mpeg1
        ? std::end(kMpeg1Bitrates) : std::end(kMpeg2Bitrates);
    const int minimumBitrate = mpeg1 ? 32 : 8;
    const int maximumBitrate = mpeg1 ? 320 : 160;
    const bool validBitrate = rateMode == Mp3RateControlMode::AverageBitrate
        ? bitrateKbps >= minimumBitrate && bitrateKbps <= maximumBitrate
        : std::find(bitrateBegin, bitrateEnd, bitrateKbps) != bitrateEnd;
    if (!validBitrate) {
        return makeUnexpected(AudioError{
            rateMode == Mp3RateControlMode::AverageBitrate
                ? "MP3 ABR target is outside the selected MPEG version's range"
                : "Unsupported MP3 bitrate for the selected MPEG version", 0});
    }

    const uint64_t frames = static_cast<uint64_t>(sampleFrameCount);
    if (frames > std::numeric_limits<size_t>::max() /
                     static_cast<size_t>(channelCount)) {
        return makeUnexpected(AudioError{"PCM input size overflow", 0});
    }

    mpeg_layer3_encoder_config config{};
    config.sample_rate = sampleRateHz;
    config.channels = channelCount;
    switch (rateMode) {
        case Mp3RateControlMode::ConstantBitrate:
            config.rate_mode = MPEG_LAYER3_RATE_MODE_CBR;
            break;
        case Mp3RateControlMode::AverageBitrate:
            config.rate_mode = MPEG_LAYER3_RATE_MODE_ABR;
            break;
        case Mp3RateControlMode::VariableBitrate:
            config.rate_mode = MPEG_LAYER3_RATE_MODE_VBR;
            break;
        default:
            return makeUnexpected(AudioError{"Unsupported MP3 rate mode", 0});
    }
    config.bitrate_kbps = bitrateKbps;
    config.vbr_quality = vbrQuality;
    config.channel_mode_hint = channelCount == 1
        ? MPEG_LAYER3_CHANNEL_MONO : MPEG_LAYER3_CHANNEL_JOINT_STEREO;
    config.pcm_format = MPEG_LAYER3_PCM_FORMAT_FLOAT32;
    config.enable_crc = enableCrc ? 1 : 0;
    config.enable_xing_header = 0;
    config.enable_gapless_info = 0;
    config.simd_override = -1;

    mpeg_layer3_encoder* encoder = mpeg_layer3_encoder_create(&config);
    if (!encoder) {
        return makeUnexpected(AudioError{
            "MP3 encoder rejected the requested configuration", 0});
    }

    constexpr size_t kFramesPerChunk = 256;
    constexpr size_t kMaxMp3FrameBytes = 1536;
    const size_t chunkSampleFrames = std::min<size_t>(
        static_cast<size_t>(frames), kFramesPerChunk * 1152);
    const size_t chunkOutBytes =
        (chunkSampleFrames / 576 + 8) * kMaxMp3FrameBytes;

    std::vector<uint8_t> output;
    std::vector<float> pcmChunk;
    std::vector<uint8_t> encodedChunk;
    try {
        pcmChunk.resize(chunkSampleFrames * static_cast<size_t>(channelCount));
        encodedChunk.resize(std::max<size_t>(chunkOutBytes, kMaxEncodedChunkBytes));
    } catch (const std::bad_alloc&) {
        mpeg_layer3_encoder_destroy(encoder);
        return makeUnexpected(AudioError{
            "Insufficient memory for MP3 encoder input buffer", 0});
    } catch (const std::length_error&) {
        mpeg_layer3_encoder_destroy(encoder);
        return makeUnexpected(AudioError{
            "MP3 encoder input buffer exceeds container limits", 0});
    }
    size_t position = 0;
    const size_t totalFrames = static_cast<size_t>(frames);
    const size_t channels = static_cast<size_t>(channelCount);

    while (position < totalFrames) {
        const size_t count = std::min<size_t>(chunkSampleFrames, totalFrames - position);
        const size_t values = count * channels;
        for (size_t i = 0; i < values; ++i) {
            const float sample = pcmSamples[position * channels + i];
            if (!std::isfinite(sample)) {
                mpeg_layer3_encoder_destroy(encoder);
                return makeUnexpected(AudioError{"PCM input contains a non-finite value", 0});
            }
            pcmChunk[i] = std::clamp(sample, -1.0f, 1.0f);
        }

        const size_t written = mpeg_layer3_encoder_encode(
            encoder, pcmChunk.data(), count,
            encodedChunk.data(), encodedChunk.size());
        if (written == static_cast<size_t>(-1)) {
            mpeg_layer3_encoder_destroy(encoder);
            return makeUnexpected(AudioError{"MP3 encoder failed to encode a frame", 0});
        }
        output.insert(output.end(), encodedChunk.begin(),
                      encodedChunk.begin() + written);
        position += count;
    }

    const size_t flushed = mpeg_layer3_encoder_flush(
        encoder, encodedChunk.data(), encodedChunk.size());
    mpeg_layer3_encoder_destroy(encoder);
    if (flushed == static_cast<size_t>(-1)) {
        return makeUnexpected(AudioError{"MP3 encoder failed to flush its final frame", 0});
    }
    output.insert(output.end(), encodedChunk.begin(),
                  encodedChunk.begin() + flushed);
    if (output.empty()) {
        return makeUnexpected(AudioError{"MP3 encoder produced no output", 0});
    }
    if (writeXingHeader) {
        return addXingInfoHeader(
            output, sampleFrameCount, rateMode, writeGaplessInfo);
    }
    return output;
}

Expected<AudioData, AudioError> Mp3Codec::decode(
    std::span<const uint8_t> bytes) const
{
    if (bytes.empty()) {
        return makeUnexpected(AudioError{"MP3 input buffer is empty", 0});
    }
    auto infoResult = inspectFrames(bytes);
    if (!infoResult) {
        return makeUnexpected(infoResult.error());
    }

    StreamInfo info = *infoResult;
    size_t offset = 0;
    if (!skipId3v2(bytes, offset)) {
        return makeUnexpected(AudioError{"Invalid or truncated ID3v2 tag", 0});
    }

    size_t frontTrim = static_cast<size_t>(info.xingFrameSamples);
    size_t endTrim = 0;
    if (info.hasGaplessInfo) {
        frontTrim += static_cast<size_t>(info.encoderDelaySamples) +
                     static_cast<size_t>(kGaplessDecoderDelaySamples);
        endTrim = info.encoderPaddingSamples > kGaplessDecoderDelaySamples
            ? static_cast<size_t>(info.encoderPaddingSamples -
                                  kGaplessDecoderDelaySamples)
            : 0;
    }

    mpeg_layer3_decoder* rawDec = mpeg_layer3_decoder_create();
    if (!rawDec) {
        return makeUnexpected(AudioError{"Could not initialize MP3 decoder", 0});
    }

    std::vector<float> output;
    if (info.totalSampleFrames > 0 && info.channelCount > 0) {
        const size_t expectedFrames =
            static_cast<size_t>(info.totalSampleFrames) + endTrim;
        const size_t ch = static_cast<size_t>(info.channelCount);
        if (expectedFrames <= output.max_size() / ch) {
            output.reserve(expectedFrames * ch);
        }
    }

    const uint8_t* const buf = bytes.data();
    const size_t bufSize = bytes.size();
    float framePcm[kPcmPerFrame];
    int decChannels = 0;
    int decSampleRate = 0;
    size_t totalDecodedFrames = 0;
    size_t remainingFrontTrim = frontTrim;

    while (offset < bufSize) {
        MpegFrameHeader frameHeader{};
        while (offset + 4 <= bufSize &&
               !parseFrameHeader(buf + offset, bufSize - offset, frameHeader)) {
            ++offset;
        }
        if (offset + 4 > bufSize) {
            offset = bufSize > 3 ? bufSize - 3 : offset;
            break;
        }
        if (frameHeader.frameBytes > bufSize - offset) {
            break;
        }

        size_t consumed = 0;
        int channels = 0;
        int sampleRate = 0;
        const size_t available = bufSize - offset;
        const int decoded = mpeg_layer3_decoder_decode(
            rawDec,
            buf + offset, available,
            &consumed,
            framePcm,
            &channels,
            &sampleRate);

        if (decoded > 0) {
            if (consumed == 0 || consumed > available ||
                channels < 1 || channels > 2 ||
                sampleRate <= 0 ||
                decoded > static_cast<int>(kPcmPerFrame / channels)) {
                mpeg_layer3_decoder_destroy(rawDec);
                return makeUnexpected(AudioError{
                    "MP3 decoder returned invalid frame dimensions", 0});
            }
            if (decChannels != 0 &&
                (channels != decChannels || sampleRate != decSampleRate)) {
                mpeg_layer3_decoder_destroy(rawDec);
                return makeUnexpected(AudioError{
                    "MP3 stream changes format while decoding", 0});
            }
            decChannels = channels;
            decSampleRate = sampleRate;

            const size_t frameSamples = static_cast<size_t>(decoded);
            totalDecodedFrames += frameSamples;
            if (remainingFrontTrim >= frameSamples) {
                remainingFrontTrim -= frameSamples;
            } else {
                const size_t skip = remainingFrontTrim;
                remainingFrontTrim = 0;
                const size_t ch = static_cast<size_t>(channels);
                output.insert(output.end(),
                              framePcm + skip * ch,
                              framePcm + frameSamples * ch);
            }
            offset += consumed;
            continue;
        }

        if (decoded == 0) {
            if (consumed > 0) {
                if (consumed > available) {
                    mpeg_layer3_decoder_destroy(rawDec);
                    return makeUnexpected(AudioError{
                        "MP3 decoder consumed beyond the available frame", 0});
                }
                offset += consumed;
                continue;
            }
            mpeg_layer3_decoder_destroy(rawDec);
            return makeUnexpected(AudioError{
                "MP3 decoder could not decode a complete frame", 0});
        }

        mpeg_layer3_decoder_destroy(rawDec);
        return makeUnexpected(AudioError{
            "MP3 decoder failed with error " + std::to_string(decoded), 0});
    }

    mpeg_layer3_decoder_destroy(rawDec);

    /* Validate trailing bytes identically to Mp3Decoder::finish() */
    if (offset < bufSize) {
        const size_t rem = bufSize - offset;
        MpegFrameHeader tailHdr{};
        if (parseFrameHeader(buf + offset, rem, tailHdr) ||
            (rem >= 2 && buf[offset] == 0xFF && (buf[offset + 1] & 0xE0) == 0xE0)) {
            return makeUnexpected(AudioError{"Truncated MP3 frame at end of input", 0});
        }
    }

    if (decChannels == 0 || decSampleRate == 0 || totalDecodedFrames == 0) {
        return makeUnexpected(AudioError{"MP3 stream contains no decodable audio", 0});
    }
    if (frontTrim > totalDecodedFrames || endTrim > totalDecodedFrames - frontTrim) {
        return makeUnexpected(AudioError{"Invalid Xing/Info trim values", 0});
    }
    const size_t ch = static_cast<size_t>(decChannels);
    const size_t retainedFrames = totalDecodedFrames - frontTrim - endTrim;
    if (output.size() > retainedFrames * ch) {
        output.resize(retainedFrames * ch);
    }

    AudioData result;
    result.samples = std::move(output);
    info.sampleRateHz = decSampleRate;
    info.channelCount = decChannels;
    info.totalSampleFrames = static_cast<int64_t>(retainedFrames);
    result.format = makeAudioFormat(info);
    return result;
}

Expected<AudioData, AudioError> Mp3Codec::decode(
    const std::filesystem::path& filePath) const
{
    auto fileResult = readFileBytes(filePath);
    if (!fileResult) {
        return makeUnexpected(fileResult.error());
    }
    return decode(std::span<const uint8_t>{*fileResult});
}

Expected<AudioFormat, AudioError> Mp3Codec::readFormat(
    std::span<const uint8_t> bytes) const
{
    if (bytes.empty()) {
        return makeUnexpected(AudioError{"MP3 input buffer is empty", 0});
    }
    auto infoResult = inspectFrames(bytes);
    if (!infoResult) {
        return makeUnexpected(infoResult.error());
    }
    return makeAudioFormat(*infoResult);
}

namespace {

Expected<Mp3SeekIndex, AudioError> scanMp3FileStream(
    const std::filesystem::path& filePath,
    bool recordFrames)
{
    errno = 0;
    std::ifstream file(filePath, std::ios::binary | std::ios::ate);
    if (!file) {
        return makeUnexpected(AudioError{"Failed to open MP3 file", errno});
    }
    const std::streampos endPos = file.tellg();
    if (endPos < 0) {
        return makeUnexpected(AudioError{"Failed to determine MP3 file size", errno});
    }
    const uint64_t fileSize = static_cast<uint64_t>(endPos);
    if (fileSize == 0) {
        return makeUnexpected(AudioError{"MP3 input buffer is empty", 0});
    }

    uint64_t fileOffset = 0;
    file.seekg(0, std::ios::beg);
    if (fileSize >= 3) {
        uint8_t id3Hdr[10]{};
        const size_t probeLen = static_cast<size_t>(std::min<uint64_t>(fileSize, 10));
        file.read(reinterpret_cast<char*>(id3Hdr), static_cast<std::streamsize>(probeLen));
        if (static_cast<size_t>(file.gcount()) != probeLen) {
            return makeUnexpected(AudioError{"Failed to read MP3 header", errno});
        }
        if (id3Hdr[0] == 'I' && id3Hdr[1] == 'D' && id3Hdr[2] == '3') {
            if (probeLen < 10) {
                return makeUnexpected(AudioError{"Invalid or truncated ID3v2 tag", 0});
            }
            uint64_t tagBytes = 0;
            for (size_t i = 6; i < 10; ++i) {
                if ((id3Hdr[i] & 0x80u) != 0u) {
                    return makeUnexpected(AudioError{"Invalid or truncated ID3v2 tag", 0});
                }
                tagBytes = (tagBytes << 7) | id3Hdr[i];
            }
            const uint64_t footerBytes =
                (id3Hdr[3] == 4 && (id3Hdr[5] & 0x10u) != 0u) ? 10u : 0u;
            if (tagBytes > fileSize || 10u + footerBytes > fileSize - tagBytes) {
                return makeUnexpected(AudioError{"Invalid or truncated ID3v2 tag", 0});
            }
            fileOffset = 10u + tagBytes + footerBytes;
        }
    }

    if (fileOffset > static_cast<uint64_t>(std::numeric_limits<std::streamoff>::max())) {
        return makeUnexpected(AudioError{"MP3 offset exceeds stream limits", 0});
    }
    file.clear();
    file.seekg(static_cast<std::streamoff>(fileOffset), std::ios::beg);
    if (!file) {
        return makeUnexpected(AudioError{"Failed to seek past ID3v2 tag", errno});
    }

    Mp3SeekIndex index;
    StreamInfo info{};
    int firstBitrate = 0;
    int64_t bitrateSum = 0;
    int64_t frameCount = 0;

    constexpr size_t kChunkBytes = 65536;
    std::vector<uint8_t> buf;
    buf.reserve(kChunkBytes + 4096);
    uint64_t bufFileStart = fileOffset;
    bool eof = false;

    while (true) {
        if (!eof && buf.size() < 4096) {
            const size_t prevSize = buf.size();
            buf.resize(prevSize + kChunkBytes);
            file.read(reinterpret_cast<char*>(buf.data() + prevSize),
                      static_cast<std::streamsize>(kChunkBytes));
            const size_t got = static_cast<size_t>(file.gcount());
            buf.resize(prevSize + got);
            if (got == 0) {
                if (file.bad()) {
                    return makeUnexpected(AudioError{"Failed to read MP3 file", errno});
                }
                eof = true;
            }
        }

        size_t pos = 0;
        const size_t avail = buf.size();
        while (pos + 4 <= avail) {
            MpegFrameHeader header{};
            if (!parseFrameHeader(buf.data() + pos, avail - pos, header)) {
                ++pos;
                continue;
            }
            if (header.frameBytes > avail - pos) {
                if (eof) {
                    pos = avail;
                }
                break;
            }

            if (frameCount == 0) {
                info.sampleRateHz = header.sampleRateHz;
                info.channelCount = header.channelCount;
                firstBitrate = header.bitrateKbps;
                auto xingResult = inspectXingHeader(
                    buf.data(), avail, pos, header, info);
                if (!xingResult) {
                    return makeUnexpected(xingResult.error());
                }
                if (*xingResult) {
                    info.xingFrameSamples = header.samplesPerChannel;
                }
            } else if (header.sampleRateHz != info.sampleRateHz ||
                       header.channelCount != info.channelCount) {
                return makeUnexpected(AudioError{
                    "MP3 stream changes sample rate or channel count between frames", 0});
            }
            if (header.bitrateKbps != firstBitrate) {
                info.isVbr = true;
            }
            if (frameCount > (std::numeric_limits<int64_t>::max() /
                              header.samplesPerChannel)) {
                return makeUnexpected(AudioError{"MP3 sample count overflow", 0});
            }

            if (recordFrames) {
                index.frames.push_back(Mp3SeekEntry{
                    bufFileStart + static_cast<uint64_t>(pos),
                    info.totalSampleFrames});
            }
            info.totalSampleFrames += header.samplesPerChannel;
            bitrateSum += header.bitrateKbps;
            ++frameCount;
            pos += header.frameBytes;
        }

        if (eof) {
            break;
        }
        if (pos == 0 && avail >= 4096) {
            // Shouldn't happen since max MP3 frame is <= 2889 bytes, guard against stall.
            pos = 1;
        }
        if (pos > 0) {
            buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(pos));
            bufFileStart += static_cast<uint64_t>(pos);
        }
    }

    if (frameCount == 0) {
        return makeUnexpected(AudioError{"No valid MPEG Layer III frames found", 0});
    }

    size_t leadingTrim = static_cast<size_t>(info.xingFrameSamples);
    size_t trailingTrim = 0;
    if (info.hasGaplessInfo) {
        leadingTrim += static_cast<size_t>(info.encoderDelaySamples) +
                       static_cast<size_t>(kGaplessDecoderDelaySamples);
        if (info.encoderPaddingSamples > kGaplessDecoderDelaySamples) {
            trailingTrim = static_cast<size_t>(
                info.encoderPaddingSamples - kGaplessDecoderDelaySamples);
        }
    }
    const int64_t totalTrim =
        static_cast<int64_t>(leadingTrim) + static_cast<int64_t>(trailingTrim);
    if (totalTrim > info.totalSampleFrames) {
        return makeUnexpected(AudioError{"Invalid Xing/Info sample counts", 0});
    }

    index.totalRawSamples = info.totalSampleFrames;
    index.leadingTrimFrames = leadingTrim;
    index.trailingTrimFrames = trailingTrim;
    info.totalSampleFrames -= totalTrim;
    info.bitrateKbps = static_cast<int>(
        (bitrateSum + frameCount / 2) / frameCount);
    index.totalPlayableSamples = info.totalSampleFrames;
    index.format = makeAudioFormat(info);
    return index;
}

} // namespace

Expected<AudioFormat, AudioError> Mp3Codec::readFormat(
    const std::filesystem::path& filePath) const
{
    auto scanned = scanMp3FileStream(filePath, false);
    if (!scanned) {
        return makeUnexpected(scanned.error());
    }
    return scanned->format;
}

Expected<Mp3SeekIndex, AudioError> Mp3Codec::buildSeekIndex(
    const std::filesystem::path& filePath) const
{
    return scanMp3FileStream(filePath, true);
}

} // namespace audio_io::mp3
