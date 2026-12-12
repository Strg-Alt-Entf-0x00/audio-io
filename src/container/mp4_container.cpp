// mp4_container.cpp - Clean-room ISO-BMFF (MP4 / M4A) audio container demuxer & muxer
// Part of audio-io
// Supports AAC (mp4a/esds), ALAC (alac), Opus (Opus/dOps), FLAC (fLaC/dfLa),
// fragmented MP4 (moof/traf/trun), and iTunes ilst metadata + cover art + lyrics.

#include "audio_io/containers.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace audio_io::containers {
namespace {

constexpr uint32_t fourcc(char a, char b, char c, char d) noexcept {
    return (static_cast<uint32_t>(static_cast<uint8_t>(a)) << 24) |
           (static_cast<uint32_t>(static_cast<uint8_t>(b)) << 16) |
           (static_cast<uint32_t>(static_cast<uint8_t>(c)) << 8) |
           static_cast<uint32_t>(static_cast<uint8_t>(d));
}

uint16_t readBe16(const uint8_t* p) noexcept {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t readBe32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t readBe64(const uint8_t* p) noexcept {
    return (static_cast<uint64_t>(readBe32(p)) << 32) | readBe32(p + 4);
}

void appendBe16(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void appendBe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

void writeBe32At(std::vector<uint8_t>& out, size_t offset, uint32_t v) {
    out[offset + 0] = static_cast<uint8_t>((v >> 24) & 0xFFu);
    out[offset + 1] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    out[offset + 2] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    out[offset + 3] = static_cast<uint8_t>(v & 0xFFu);
}

struct Box {
    uint32_t type = 0;
    size_t start = 0;
    size_t payloadStart = 0;
    size_t end = 0;
};

bool readNextBox(std::span<const uint8_t> data, size_t offset, size_t limit, Box& out) noexcept {
    if (offset + 8 > limit || limit > data.size()) return false;
    uint64_t size = readBe32(data.data() + offset);
    const uint32_t type = readBe32(data.data() + offset + 4);
    size_t headerSize = 8;
    if (size == 1) {
        if (offset + 16 > limit) return false;
        size = readBe64(data.data() + offset + 8);
        headerSize = 16;
    } else if (size == 0) {
        size = limit - offset;
    }
    if (size < headerSize || offset + size > limit) return false;
    out.type = type;
    out.start = offset;
    out.payloadStart = offset + headerSize;
    out.end = static_cast<size_t>(offset + size);
    return true;
}

// Parse MPEG-4 ES_Descriptor inside `esds` box to extract objectTypeIndication,
// avgBitrate, and DecoderSpecificInfo (AudioSpecificConfig).
void parseEsds(std::span<const uint8_t> payload, Mp4AudioTrackInfo& track) {
    if (payload.size() < 4) return;
    size_t pos = 4; // skip version + flags

    auto readDescrLen = [&](uint32_t& outLen) -> bool {
        outLen = 0;
        for (int i = 0; i < 4; ++i) {
            if (pos >= payload.size()) return false;
            const uint8_t b = payload[pos++];
            outLen = (outLen << 7) | (b & 0x7Fu);
            if ((b & 0x80u) == 0) return true;
        }
        return true;
    };

    while (pos < payload.size()) {
        const uint8_t tag = payload[pos++];
        uint32_t len = 0;
        if (!readDescrLen(len)) break;
        if (pos + len > payload.size()) len = static_cast<uint32_t>(payload.size() - pos);

        if (tag == 0x03) { // ES_DescrTag
            if (len < 3) break;
            pos += 2; // ES_ID
            const uint8_t flags = payload[pos++];
            if (flags & 0x80u) pos += 2; // dependsOn_ES_ID
            if (flags & 0x40u) {
                if (pos < payload.size()) pos += 1 + payload[pos]; // URL
            }
            if (flags & 0x20u) pos += 2; // OCR_ES_Id
        } else if (tag == 0x04) { // DecoderConfigDescrTag
            if (len < 13 || pos + 13 > payload.size()) break;
            const uint8_t oti = payload[pos];
            const uint32_t avgBitrate = readBe32(payload.data() + pos + 9);
            if (avgBitrate > 0) {
                track.bitrateKbps = static_cast<int>((avgBitrate + 500u) / 1000u);
            }
            if (oti == 0x40 || oti == 0x66 || oti == 0x67 || oti == 0x68) {
                track.codec = CodecId::Aac;
            } else if (oti == 0x69 || oti == 0x6B) {
                track.codec = CodecId::Mp3;
            }
            pos += 13;
        } else if (tag == 0x05) { // DecSpecificInfoTag
            track.extradata.assign(payload.data() + pos, payload.data() + pos + len);
            // Parse AudioSpecificConfig sampling frequency / channel count if AAC.
            if (track.codec == CodecId::Aac && track.extradata.size() >= 2) {
                const uint16_t asc = readBe16(track.extradata.data());
                const uint8_t srIdx = static_cast<uint8_t>((asc >> 7) & 0x0Fu);
                const uint8_t chCfg = static_cast<uint8_t>((asc >> 3) & 0x0Fu);
                static constexpr int kSr[13] = {
                    96000, 88200, 64000, 48000, 44100, 32000, 24000,
                    22050, 16000, 12000, 11025, 8000, 7350
                };
                static constexpr int kCh[8] = {0, 1, 2, 3, 4, 5, 6, 8};
                if (srIdx < 13) track.sampleRateHz = kSr[srIdx];
                if (chCfg > 0 && chCfg < 8) track.channelCount = kCh[chCfg];
            }
            pos += len;
        } else {
            pos += len;
        }
    }
}

void parseIlst(std::span<const uint8_t> data, size_t start, size_t end, AudioMetadata& meta) {
    Box item;
    for (size_t pos = start; readNextBox(data, pos, end, item); pos = item.end) {
        // Inside each ilst item box, locate the `data` sub-box.
        Box sub;
        for (size_t sp = item.payloadStart; readNextBox(data, sp, item.end, sub); sp = sub.end) {
            if (sub.type != fourcc('d', 'a', 't', 'a')) continue;
            if (sub.end - sub.payloadStart < 8) continue;
            const uint32_t dataType = readBe32(data.data() + sub.payloadStart) & 0x00FFFFFFu;
            const uint8_t* valPtr = data.data() + sub.payloadStart + 8;
            const size_t valLen = sub.end - (sub.payloadStart + 8);
            auto asString = [&]() {
                return std::string(reinterpret_cast<const char*>(valPtr), valLen);
            };

            if (item.type == fourcc('\xA9', 'n', 'a', 'm')) {
                meta.title = asString();
            } else if (item.type == fourcc('\xA9', 'A', 'R', 'T')) {
                meta.artist = asString();
            } else if (item.type == fourcc('\xA9', 'a', 'l', 'b')) {
                meta.album = asString();
            } else if (item.type == fourcc('\xA9', 'g', 'e', 'n')) {
                meta.genre = asString();
            } else if (item.type == fourcc('\xA9', 'c', 'm', 't')) {
                meta.comment = asString();
            } else if (item.type == fourcc('\xA9', 'l', 'y', 'r')) {
                meta.lyrics = asString();
                if (meta.lyrics.find('[') != std::string::npos) {
                    meta.syncedLyrics = parseLrcLyrics(meta.lyrics);
                }
            } else if (item.type == fourcc('\xA9', 'd', 'a', 'y')) {
                const std::string s = asString();
                if (s.size() >= 4) {
                    try { meta.year = std::stoi(s.substr(0, 4)); } catch (...) {}
                }
            } else if (item.type == fourcc('t', 'r', 'k', 'n')) {
                if (valLen >= 4) meta.trackNumber = static_cast<int>(readBe16(valPtr + 2));
            } else if (item.type == fourcc('c', 'o', 'v', 'r')) {
                meta.coverArtData.assign(valPtr, valPtr + valLen);
                if (dataType == 13) meta.coverArtMimeType = "image/jpeg";
                else if (dataType == 14) meta.coverArtMimeType = "image/png";
            }
        }
    }
}

void parseUdta(std::span<const uint8_t> data, size_t start, size_t end, AudioMetadata& meta) {
    Box box;
    for (size_t pos = start; readNextBox(data, pos, end, box); pos = box.end) {
        if (box.type == fourcc('m', 'e', 't', 'a')) {
            // `meta` is a FullBox (4 bytes version+flags) before child boxes.
            size_t childStart = box.payloadStart + 4;
            if (childStart >= box.end) continue;
            Box sub;
            for (size_t sp = childStart; readNextBox(data, sp, box.end, sub); sp = sub.end) {
                if (sub.type == fourcc('i', 'l', 's', 't')) {
                    parseIlst(data, sub.payloadStart, sub.end, meta);
                }
            }
        }
    }
}

struct SampleTable {
    struct SttsEntry { uint32_t count; uint32_t delta; };
    struct StscEntry { uint32_t firstChunk; uint32_t samplesPerChunk; uint32_t descIdx; };
    std::vector<SttsEntry> stts;
    std::vector<StscEntry> stsc;
    uint32_t fixedSampleSize = 0;
    uint32_t sampleCount = 0;
    std::vector<uint32_t> sampleSizes;
    std::vector<uint64_t> chunkOffsets;
};

struct ParsedTrak {
    bool isAudio = false;
    Mp4AudioTrackInfo info;
    SampleTable stbl;
};

ParsedTrak parseTrak(std::span<const uint8_t> data, size_t start, size_t end) {
    ParsedTrak tr;
    Box box;
    for (size_t pos = start; readNextBox(data, pos, end, box); pos = box.end) {
        if (box.type == fourcc('t', 'k', 'h', 'd')) {
            if (box.end - box.payloadStart >= 24) {
                const uint8_t ver = data[box.payloadStart];
                tr.info.trackId = (ver == 1 && box.end - box.payloadStart >= 28)
                    ? readBe32(data.data() + box.payloadStart + 20)
                    : readBe32(data.data() + box.payloadStart + 12);
            }
        } else if (box.type == fourcc('m', 'd', 'i', 'a')) {
            Box mb;
            for (size_t mp = box.payloadStart; readNextBox(data, mp, box.end, mb); mp = mb.end) {
                if (mb.type == fourcc('m', 'd', 'h', 'd')) {
                    const size_t len = mb.end - mb.payloadStart;
                    if (len >= 20) {
                        const uint8_t ver = data[mb.payloadStart];
                        if (ver == 1 && len >= 32) {
                            tr.info.timescale = readBe32(data.data() + mb.payloadStart + 20);
                            tr.info.durationTicks = readBe64(data.data() + mb.payloadStart + 24);
                        } else {
                            tr.info.timescale = readBe32(data.data() + mb.payloadStart + 12);
                            tr.info.durationTicks = readBe32(data.data() + mb.payloadStart + 16);
                        }
                    }
                } else if (mb.type == fourcc('h', 'd', 'l', 'r')) {
                    if (mb.end - mb.payloadStart >= 12) {
                        const uint32_t handler = readBe32(data.data() + mb.payloadStart + 8);
                        if (handler == fourcc('s', 'o', 'u', 'n')) tr.isAudio = true;
                    }
                } else if (mb.type == fourcc('m', 'i', 'n', 'f')) {
                    Box minb;
                    for (size_t mip = mb.payloadStart; readNextBox(data, mip, mb.end, minb); mip = minb.end) {
                        if (minb.type != fourcc('s', 't', 'b', 'l')) continue;
                        Box sb;
                        for (size_t sp = minb.payloadStart; readNextBox(data, sp, minb.end, sb); sp = sb.end) {
                            const uint8_t* p = data.data() + sb.payloadStart;
                            const size_t plen = sb.end - sb.payloadStart;
                            if (sb.type == fourcc('s', 't', 's', 'd') && plen >= 8) {
                                Box entry;
                                if (readNextBox(data, sb.payloadStart + 8, sb.end, entry)) {
                                    const uint32_t et = entry.type;
                                    tr.info.fourcc = {
                                        static_cast<char>((et >> 24) & 0xFFu),
                                        static_cast<char>((et >> 16) & 0xFFu),
                                        static_cast<char>((et >> 8) & 0xFFu),
                                        static_cast<char>(et & 0xFFu)
                                    };
                                    if (et == fourcc('m', 'p', '4', 'a')) tr.info.codec = CodecId::Aac;
                                    else if (et == fourcc('a', 'l', 'a', 'c')) tr.info.codec = CodecId::Alac;
                                    else if (et == fourcc('O', 'p', 'u', 's')) tr.info.codec = CodecId::Opus;
                                    else if (et == fourcc('f', 'L', 'a', 'C')) tr.info.codec = CodecId::Flac;

                                    // AudioSampleEntry fixed fields = 28 bytes after box header
                                    if (entry.end - entry.payloadStart >= 28) {
                                        const uint8_t* ap = data.data() + entry.payloadStart;
                                        const uint16_t version = readBe16(ap + 8);
                                        tr.info.channelCount = static_cast<int>(readBe16(ap + 16));
                                        tr.info.bitDepth = static_cast<int>(readBe16(ap + 18));
                                        tr.info.sampleRateHz = static_cast<int>(readBe32(ap + 24) >> 16);
                                        size_t extraOff = entry.payloadStart + 28;
                                        if (version == 1) extraOff += 16;
                                        else if (version == 2) extraOff += 36;
                                        Box cb;
                                        for (size_t cp = extraOff; readNextBox(data, cp, entry.end, cb); cp = cb.end) {
                                            const auto subSpan = data.subspan(cb.payloadStart, cb.end - cb.payloadStart);
                                            if (cb.type == fourcc('e', 's', 'd', 's')) {
                                                parseEsds(subSpan, tr.info);
                                            } else if (cb.type == fourcc('a', 'l', 'a', 'c') ||
                                                       cb.type == fourcc('d', 'O', 'p', 's') ||
                                                       cb.type == fourcc('d', 'f', 'L', 'a')) {
                                                tr.info.extradata.assign(subSpan.begin(), subSpan.end());
                                            }
                                        }
                                    }
                                }
                            } else if (sb.type == fourcc('s', 't', 't', 's') && plen >= 8) {
                                const uint32_t cnt = readBe32(p + 4);
                                for (uint32_t i = 0; i < cnt && 8 + (i + 1) * 8 <= plen; ++i) {
                                    tr.stbl.stts.push_back({readBe32(p + 8 + i * 8), readBe32(p + 12 + i * 8)});
                                }
                            } else if (sb.type == fourcc('s', 't', 's', 'c') && plen >= 8) {
                                const uint32_t cnt = readBe32(p + 4);
                                for (uint32_t i = 0; i < cnt && 8 + (i + 1) * 12 <= plen; ++i) {
                                    tr.stbl.stsc.push_back({
                                        readBe32(p + 8 + i * 12),
                                        readBe32(p + 12 + i * 12),
                                        readBe32(p + 16 + i * 12)
                                    });
                                }
                            } else if (sb.type == fourcc('s', 't', 's', 'z') && plen >= 12) {
                                tr.stbl.fixedSampleSize = readBe32(p + 4);
                                tr.stbl.sampleCount = readBe32(p + 8);
                                if (tr.stbl.fixedSampleSize == 0) {
                                    const uint32_t maxEntries = static_cast<uint32_t>((plen - 12) / 4);
                                    const uint32_t n = std::min(tr.stbl.sampleCount, maxEntries);
                                    tr.stbl.sampleSizes.reserve(n);
                                    for (uint32_t i = 0; i < n; ++i) {
                                        tr.stbl.sampleSizes.push_back(readBe32(p + 12 + i * 4));
                                    }
                                }
                            } else if (sb.type == fourcc('s', 't', 'c', 'o') && plen >= 8) {
                                const uint32_t cnt = readBe32(p + 4);
                                for (uint32_t i = 0; i < cnt && 8 + (i + 1) * 4 <= plen; ++i) {
                                    tr.stbl.chunkOffsets.push_back(readBe32(p + 8 + i * 4));
                                }
                            } else if (sb.type == fourcc('c', 'o', '6', '4') && plen >= 8) {
                                const uint32_t cnt = readBe32(p + 4);
                                for (uint32_t i = 0; i < cnt && 8 + (i + 1) * 8 <= plen; ++i) {
                                    tr.stbl.chunkOffsets.push_back(readBe64(p + 8 + i * 8));
                                }
                            }
                        }
                    }
                }
            }
        }
    }
    return tr;
}

void extractPacketsFromStbl(
    std::span<const uint8_t> data,
    const SampleTable& stbl,
    std::vector<Mp4SamplePacket>& outPackets) {
    if (stbl.sampleCount == 0 || stbl.chunkOffsets.empty() || stbl.stsc.empty()) return;

    // Expand per-sample durations from stts.
    std::vector<uint32_t> durations;
    durations.reserve(stbl.sampleCount);
    for (const auto& e : stbl.stts) {
        const uint32_t take = std::min<uint32_t>(
            e.count, stbl.sampleCount - static_cast<uint32_t>(durations.size()));
        durations.insert(durations.end(), take, e.delta);
        if (durations.size() >= stbl.sampleCount) break;
    }

    uint32_t sampleIdx = 0;
    uint64_t dts = 0;
    const size_t numChunks = stbl.chunkOffsets.size();
    for (size_t chunkIdx = 0; chunkIdx < numChunks && sampleIdx < stbl.sampleCount; ++chunkIdx) {
        const uint32_t chunkNum1 = static_cast<uint32_t>(chunkIdx + 1);
        uint32_t samplesInChunk = stbl.stsc[0].samplesPerChunk;
        for (size_t i = 0; i < stbl.stsc.size(); ++i) {
            if (stbl.stsc[i].firstChunk <= chunkNum1) {
                samplesInChunk = stbl.stsc[i].samplesPerChunk;
            } else {
                break;
            }
        }

        uint64_t offset = stbl.chunkOffsets[chunkIdx];
        for (uint32_t s = 0; s < samplesInChunk && sampleIdx < stbl.sampleCount; ++s, ++sampleIdx) {
            const uint32_t sz = (stbl.fixedSampleSize != 0)
                ? stbl.fixedSampleSize
                : (sampleIdx < stbl.sampleSizes.size() ? stbl.sampleSizes[sampleIdx] : 0);
            if (offset + sz > data.size()) return;
            Mp4SamplePacket pkt;
            pkt.data.assign(data.data() + offset, data.data() + offset + sz);
            pkt.dts = dts;
            pkt.duration = sampleIdx < durations.size() ? durations[sampleIdx] : 0;
            dts += pkt.duration;
            offset += sz;
            outPackets.push_back(std::move(pkt));
        }
    }
}

void extractPacketsFromMoof(
    std::span<const uint8_t> data,
    const Box& moof,
    uint32_t targetTrackId,
    uint64_t& runningDts,
    std::vector<Mp4SamplePacket>& outPackets) {
    Box child;
    for (size_t pos = moof.payloadStart; readNextBox(data, pos, moof.end, child); pos = child.end) {
        if (child.type != fourcc('t', 'r', 'a', 'f')) continue;
        uint32_t trackId = 0;
        uint64_t baseDataOffset = moof.start;
        uint32_t defaultDuration = 0;
        uint32_t defaultSize = 0;

        Box tb;
        for (size_t tp = child.payloadStart; readNextBox(data, tp, child.end, tb); tp = tb.end) {
            const uint8_t* p = data.data() + tb.payloadStart;
            const size_t plen = tb.end - tb.payloadStart;
            if (tb.type == fourcc('t', 'f', 'h', 'd') && plen >= 8) {
                const uint32_t flags = readBe32(p) & 0x00FFFFFFu;
                trackId = readBe32(p + 4);
                size_t cur = 8;
                if (flags & 0x000001u) { if (cur + 8 <= plen) baseDataOffset = readBe64(p + cur); cur += 8; }
                if (flags & 0x000002u) cur += 4;
                if (flags & 0x000008u) { if (cur + 4 <= plen) defaultDuration = readBe32(p + cur); cur += 4; }
                if (flags & 0x000010u) { if (cur + 4 <= plen) defaultSize = readBe32(p + cur); cur += 4; }
            } else if (tb.type == fourcc('t', 'r', 'u', 'n') && plen >= 8) {
                if (targetTrackId != 0 && trackId != targetTrackId) continue;
                const uint32_t flags = readBe32(p) & 0x00FFFFFFu;
                const uint32_t count = readBe32(p + 4);
                size_t cur = 8;
                int32_t dataOffset = 0;
                if (flags & 0x000001u) {
                    if (cur + 4 > plen) continue;
                    dataOffset = static_cast<int32_t>(readBe32(p + cur));
                    cur += 4;
                }
                if (flags & 0x000004u) cur += 4; // first_sample_flags

                int64_t sampleOff = static_cast<int64_t>(baseDataOffset) + dataOffset;
                for (uint32_t i = 0; i < count; ++i) {
                    uint32_t dur = defaultDuration;
                    uint32_t sz = defaultSize;
                    if (flags & 0x000100u) { if (cur + 4 > plen) break; dur = readBe32(p + cur); cur += 4; }
                    if (flags & 0x000200u) { if (cur + 4 > plen) break; sz = readBe32(p + cur); cur += 4; }
                    if (flags & 0x000400u) { if (cur + 4 > plen) break; cur += 4; }
                    if (flags & 0x000800u) { if (cur + 4 > plen) break; cur += 4; }
                    if (sampleOff < 0 || static_cast<uint64_t>(sampleOff) + sz > data.size()) break;
                    Mp4SamplePacket pkt;
                    pkt.data.assign(data.data() + sampleOff, data.data() + sampleOff + sz);
                    pkt.dts = runningDts;
                    pkt.duration = dur;
                    runningDts += dur;
                    sampleOff += sz;
                    outPackets.push_back(std::move(pkt));
                }
            }
        }
    }
}

std::vector<uint8_t> makeBox(uint32_t type, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> out;
    out.reserve(8 + payload.size());
    appendBe32(out, static_cast<uint32_t>(8 + payload.size()));
    appendBe32(out, type);
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

std::vector<uint8_t> makeIlstStringItem(uint32_t itemType, const std::string& text) {
    std::vector<uint8_t> dataPayload;
    appendBe32(dataPayload, 1u); // UTF-8
    appendBe32(dataPayload, 0u); // locale
    dataPayload.insert(dataPayload.end(), text.begin(), text.end());
    return makeBox(itemType, makeBox(fourcc('d', 'a', 't', 'a'), dataPayload));
}

} // namespace

bool isMp4Container(std::span<const uint8_t> bytes) noexcept {
    if (bytes.size() < 12) return false;
    const uint32_t sz = readBe32(bytes.data());
    const uint32_t type = readBe32(bytes.data() + 4);
    return type == fourcc('f', 't', 'y', 'p') && sz >= 12 && sz <= bytes.size();
}

Expected<Mp4DemuxResult, AudioError> demuxMp4Audio(std::span<const uint8_t> bytes) {
    if (!isMp4Container(bytes)) {
        return makeUnexpected(AudioError{
            "Buffer is not a valid ISO-BMFF (MP4/M4A) container", 0});
    }

    Mp4DemuxResult result;
    bool foundAudio = false;
    SampleTable selectedStbl;
    uint64_t runningDts = 0;

    Box box;
    for (size_t pos = 0; readNextBox(bytes, pos, bytes.size(), box); pos = box.end) {
        if (box.type == fourcc('m', 'o', 'o', 'v')) {
            Box mb;
            for (size_t mp = box.payloadStart; readNextBox(bytes, mp, box.end, mb); mp = mb.end) {
                if (mb.type == fourcc('t', 'r', 'a', 'k')) {
                    ParsedTrak tr = parseTrak(bytes, mb.payloadStart, mb.end);
                    if (tr.isAudio && !foundAudio) {
                        foundAudio = true;
                        result.track = std::move(tr.info);
                        selectedStbl = std::move(tr.stbl);
                    }
                } else if (mb.type == fourcc('u', 'd', 't', 'a')) {
                    parseUdta(bytes, mb.payloadStart, mb.end, result.metadata);
                }
            }
        } else if (box.type == fourcc('m', 'o', 'o', 'f') && foundAudio) {
            extractPacketsFromMoof(bytes, box, result.track.trackId, runningDts, result.packets);
        }
    }

    if (!foundAudio) {
        return makeUnexpected(AudioError{
            "No audio track found in MP4/M4A container", 0});
    }

    if (result.packets.empty()) {
        extractPacketsFromStbl(bytes, selectedStbl, result.packets);
    }

    return result;
}

Expected<Mp4AudioTrackInfo, AudioError> readMp4TrackInfo(std::span<const uint8_t> bytes) {
    if (!isMp4Container(bytes)) {
        return makeUnexpected(AudioError{
            "Buffer is not a valid ISO-BMFF (MP4/M4A) container", 0});
    }
    Box box;
    for (size_t pos = 0; readNextBox(bytes, pos, bytes.size(), box); pos = box.end) {
        if (box.type != fourcc('m', 'o', 'o', 'v')) continue;
        Box mb;
        for (size_t mp = box.payloadStart; readNextBox(bytes, mp, box.end, mb); mp = mb.end) {
            if (mb.type == fourcc('t', 'r', 'a', 'k')) {
                ParsedTrak tr = parseTrak(bytes, mb.payloadStart, mb.end);
                if (tr.isAudio) return tr.info;
            }
        }
    }
    return makeUnexpected(AudioError{
        "No audio track found in MP4/M4A container", 0});
}

Expected<AudioMetadata, AudioError> readMp4Metadata(std::span<const uint8_t> bytes) {
    if (!isMp4Container(bytes)) {
        return makeUnexpected(AudioError{
            "Buffer is not a valid ISO-BMFF (MP4/M4A) container", 0});
    }
    AudioMetadata meta;
    Box box;
    for (size_t pos = 0; readNextBox(bytes, pos, bytes.size(), box); pos = box.end) {
        if (box.type != fourcc('m', 'o', 'o', 'v')) continue;
        Box mb;
        for (size_t mp = box.payloadStart; readNextBox(bytes, mp, box.end, mb); mp = mb.end) {
            if (mb.type == fourcc('u', 'd', 't', 'a')) {
                parseUdta(bytes, mb.payloadStart, mb.end, meta);
            }
        }
    }
    return meta;
}

Expected<std::vector<uint8_t>, AudioError> muxMp4Audio(
    const Mp4AudioTrackInfo& trackInfo,
    const std::vector<Mp4SamplePacket>& packets,
    const AudioMetadata* metadata) {
    if (trackInfo.sampleRateHz <= 0 || trackInfo.channelCount <= 0) {
        return makeUnexpected(AudioError{
            "Invalid track sampleRateHz or channelCount for MP4 muxer", 0});
    }
    if (trackInfo.codec != CodecId::Aac && trackInfo.codec != CodecId::Alac &&
        trackInfo.codec != CodecId::Opus && trackInfo.codec != CodecId::Flac) {
        return makeUnexpected(AudioError{
            "MP4 muxer supports AAC, ALAC, Opus, and FLAC tracks", 0});
    }

    const uint32_t timescale = trackInfo.timescale != 0
        ? trackInfo.timescale
        : static_cast<uint32_t>(trackInfo.sampleRateHz);
    uint64_t totalDuration = 0;
    size_t totalMdatBytes = 0;
    for (const auto& pkt : packets) {
        totalDuration += pkt.duration != 0 ? pkt.duration : 1024u;
        totalMdatBytes += pkt.data.size();
    }

    // 1. ftyp box ("M4A ", compatible "M4A ", "mp42", "isom")
    std::vector<uint8_t> ftypPayload;
    appendBe32(ftypPayload, fourcc('M', '4', 'A', ' '));
    appendBe32(ftypPayload, 0u);
    appendBe32(ftypPayload, fourcc('M', '4', 'A', ' '));
    appendBe32(ftypPayload, fourcc('m', 'p', '4', '2'));
    appendBe32(ftypPayload, fourcc('i', 's', 'o', 'm'));
    auto ftypBox = makeBox(fourcc('f', 't', 'y', 'p'), ftypPayload);

    // 2. Build moov children (with a placeholder stco offset patched once moov size is known).
    // mvhd (v0, 100 bytes payload)
    std::vector<uint8_t> mvhdP(100, 0);
    writeBe32At(mvhdP, 12, timescale);
    writeBe32At(mvhdP, 16, static_cast<uint32_t>(totalDuration));
    writeBe32At(mvhdP, 20, 0x00010000u); // rate 1.0
    mvhdP[24] = 0x01; // volume 1.0
    writeBe32At(mvhdP, 36, 0x00010000u);
    writeBe32At(mvhdP, 52, 0x00010000u);
    writeBe32At(mvhdP, 68, 0x40000000u);
    writeBe32At(mvhdP, 96, 2u); // next_track_ID
    auto mvhdBox = makeBox(fourcc('m', 'v', 'h', 'd'), mvhdP);

    // tkhd (v0, 84 bytes payload)
    std::vector<uint8_t> tkhdP(84, 0);
    tkhdP[3] = 0x03; // enabled + in_movie
    writeBe32At(tkhdP, 12, 1u); // track_ID
    writeBe32At(tkhdP, 20, static_cast<uint32_t>(totalDuration));
    tkhdP[36] = 0x01; // audio volume 1.0
    writeBe32At(tkhdP, 40, 0x00010000u);
    writeBe32At(tkhdP, 56, 0x00010000u);
    writeBe32At(tkhdP, 72, 0x40000000u);
    auto tkhdBox = makeBox(fourcc('t', 'k', 'h', 'd'), tkhdP);

    // mdhd (v0, 24 bytes payload)
    std::vector<uint8_t> mdhdP(24, 0);
    writeBe32At(mdhdP, 12, timescale);
    writeBe32At(mdhdP, 16, static_cast<uint32_t>(totalDuration));
    mdhdP[20] = 0x55; mdhdP[21] = 0xC4; // 'und'
    auto mdhdBox = makeBox(fourcc('m', 'd', 'h', 'd'), mdhdP);

    // hdlr
    std::vector<uint8_t> hdlrP(37, 0);
    writeBe32At(hdlrP, 8, fourcc('s', 'o', 'u', 'n'));
    std::memcpy(hdlrP.data() + 24, "SoundHandler", 13);
    auto hdlrBox = makeBox(fourcc('h', 'd', 'l', 'r'), hdlrP);

    // smhd + dinf(dref(url ))
    std::vector<uint8_t> smhdP(8, 0);
    auto smhdBox = makeBox(fourcc('s', 'm', 'h', 'd'), smhdP);
    std::vector<uint8_t> urlP = {0, 0, 0, 1};
    auto urlBox = makeBox(fourcc('u', 'r', 'l', ' '), urlP);
    std::vector<uint8_t> drefP(8, 0);
    writeBe32At(drefP, 4, 1u);
    drefP.insert(drefP.end(), urlBox.begin(), urlBox.end());
    auto dinfBox = makeBox(fourcc('d', 'i', 'n', 'f'), makeBox(fourcc('d', 'r', 'e', 'f'), drefP));

    // stsd (AudioSampleEntry)
    std::vector<uint8_t> asc = trackInfo.extradata;
    if (asc.empty() && trackInfo.codec == CodecId::Aac) {
        asc = buildAacAudioSpecificConfig(2, trackInfo.sampleRateHz, trackInfo.channelCount);
    }

    uint32_t sampleType = fourcc('m', 'p', '4', 'a');
    std::vector<uint8_t> codecConfigBox;
    if (trackInfo.codec == CodecId::Aac) {
        sampleType = fourcc('m', 'p', '4', 'a');
        std::vector<uint8_t> esdsP(4, 0); // version+flags
        const size_t decSpecLen = 2 + asc.size();
        const size_t decCfgLen = 2 + 13 + decSpecLen;
        const size_t esLen = 3 + decCfgLen + 3;
        esdsP.push_back(0x03); esdsP.push_back(static_cast<uint8_t>(esLen));
        appendBe16(esdsP, 1u); esdsP.push_back(0x00);
        esdsP.push_back(0x04); esdsP.push_back(static_cast<uint8_t>(decCfgLen - 2));
        esdsP.push_back(0x40); // MPEG-4 Audio
        esdsP.push_back(0x15); // streamType=audio
        esdsP.push_back(0); esdsP.push_back(0); esdsP.push_back(0);
        const uint32_t bps = static_cast<uint32_t>(std::max(1, trackInfo.bitrateKbps) * 1000);
        appendBe32(esdsP, bps);
        appendBe32(esdsP, bps);
        esdsP.push_back(0x05); esdsP.push_back(static_cast<uint8_t>(asc.size()));
        esdsP.insert(esdsP.end(), asc.begin(), asc.end());
        esdsP.push_back(0x06); esdsP.push_back(0x01); esdsP.push_back(0x02);
        codecConfigBox = makeBox(fourcc('e', 's', 'd', 's'), esdsP);
    } else if (trackInfo.codec == CodecId::Alac) {
        sampleType = fourcc('a', 'l', 'a', 'c');
        codecConfigBox = makeBox(fourcc('a', 'l', 'a', 'c'), asc);
    } else if (trackInfo.codec == CodecId::Opus) {
        sampleType = fourcc('O', 'p', 'u', 's');
        codecConfigBox = makeBox(fourcc('d', 'O', 'p', 's'), asc);
    } else {
        sampleType = fourcc('f', 'L', 'a', 'C');
        codecConfigBox = makeBox(fourcc('d', 'f', 'L', 'a'), asc);
    }

    std::vector<uint8_t> entryP(28, 0);
    entryP[7] = 1; // data_reference_index = 1
    entryP[16] = static_cast<uint8_t>((trackInfo.channelCount >> 8) & 0xFF);
    entryP[17] = static_cast<uint8_t>(trackInfo.channelCount & 0xFF);
    entryP[19] = static_cast<uint8_t>(trackInfo.bitDepth > 0 ? trackInfo.bitDepth : 16);
    writeBe32At(entryP, 24, static_cast<uint32_t>(trackInfo.sampleRateHz) << 16);
    entryP.insert(entryP.end(), codecConfigBox.begin(), codecConfigBox.end());
    auto sampleEntryBox = makeBox(sampleType, entryP);

    std::vector<uint8_t> stsdP(8, 0);
    writeBe32At(stsdP, 4, 1u);
    stsdP.insert(stsdP.end(), sampleEntryBox.begin(), sampleEntryBox.end());
    auto stsdBox = makeBox(fourcc('s', 't', 's', 'd'), stsdP);

    // stts (run-length encoded packet durations)
    std::vector<std::pair<uint32_t, uint32_t>> sttsRuns;
    for (const auto& pkt : packets) {
        const uint32_t d = pkt.duration != 0 ? pkt.duration : 1024u;
        if (!sttsRuns.empty() && sttsRuns.back().second == d) {
            sttsRuns.back().first++;
        } else {
            sttsRuns.push_back({1u, d});
        }
    }
    std::vector<uint8_t> sttsP(8, 0);
    writeBe32At(sttsP, 4, static_cast<uint32_t>(sttsRuns.size()));
    for (const auto& r : sttsRuns) {
        appendBe32(sttsP, r.first);
        appendBe32(sttsP, r.second);
    }
    auto sttsBox = makeBox(fourcc('s', 't', 't', 's'), sttsP);

    // stsc (1 chunk containing all packets)
    std::vector<uint8_t> stscP(8, 0);
    if (!packets.empty()) {
        writeBe32At(stscP, 4, 1u);
        appendBe32(stscP, 1u);
        appendBe32(stscP, static_cast<uint32_t>(packets.size()));
        appendBe32(stscP, 1u);
    }
    auto stscBox = makeBox(fourcc('s', 't', 's', 'c'), stscP);

    // stsz
    std::vector<uint8_t> stszP(12, 0);
    writeBe32At(stszP, 8, static_cast<uint32_t>(packets.size()));
    for (const auto& pkt : packets) {
        appendBe32(stszP, static_cast<uint32_t>(pkt.data.size()));
    }
    auto stszBox = makeBox(fourcc('s', 't', 's', 'z'), stszP);

    // stco (placeholder offset = 0, patched after moov assembly)
    std::vector<uint8_t> stcoP(8, 0);
    if (!packets.empty()) {
        writeBe32At(stcoP, 4, 1u);
        appendBe32(stcoP, 0u);
    }
    auto stcoBox = makeBox(fourcc('s', 't', 'c', 'o'), stcoP);

    // Assemble stbl -> minf -> mdia -> trak -> moov
    std::vector<uint8_t> stblP;
    stblP.insert(stblP.end(), stsdBox.begin(), stsdBox.end());
    stblP.insert(stblP.end(), sttsBox.begin(), sttsBox.end());
    stblP.insert(stblP.end(), stscBox.begin(), stscBox.end());
    stblP.insert(stblP.end(), stszBox.begin(), stszBox.end());
    const size_t stcoOffInStbl = stblP.size();
    stblP.insert(stblP.end(), stcoBox.begin(), stcoBox.end());
    auto stblBox = makeBox(fourcc('s', 't', 'b', 'l'), stblP);

    std::vector<uint8_t> minfP;
    minfP.insert(minfP.end(), smhdBox.begin(), smhdBox.end());
    minfP.insert(minfP.end(), dinfBox.begin(), dinfBox.end());
    const size_t stblOffInMinf = minfP.size();
    minfP.insert(minfP.end(), stblBox.begin(), stblBox.end());
    auto minfBox = makeBox(fourcc('m', 'i', 'n', 'f'), minfP);

    std::vector<uint8_t> mdiaP;
    mdiaP.insert(mdiaP.end(), mdhdBox.begin(), mdhdBox.end());
    mdiaP.insert(mdiaP.end(), hdlrBox.begin(), hdlrBox.end());
    const size_t minfOffInMdia = mdiaP.size();
    mdiaP.insert(mdiaP.end(), minfBox.begin(), minfBox.end());
    auto mdiaBox = makeBox(fourcc('m', 'd', 'i', 'a'), mdiaP);

    std::vector<uint8_t> trakP;
    trakP.insert(trakP.end(), tkhdBox.begin(), tkhdBox.end());
    const size_t mdiaOffInTrak = trakP.size();
    trakP.insert(trakP.end(), mdiaBox.begin(), mdiaBox.end());
    auto trakBox = makeBox(fourcc('t', 'r', 'a', 'k'), trakP);

    std::vector<uint8_t> moovP;
    moovP.insert(moovP.end(), mvhdBox.begin(), mvhdBox.end());
    const size_t trakOffInMoov = moovP.size();
    moovP.insert(moovP.end(), trakBox.begin(), trakBox.end());

    // Optional udta/meta/ilst iTunes tags
    if (metadata && !metadata->isEmpty()) {
        std::vector<uint8_t> ilstP;
        auto addStr = [&](uint32_t tag, const std::string& v) {
            if (!v.empty()) {
                auto b = makeIlstStringItem(tag, v);
                ilstP.insert(ilstP.end(), b.begin(), b.end());
            }
        };
        addStr(fourcc('\xA9', 'n', 'a', 'm'), metadata->title);
        addStr(fourcc('\xA9', 'A', 'R', 'T'), metadata->artist);
        addStr(fourcc('\xA9', 'a', 'l', 'b'), metadata->album);
        addStr(fourcc('\xA9', 'g', 'e', 'n'), metadata->genre);
        addStr(fourcc('\xA9', 'c', 'm', 't'), metadata->comment);
        const std::string lyr = !metadata->lyrics.empty()
            ? metadata->lyrics
            : (!metadata->syncedLyrics.empty() ? formatLrcLyrics(metadata->syncedLyrics) : "");
        addStr(fourcc('\xA9', 'l', 'y', 'r'), lyr);
        if (metadata->year > 0) addStr(fourcc('\xA9', 'd', 'a', 'y'), std::to_string(metadata->year));
        if (metadata->trackNumber > 0) {
            std::vector<uint8_t> dp(16, 0);
            dp[11] = static_cast<uint8_t>(metadata->trackNumber & 0xFF);
            dp[10] = static_cast<uint8_t>((metadata->trackNumber >> 8) & 0xFF);
            auto b = makeBox(fourcc('t', 'r', 'k', 'n'), makeBox(fourcc('d', 'a', 't', 'a'), dp));
            ilstP.insert(ilstP.end(), b.begin(), b.end());
        }
        if (!metadata->coverArtData.empty()) {
            std::vector<uint8_t> dp;
            const uint32_t imgType = (metadata->coverArtMimeType.find("png") != std::string::npos) ? 14u : 13u;
            appendBe32(dp, imgType);
            appendBe32(dp, 0u);
            dp.insert(dp.end(), metadata->coverArtData.begin(), metadata->coverArtData.end());
            auto b = makeBox(fourcc('c', 'o', 'v', 'r'), makeBox(fourcc('d', 'a', 't', 'a'), dp));
            ilstP.insert(ilstP.end(), b.begin(), b.end());
        }

        if (!ilstP.empty()) {
            std::vector<uint8_t> mhdlrP(25, 0);
            writeBe32At(mhdlrP, 8, fourcc('m', 'd', 'i', 'r'));
            writeBe32At(mhdlrP, 12, fourcc('a', 'p', 'p', 'l'));
            auto mhdlrBox = makeBox(fourcc('h', 'd', 'l', 'r'), mhdlrP);
            auto ilstBox = makeBox(fourcc('i', 'l', 's', 't'), ilstP);
            std::vector<uint8_t> metaP(4, 0); // FullBox version+flags
            metaP.insert(metaP.end(), mhdlrBox.begin(), mhdlrBox.end());
            metaP.insert(metaP.end(), ilstBox.begin(), ilstBox.end());
            auto udtaBox = makeBox(fourcc('u', 'd', 't', 'a'), makeBox(fourcc('m', 'e', 't', 'a'), metaP));
            moovP.insert(moovP.end(), udtaBox.begin(), udtaBox.end());
        }
    }

    auto moovBox = makeBox(fourcc('m', 'o', 'o', 'v'), moovP);

    // Patch stco chunk offset = ftyp.size() + moov.size() + 8 (mdat header).
    if (!packets.empty()) {
        const size_t stcoEntryOffsetInMoov =
            8 + trakOffInMoov + 8 + mdiaOffInTrak + 8 + minfOffInMdia + 8 + stblOffInMinf + 8 + stcoOffInStbl + 16;
        const uint32_t mdatPayloadOffset = static_cast<uint32_t>(ftypBox.size() + moovBox.size() + 8);
        writeBe32At(moovBox, stcoEntryOffsetInMoov, mdatPayloadOffset);
    }

    // 3. Assemble final fast-start M4A file: ftyp + moov + mdat
    std::vector<uint8_t> out;
    out.reserve(ftypBox.size() + moovBox.size() + 8 + totalMdatBytes);
    out.insert(out.end(), ftypBox.begin(), ftypBox.end());
    out.insert(out.end(), moovBox.begin(), moovBox.end());
    appendBe32(out, static_cast<uint32_t>(8 + totalMdatBytes));
    appendBe32(out, fourcc('m', 'd', 'a', 't'));
    for (const auto& pkt : packets) {
        out.insert(out.end(), pkt.data.begin(), pkt.data.end());
    }
    return out;
}

} // namespace audio_io::containers
