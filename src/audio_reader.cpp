// audio_reader.cpp - Main audio reader implementation
// Part of audio-io-1.0.0
// Cross-platform, C++20

#include "audio_io/audio_reader.h"
#include "audio_io/ogg.h"
#include "audio_io/vorbis.h"
#include "audio_io/containers.h"
#include "audio_io/codec_backend.h"
#include "io/file_reader.h"
#include "resampler/sinc_resampler.h"
#include "wave/wave_decoder.h"
#include "mp3/mpeg_layer3_codec.h"
#include "metadata/id3v2_reader.h"
#include "metadata/riff_metadata_reader.h"
#include "metadata/flac_metadata_adapter.h"
#include "audio_io/flac.h"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cctype>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <utility>

namespace audio_io {
namespace {

uint32_t defaultChannelMaskForCount(int channels) {
    switch (channels) {
        case 1: return 0x04u;
        case 2: return 0x03u;
        case 3: return 0x07u;
        case 4: return 0x33u;
        case 5: return 0x37u;
        case 6: return 0x3Fu;
        case 7: return 0x70Fu;
        case 8: return 0x63Fu;
        default: return 0u;
    }
}

Expected<AudioFormat, AudioError> readOggOpusFormat(std::span<const uint8_t> data) {
    ogg::OggStreamDemuxer demuxer;
    auto count = demuxer.feed(data);
    if (!count) return makeUnexpected(count.error());
    ogg::OggPacket pkt;
    bool foundHead = false;
    AudioFormat fmt{};
    uint32_t targetSerial = 0;
    uint16_t preSkip = 0;
    uint64_t lastGranule = 0;
    while (demuxer.popPacket(pkt)) {
        if (!foundHead && pkt.isBos && pkt.codec == CodecId::Opus) {
            if (pkt.data.size() < 19 || std::memcmp(pkt.data.data(), "OpusHead", 8) != 0) {
                return makeUnexpected(AudioError{"Invalid OpusHead packet", 0});
            }
            targetSerial = pkt.serialNumber;
            fmt.fileFormat = FileFormat::OggOpus;
            fmt.containerFormat = ContainerFormat::Ogg;
            fmt.codecId = CodecId::Opus;
            fmt.sampleRateHz = 48000;
            fmt.channelCount = static_cast<int>(pkt.data[9]);
            fmt.channelMask = defaultChannelMaskForCount(fmt.channelCount);
            fmt.sampleFormat = SampleFormat::Float32;
            fmt.bitDepth = 32;
            fmt.isVbr = true;
            preSkip = static_cast<uint16_t>(pkt.data[10]) |
                      (static_cast<uint16_t>(pkt.data[11]) << 8);
            foundHead = true;
        } else if (foundHead && pkt.serialNumber == targetSerial) {
            if (pkt.granulePosition != ~uint64_t{0} && pkt.granulePosition > lastGranule) {
                lastGranule = pkt.granulePosition;
            }
        }
    }
    if (!foundHead) {
        return makeUnexpected(AudioError{"Missing OpusHead packet in Ogg stream", 0});
    }
    if (lastGranule > preSkip) {
        fmt.totalSampleFrames = static_cast<int64_t>(lastGranule - preSkip);
    }
    return fmt;
}

Expected<AudioMetadata, AudioError> readOggOpusMetadata(std::span<const uint8_t> data) {
    ogg::OggStreamDemuxer demuxer;
    auto count = demuxer.feed(data);
    if (!count) return makeUnexpected(count.error());
    ogg::OggPacket pkt;
    uint32_t targetSerial = 0;
    bool foundHead = false;
    while (demuxer.popPacket(pkt)) {
        if (!foundHead && pkt.isBos && pkt.codec == CodecId::Opus) {
            targetSerial = pkt.serialNumber;
            foundHead = true;
        } else if (foundHead && pkt.serialNumber == targetSerial &&
                   pkt.data.size() >= 8 && std::memcmp(pkt.data.data(), "OpusTags", 8) == 0) {
            auto parsed = ogg::parseVorbisCommentPacket(pkt.data, ogg::VorbisCommentFraming::Opus);
            if (!parsed) return makeUnexpected(parsed.error());
            return parsed->metadata;
        }
    }
    return AudioMetadata{};
}

Expected<AudioData, AudioError> decodeOggOpusMemory(std::span<const uint8_t> data) {
    auto fmtRes = readOggOpusFormat(data);
    if (!fmtRes) return makeUnexpected(fmtRes.error());
    auto decoder = CodecBackendRegistry::instance().createDecoder(CodecId::Opus);
    if (!decoder) {
        return makeUnexpected(AudioError{
            "No Opus codec backend registered; register an ICodecBackend for CodecId::Opus via CodecBackendRegistry", 0});
    }
    ogg::OggStreamDemuxer demuxer;
    auto fed = demuxer.feed(data);
    if (!fed) return makeUnexpected(fed.error());

    ogg::OggPacket pkt;
    bool initialized = false;
    uint32_t targetSerial = 0;
    uint16_t preSkip = 0;
    uint64_t lastGranule = 0;
    std::vector<float> allSamples;
    while (demuxer.popPacket(pkt)) {
        if (!initialized && pkt.isBos && pkt.codec == CodecId::Opus) {
            if (pkt.data.size() < 19) {
                return makeUnexpected(AudioError{"Truncated OpusHead", 0});
            }
            targetSerial = pkt.serialNumber;
            preSkip = static_cast<uint16_t>(pkt.data[10]) |
                      (static_cast<uint16_t>(pkt.data[11]) << 8);
            PacketDecoderConfig cfg;
            cfg.codec = CodecId::Opus;
            cfg.sampleRateHz = 48000;
            cfg.channelCount = static_cast<int>(pkt.data[9]);
            cfg.extradata = pkt.data;
            auto initRes = decoder->initialize(cfg);
            if (!initRes) return makeUnexpected(initRes.error());
            initialized = true;
        } else if (initialized && pkt.serialNumber == targetSerial) {
            if (pkt.packetNumber == 1 && pkt.data.size() >= 8 &&
                std::memcmp(pkt.data.data(), "OpusTags", 8) == 0) {
                continue;
            }
            if (pkt.granulePosition != ~uint64_t{0}) {
                lastGranule = pkt.granulePosition;
            }
            auto decoded = decoder->decodePacket(pkt.data);
            if (!decoded) return makeUnexpected(decoded.error());
            allSamples.insert(allSamples.end(), decoded->begin(), decoded->end());
        }
    }
    auto flushed = decoder->flush();
    if (!flushed) return makeUnexpected(flushed.error());
    allSamples.insert(allSamples.end(), flushed->begin(), flushed->end());

    const size_t ch = static_cast<size_t>(std::max(1, fmtRes->channelCount));
    const size_t skipSamples = std::min(allSamples.size(), static_cast<size_t>(preSkip) * ch);
    if (skipSamples > 0) {
        allSamples.erase(allSamples.begin(),
                         allSamples.begin() + static_cast<std::ptrdiff_t>(skipSamples));
    }
    if (lastGranule > preSkip) {
        const size_t maxSamples = static_cast<size_t>(lastGranule - preSkip) * ch;
        if (allSamples.size() > maxSamples) {
            allSamples.resize(maxSamples);
        }
    }

    AudioData out;
    out.format = *fmtRes;
    out.format.totalSampleFrames = static_cast<int64_t>(allSamples.size() / ch);
    out.samples = std::move(allSamples);
    return out;
}

Expected<AudioFormat, AudioError> readM4aFormatMemory(std::span<const uint8_t> data) {
    auto infoRes = containers::readMp4TrackInfo(data);
    if (!infoRes) return makeUnexpected(infoRes.error());
    AudioFormat fmt{};
    fmt.fileFormat = FileFormat::M4a;
    fmt.containerFormat = ContainerFormat::Mp4;
    fmt.codecId = infoRes->codec;
    fmt.sampleRateHz = infoRes->sampleRateHz;
    fmt.channelCount = infoRes->channelCount;
    fmt.channelMask = defaultChannelMaskForCount(infoRes->channelCount);
    fmt.sampleFormat = SampleFormat::Float32;
    fmt.bitDepth = infoRes->bitDepth > 0 ? infoRes->bitDepth : 16;
    fmt.bitrateKbps = infoRes->bitrateKbps;
    fmt.isVbr = true;
    if (infoRes->timescale > 0 && infoRes->sampleRateHz > 0) {
        fmt.totalSampleFrames = static_cast<int64_t>(
            (static_cast<double>(infoRes->durationTicks) /
             static_cast<double>(infoRes->timescale)) *
            static_cast<double>(infoRes->sampleRateHz));
    }
    return fmt;
}

Expected<AudioData, AudioError> decodeM4aMemory(std::span<const uint8_t> data) {
    auto demuxRes = containers::demuxMp4Audio(data);
    if (!demuxRes) return makeUnexpected(demuxRes.error());
    const auto& track = demuxRes->track;

    if (track.codec == CodecId::Mp3) {
        std::vector<uint8_t> mp3Stream;
        for (const auto& p : demuxRes->packets) {
            mp3Stream.insert(mp3Stream.end(), p.data.begin(), p.data.end());
        }
        mp3::Mp3Codec mp3Codec;
        auto decoded = mp3Codec.decode(mp3Stream);
        if (!decoded) return makeUnexpected(decoded.error());
        decoded->format.containerFormat = ContainerFormat::Mp4;
        decoded->format.codecId = CodecId::Mp3;
        return decoded;
    }

    auto decoder = CodecBackendRegistry::instance().createDecoder(track.codec);
    if (!decoder) {
        return makeUnexpected(AudioError{
            "No codec backend registered for M4A codec '" + track.fourcc +
                "' (enable WMF on Windows, AudioToolbox on macOS, or register an ICodecBackend)",
            0});
    }
    PacketDecoderConfig cfg;
    cfg.codec = track.codec;
    cfg.sampleRateHz = track.sampleRateHz;
    cfg.channelCount = track.channelCount;
    cfg.channelMask = defaultChannelMaskForCount(track.channelCount);
    cfg.extradata = track.extradata;
    auto initRes = decoder->initialize(cfg);
    if (!initRes) return makeUnexpected(initRes.error());

    std::vector<float> allSamples;
    for (const auto& p : demuxRes->packets) {
        auto dec = decoder->decodePacket(p.data);
        if (!dec) return makeUnexpected(dec.error());
        allSamples.insert(allSamples.end(), dec->begin(), dec->end());
    }
    auto flushed = decoder->flush();
    if (!flushed) return makeUnexpected(flushed.error());
    allSamples.insert(allSamples.end(), flushed->begin(), flushed->end());

    AudioData out;
    out.format = decoder->outputFormat();
    if (out.format.sampleRateHz <= 0) out.format.sampleRateHz = track.sampleRateHz;
    if (out.format.channelCount <= 0) out.format.channelCount = track.channelCount;
    out.format.fileFormat = FileFormat::M4a;
    out.format.containerFormat = ContainerFormat::Mp4;
    out.format.codecId = track.codec;
    out.format.sampleFormat = SampleFormat::Float32;
    out.format.channelMask = defaultChannelMaskForCount(out.format.channelCount);
    const size_t ch = static_cast<size_t>(std::max(1, out.format.channelCount));
    out.format.totalSampleFrames = static_cast<int64_t>(allSamples.size() / ch);
    out.samples = std::move(allSamples);
    return out;
}

Expected<AudioFormat, AudioError> readAdtsFormatMemory(std::span<const uint8_t> data) {
    containers::AdtsStreamFramer framer;
    auto fed = framer.feed(data);
    if (!fed) return makeUnexpected(fed.error());
    containers::AdtsFrame frame;
    if (!framer.popFrame(frame)) {
        return makeUnexpected(AudioError{"No valid ADTS AAC frames found", 0});
    }
    size_t frameCount = 1;
    size_t totalBytes = frame.fullFrame.size();
    containers::AdtsFrame extra;
    while (framer.popFrame(extra)) {
        ++frameCount;
        totalBytes += extra.fullFrame.size();
    }
    AudioFormat fmt{};
    fmt.fileFormat = FileFormat::AacAdts;
    fmt.containerFormat = ContainerFormat::Adts;
    fmt.codecId = CodecId::Aac;
    fmt.sampleRateHz = frame.header.sampleRateHz;
    fmt.channelCount = frame.header.channelCount;
    fmt.channelMask = defaultChannelMaskForCount(frame.header.channelCount);
    fmt.sampleFormat = SampleFormat::Float32;
    fmt.bitDepth = 32;
    fmt.isVbr = true;
    fmt.totalSampleFrames = static_cast<int64_t>(frameCount * 1024u);
    if (fmt.sampleRateHz > 0 && fmt.totalSampleFrames > 0) {
        const double sec = static_cast<double>(fmt.totalSampleFrames) /
                           static_cast<double>(fmt.sampleRateHz);
        if (sec > 0.0) {
            fmt.bitrateKbps = static_cast<int>((static_cast<double>(totalBytes) * 8.0) /
                                               (sec * 1000.0));
        }
    }
    return fmt;
}

Expected<AudioData, AudioError> decodeAdtsMemory(std::span<const uint8_t> data) {
    auto decoder = CodecBackendRegistry::instance().createDecoder(CodecId::Aac);
    if (!decoder) {
        return makeUnexpected(AudioError{
            "No AAC codec backend registered (enable WMF on Windows, AudioToolbox on macOS, or register an ICodecBackend)",
            0});
    }
    containers::AdtsStreamFramer framer;
    auto fed = framer.feed(data);
    if (!fed) return makeUnexpected(fed.error());
    containers::AdtsFrame frame;
    bool initialized = false;
    AudioFormat fmt{};
    std::vector<float> allSamples;
    while (framer.popFrame(frame)) {
        if (!initialized) {
            PacketDecoderConfig cfg;
            cfg.codec = CodecId::Aac;
            cfg.sampleRateHz = frame.header.sampleRateHz;
            cfg.channelCount = frame.header.channelCount;
            cfg.channelMask = defaultChannelMaskForCount(frame.header.channelCount);
            cfg.extradata = containers::buildAacAudioSpecificConfig(
                frame.header.audioObjectType,
                frame.header.sampleRateHz,
                frame.header.channelCount);
            auto initRes = decoder->initialize(cfg);
            if (!initRes) return makeUnexpected(initRes.error());
            fmt = decoder->outputFormat();
            if (fmt.sampleRateHz <= 0) fmt.sampleRateHz = frame.header.sampleRateHz;
            if (fmt.channelCount <= 0) fmt.channelCount = frame.header.channelCount;
            initialized = true;
        }
        auto dec = decoder->decodePacket(frame.rawAacPayload);
        if (!dec) return makeUnexpected(dec.error());
        allSamples.insert(allSamples.end(), dec->begin(), dec->end());
    }
    if (!initialized) {
        return makeUnexpected(AudioError{"No valid ADTS AAC frames found", 0});
    }
    auto flushed = decoder->flush();
    if (!flushed) return makeUnexpected(flushed.error());
    allSamples.insert(allSamples.end(), flushed->begin(), flushed->end());

    AudioData out;
    out.format = fmt;
    out.format.fileFormat = FileFormat::AacAdts;
    out.format.containerFormat = ContainerFormat::Adts;
    out.format.codecId = CodecId::Aac;
    out.format.sampleFormat = SampleFormat::Float32;
    out.format.channelMask = defaultChannelMaskForCount(out.format.channelCount);
    const size_t ch = static_cast<size_t>(std::max(1, out.format.channelCount));
    out.format.totalSampleFrames = static_cast<int64_t>(allSamples.size() / ch);
    out.samples = std::move(allSamples);
    return out;
}

AudioFormat makeFlacAudioFormat(const flac::FlacFormat& flacFormat) {
    AudioFormat format{};
    format.sampleRateHz = flacFormat.sampleRateHz;
    format.channelCount = flacFormat.channelCount;
    format.sampleFormat = flacFormat.bitDepth <= 8 ? SampleFormat::Int8
        : flacFormat.bitDepth <= 16 ? SampleFormat::Int16
        : flacFormat.bitDepth <= 24 ? SampleFormat::Int24
                                    : SampleFormat::Int32;
    format.fileFormat = FileFormat::Flac;
    format.bitDepth = flacFormat.bitDepth;
    format.bitrateKbps = 0;
    format.isVbr = false;
    format.totalSampleFrames = static_cast<int64_t>(flacFormat.totalSampleFrames);
    switch (flacFormat.channelCount) {
        case 1: format.channelMask = 0x04u; break;
        case 2: format.channelMask = 0x03u; break;
        case 3: format.channelMask = 0x07u; break;
        case 4: format.channelMask = 0x33u; break;
        case 5: format.channelMask = 0x37u; break;
        case 6: format.channelMask = 0x3Fu; break;
        case 7: format.channelMask = 0x70Fu; break;
        case 8: format.channelMask = 0x63Fu; break;
        default: format.channelMask = 0u; break;
    }
    return format;
}

AudioError toAudioError(const flac::FlacError& error) {
    return AudioError{error.message, error.systemErrorCode};
}

bool parseMpegLayer3HeaderLength(const uint8_t* data, size_t avail, size_t& frameBytesOut) {
    if (avail < 4) return false;
    const uint32_t hdr = (static_cast<uint32_t>(data[0]) << 24) |
                         (static_cast<uint32_t>(data[1]) << 16) |
                         (static_cast<uint32_t>(data[2]) << 8) |
                         static_cast<uint32_t>(data[3]);
    if ((hdr & 0xFFE00000u) != 0xFFE00000u) return false;
    const int version = static_cast<int>((hdr >> 19) & 0x3u);
    const int layer = static_cast<int>((hdr >> 17) & 0x3u);
    const int brIdx = static_cast<int>((hdr >> 12) & 0xFu);
    const int srIdx = static_cast<int>((hdr >> 10) & 0x3u);
    if (version == 1 || layer != 1 || brIdx == 0 || brIdx == 15 || srIdx == 3) return false;

    static constexpr int kBaseSr[] = {44100, 48000, 32000};
    int sr = kBaseSr[srIdx];
    if (version == 2) sr /= 2;
    else if (version == 0) sr /= 4;

    static constexpr int kBr1[] = {32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
    static constexpr int kBr2[] = {8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
    const int br = (version == 3) ? kBr1[brIdx - 1] : kBr2[brIdx - 1];
    const int coeff = (version == 3) ? 144000 : 72000;
    const int pad = static_cast<int>((hdr >> 9) & 1u);
    const size_t frameBytes = static_cast<size_t>(coeff * br / sr + pad);
    if (frameBytes < 4) return false;
    frameBytesOut = frameBytes;
    return true;
}

FileFormat detectFormatFromExtension(const std::filesystem::path& filePath) {
    std::string ext = filePath.extension().string();
    if (ext.empty()) return FileFormat::Unknown;
    if (ext[0] == '.') ext = ext.substr(1);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == "wav" || ext == "wave") return FileFormat::Wave;
    if (ext == "mp3")                  return FileFormat::Mp3;
    if (ext == "flac" || ext == "oga") return FileFormat::Flac;
    if (ext == "ogg")                  return FileFormat::OggVorbis;
    if (ext == "opus")                 return FileFormat::OggOpus;
    if (ext == "m4a" || ext == "mp4")  return FileFormat::M4a;
    if (ext == "aac")                  return FileFormat::AacAdts;
    return FileFormat::Unknown;
}

// ITU-R BS.775 multi-channel downmix to stereo (unity-peak safe normalization).
std::vector<float> downmixSurroundToStereo(
    const float* input,
    size_t frameCount,
    int channels)
{
    constexpr float kInvSqrt2 = 0.7071067811865475f;
    std::vector<float> stereo(frameCount * 2);

    if (channels == 3) {
        // 3.0: L, R, C
        const float norm = 1.0f / (1.0f + kInvSqrt2);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * 3;
            const float c = kInvSqrt2 * s[2];
            stereo[f * 2 + 0] = (s[0] + c) * norm;
            stereo[f * 2 + 1] = (s[1] + c) * norm;
        }
    } else if (channels == 4) {
        // Quad: L, R, Ls, Rs
        const float norm = 1.0f / (1.0f + kInvSqrt2);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * 4;
            stereo[f * 2 + 0] = (s[0] + kInvSqrt2 * s[2]) * norm;
            stereo[f * 2 + 1] = (s[1] + kInvSqrt2 * s[3]) * norm;
        }
    } else if (channels == 5) {
        // 5.0: L, R, C, Ls, Rs
        const float norm = 1.0f / (1.0f + 2.0f * kInvSqrt2);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * 5;
            const float c = kInvSqrt2 * s[2];
            stereo[f * 2 + 0] = (s[0] + c + kInvSqrt2 * s[3]) * norm;
            stereo[f * 2 + 1] = (s[1] + c + kInvSqrt2 * s[4]) * norm;
        }
    } else if (channels == 6) {
        // 5.1: L, R, C, LFE, Ls, Rs (ITU-R BS.775 excludes LFE by default)
        const float norm = 1.0f / (1.0f + 2.0f * kInvSqrt2);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * 6;
            const float c = kInvSqrt2 * s[2];
            stereo[f * 2 + 0] = (s[0] + c + kInvSqrt2 * s[4]) * norm;
            stereo[f * 2 + 1] = (s[1] + c + kInvSqrt2 * s[5]) * norm;
        }
    } else if (channels == 7) {
        // 6.1: L, R, C, LFE, Bc, Ls, Rs
        const float norm = 1.0f / (1.0f + 2.0f * kInvSqrt2 + 0.5f);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * 7;
            const float c = kInvSqrt2 * s[2] + 0.5f * s[4];
            stereo[f * 2 + 0] = (s[0] + c + kInvSqrt2 * s[5]) * norm;
            stereo[f * 2 + 1] = (s[1] + c + kInvSqrt2 * s[6]) * norm;
        }
    } else if (channels == 8) {
        // 7.1: L, R, C, LFE, Lb, Rb, Ls, Rs
        const float norm = 1.0f / (1.0f + 3.0f * kInvSqrt2);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * 8;
            const float c = kInvSqrt2 * s[2];
            stereo[f * 2 + 0] = (s[0] + c + kInvSqrt2 * (s[4] + s[6])) * norm;
            stereo[f * 2 + 1] = (s[1] + c + kInvSqrt2 * (s[5] + s[7])) * norm;
        }
    } else {
        // Generic N-channel folddown
        const float invN = 1.0f / static_cast<float>(channels);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * static_cast<size_t>(channels);
            float sumL = 0.0f;
            float sumR = 0.0f;
            for (int c = 0; c < channels; ++c) {
                if ((c & 1) == 0) sumL += s[c];
                else sumR += s[c];
            }
            stereo[f * 2 + 0] = sumL * (2.0f * invN);
            stereo[f * 2 + 1] = sumR * (2.0f * invN);
        }
    }
    return stereo;
}

} // namespace

// Detect container/codec from magic bytes
FileFormat AudioReader::detectFormat(std::span<const uint8_t> headerBytes) {
    const size_t n = headerBytes.size();
    const uint8_t* p = headerBytes.data();
    if (!p || n < 3) return FileFormat::Unknown;

    if (n >= 12 &&
        (std::memcmp(p, "RIFF", 4) == 0 || std::memcmp(p, "RF64", 4) == 0) &&
        std::memcmp(p + 8, "WAVE", 4) == 0) {
        return FileFormat::Wave;
    }
    if (n >= 4 && std::memcmp(p, "fLaC", 4) == 0) {
        return FileFormat::Flac;
    }
    if (n >= 4 && std::memcmp(p, "OggS", 4) == 0) {
        const FileFormat oggFmt = ogg::detectOggFileFormat(headerBytes);
        return oggFmt != FileFormat::Unknown ? oggFmt : FileFormat::Flac;
    }
    if (containers::isMp4Container(headerBytes)) {
        return FileFormat::M4a;
    }
    if (p[0] == 'I' && p[1] == 'D' && p[2] == '3') {
        return FileFormat::Mp3;
    }

    // Check for raw MPEG Layer III frame sync (verify 2 consecutive frames if buffer permits)
    const size_t scanLimit = std::min<size_t>(n, 4096);
    for (size_t off = 0; off + 4 <= scanLimit; ++off) {
        size_t frameLen = 0;
        if (!parseMpegLayer3HeaderLength(p + off, n - off, frameLen)) {
            continue;
        }
        if (off + frameLen + 4 <= n) {
            size_t nextLen = 0;
            if (parseMpegLayer3HeaderLength(p + off + frameLen, n - off - frameLen, nextLen)) {
                return FileFormat::Mp3;
            }
        } else if (off == 0 && frameLen <= n) {
            return FileFormat::Mp3;
        }
    }

    // Check for raw MPEG-2/4 ADTS AAC frames (layer == 0, never collides with MP3)
    for (size_t off = 0; off + 7 <= scanLimit; ++off) {
        if (p[off] == 0xFF && (p[off + 1] & 0xF6u) == 0xF0u) {
            auto hdr = containers::parseAdtsHeader(headerBytes.subspan(off));
            if (hdr && hdr->frameLength >= hdr->headerLength) {
                if (off + hdr->frameLength + 7 <= n) {
                    auto nextHdr = containers::parseAdtsHeader(
                        headerBytes.subspan(off + hdr->frameLength));
                    if (nextHdr) return FileFormat::AacAdts;
                } else if (off == 0 && hdr->frameLength <= n) {
                    return FileFormat::AacAdts;
                }
            }
        }
    }

    return FileFormat::Unknown;
}

// Detect file format from magic bytes first, then fallback to extension
FileFormat AudioReader::detectFileFormat(const std::filesystem::path& filePath) {
    std::ifstream file(filePath, std::ios::binary);
    if (file) {
        std::array<uint8_t, 4096> header{};
        file.read(reinterpret_cast<char*>(header.data()),
                  static_cast<std::streamsize>(header.size()));
        const std::streamsize got = file.gcount();
        if (got >= 3) {
            const FileFormat detected = detectFormat(
                std::span<const uint8_t>{header.data(), static_cast<size_t>(got)});
            if (detected != FileFormat::Unknown) {
                return detected;
            }
        }
    }
    return detectFormatFromExtension(filePath);
}

// Apply ReadOptions to decoded AudioData
AudioError AudioReader::applyReadOptions(AudioData& audioData, const ReadOptions& opts) {
    const int native_channels   = audioData.format.channelCount;
    const int native_rate       = audioData.format.sampleRateHz;
    const int target_channels   = (opts.targetChannelCount > 0) ? opts.targetChannelCount : native_channels;
    const int target_rate       = (opts.targetSampleRateHz > 0) ? opts.targetSampleRateHz : native_rate;

    // Step 1: Channel conversion (before resampling = cheaper)
    if (target_channels != native_channels) {
        const size_t frame_count = native_channels > 0
            ? audioData.samples.size() / static_cast<size_t>(native_channels)
            : 0;
        if (native_channels == 2 && target_channels == 1) {
            // Stereo -> Mono
            audioData.samples = resampler::stereo_to_mono(audioData.samples.data(), frame_count);
            audioData.format.channelCount = 1;
            audioData.format.channelMask = 0x04u;
            audioData.format.totalSampleFrames = static_cast<int64_t>(frame_count);
        } else if (native_channels == 1 && target_channels == 2) {
            // Mono -> Stereo
            audioData.samples = resampler::mono_to_stereo(audioData.samples.data(), frame_count);
            audioData.format.channelCount = 2;
            audioData.format.channelMask = 0x03u;
            audioData.format.totalSampleFrames = static_cast<int64_t>(frame_count);
        } else if (native_channels > 2 && target_channels == 2) {
            // Surround (3.0/4.0/5.0/5.1/6.1/7.1) -> Stereo via ITU-R BS.775
            audioData.samples = downmixSurroundToStereo(
                audioData.samples.data(), frame_count, native_channels);
            audioData.format.channelCount = 2;
            audioData.format.channelMask = 0x03u;
            audioData.format.totalSampleFrames = static_cast<int64_t>(frame_count);
        } else if (native_channels > 2 && target_channels == 1) {
            // Surround -> Stereo (ITU-R BS.775) -> Mono
            auto stereo = downmixSurroundToStereo(
                audioData.samples.data(), frame_count, native_channels);
            audioData.samples = resampler::stereo_to_mono(stereo.data(), frame_count);
            audioData.format.channelCount = 1;
            audioData.format.channelMask = 0x04u;
            audioData.format.totalSampleFrames = static_cast<int64_t>(frame_count);
        } else {
            return AudioError{
                "Unsupported channel conversion: " +
                std::to_string(native_channels) + " -> " +
                std::to_string(target_channels) +
                " (supported: stereo<->mono, surround->stereo/mono)",
                0
            };
        }
    }

    // Step 2: Resampling
    if (target_rate != audioData.format.sampleRateHz) {
        const int channels = audioData.format.channelCount;
        const size_t frames_in = static_cast<size_t>(audioData.format.totalSampleFrames);

        if (channels == 1) {
            audioData.samples = resampler::resample_mono(
                audioData.samples.data(), frames_in, audioData.format.sampleRateHz, target_rate);
        } else if (channels == 2) {
            resampler::StreamingSincResampler stereoResampler(
                audioData.format.sampleRateHz, target_rate, 2);
            if (stereoResampler.isValid()) {
                audioData.samples = stereoResampler.process(
                    audioData.samples.data(), frames_in, true);
            } else {
                std::vector<float> deinterleaved_ch(frames_in);
                std::vector<std::vector<float>> resampled_channels(2);
                for (int ch = 0; ch < 2; ++ch) {
                    for (size_t f = 0; f < frames_in; ++f) {
                        deinterleaved_ch[f] = audioData.samples[f * 2 + static_cast<size_t>(ch)];
                    }
                    resampled_channels[static_cast<size_t>(ch)] = resampler::resample_mono(
                        deinterleaved_ch.data(), frames_in, audioData.format.sampleRateHz, target_rate);
                }
                const size_t frames_out = resampled_channels[0].size();
                std::vector<float> resampled(frames_out * 2);
                for (size_t f = 0; f < frames_out; ++f) {
                    resampled[f * 2 + 0] = resampled_channels[0][f];
                    resampled[f * 2 + 1] = resampled_channels[1][f];
                }
                audioData.samples = std::move(resampled);
            }
        } else {
            // Multi-channel: resample each channel independently, re-interleave
            std::vector<float> deinterleaved_ch(frames_in);
            std::vector<std::vector<float>> resampled_channels(static_cast<size_t>(channels));

            for (int ch = 0; ch < channels; ++ch) {
                for (size_t f = 0; f < frames_in; ++f) {
                    deinterleaved_ch[f] = audioData.samples[f * static_cast<size_t>(channels) + static_cast<size_t>(ch)];
                }
                resampled_channels[static_cast<size_t>(ch)] = resampler::resample_mono(
                    deinterleaved_ch.data(), frames_in, audioData.format.sampleRateHz, target_rate);
            }

            const size_t frames_out = resampled_channels[0].size();
            std::vector<float> resampled(frames_out * static_cast<size_t>(channels));
            for (int ch = 0; ch < channels; ++ch) {
                for (size_t f = 0; f < frames_out; ++f) {
                    resampled[f * static_cast<size_t>(channels) + static_cast<size_t>(ch)] =
                        resampled_channels[static_cast<size_t>(ch)][f];
                }
            }
            audioData.samples = std::move(resampled);
        }

        audioData.format.sampleRateHz = target_rate;
        audioData.format.totalSampleFrames =
            static_cast<int64_t>(audioData.samples.size() / static_cast<size_t>(channels));
    }

    return AudioError{"", 0};  // Success
}

// ============================================================================
// Public API
// ============================================================================

Expected<AudioFormat, AudioError> AudioReader::readFormat(const std::filesystem::path& filePath) {
    FileFormat format = detectFileFormat(filePath);
    
    switch (format) {
        case FileFormat::Wave: return readWaveFormat(filePath);
        case FileFormat::Mp3:  return readMp3Format(filePath);
        case FileFormat::Flac: return readFlacFormat(filePath);
        case FileFormat::OggVorbis: {
            vorbis::VorbisCodec codec;
            return codec.readFormat(filePath);
        }
        case FileFormat::OggOpus:
        case FileFormat::M4a:
        case FileFormat::AacAdts: {
            auto bytes = io::readEntireFile(filePath);
            if (!bytes) return makeUnexpected(bytes.error());
            if (format == FileFormat::OggOpus) return readOggOpusFormat(*bytes);
            if (format == FileFormat::M4a) return readM4aFormatMemory(*bytes);
            return readAdtsFormatMemory(*bytes);
        }
        default:
            return makeUnexpected(AudioError{
                "Unsupported audio file format (supported: WAV, MP3, FLAC, Ogg-Vorbis, Ogg-Opus, M4A, AAC-ADTS)", 0});
    }
}

Expected<AudioFormat, AudioError> AudioReader::readFormat(std::span<const uint8_t> data) {
    const FileFormat format = detectFormat(data);
    switch (format) {
        case FileFormat::Wave: {
            wave::WaveDecoder decoder;
            return decoder.readFormat(data);
        }
        case FileFormat::Mp3: {
            mp3::Mp3Codec decoder;
            return decoder.readFormat(data);
        }
        case FileFormat::Flac: {
            flac::FlacCodec decoder;
            auto result = decoder.readFormat(data);
            if (!result) return makeUnexpected(toAudioError(result.error()));
            return makeFlacAudioFormat(*result);
        }
        case FileFormat::OggVorbis: {
            vorbis::VorbisCodec codec;
            return codec.readFormat(data);
        }
        case FileFormat::OggOpus:
            return readOggOpusFormat(data);
        case FileFormat::M4a:
            return readM4aFormatMemory(data);
        case FileFormat::AacAdts:
            return readAdtsFormatMemory(data);
        default:
            return makeUnexpected(AudioError{
                "Unrecognized audio buffer format (supported: WAV, MP3, FLAC, Ogg-Vorbis, Ogg-Opus, M4A, AAC-ADTS)", 0});
    }
}

Expected<AudioData, AudioError> AudioReader::readFile(
    const std::filesystem::path& filePath,
    const ReadOptions& opts)
{
    FileFormat fmt = detectFileFormat(filePath);

    Expected<AudioData, AudioError> result = makeUnexpected(
        AudioError{"Unsupported audio file format (supported: WAV, MP3, FLAC, Ogg-Vorbis, Ogg-Opus, M4A, AAC-ADTS)", 0});

    switch (fmt) {
        case FileFormat::Wave: result = readWaveFile(filePath); break;
        case FileFormat::Mp3:  result = readMp3File(filePath);  break;
        case FileFormat::Flac: result = readFlacFile(filePath); break;
        case FileFormat::OggVorbis: {
            vorbis::VorbisCodec codec;
            result = codec.decode(filePath);
            break;
        }
        case FileFormat::OggOpus:
        case FileFormat::M4a:
        case FileFormat::AacAdts: {
            auto bytes = io::readEntireFile(filePath);
            if (!bytes) return makeUnexpected(bytes.error());
            if (fmt == FileFormat::OggOpus) result = decodeOggOpusMemory(*bytes);
            else if (fmt == FileFormat::M4a) result = decodeM4aMemory(*bytes);
            else result = decodeAdtsMemory(*bytes);
            break;
        }
        default: return result;
    }

    if (!result.has_value()) return result;

    // Apply channel conversion and resampling if requested
    const bool needs_channel = (opts.targetChannelCount > 0 &&
                                opts.targetChannelCount != result.value().format.channelCount);
    const bool needs_resample = (opts.targetSampleRateHz > 0 &&
                                 opts.targetSampleRateHz != result.value().format.sampleRateHz);

    if (needs_channel || needs_resample) {
        AudioError err = applyReadOptions(result.value(), opts);
        if (!err.message.empty()) {
            return makeUnexpected(err);
        }
    }

    return result;
}

Expected<AudioData, AudioError> AudioReader::readMemory(
    std::span<const uint8_t> data,
    const ReadOptions& opts)
{
    const FileFormat fmt = detectFormat(data);
    Expected<AudioData, AudioError> result = makeUnexpected(
        AudioError{"Unrecognized audio buffer format (supported: WAV, MP3, FLAC, Ogg-Vorbis, Ogg-Opus, M4A, AAC-ADTS)", 0});

    switch (fmt) {
        case FileFormat::Wave: {
            wave::WaveDecoder decoder;
            result = decoder.decode(data);
            break;
        }
        case FileFormat::Mp3: {
            mp3::Mp3Codec decoder;
            result = decoder.decode(data);
            break;
        }
        case FileFormat::Flac: {
            flac::FlacCodec decoder;
            auto decoded = decoder.decode(data);
            if (!decoded) {
                result = makeUnexpected(toAudioError(decoded.error()));
            } else {
                AudioData audio;
                audio.samples = std::move(decoded->samples);
                audio.format = makeFlacAudioFormat(decoded->format);
                result = std::move(audio);
            }
            break;
        }
        case FileFormat::OggVorbis: {
            vorbis::VorbisCodec codec;
            result = codec.decode(data);
            break;
        }
        case FileFormat::OggOpus:
            result = decodeOggOpusMemory(data);
            break;
        case FileFormat::M4a:
            result = decodeM4aMemory(data);
            break;
        case FileFormat::AacAdts:
            result = decodeAdtsMemory(data);
            break;
        default:
            return result;
    }

    if (!result.has_value()) return result;

    const bool needs_channel = (opts.targetChannelCount > 0 &&
                                opts.targetChannelCount != result.value().format.channelCount);
    const bool needs_resample = (opts.targetSampleRateHz > 0 &&
                                 opts.targetSampleRateHz != result.value().format.sampleRateHz);
    if (needs_channel || needs_resample) {
        AudioError err = applyReadOptions(result.value(), opts);
        if (!err.message.empty()) {
            return makeUnexpected(err);
        }
    }

    return result;
}

// ============================================================================
// Format-specific readers (delegates)
// ============================================================================

Expected<AudioData, AudioError> AudioReader::readWaveFile(const std::filesystem::path& filePath) {
    wave::WaveDecoder decoder;
    return decoder.decode(filePath);
}

Expected<AudioFormat, AudioError> AudioReader::readWaveFormat(const std::filesystem::path& filePath) {
    wave::WaveDecoder decoder;
    return decoder.readFormat(filePath);
}

Expected<AudioData, AudioError> AudioReader::readMp3File(const std::filesystem::path& filePath) {
    mp3::Mp3Codec decoder;
    return decoder.decode(filePath);
}

Expected<AudioFormat, AudioError> AudioReader::readMp3Format(const std::filesystem::path& filePath) {
    mp3::Mp3Codec decoder;
    return decoder.readFormat(filePath);
}

Expected<AudioData, AudioError> AudioReader::readFlacFile(
    const std::filesystem::path& filePath) {
    flac::FlacCodec decoder;
    auto result = decoder.decode(filePath);
    if (!result) return makeUnexpected(toAudioError(result.error()));

    AudioData audio;
    audio.samples = std::move(result->samples);
    audio.format = makeFlacAudioFormat(result->format);
    return audio;
}

Expected<AudioFormat, AudioError> AudioReader::readFlacFormat(
    const std::filesystem::path& filePath) {
    flac::FlacCodec decoder;
    auto result = decoder.readFormat(filePath);
    if (!result) return makeUnexpected(toAudioError(result.error()));
    return makeFlacAudioFormat(*result);
}

// ============================================================================
// Metadata
// ============================================================================

Expected<AudioMetadata, AudioError> AudioReader::readMetadata(std::span<const uint8_t> data) {
    const FileFormat format = detectFormat(data);
    AudioMetadata metadata{};

    switch (format) {
        case FileFormat::Mp3: {
            auto metadataOpt = metadata::Id3v2Reader::readFromMemory(data.data(), data.size());
            if (metadataOpt) metadata = *metadataOpt;
            break;
        }
        case FileFormat::Wave: {
            auto metadataOpt = metadata::RiffMetadataReader::readFromMemory(data.data(), data.size());
            if (metadataOpt) metadata = *metadataOpt;
            break;
        }
        case FileFormat::Flac: {
            flac::FlacCodec codec;
            auto flacMetadata = codec.readMetadata(data);
            if (!flacMetadata) {
                return makeUnexpected(toAudioError(flacMetadata.error()));
            }
            auto converted = metadata::fromFlacMetadata(*flacMetadata);
            if (!converted) return makeUnexpected(converted.error());
            metadata = std::move(*converted);
            break;
        }
        case FileFormat::OggVorbis: {
            vorbis::VorbisCodec codec;
            auto res = codec.readMetadata(data);
            if (!res) return makeUnexpected(res.error());
            metadata = std::move(*res);
            break;
        }
        case FileFormat::OggOpus: {
            auto res = readOggOpusMetadata(data);
            if (!res) return makeUnexpected(res.error());
            metadata = std::move(*res);
            break;
        }
        case FileFormat::M4a: {
            auto res = containers::readMp4Metadata(data);
            if (!res) return makeUnexpected(res.error());
            metadata = std::move(*res);
            break;
        }
        case FileFormat::AacAdts:
            break;
        default:
            return makeUnexpected(AudioError{
                "Unsupported buffer format for metadata reading", 0});
    }

    if (metadata.durationMs == 0) {
        auto formatResult = readFormat(data);
        if (formatResult.has_value()) {
            const double durationMs = formatResult.value().durationSeconds() * 1000.0;
            if (std::isfinite(durationMs) && durationMs >= 0.0
                && durationMs <= std::numeric_limits<int>::max()) {
                metadata.durationMs = static_cast<int>(durationMs);
            }
        }
    }

    return metadata;
}

Expected<AudioMetadata, AudioError> AudioReader::readMetadata(const std::filesystem::path& filePath) {
    std::error_code fileStatusError;
    if (!std::filesystem::is_regular_file(filePath, fileStatusError)) {
        return makeUnexpected(AudioError{
            fileStatusError
                ? "Unable to inspect audio file for metadata"
                : "Metadata input is not a regular file",
            fileStatusError.value()});
    }

    {
        errno = 0;
        std::ifstream input(filePath, std::ios::binary);
        if (!input) {
            return makeUnexpected(AudioError{
                "Unable to open audio file for metadata reading", errno});
        }
    }

    FileFormat format = detectFileFormat(filePath);
    AudioMetadata metadata{};

    switch (format) {
        case FileFormat::Mp3: {
            auto metadataOpt = metadata::Id3v2Reader::readFromFile(filePath);
            if (metadataOpt) metadata = *metadataOpt;
            break;
        }
        case FileFormat::Wave: {
            auto metadataOpt = metadata::RiffMetadataReader::readFromFile(filePath);
            if (metadataOpt) metadata = *metadataOpt;
            break;
        }
        case FileFormat::Flac: {
            flac::FlacCodec codec;
            auto flacMetadata = codec.readMetadata(filePath);
            if (!flacMetadata) {
                return makeUnexpected(toAudioError(flacMetadata.error()));
            }
            auto converted = metadata::fromFlacMetadata(*flacMetadata);
            if (!converted) return makeUnexpected(converted.error());
            metadata = std::move(*converted);
            break;
        }
        case FileFormat::OggVorbis: {
            vorbis::VorbisCodec codec;
            auto res = codec.readMetadata(filePath);
            if (!res) return makeUnexpected(res.error());
            metadata = std::move(*res);
            break;
        }
        case FileFormat::OggOpus:
        case FileFormat::M4a: {
            auto bytes = io::readEntireFile(filePath);
            if (!bytes) return makeUnexpected(bytes.error());
            auto res = (format == FileFormat::OggOpus)
                ? readOggOpusMetadata(*bytes)
                : containers::readMp4Metadata(*bytes);
            if (!res) return makeUnexpected(res.error());
            metadata = std::move(*res);
            break;
        }
        case FileFormat::AacAdts:
            break;
        default:
            return makeUnexpected(AudioError{
                "Unsupported file format for metadata reading", 0});
    }

    // Populate duration from format if not in tags
    if (metadata.durationMs == 0) {
        auto formatResult = readFormat(filePath);
        if (formatResult.has_value()) {
            const double durationMs =
                formatResult.value().durationSeconds() * 1000.0;
            if (std::isfinite(durationMs) && durationMs >= 0.0
                && durationMs <= std::numeric_limits<int>::max()) {
                metadata.durationMs = static_cast<int>(durationMs);
            }
        }
    }

    return metadata;
}

} // namespace audio_io
