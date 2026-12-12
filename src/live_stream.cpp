// live_stream.cpp - Implementation of LiveAudioDecoder and LiveAudioEncoder
// Part of audio-io

#include "audio_io/live_stream.h"
#include "audio_io/codec_backend.h"
#include "audio_io/containers.h"
#include "audio_io/flac.h"
#include "audio_io/ogg.h"
#include "audio_io/vorbis.h"

#include "metadata/id3v2_reader.h"
#include "metadata/id3v2_writer.h"
#include "mp3/mpeg_layer3_codec.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <vector>

namespace audio_io {
namespace {

uint16_t readLe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t readLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void appendLe16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

void appendLe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

} // namespace

// ============================================================================
// LiveAudioDecoder
// ============================================================================

struct LiveAudioDecoder::Impl {
    LiveDecodeOptions options;
    containers::IcyMetadataDemuxer icyDemuxer;

    FileFormat detectedFormat = FileFormat::Unknown;
    AudioFormat format;
    AudioMetadata metadata;

    std::vector<uint8_t> sniffBuf;
    std::vector<float> pcmQueue;
    size_t pcmReadOffset = 0;
    std::deque<LiveStreamEvent> events;

    // Format-specific streaming state
    // 1. Ogg (Vorbis / Ogg-FLAC / Ogg-Opus)
    ogg::OggStreamDemuxer oggDemuxer;
    uint32_t activeOggSerial = 0;
    uint32_t activeOggChain = ~uint32_t{0};
    CodecId activeOggCodec = CodecId::Unknown;
    vorbis::VorbisPacketDecoder vorbisDec;
    uint64_t oggVorbisHeadersSeen = 0;

    // Ogg-FLAC streaming header cache + decoder
    std::vector<uint8_t> oggFlacHeaderPrefix;
    bool oggFlacHeadersDone = false;
    flac::FlacCodec flacCodec;

    // Ogg-Opus / ADTS-AAC backend decoder
    std::unique_ptr<IAudioPacketDecoder> backendDec;
    bool opusHeadersDone = false;
    uint16_t opusPreSkip = 0;
    uint64_t opusPreSkipRemaining = 0;

    // 2. MP3 streaming
    mp3::Mp3Decoder mp3Dec;
    bool mp3Id3Parsed = false;
    std::vector<uint8_t> mp3HeaderBuf;

    // 3. ADTS-AAC streaming
    containers::AdtsStreamFramer adtsFramer;
    bool adtsBackendInit = false;

    // 4. Native FLAC streaming
    std::vector<uint8_t> nativeFlacBuf;
    std::vector<uint8_t> nativeFlacHeaderPrefix;
    bool nativeFlacHeaderReady = false;

    // 5. WAV streaming
    std::vector<uint8_t> wavBuf;
    bool wavHeaderParsed = false;
    uint16_t wavAudioFormat = 1;
    uint16_t wavBitsPerSample = 16;
    uint16_t wavBlockAlign = 4;

    void pushPcm(const float* samples, size_t sampleCount) {
        if (sampleCount == 0) return;
        if (pcmReadOffset > 0 && pcmReadOffset == pcmQueue.size()) {
            pcmQueue.clear();
            pcmReadOffset = 0;
        } else if (pcmReadOffset > 65536) {
            pcmQueue.erase(pcmQueue.begin(),
                           pcmQueue.begin() + static_cast<std::ptrdiff_t>(pcmReadOffset));
            pcmReadOffset = 0;
        }
        pcmQueue.insert(pcmQueue.end(), samples, samples + sampleCount);
    }

    void emitFormatEvent(const AudioFormat& fmt) {
        format = fmt;
        LiveStreamEvent ev;
        ev.type = LiveStreamEventType::FormatChanged;
        ev.format = fmt;
        events.push_back(std::move(ev));
    }

    void emitMetadataEvent(const AudioMetadata& meta) {
        metadata = meta;
        LiveStreamEvent ev;
        ev.type = LiveStreamEventType::MetadataChanged;
        ev.metadata = meta;
        events.push_back(std::move(ev));
    }

    bool trySniffFormat() {
        if (options.formatHint != FileFormat::Unknown) {
            detectedFormat = options.formatHint;
            return true;
        }
        if (sniffBuf.size() < 12) return false;

        // Check RIFF / RF64 WAV
        if ((std::memcmp(sniffBuf.data(), "RIFF", 4) == 0 ||
             std::memcmp(sniffBuf.data(), "RF64", 4) == 0) &&
            std::memcmp(sniffBuf.data() + 8, "WAVE", 4) == 0) {
            detectedFormat = FileFormat::Wave;
            return true;
        }
        // Check Native FLAC
        if (std::memcmp(sniffBuf.data(), "fLaC", 4) == 0) {
            detectedFormat = FileFormat::Flac;
            return true;
        }
        // Check Ogg container (needs enough bytes to inspect first page BOS)
        if (std::memcmp(sniffBuf.data(), "OggS", 4) == 0) {
            if (sniffBuf.size() < 40) return false;
            const FileFormat oggFmt = ogg::detectOggFileFormat(sniffBuf);
            if (oggFmt != FileFormat::Unknown) {
                detectedFormat = oggFmt;
                return true;
            }
            if (sniffBuf.size() >= 128) {
                detectedFormat = FileFormat::OggVorbis;
                return true;
            }
            return false;
        }
        // Check ID3v2 header -> MP3
        if (std::memcmp(sniffBuf.data(), "ID3", 3) == 0) {
            detectedFormat = FileFormat::Mp3;
            return true;
        }
        // Distinguish ADTS AAC (layer == 00) vs MP3 (layer == 01)
        if (sniffBuf[0] == 0xFFu && (sniffBuf[1] & 0xE0u) == 0xE0u) {
            const uint8_t layer = (sniffBuf[1] >> 1) & 3u;
            if (layer == 0) {
                detectedFormat = FileFormat::AacAdts;
                return true;
            }
            if (layer == 1) {
                detectedFormat = FileFormat::Mp3;
                return true;
            }
        }
        if (sniffBuf.size() >= 64) {
            // Scan for first MP3 or ADTS syncword
            for (size_t i = 0; i + 2 < sniffBuf.size(); ++i) {
                if (sniffBuf[i] == 0xFFu && (sniffBuf[i + 1] & 0xE0u) == 0xE0u) {
                    const uint8_t layer = (sniffBuf[i + 1] >> 1) & 3u;
                    if (layer == 1) { detectedFormat = FileFormat::Mp3; return true; }
                    if (layer == 0) { detectedFormat = FileFormat::AacAdts; return true; }
                }
            }
        }
        return false;
    }

    Expected<bool, AudioError> processOggBytes(std::span<const uint8_t> bytes) {
        auto feedRes = oggDemuxer.feed(bytes);
        if (!feedRes) return Unexpected(feedRes.error());

        ogg::OggPacket pkt;
        while (oggDemuxer.popPacket(pkt)) {
            if (pkt.isBos) {
                // Start of new logical stream OR chained Icecast track!
                if (pkt.codec == CodecId::Vorbis ||
                    pkt.codec == CodecId::Flac ||
                    pkt.codec == CodecId::Opus) {
                    activeOggSerial = pkt.serialNumber;
                    activeOggChain = pkt.chainIndex;
                    activeOggCodec = pkt.codec;
                    oggVorbisHeadersSeen = 0;
                    vorbisDec.resetAll();
                    oggFlacHeaderPrefix.clear();
                    oggFlacHeadersDone = false;
                    backendDec.reset();
                    opusHeadersDone = false;
                    opusPreSkip = 0;
                    opusPreSkipRemaining = 0;
                } else {
                    continue;
                }
            }

            if (pkt.serialNumber != activeOggSerial || pkt.chainIndex != activeOggChain) {
                continue;
            }

            if (activeOggCodec == CodecId::Vorbis) {
                if (!vorbisDec.headersComplete()) {
                    auto hr = vorbisDec.decodeHeaderPacket(pkt.data);
                    if (!hr) return Unexpected(hr.error());
                    ++oggVorbisHeadersSeen;
                    if (oggVorbisHeadersSeen == 2) {
                        // Vorbis comment packet parsed -> emit live MetadataChanged!
                        emitMetadataEvent(vorbisDec.metadata());
                    } else if (vorbisDec.headersComplete()) {
                        const auto& vf = vorbisDec.format();
                        if (vf.sampleRateHz != format.sampleRateHz ||
                            vf.channelCount != format.channelCount ||
                            format.codecId != CodecId::Vorbis) {
                            emitFormatEvent(vf);
                        }
                    }
                } else {
                    auto pcmRes = vorbisDec.decodeAudioPacket(pkt.data);
                    if (!pcmRes) return Unexpected(pcmRes.error());
                    if (!pcmRes->empty()) {
                        pushPcm(pcmRes->data(), pcmRes->size());
                    }
                }
            } else if (activeOggCodec == CodecId::Flac) {
                if (pkt.isBos) {
                    // Ogg-FLAC BOS: 0x7F "FLAC" ver(2) hdrCount(2) "fLaC" + STREAMINFO block (38 bytes)
                    if (pkt.data.size() >= 51 && std::memcmp(pkt.data.data() + 9, "fLaC", 4) == 0) {
                        oggFlacHeaderPrefix.assign(pkt.data.begin() + 9, pkt.data.end());
                        // Mark STREAMINFO as last metadata block for synthetic single-frame decoding
                        if (oggFlacHeaderPrefix.size() >= 5) {
                            oggFlacHeaderPrefix[4] |= 0x80u;
                            // Clear totalSamples (byte 21 low nibble + bytes 22..25) and MD5 (bytes 26..41)
                            if (oggFlacHeaderPrefix.size() >= 42) {
                                oggFlacHeaderPrefix[21] &= 0xF0u;
                                for (size_t i = 22; i < 42; ++i) oggFlacHeaderPrefix[i] = 0;
                            }
                        }
                        auto fmtRes = flacCodec.readFormat(oggFlacHeaderPrefix);
                        if (fmtRes) {
                            AudioFormat af;
                            af.sampleRateHz = fmtRes->sampleRateHz;
                            af.channelCount = fmtRes->channelCount;
                            af.bitDepth = fmtRes->bitDepth;
                            af.sampleFormat = SampleFormat::Float32;
                            af.fileFormat = FileFormat::Flac;
                            af.containerFormat = ContainerFormat::Ogg;
                            af.codecId = CodecId::Flac;
                            emitFormatEvent(af);
                        }
                    }
                } else if (!oggFlacHeadersDone) {
                    if (!pkt.data.empty()) {
                        const uint8_t hdr = pkt.data[0];
                        const uint8_t btype = hdr & 0x7Fu;
                        if (btype == 4 && pkt.data.size() >= 4) {
                            auto parsed = ogg::parseVorbisCommentPacket(
                                std::span<const uint8_t>(pkt.data.data() + 4, pkt.data.size() - 4),
                                ogg::VorbisCommentFraming::Raw);
                            if (parsed) emitMetadataEvent(parsed->metadata);
                        }
                        if ((hdr & 0x80u) != 0) oggFlacHeadersDone = true;
                    }
                } else if (pkt.data.size() >= 2 && pkt.data[0] == 0xFFu && (pkt.data[1] & 0xFCu) == 0xF8u) {
                    // Decode single FLAC frame by pairing with clean STREAMINFO prefix
                    auto decRes = flacCodec.decodeLiveFrames(oggFlacHeaderPrefix, pkt.data);
                    if (decRes && !decRes->samples.empty()) {
                        pushPcm(decRes->samples.data(), decRes->samples.size());
                    }
                }
            } else if (activeOggCodec == CodecId::Opus) {
                if (pkt.isBos) {
                    if (pkt.data.size() >= 19 && std::memcmp(pkt.data.data(), "OpusHead", 8) == 0) {
                        AudioFormat af;
                        af.sampleRateHz = 48000; // Opus always decodes at 48 kHz
                        af.channelCount = pkt.data[9];
                        af.sampleFormat = SampleFormat::Float32;
                        af.fileFormat = FileFormat::OggOpus;
                        af.containerFormat = ContainerFormat::Ogg;
                        af.codecId = CodecId::Opus;
                        opusPreSkip = readLe16(pkt.data.data() + 10);
                        opusPreSkipRemaining = opusPreSkip;
                        emitFormatEvent(af);

                        backendDec = CodecBackendRegistry::instance().createDecoder(CodecId::Opus);
                        if (backendDec) {
                            PacketDecoderConfig cfg;
                            cfg.codec = CodecId::Opus;
                            cfg.sampleRateHz = 48000;
                            cfg.channelCount = af.channelCount;
                            cfg.extradata.assign(pkt.data.begin(), pkt.data.end());
                            auto initRes = backendDec->initialize(cfg);
                            if (!initRes) return Unexpected(initRes.error());
                        }
                    }
                } else if (!opusHeadersDone) {
                    auto parsed = ogg::parseVorbisCommentPacket(
                        pkt.data, ogg::VorbisCommentFraming::Opus);
                    if (parsed) emitMetadataEvent(parsed->metadata);
                    opusHeadersDone = true;
                } else {
                    if (!backendDec) {
                        return makeUnexpected(AudioError{
                            "Ogg-Opus audio decoding requires a registered Opus codec backend", 0});
                    }
                    auto pcmRes = backendDec->decodePacket(pkt.data);
                    if (!pcmRes) return Unexpected(pcmRes.error());
                    if (!pcmRes->empty()) {
                        const size_t ch = static_cast<size_t>(std::max(1, format.channelCount));
                        size_t startSample = 0;
                        if (opusPreSkipRemaining > 0) {
                            const size_t frames = pcmRes->size() / ch;
                            const size_t skip = static_cast<size_t>(
                                std::min<uint64_t>(opusPreSkipRemaining, frames));
                            opusPreSkipRemaining -= skip;
                            startSample = skip * ch;
                        }
                        if (startSample < pcmRes->size()) {
                            pushPcm(pcmRes->data() + startSample, pcmRes->size() - startSample);
                        }
                    }
                }
            }
        }
        return true;
    }

    Expected<bool, AudioError> processMp3Bytes(std::span<const uint8_t> bytes) {
        std::span<const uint8_t> audioSlice = bytes;
        if (!mp3Id3Parsed) {
            mp3HeaderBuf.insert(mp3HeaderBuf.end(), bytes.begin(), bytes.end());
            if (mp3HeaderBuf.size() < 10) return true;
            if (std::memcmp(mp3HeaderBuf.data(), "ID3", 3) == 0) {
                const uint32_t tagSize =
                    ((static_cast<uint32_t>(mp3HeaderBuf[6] & 0x7Fu)) << 21) |
                    ((static_cast<uint32_t>(mp3HeaderBuf[7] & 0x7Fu)) << 14) |
                    ((static_cast<uint32_t>(mp3HeaderBuf[8] & 0x7Fu)) << 7) |
                    (static_cast<uint32_t>(mp3HeaderBuf[9] & 0x7Fu));
                const size_t totalTag = 10u + tagSize;
                if (mp3HeaderBuf.size() < totalTag) return true;
                auto parsedOpt = metadata::Id3v2Reader::readFromMemory(mp3HeaderBuf.data(), totalTag);
                if (parsedOpt && !parsedOpt->isEmpty()) {
                    emitMetadataEvent(*parsedOpt);
                }
                mp3Id3Parsed = true;
                std::vector<uint8_t> rem(
                    mp3HeaderBuf.begin() + static_cast<std::ptrdiff_t>(totalTag),
                    mp3HeaderBuf.end());
                mp3HeaderBuf.clear();
                if (rem.empty()) return true;
                return processMp3Bytes(rem);
            } else {
                mp3Id3Parsed = true;
                std::vector<uint8_t> all = std::move(mp3HeaderBuf);
                mp3HeaderBuf.clear();
                return processMp3Bytes(all);
            }
        }

        if (audioSlice.empty()) return true;
        auto decRes = mp3Dec.decode(audioSlice.data(), audioSlice.size());
        if (!decRes) return Unexpected(decRes.error());
        if (mp3Dec.sampleRateHz() > 0 && mp3Dec.channelCount() > 0 &&
            (format.sampleRateHz != mp3Dec.sampleRateHz() ||
             format.channelCount != mp3Dec.channelCount() ||
             format.codecId != CodecId::Mp3)) {
            AudioFormat af;
            af.sampleRateHz = mp3Dec.sampleRateHz();
            af.channelCount = mp3Dec.channelCount();
            af.sampleFormat = SampleFormat::Float32;
            af.fileFormat = FileFormat::Mp3;
            af.containerFormat = ContainerFormat::Raw;
            af.codecId = CodecId::Mp3;
            emitFormatEvent(af);
        }
        if (!decRes->empty()) {
            pushPcm(decRes->data(), decRes->size());
        }
        return true;
    }

    Expected<bool, AudioError> processAdtsBytes(std::span<const uint8_t> bytes) {
        auto fr = adtsFramer.feed(bytes);
        if (!fr) return Unexpected(fr.error());
        containers::AdtsFrame frame;
        while (adtsFramer.popFrame(frame)) {
            if (!adtsBackendInit) {
                AudioFormat af;
                af.sampleRateHz = frame.header.sampleRateHz;
                af.channelCount = frame.header.channelCount;
                af.sampleFormat = SampleFormat::Float32;
                af.fileFormat = FileFormat::AacAdts;
                af.containerFormat = ContainerFormat::Adts;
                af.codecId = CodecId::Aac;
                emitFormatEvent(af);

                backendDec = CodecBackendRegistry::instance().createDecoder(CodecId::Aac);
                if (!backendDec) {
                    return makeUnexpected(AudioError{
                        "ADTS/AAC decoding requires a registered platform AAC backend (e.g. WMF/AudioToolbox)", 0});
                }
                PacketDecoderConfig cfg;
                cfg.codec = CodecId::Aac;
                cfg.sampleRateHz = frame.header.sampleRateHz;
                cfg.channelCount = frame.header.channelCount;
                cfg.extradata = containers::buildAacAudioSpecificConfig(
                    frame.header.audioObjectType,
                    frame.header.sampleRateHz,
                    frame.header.channelCount);
                auto initRes = backendDec->initialize(cfg);
                if (!initRes) return Unexpected(initRes.error());
                adtsBackendInit = true;
            }
            auto pcmRes = backendDec->decodePacket(frame.rawAacPayload);
            if (!pcmRes) return Unexpected(pcmRes.error());
            if (!pcmRes->empty()) {
                pushPcm(pcmRes->data(), pcmRes->size());
            }
        }
        return true;
    }

    Expected<bool, AudioError> processWavBytes(std::span<const uint8_t> bytes) {
        wavBuf.insert(wavBuf.end(), bytes.begin(), bytes.end());
        if (!wavHeaderParsed) {
            if (wavBuf.size() < 44) return true;
            size_t pos = 12;
            bool gotFmt = false;
            size_t dataOffset = 0;
            while (pos + 8 <= wavBuf.size()) {
                const uint32_t ckSize = readLe32(wavBuf.data() + pos + 4);
                if (std::memcmp(wavBuf.data() + pos, "fmt ", 4) == 0) {
                    if (pos + 8 + 16 > wavBuf.size()) return true;
                    const uint8_t* fp = wavBuf.data() + pos + 8;
                    wavAudioFormat = readLe16(fp);
                    format.channelCount = readLe16(fp + 2);
                    format.sampleRateHz = static_cast<int>(readLe32(fp + 4));
                    wavBlockAlign = readLe16(fp + 12);
                    wavBitsPerSample = readLe16(fp + 14);
                    if (wavAudioFormat == 0xFFFEu && ckSize >= 40 && pos + 8 + 40 <= wavBuf.size()) {
                        wavAudioFormat = readLe16(fp + 24);
                    }
                    gotFmt = true;
                } else if (std::memcmp(wavBuf.data() + pos, "data", 4) == 0) {
                    dataOffset = pos + 8;
                    break;
                }
                const size_t next = pos + 8 + ckSize + (ckSize & 1u);
                if (next <= pos || next > wavBuf.size()) return true;
                pos = next;
            }
            if (!gotFmt || dataOffset == 0) return true;
            if (format.channelCount <= 0 || format.sampleRateHz <= 0 || wavBlockAlign == 0) {
                return makeUnexpected(AudioError{"Invalid WAV stream header", 0});
            }
            format.bitDepth = wavBitsPerSample;
            format.sampleFormat = SampleFormat::Float32;
            format.fileFormat = FileFormat::Wave;
            format.containerFormat = ContainerFormat::Wave;
            format.codecId = CodecId::Pcm;
            wavHeaderParsed = true;
            emitFormatEvent(format);
            wavBuf.erase(wavBuf.begin(), wavBuf.begin() + static_cast<std::ptrdiff_t>(dataOffset));
        }

        const size_t framesAvail = wavBuf.size() / wavBlockAlign;
        if (framesAvail == 0) return true;
        const size_t bytesUsed = framesAvail * wavBlockAlign;
        const size_t totalSamples = framesAvail * static_cast<size_t>(format.channelCount);
        std::vector<float> tmp(totalSamples);
        const uint8_t* src = wavBuf.data();
        if (wavAudioFormat == 3 && wavBitsPerSample == 32) {
            std::memcpy(tmp.data(), src, totalSamples * sizeof(float));
        } else if (wavAudioFormat == 1 && wavBitsPerSample == 16) {
            for (size_t i = 0; i < totalSamples; ++i) {
                const int16_t s = static_cast<int16_t>(readLe16(src + i * 2));
                tmp[i] = static_cast<float>(s) / 32768.0f;
            }
        } else if (wavAudioFormat == 1 && wavBitsPerSample == 24) {
            for (size_t i = 0; i < totalSamples; ++i) {
                int32_t v = static_cast<int32_t>(src[i * 3]) |
                            (static_cast<int32_t>(src[i * 3 + 1]) << 8) |
                            (static_cast<int32_t>(src[i * 3 + 2]) << 16);
                if (v & 0x800000) v |= ~0xFFFFFF;
                tmp[i] = static_cast<float>(v) / 8388608.0f;
            }
        } else if (wavAudioFormat == 1 && wavBitsPerSample == 32) {
            for (size_t i = 0; i < totalSamples; ++i) {
                const int32_t s = static_cast<int32_t>(readLe32(src + i * 4));
                tmp[i] = static_cast<float>(static_cast<double>(s) / 2147483648.0);
            }
        } else {
            return makeUnexpected(AudioError{
                "Unsupported WAV sample format in live stream", 0});
        }
        pushPcm(tmp.data(), tmp.size());
        wavBuf.erase(wavBuf.begin(), wavBuf.begin() + static_cast<std::ptrdiff_t>(bytesUsed));
        return true;
    }

    Expected<bool, AudioError> processNativeFlacBytes(std::span<const uint8_t> bytes, bool isFinal) {
        nativeFlacBuf.insert(nativeFlacBuf.end(), bytes.begin(), bytes.end());
        if (!nativeFlacHeaderReady) {
            if (nativeFlacBuf.size() < 42 || std::memcmp(nativeFlacBuf.data(), "fLaC", 4) != 0) {
                return true;
            }
            size_t pos = 4;
            bool last = false;
            while (!last) {
                if (pos + 4 > nativeFlacBuf.size()) return true;
                const uint8_t hdr = nativeFlacBuf[pos];
                last = (hdr & 0x80u) != 0;
                const uint32_t len = (static_cast<uint32_t>(nativeFlacBuf[pos + 1]) << 16) |
                                     (static_cast<uint32_t>(nativeFlacBuf[pos + 2]) << 8) |
                                     nativeFlacBuf[pos + 3];
                if (pos + 4 + len > nativeFlacBuf.size()) return true;
                if ((hdr & 0x7Fu) == 4) {
                    auto parsed = ogg::parseVorbisCommentPacket(
                        std::span<const uint8_t>(nativeFlacBuf.data() + pos + 4, len),
                        ogg::VorbisCommentFraming::Raw);
                    if (parsed && !parsed->metadata.isEmpty()) emitMetadataEvent(parsed->metadata);
                }
                pos += 4 + len;
            }
            nativeFlacHeaderPrefix.assign(nativeFlacBuf.begin(), nativeFlacBuf.begin() + 42);
            nativeFlacHeaderPrefix[4] = 0x80u; // STREAMINFO only, marked last
            // Clear totalSamples (byte 21 low nibble + bytes 22..25) and MD5 (bytes 26..41)
            nativeFlacHeaderPrefix[21] &= 0xF0u;
            for (size_t i = 22; i < 42; ++i) nativeFlacHeaderPrefix[i] = 0;

            auto fmtRes = flacCodec.readFormat(nativeFlacHeaderPrefix);
            if (!fmtRes) {
                return makeUnexpected(AudioError{fmtRes.error().message, 0});
            }
            AudioFormat af;
            af.sampleRateHz = fmtRes->sampleRateHz;
            af.channelCount = fmtRes->channelCount;
            af.bitDepth = fmtRes->bitDepth;
            af.sampleFormat = SampleFormat::Float32;
            af.fileFormat = FileFormat::Flac;
            af.containerFormat = ContainerFormat::FlacNative;
            af.codecId = CodecId::Flac;
            emitFormatEvent(af);
            nativeFlacHeaderReady = true;
            nativeFlacBuf.erase(nativeFlacBuf.begin(),
                                nativeFlacBuf.begin() + static_cast<std::ptrdiff_t>(pos));
        }

        // Decode complete FLAC frames as soon as the next frame sync (0xFF 0xF8/0xF9) arrives
        // (or all remaining bytes on finish()).
        while (nativeFlacBuf.size() >= 16) {
            if (nativeFlacBuf[0] != 0xFFu || (nativeFlacBuf[1] & 0xFCu) != 0xF8u) {
                nativeFlacBuf.erase(nativeFlacBuf.begin());
                continue;
            }
            size_t frameEnd = isFinal ? nativeFlacBuf.size() : 0;
            if (!isFinal) {
                // Find next plausible FLAC frame sync boundary and validate via decodeLiveFrames.
                for (size_t i = 16; i + 2 <= nativeFlacBuf.size(); ++i) {
                    if (nativeFlacBuf[i] == 0xFFu && (nativeFlacBuf[i + 1] & 0xFCu) == 0xF8u) {
                        auto dec = flacCodec.decodeLiveFrames(
                            nativeFlacHeaderPrefix,
                            std::span<const uint8_t>(nativeFlacBuf.data(), i));
                        if (dec && !dec->samples.empty()) {
                            pushPcm(dec->samples.data(), dec->samples.size());
                            frameEnd = i;
                            break;
                        }
                    }
                }
                if (frameEnd == 0) break; // Wait for more bytes
                nativeFlacBuf.erase(nativeFlacBuf.begin(),
                                    nativeFlacBuf.begin() + static_cast<std::ptrdiff_t>(frameEnd));
            } else {
                auto dec = flacCodec.decodeLiveFrames(
                    nativeFlacHeaderPrefix,
                    std::span<const uint8_t>(nativeFlacBuf.data(), nativeFlacBuf.size()));
                if (dec && !dec->samples.empty()) {
                    pushPcm(dec->samples.data(), dec->samples.size());
                }
                nativeFlacBuf.clear();
                break;
            }
        }
        return true;
    }

    Expected<bool, AudioError> dispatchAudioBytes(std::span<const uint8_t> audioBytes, bool isFinal) {
        if (detectedFormat == FileFormat::Unknown) {
            sniffBuf.insert(sniffBuf.end(), audioBytes.begin(), audioBytes.end());
            if (!trySniffFormat()) return true;
            std::vector<uint8_t> buffered = std::move(sniffBuf);
            sniffBuf.clear();
            return dispatchAudioBytes(buffered, isFinal);
        }

        switch (detectedFormat) {
            case FileFormat::OggVorbis:
            case FileFormat::OggOpus:
                return processOggBytes(audioBytes);
            case FileFormat::Flac:
                if (!nativeFlacHeaderReady && nativeFlacBuf.empty() &&
                    audioBytes.size() >= 4 && std::memcmp(audioBytes.data(), "OggS", 4) == 0) {
                    activeOggCodec = CodecId::Flac;
                    return processOggBytes(audioBytes);
                }
                if (activeOggCodec == CodecId::Flac) {
                    return processOggBytes(audioBytes);
                }
                return processNativeFlacBytes(audioBytes, isFinal);
            case FileFormat::Mp3:
                return processMp3Bytes(audioBytes);
            case FileFormat::AacAdts:
                return processAdtsBytes(audioBytes);
            case FileFormat::Wave:
                return processWavBytes(audioBytes);
            default:
                return makeUnexpected(AudioError{
                    "Unsupported format in LiveAudioDecoder", 0});
        }
    }
};

LiveAudioDecoder::LiveAudioDecoder() : impl_(std::make_unique<Impl>()) {}
LiveAudioDecoder::~LiveAudioDecoder() = default;
LiveAudioDecoder::LiveAudioDecoder(LiveAudioDecoder&&) noexcept = default;
LiveAudioDecoder& LiveAudioDecoder::operator=(LiveAudioDecoder&&) noexcept = default;

void LiveAudioDecoder::configure(const LiveDecodeOptions& options) {
    reset();
    impl_->options = options;
    impl_->icyDemuxer.reset(options.icyMetaInterval);
}

Expected<size_t, AudioError> LiveAudioDecoder::pushBytes(std::span<const uint8_t> compressedBytes) {
    if (compressedBytes.empty()) return availableFrames();

    std::span<const uint8_t> audioBytes = compressedBytes;
    std::vector<uint8_t> demuxedAudio;
    if (impl_->icyDemuxer.metaintBytes() > 0) {
        std::vector<containers::IcyMetadataEvent> icyEvents;
        impl_->icyDemuxer.process(compressedBytes, demuxedAudio, icyEvents);
        for (const auto& ev : icyEvents) {
            AudioMetadata meta = impl_->metadata;
            if (!ev.artist.empty()) meta.artist = ev.artist;
            if (!ev.title.empty()) meta.title = ev.title;
            else if (!ev.streamTitle.empty()) meta.title = ev.streamTitle;
            if (!ev.streamUrl.empty()) meta.streamUrl = ev.streamUrl;
            impl_->emitMetadataEvent(meta);
        }
        audioBytes = demuxedAudio;
    }

    auto res = impl_->dispatchAudioBytes(audioBytes, false);
    if (!res) return Unexpected(res.error());
    return availableFrames();
}

Expected<size_t, AudioError> LiveAudioDecoder::finish() {
    if (impl_->detectedFormat == FileFormat::Mp3) {
        auto fl = impl_->mp3Dec.finish();
        if (fl && !fl->empty()) {
            impl_->pushPcm(fl->data(), fl->size());
        }
    } else if (impl_->detectedFormat == FileFormat::Flac &&
               impl_->activeOggCodec != CodecId::Flac) {
        auto res = impl_->processNativeFlacBytes({}, true);
        if (!res) return Unexpected(res.error());
    } else if (impl_->backendDec) {
        auto fl = impl_->backendDec->flush();
        if (fl && !fl->empty()) {
            impl_->pushPcm(fl->data(), fl->size());
        }
    }
    LiveStreamEvent eos;
    eos.type = LiveStreamEventType::EndOfStream;
    eos.format = impl_->format;
    impl_->events.push_back(std::move(eos));
    return availableFrames();
}

size_t LiveAudioDecoder::pullPcm(float* outInterleavedPcm, size_t maxSampleFrames) {
    if (!outInterleavedPcm || maxSampleFrames == 0) return 0;
    const size_t ch = static_cast<size_t>(std::max(1, impl_->format.channelCount));
    const size_t availFrames = availableFrames();
    const size_t takeFrames = std::min(maxSampleFrames, availFrames);
    const size_t takeSamples = takeFrames * ch;
    std::memcpy(outInterleavedPcm, impl_->pcmQueue.data() + impl_->pcmReadOffset,
                takeSamples * sizeof(float));
    impl_->pcmReadOffset += takeSamples;
    if (impl_->pcmReadOffset == impl_->pcmQueue.size()) {
        impl_->pcmQueue.clear();
        impl_->pcmReadOffset = 0;
    }
    return takeFrames;
}

std::vector<float> LiveAudioDecoder::drainPcm() {
    const size_t avail = impl_->pcmQueue.size() - impl_->pcmReadOffset;
    if (avail == 0) return {};
    std::vector<float> out(
        impl_->pcmQueue.begin() + static_cast<std::ptrdiff_t>(impl_->pcmReadOffset),
        impl_->pcmQueue.end());
    impl_->pcmQueue.clear();
    impl_->pcmReadOffset = 0;
    return out;
}

size_t LiveAudioDecoder::availableFrames() const noexcept {
    const size_t ch = static_cast<size_t>(std::max(1, impl_->format.channelCount));
    return (impl_->pcmQueue.size() - impl_->pcmReadOffset) / ch;
}

bool LiveAudioDecoder::popEvent(LiveStreamEvent& outEvent) {
    if (impl_->events.empty()) return false;
    outEvent = std::move(impl_->events.front());
    impl_->events.pop_front();
    return true;
}

bool LiveAudioDecoder::hasEvents() const noexcept {
    return !impl_->events.empty();
}

const AudioFormat& LiveAudioDecoder::format() const noexcept {
    return impl_->format;
}

const AudioMetadata& LiveAudioDecoder::metadata() const noexcept {
    return impl_->metadata;
}

void LiveAudioDecoder::reset() {
    impl_->detectedFormat = FileFormat::Unknown;
    impl_->format = AudioFormat{};
    impl_->metadata = AudioMetadata{};
    impl_->sniffBuf.clear();
    impl_->pcmQueue.clear();
    impl_->pcmReadOffset = 0;
    impl_->events.clear();
    impl_->oggDemuxer.reset();
    impl_->activeOggSerial = 0;
    impl_->activeOggChain = ~uint32_t{0};
    impl_->activeOggCodec = CodecId::Unknown;
    impl_->vorbisDec.resetAll();
    impl_->oggVorbisHeadersSeen = 0;
    impl_->oggFlacHeaderPrefix.clear();
    impl_->oggFlacHeadersDone = false;
    impl_->backendDec.reset();
    impl_->opusHeadersDone = false;
    impl_->opusPreSkip = 0;
    impl_->opusPreSkipRemaining = 0;
    impl_->mp3Dec.reset();
    impl_->mp3Id3Parsed = false;
    impl_->mp3HeaderBuf.clear();
    impl_->adtsFramer.reset();
    impl_->adtsBackendInit = false;
    impl_->nativeFlacBuf.clear();
    impl_->nativeFlacHeaderPrefix.clear();
    impl_->nativeFlacHeaderReady = false;
    impl_->wavBuf.clear();
    impl_->wavHeaderParsed = false;
}

// ============================================================================
// LiveAudioEncoder
// ============================================================================

struct LiveAudioEncoder::Impl {
    bool open = false;
    LiveEncodeOptions options;

    vorbis::VorbisStreamEncoder vorbisEnc;
    flac::FlacStreamEncoder flacEnc;
    mp3::Mp3StreamEncoder mp3Enc;
    std::unique_ptr<IAudioPacketEncoder> backendEnc;
};

LiveAudioEncoder::LiveAudioEncoder() : impl_(std::make_unique<Impl>()) {}
LiveAudioEncoder::~LiveAudioEncoder() = default;
LiveAudioEncoder::LiveAudioEncoder(LiveAudioEncoder&&) noexcept = default;
LiveAudioEncoder& LiveAudioEncoder::operator=(LiveAudioEncoder&&) noexcept = default;

Expected<std::vector<uint8_t>, AudioError> LiveAudioEncoder::open(const LiveEncodeOptions& options) {
    reset();
    if (options.sampleRateHz <= 0 || options.channelCount <= 0) {
        return makeUnexpected(AudioError{
            "Invalid sampleRateHz or channelCount for LiveAudioEncoder", 0});
    }
    impl_->options = options;
    const AudioMetadata* metaPtr = options.hasMetadata ? &options.metadata : nullptr;

    switch (options.format) {
        case FileFormat::OggVorbis: {
            auto hdr = impl_->vorbisEnc.open(
                options.sampleRateHz, options.channelCount, options.vorbis, metaPtr);
            if (!hdr) return Unexpected(hdr.error());
            impl_->open = true;
            return hdr;
        }
        case FileFormat::Flac: {
            flac::FlacMetadata flacMeta;
            const flac::FlacMetadata* fmPtr = nullptr;
            if (metaPtr) {
                flacMeta.title = metaPtr->title;
                flacMeta.artist = metaPtr->artist;
                flacMeta.album = metaPtr->album;
                flacMeta.genre = metaPtr->genre;
                flacMeta.comment = metaPtr->comment;
                flacMeta.lyrics = metaPtr->lyrics;
                flacMeta.year = metaPtr->year;
                flacMeta.trackNumber = metaPtr->trackNumber;
                flacMeta.coverArtData = metaPtr->coverArtData;
                flacMeta.coverArtMimeType = metaPtr->coverArtMimeType;
                fmPtr = &flacMeta;
            }
            auto hdr = impl_->flacEnc.open(
                options.sampleRateHz, options.channelCount, options.bitDepth, fmPtr, options.flac);
            if (!hdr) return makeUnexpected(AudioError{hdr.error().message, 0});
            impl_->open = true;
            return *hdr;
        }
        case FileFormat::Mp3: {
            const int br = options.mp3.bitrateKbps > 0
                ? options.mp3.bitrateKbps
                : (options.sampleRateHz >= 32000 ? 192 : 128);
            const auto rcMode = options.mp3.rateMode == Mp3RateMode::VariableBitrate
                ? mp3::Mp3RateControlMode::VariableBitrate
                : (options.mp3.rateMode == Mp3RateMode::AverageBitrate
                       ? mp3::Mp3RateControlMode::AverageBitrate
                       : mp3::Mp3RateControlMode::ConstantBitrate);
            auto ok = impl_->mp3Enc.open(
                options.sampleRateHz, options.channelCount, br,
                options.mp3.enableCrc, rcMode, options.mp3.vbrQuality);
            if (!ok) return Unexpected(ok.error());
            std::vector<uint8_t> hdr;
            if (metaPtr && !metaPtr->isEmpty()) {
                auto tagRes = metadata::Id3v2Writer::prependTag({}, *metaPtr);
                if (tagRes) hdr = std::move(*tagRes);
            }
            impl_->open = true;
            return hdr;
        }
        case FileFormat::Wave: {
            if (options.bitDepth != 16 && options.bitDepth != 24 && options.bitDepth != 32) {
                return makeUnexpected(AudioError{
                    "Live WAV encoder supports 16-bit, 24-bit PCM, or 32-bit float", 0});
            }
            const uint16_t audioFmt = (options.bitDepth == 32) ? 3u : 1u;
            const uint16_t blockAlign = static_cast<uint16_t>(
                options.channelCount * (options.bitDepth / 8));
            const uint32_t byteRate = static_cast<uint32_t>(options.sampleRateHz) * blockAlign;
            // Streaming WAV uses 0xFFFFFFFF indeterminate sizes (RFC / broadcast convention).
            std::vector<uint8_t> hdr;
            hdr.reserve(44);
            hdr.insert(hdr.end(), {'R', 'I', 'F', 'F'});
            appendLe32(hdr, 0xFFFFFFFFu);
            hdr.insert(hdr.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
            appendLe32(hdr, 16u);
            appendLe16(hdr, audioFmt);
            appendLe16(hdr, static_cast<uint16_t>(options.channelCount));
            appendLe32(hdr, static_cast<uint32_t>(options.sampleRateHz));
            appendLe32(hdr, byteRate);
            appendLe16(hdr, blockAlign);
            appendLe16(hdr, static_cast<uint16_t>(options.bitDepth));
            hdr.insert(hdr.end(), {'d', 'a', 't', 'a'});
            appendLe32(hdr, 0xFFFFFFFFu);
            impl_->open = true;
            return hdr;
        }
        case FileFormat::AacAdts: {
            impl_->backendEnc = CodecBackendRegistry::instance().createEncoder(CodecId::Aac);
            if (!impl_->backendEnc) {
                return makeUnexpected(AudioError{
                    "ADTS/AAC live encoding requires a registered AAC encoder backend", 0});
            }
            PacketEncoderConfig cfg;
            cfg.codec = CodecId::Aac;
            cfg.sampleRateHz = options.sampleRateHz;
            cfg.channelCount = options.channelCount;
            cfg.bitrateKbps = options.aacBitrateKbps;
            auto initRes = impl_->backendEnc->initialize(cfg);
            if (!initRes) return Unexpected(initRes.error());
            impl_->open = true;
            return std::vector<uint8_t>{};
        }
        default:
            return makeUnexpected(AudioError{
                "Unsupported output format for LiveAudioEncoder", 0});
    }
}

Expected<std::vector<uint8_t>, AudioError> LiveAudioEncoder::encodePcm(
    const float* interleavedPcm,
    size_t sampleFrameCount) {
    if (!impl_->open) {
        return makeUnexpected(AudioError{"LiveAudioEncoder is not open", 0});
    }
    if (sampleFrameCount == 0) return std::vector<uint8_t>{};
    if (!interleavedPcm) {
        return makeUnexpected(AudioError{"Null PCM pointer", 0});
    }

    switch (impl_->options.format) {
        case FileFormat::OggVorbis:
            return impl_->vorbisEnc.encodeChunk(interleavedPcm, sampleFrameCount);
        case FileFormat::Flac: {
            auto r = impl_->flacEnc.encodeFloatChunk(interleavedPcm, sampleFrameCount);
            if (!r) return makeUnexpected(AudioError{r.error().message, 0});
            return *r;
        }
        case FileFormat::Mp3:
            return impl_->mp3Enc.encodeChunk(interleavedPcm, sampleFrameCount);
        case FileFormat::Wave: {
            const size_t n = sampleFrameCount * static_cast<size_t>(impl_->options.channelCount);
            std::vector<uint8_t> out;
            if (impl_->options.bitDepth == 32) {
                out.resize(n * sizeof(float));
                std::memcpy(out.data(), interleavedPcm, n * sizeof(float));
            } else if (impl_->options.bitDepth == 16) {
                out.reserve(n * 2);
                for (size_t i = 0; i < n; ++i) {
                    const float c = std::clamp(interleavedPcm[i], -1.0f, 1.0f);
                    const int16_t s = static_cast<int16_t>(std::lrint(c * 32767.0f));
                    appendLe16(out, static_cast<uint16_t>(s));
                }
            } else { // 24-bit
                out.reserve(n * 3);
                for (size_t i = 0; i < n; ++i) {
                    const float c = std::clamp(interleavedPcm[i], -1.0f, 1.0f);
                    const int32_t s = static_cast<int32_t>(std::lrint(c * 8388607.0f));
                    out.push_back(static_cast<uint8_t>(s & 0xFF));
                    out.push_back(static_cast<uint8_t>((s >> 8) & 0xFF));
                    out.push_back(static_cast<uint8_t>((s >> 16) & 0xFF));
                }
            }
            return out;
        }
        case FileFormat::AacAdts: {
            const size_t n = sampleFrameCount * static_cast<size_t>(impl_->options.channelCount);
            auto pkts = impl_->backendEnc->encodePcm(std::span<const float>(interleavedPcm, n));
            if (!pkts) return Unexpected(pkts.error());
            std::vector<uint8_t> out;
            for (const auto& pkt : *pkts) {
                auto adtsHdr = containers::buildAdtsHeader(
                    2, impl_->options.sampleRateHz, impl_->options.channelCount, pkt.size());
                if (!adtsHdr) return Unexpected(adtsHdr.error());
                out.insert(out.end(), adtsHdr->begin(), adtsHdr->end());
                out.insert(out.end(), pkt.begin(), pkt.end());
            }
            return out;
        }
        default:
            return makeUnexpected(AudioError{"Unsupported format", 0});
    }
}

Expected<std::vector<uint8_t>, AudioError> LiveAudioEncoder::finish() {
    if (!impl_->open) {
        return makeUnexpected(AudioError{"LiveAudioEncoder is not open", 0});
    }
    impl_->open = false;
    switch (impl_->options.format) {
        case FileFormat::OggVorbis:
            return impl_->vorbisEnc.finish();
        case FileFormat::Flac: {
            auto r = impl_->flacEnc.finish();
            if (!r) return makeUnexpected(AudioError{r.error().message, 0});
            return *r;
        }
        case FileFormat::Mp3:
            return impl_->mp3Enc.flush();
        case FileFormat::Wave:
            return std::vector<uint8_t>{};
        case FileFormat::AacAdts: {
            auto pkts = impl_->backendEnc->flush();
            if (!pkts) return Unexpected(pkts.error());
            std::vector<uint8_t> out;
            for (const auto& pkt : *pkts) {
                auto adtsHdr = containers::buildAdtsHeader(
                    2, impl_->options.sampleRateHz, impl_->options.channelCount, pkt.size());
                if (!adtsHdr) return Unexpected(adtsHdr.error());
                out.insert(out.end(), adtsHdr->begin(), adtsHdr->end());
                out.insert(out.end(), pkt.begin(), pkt.end());
            }
            return out;
        }
        default:
            return std::vector<uint8_t>{};
    }
}

bool LiveAudioEncoder::isOpen() const noexcept {
    return impl_->open;
}

void LiveAudioEncoder::reset() {
    impl_->open = false;
    impl_->vorbisEnc.reset();
    impl_->flacEnc.reset();
    impl_->mp3Enc.reset();
    impl_->backendEnc.reset();
}

} // namespace audio_io
