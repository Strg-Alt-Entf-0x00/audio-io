// adts_framer.cpp - Clean-room MPEG-2/4 ADTS stream parser, framer, and ICY metadata demuxer
// Part of audio-io

#include "audio_io/containers.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace audio_io::containers {
namespace {

constexpr int kAdtsSampleRates[13] = {
    96000, 88200, 64000, 48000, 44100, 32000, 24000,
    22050, 16000, 12000, 11025, 8000, 7350
};

constexpr int kAdtsChannelCounts[8] = {
    0, 1, 2, 3, 4, 5, 6, 8
};

int sampleRateToAdtsIndex(int sr) noexcept {
    for (int i = 0; i < 13; ++i) {
        if (kAdtsSampleRates[i] == sr) return i;
    }
    return -1;
}

int channelCountToAdtsConfig(int ch) noexcept {
    for (int i = 1; i < 8; ++i) {
        if (kAdtsChannelCounts[i] == ch) return i;
    }
    return -1;
}

std::string trimSpaces(std::string_view sv) {
    size_t b = 0;
    size_t e = sv.size();
    while (b < e && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
    return std::string(sv.substr(b, e - b));
}

std::string extractIcyField(std::string_view raw, std::string_view key) {
    // Format: StreamTitle='Artist - Song';StreamUrl='https://...';
    const std::string needle = std::string(key) + "='";
    const size_t pos = raw.find(needle);
    if (pos == std::string_view::npos) return {};
    const size_t start = pos + needle.size();
    // ICY uses `';` as terminator (single quotes inside titles are possible without `;`).
    size_t end = raw.find("';", start);
    if (end == std::string_view::npos) {
        end = raw.rfind('\'');
        if (end == std::string_view::npos || end < start) return {};
    }
    return std::string(raw.substr(start, end - start));
}

} // namespace

Expected<AdtsHeader, AudioError> parseAdtsHeader(std::span<const uint8_t> bytes) {
    if (bytes.size() < 7) {
        return makeUnexpected(AudioError{"ADTS header requires at least 7 bytes", 0});
    }
    // 12-bit syncword = 0xFFF, layer (bits 1..2 of byte 1) MUST be 00.
    if (bytes[0] != 0xFFu || (bytes[1] & 0xF6u) != 0xF0u) {
        return makeUnexpected(AudioError{"Invalid ADTS syncword or layer bits", 0});
    }

    AdtsHeader h;
    h.mpegVersion = static_cast<uint8_t>((bytes[1] >> 3) & 1u);
    h.protectionAbsent = (bytes[1] & 1u) != 0;
    h.headerLength = h.protectionAbsent ? 7 : 9;

    const uint8_t profileMinus1 = static_cast<uint8_t>((bytes[2] >> 6) & 3u);
    h.audioObjectType = static_cast<uint8_t>(profileMinus1 + 1);
    h.samplingFreqIndex = static_cast<uint8_t>((bytes[2] >> 2) & 0x0Fu);
    if (h.samplingFreqIndex >= 13) {
        return makeUnexpected(AudioError{"Invalid ADTS sampling_frequency_index", 0});
    }
    h.sampleRateHz = kAdtsSampleRates[h.samplingFreqIndex];

    h.channelConfig = static_cast<uint8_t>(
        ((bytes[2] & 1u) << 2) | ((bytes[3] >> 6) & 3u));
    if (h.channelConfig >= 8) {
        return makeUnexpected(AudioError{"Invalid ADTS channel_configuration", 0});
    }
    h.channelCount = kAdtsChannelCounts[h.channelConfig];

    h.frameLength = static_cast<uint16_t>(
        ((static_cast<uint16_t>(bytes[3] & 0x03u)) << 11) |
        (static_cast<uint16_t>(bytes[4]) << 3) |
        ((bytes[5] >> 5) & 0x07u));
    h.rawDataBlocks = static_cast<uint8_t>((bytes[6] & 0x03u) + 1);

    if (h.frameLength < h.headerLength) {
        return makeUnexpected(AudioError{"ADTS frame_length is smaller than header size", 0});
    }
    return h;
}

std::vector<uint8_t> buildAacAudioSpecificConfig(
    uint8_t audioObjectType,
    int sampleRateHz,
    int channelCount) {
    const int srIdx = sampleRateToAdtsIndex(sampleRateHz);
    const int chCfg = channelCountToAdtsConfig(channelCount);
    const uint8_t aot = (audioObjectType >= 1 && audioObjectType <= 31) ? audioObjectType : 2;
    const uint8_t ch = (chCfg >= 0) ? static_cast<uint8_t>(chCfg) : 2;

    if (srIdx >= 0) {
        // 5 bits AOT | 4 bits srIdx | 4 bits chCfg | 3 bits GASpecificConfig(0)
        const uint16_t asc = static_cast<uint16_t>(
            (static_cast<uint16_t>(aot) << 11) |
            (static_cast<uint16_t>(srIdx) << 7) |
            (static_cast<uint16_t>(ch) << 3));
        return {static_cast<uint8_t>(asc >> 8), static_cast<uint8_t>(asc & 0xFFu)};
    }

    // Explicit 24-bit sampling frequency (srIdx = 15): 5 + 4 + 24 + 4 + 3 = 40 bits (5 bytes)
    const uint32_t sr = static_cast<uint32_t>(std::max(0, sampleRateHz));
    const uint64_t bits =
        (static_cast<uint64_t>(aot) << 35) |
        (uint64_t{15} << 31) |
        (static_cast<uint64_t>(sr & 0xFFFFFFu) << 7) |
        (static_cast<uint64_t>(ch) << 3);
    return {
        static_cast<uint8_t>((bits >> 32) & 0xFFu),
        static_cast<uint8_t>((bits >> 24) & 0xFFu),
        static_cast<uint8_t>((bits >> 16) & 0xFFu),
        static_cast<uint8_t>((bits >> 8) & 0xFFu),
        static_cast<uint8_t>(bits & 0xFFu)
    };
}

Expected<std::vector<uint8_t>, AudioError> buildAdtsHeader(
    uint8_t audioObjectType,
    int sampleRateHz,
    int channelCount,
    size_t rawPayloadSize) {
    const int srIdx = sampleRateToAdtsIndex(sampleRateHz);
    if (srIdx < 0) {
        return makeUnexpected(AudioError{"Sample rate not supported by ADTS header", 0});
    }
    const int chCfg = channelCountToAdtsConfig(channelCount);
    if (chCfg < 0) {
        return makeUnexpected(AudioError{"Channel count not supported by ADTS header", 0});
    }
    const size_t totalLen = rawPayloadSize + 7;
    if (totalLen > 0x1FFFu) {
        return makeUnexpected(AudioError{
            "ADTS frame exceeds 13-bit frame_length limit (8191 bytes)", 0});
    }

    const uint8_t profile = static_cast<uint8_t>(std::clamp<int>(audioObjectType, 1, 4) - 1);
    std::vector<uint8_t> h(7, 0);
    h[0] = 0xFFu;
    h[1] = 0xF1u; // MPEG-4 (ID=0), layer=00, protection_absent=1
    h[2] = static_cast<uint8_t>((profile << 6) | (srIdx << 2) | ((chCfg >> 2) & 1));
    h[3] = static_cast<uint8_t>(((chCfg & 3) << 6) | ((totalLen >> 11) & 3));
    h[4] = static_cast<uint8_t>((totalLen >> 3) & 0xFFu);
    h[5] = static_cast<uint8_t>(((totalLen & 7) << 5) | 0x1Fu); // fullness = 0x7FF (VBR)
    h[6] = 0xFCu; // fullness low + 0 raw_data_blocks_minus_1
    return h;
}

Expected<size_t, AudioError> AdtsStreamFramer::feed(std::span<const uint8_t> bytes) {
    if (!bytes.empty()) {
        if (readOffset_ > 0 && readOffset_ == buffer_.size()) {
            buffer_.clear();
            readOffset_ = 0;
        } else if (readOffset_ > 65536) {
            buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(readOffset_));
            readOffset_ = 0;
        }
        buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
    }

    size_t produced = 0;
    while (buffer_.size() - readOffset_ >= 7) {
        const size_t avail = buffer_.size() - readOffset_;
        const uint8_t* ptr = buffer_.data() + readOffset_;

        if (ptr[0] != 0xFFu || (ptr[1] & 0xF6u) != 0xF0u) {
            // Resync to next 0xFF byte.
            const uint8_t* nextFf = static_cast<const uint8_t*>(
                std::memchr(ptr + 1, 0xFF, avail - 1));
            if (!nextFf) {
                resyncBytesSkipped_ += avail;
                buffer_.clear();
                readOffset_ = 0;
                break;
            }
            const size_t skip = static_cast<size_t>(nextFf - ptr);
            resyncBytesSkipped_ += skip;
            readOffset_ += skip;
            continue;
        }

        auto hdrRes = parseAdtsHeader(std::span<const uint8_t>(ptr, avail));
        if (!hdrRes) {
            ++resyncBytesSkipped_;
            ++readOffset_;
            continue;
        }
        const AdtsHeader hdr = *hdrRes;
        if (avail < hdr.frameLength) {
            break; // Need more bytes to complete this frame.
        }

        // If at least 2 bytes follow this frame, verify they also begin with ADTS sync
        // (guards against false 0xFFF sync inside garbage/ID3 preamble).
        if (avail >= static_cast<size_t>(hdr.frameLength) + 2) {
            const uint8_t* next = ptr + hdr.frameLength;
            if (next[0] != 0xFFu || (next[1] & 0xF6u) != 0xF0u) {
                ++resyncBytesSkipped_;
                ++readOffset_;
                continue;
            }
        }

        AdtsFrame frame;
        frame.header = hdr;
        frame.fullFrame.assign(ptr, ptr + hdr.frameLength);
        frame.rawAacPayload.assign(ptr + hdr.headerLength, ptr + hdr.frameLength);
        frames_.push_back(std::move(frame));
        ++produced;
        readOffset_ += hdr.frameLength;
    }

    return produced;
}

bool AdtsStreamFramer::popFrame(AdtsFrame& outFrame) {
    if (frames_.empty()) return false;
    outFrame = std::move(frames_.front());
    frames_.pop_front();
    return true;
}

void AdtsStreamFramer::reset() {
    buffer_.clear();
    readOffset_ = 0;
    frames_.clear();
    resyncBytesSkipped_ = 0;
}

// ============================================================================
// ICY Metadata Demuxer
// ============================================================================

IcyMetadataDemuxer::IcyMetadataDemuxer(size_t metaintBytes) {
    reset(metaintBytes);
}

void IcyMetadataDemuxer::reset(size_t metaintBytes) {
    metaint_ = metaintBytes;
    state_ = State::Audio;
    remainingAudio_ = metaintBytes;
    remainingMeta_ = 0;
    currentMeta_.clear();
}

void IcyMetadataDemuxer::process(
    std::span<const uint8_t> incomingBytes,
    std::vector<uint8_t>& outAudioBytes,
    std::vector<IcyMetadataEvent>& outEvents) {
    if (incomingBytes.empty()) return;
    if (metaint_ == 0) {
        outAudioBytes.insert(outAudioBytes.end(), incomingBytes.begin(), incomingBytes.end());
        return;
    }

    size_t pos = 0;
    while (pos < incomingBytes.size()) {
        if (state_ == State::Audio) {
            const size_t take = std::min(remainingAudio_, incomingBytes.size() - pos);
            outAudioBytes.insert(outAudioBytes.end(),
                                 incomingBytes.begin() + static_cast<std::ptrdiff_t>(pos),
                                 incomingBytes.begin() + static_cast<std::ptrdiff_t>(pos + take));
            pos += take;
            remainingAudio_ -= take;
            if (remainingAudio_ == 0) {
                state_ = State::MetaLength;
            }
        } else if (state_ == State::MetaLength) {
            const size_t metaBytes = static_cast<size_t>(incomingBytes[pos++]) * 16u;
            if (metaBytes == 0) {
                state_ = State::Audio;
                remainingAudio_ = metaint_;
            } else {
                remainingMeta_ = metaBytes;
                currentMeta_.clear();
                currentMeta_.reserve(metaBytes);
                state_ = State::MetaPayload;
            }
        } else { // State::MetaPayload
            const size_t take = std::min(remainingMeta_, incomingBytes.size() - pos);
            currentMeta_.append(
                reinterpret_cast<const char*>(incomingBytes.data() + pos), take);
            pos += take;
            remainingMeta_ -= take;
            if (remainingMeta_ == 0) {
                // Trim trailing NUL padding bytes from ICY 16-byte block.
                while (!currentMeta_.empty() && currentMeta_.back() == '\0') {
                    currentMeta_.pop_back();
                }
                IcyMetadataEvent ev;
                ev.rawText = currentMeta_;
                ev.streamTitle = extractIcyField(currentMeta_, "StreamTitle");
                ev.streamUrl = extractIcyField(currentMeta_, "StreamUrl");
                if (!ev.streamTitle.empty()) {
                    const size_t sep = ev.streamTitle.find(" - ");
                    if (sep != std::string::npos) {
                        ev.artist = trimSpaces(std::string_view(ev.streamTitle).substr(0, sep));
                        ev.title = trimSpaces(std::string_view(ev.streamTitle).substr(sep + 3));
                    } else {
                        ev.title = trimSpaces(ev.streamTitle);
                    }
                }
                if (!ev.rawText.empty()) {
                    outEvents.push_back(std::move(ev));
                }
                currentMeta_.clear();
                state_ = State::Audio;
                remainingAudio_ = metaint_;
            }
        }
    }
}

} // namespace audio_io::containers
