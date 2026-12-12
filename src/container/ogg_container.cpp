// ogg_container.cpp - Clean-room RFC 3533 Ogg demuxer, muxer, CRC-32, and comments

#include "audio_io/ogg.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cstring>
#include <limits>

namespace audio_io::ogg {
namespace {

constexpr size_t kOggHeaderSize = 27;
constexpr size_t kMaxOggPacketBytes = 64u * 1024u * 1024u;
constexpr size_t kMaxOggBufferBytes = 16u * 1024u * 1024u;
constexpr uint64_t kUnspecifiedGranule = ~uint64_t{0};

// Slicing-by-8 lookup tables for MSB-first CRC-32 (polynomial 0x04C11DB7).
struct OggCrcTables {
    std::array<std::array<uint32_t, 256>, 8> t{};

    OggCrcTables() noexcept {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t r = i << 24;
            for (int bit = 0; bit < 8; ++bit) {
                r = (r & 0x80000000u) ? ((r << 1) ^ 0x04C11DB7u) : (r << 1);
            }
            t[0][i] = r;
        }
        for (size_t slice = 1; slice < 8; ++slice) {
            for (uint32_t i = 0; i < 256; ++i) {
                const uint32_t prev = t[slice - 1][i];
                t[slice][i] = (prev << 8) ^ t[0][(prev >> 24) & 0xFFu];
            }
        }
    }
};

const OggCrcTables& crcTables() noexcept {
    static const OggCrcTables tables{};
    return tables;
}

uint32_t updateOggCrc(uint32_t crc, const uint8_t* data, size_t len) noexcept {
    const auto& t = crcTables().t;
    size_t i = 0;
    while (i + 8 <= len) {
        const uint32_t c = crc ^ (
            (static_cast<uint32_t>(data[i + 0]) << 24) |
            (static_cast<uint32_t>(data[i + 1]) << 16) |
            (static_cast<uint32_t>(data[i + 2]) << 8)  |
             static_cast<uint32_t>(data[i + 3]));
        crc = t[7][(c >> 24) & 0xFFu] ^
              t[6][(c >> 16) & 0xFFu] ^
              t[5][(c >> 8)  & 0xFFu] ^
              t[4][c & 0xFFu] ^
              t[3][data[i + 4]] ^
              t[2][data[i + 5]] ^
              t[1][data[i + 6]] ^
              t[0][data[i + 7]];
        i += 8;
    }
    while (i < len) {
        crc = (crc << 8) ^ t[0][((crc >> 24) ^ data[i]) & 0xFFu];
        ++i;
    }
    return crc;
}

uint32_t readLe32(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t readLe64(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(readLe32(p)) |
           (static_cast<uint64_t>(readLe32(p + 4)) << 32);
}

uint32_t readBe32(const uint8_t* p) noexcept {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

void appendLe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

void appendLe64(std::vector<uint8_t>& out, uint64_t v) {
    appendLe32(out, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    appendLe32(out, static_cast<uint32_t>((v >> 32) & 0xFFFFFFFFu));
}

void appendBe32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
    out.push_back(static_cast<uint8_t>(v & 0xFFu));
}

std::string toUpperAscii(std::string s) {
    for (char& ch : s) {
        if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - 'a' + 'A');
    }
    return s;
}

bool decodeBase64(const std::string& input, std::vector<uint8_t>& out) {
    static constexpr int8_t kTable[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-2,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };

    out.clear();
    out.reserve((input.size() / 4) * 3);
    uint32_t acc = 0;
    int bits = 0;
    for (unsigned char ch : input) {
        if (std::isspace(ch)) continue;
        const int8_t v = kTable[ch];
        if (v == -2) break; // '=' padding
        if (v < 0) return false;
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((acc >> bits) & 0xFFu));
        }
    }
    return true;
}

std::string encodeBase64(std::span<const uint8_t> data) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((data.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 3 <= data.size()) {
        const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) |
                           (static_cast<uint32_t>(data[i + 1]) << 8) |
                           static_cast<uint32_t>(data[i + 2]);
        out.push_back(kAlphabet[(v >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(v >> 12) & 0x3Fu]);
        out.push_back(kAlphabet[(v >> 6) & 0x3Fu]);
        out.push_back(kAlphabet[v & 0x3Fu]);
        i += 3;
    }
    const size_t rem = data.size() - i;
    if (rem == 1) {
        const uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        out.push_back(kAlphabet[(v >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(v >> 12) & 0x3Fu]);
        out.push_back('=');
        out.push_back('=');
    } else if (rem == 2) {
        const uint32_t v = (static_cast<uint32_t>(data[i]) << 16) |
                           (static_cast<uint32_t>(data[i + 1]) << 8);
        out.push_back(kAlphabet[(v >> 18) & 0x3Fu]);
        out.push_back(kAlphabet[(v >> 12) & 0x3Fu]);
        out.push_back(kAlphabet[(v >> 6) & 0x3Fu]);
        out.push_back('=');
    }
    return out;
}

bool parseFlacPictureBlock(std::span<const uint8_t> bin,
                           std::vector<uint8_t>& outData,
                           std::string& outMime) {
    if (bin.size() < 32) return false;
    size_t off = 4; // skip pictureType
    const uint32_t mimeLen = readBe32(bin.data() + off);
    off += 4;
    if (mimeLen > bin.size() - off) return false;
    std::string mime(reinterpret_cast<const char*>(bin.data() + off), mimeLen);
    off += mimeLen;
    if (4 > bin.size() - off) return false;
    const uint32_t descLen = readBe32(bin.data() + off);
    off += 4;
    if (descLen > bin.size() - off) return false;
    off += descLen;
    if (20 > bin.size() - off) return false;
    off += 16; // width, height, depth, colors
    const uint32_t dataLen = readBe32(bin.data() + off);
    off += 4;
    if (dataLen > bin.size() - off) return false;
    outMime = std::move(mime);
    outData.assign(bin.begin() + static_cast<std::ptrdiff_t>(off),
                   bin.begin() + static_cast<std::ptrdiff_t>(off + dataLen));
    return true;
}

std::vector<uint8_t> buildFlacPictureBlock(std::span<const uint8_t> coverData,
                                           const std::string& mimeType) {
    const std::string mime = mimeType.empty() ? "image/jpeg" : mimeType;
    std::vector<uint8_t> block;
    block.reserve(32 + mime.size() + coverData.size());
    appendBe32(block, 3u); // Front cover
    appendBe32(block, static_cast<uint32_t>(mime.size()));
    block.insert(block.end(), mime.begin(), mime.end());
    appendBe32(block, 0u); // description length
    appendBe32(block, 0u); // width
    appendBe32(block, 0u); // height
    appendBe32(block, 0u); // depth
    appendBe32(block, 0u); // colors
    appendBe32(block, static_cast<uint32_t>(coverData.size()));
    block.insert(block.end(), coverData.begin(), coverData.end());
    return block;
}

} // namespace

uint32_t computePageCrc(std::span<const uint8_t> pageBytes) noexcept {
    if (pageBytes.size() < kOggHeaderSize) return 0;
    uint32_t crc = 0;
    crc = updateOggCrc(crc, pageBytes.data(), 22);
    static constexpr uint8_t kZeros[4] = {0, 0, 0, 0};
    crc = updateOggCrc(crc, kZeros, 4);
    crc = updateOggCrc(crc, pageBytes.data() + 26, pageBytes.size() - 26);
    return crc;
}

CodecId identifyBosCodec(std::span<const uint8_t> bosPacket) noexcept {
    if (bosPacket.size() >= 7 &&
        bosPacket[0] == 0x01 &&
        std::memcmp(bosPacket.data() + 1, "vorbis", 6) == 0) {
        return CodecId::Vorbis;
    }
    if (bosPacket.size() >= 8 &&
        std::memcmp(bosPacket.data(), "OpusHead", 8) == 0) {
        return CodecId::Opus;
    }
    if (bosPacket.size() >= 5 &&
        bosPacket[0] == 0x7F &&
        std::memcmp(bosPacket.data() + 1, "FLAC", 4) == 0) {
        return CodecId::Flac;
    }
    return CodecId::Unknown;
}

FileFormat detectOggFileFormat(std::span<const uint8_t> bytes) noexcept {
    if (bytes.size() < kOggHeaderSize + 1) return FileFormat::Unknown;
    if (std::memcmp(bytes.data(), "OggS", 4) != 0 || bytes[4] != 0) {
        return FileFormat::Unknown;
    }
    const uint8_t segCount = bytes[26];
    const size_t bodyOff = kOggHeaderSize + segCount;
    if (bodyOff >= bytes.size()) return FileFormat::Unknown;

    // Inspect the beginning of the first page payload directly (even if buffer is truncated).
    const size_t availPayload = bytes.size() - bodyOff;
    const CodecId codec = identifyBosCodec(
        std::span<const uint8_t>(bytes.data() + bodyOff, availPayload));
    switch (codec) {
        case CodecId::Flac:   return FileFormat::Flac;
        case CodecId::Vorbis: return FileFormat::OggVorbis;
        case CodecId::Opus:   return FileFormat::OggOpus;
        default:              return FileFormat::Unknown;
    }
}

// ============================================================================
// OggStreamDemuxer
// ============================================================================

void OggStreamDemuxer::reset() {
    buffer_.clear();
    readOffset_ = 0;
    streams_.clear();
    packets_.clear();
    chainIndex_ = 0;
    anyActiveStreamEnded_ = false;
    resyncBytesSkipped_ = 0;
}

Expected<size_t, AudioError> OggStreamDemuxer::feed(std::span<const uint8_t> bytes) {
    if (!bytes.empty()) {
        // Compact consumed prefix before appending if needed.
        if (readOffset_ > 0 && (readOffset_ == buffer_.size() || readOffset_ >= 65536)) {
            buffer_.erase(buffer_.begin(),
                          buffer_.begin() + static_cast<std::ptrdiff_t>(readOffset_));
            readOffset_ = 0;
        }
        if (bytes.size() > kMaxOggBufferBytes - (buffer_.size() - readOffset_)) {
            return makeUnexpected(AudioError{"Ogg demuxer input buffer exceeded safety limit", 0});
        }
        buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
    }

    const size_t initialPackets = packets_.size();

    while (buffer_.size() - readOffset_ >= kOggHeaderSize) {
        const uint8_t* ptr = buffer_.data() + readOffset_;
        const size_t avail = buffer_.size() - readOffset_;

        // Capture pattern search & resynchronization.
        if (std::memcmp(ptr, "OggS", 4) != 0) {
            size_t found = 1;
            while (found + 4 <= avail && std::memcmp(ptr + found, "OggS", 4) != 0) {
                ++found;
            }
            if (found + 4 > avail) {
                // Keep last 3 bytes in case "OggS" splits across chunks.
                const size_t drop = avail > 3 ? avail - 3 : 0;
                readOffset_ += drop;
                resyncBytesSkipped_ += drop;
                break;
            }
            readOffset_ += found;
            resyncBytesSkipped_ += found;
            continue;
        }

        // Validate stream_structure_version == 0 and segment table availability.
        if (ptr[4] != 0) {
            readOffset_ += 4;
            resyncBytesSkipped_ += 4;
            continue;
        }

        const uint8_t pageFlags = ptr[5];
        const uint64_t granulePosition = readLe64(ptr + 6);
        const uint32_t serial = readLe32(ptr + 14);
        const uint32_t sequence = readLe32(ptr + 18);
        const uint32_t expectedCrc = readLe32(ptr + 22);
        const uint8_t segCount = ptr[26];

        if (avail < kOggHeaderSize + segCount) {
            break; // Wait for more bytes
        }

        size_t bodySize = 0;
        for (size_t s = 0; s < segCount; ++s) {
            bodySize += ptr[kOggHeaderSize + s];
        }
        const size_t pageSize = kOggHeaderSize + segCount + bodySize;
        if (avail < pageSize) {
            break; // Wait for full page
        }

        const std::span<const uint8_t> pageSpan(ptr, pageSize);
        if (computePageCrc(pageSpan) != expectedCrc) {
            // Corrupted page or false "OggS" match inside payload -> resync by 1 byte.
            readOffset_ += 1;
            resyncBytesSkipped_ += 1;
            continue;
        }

        const bool isContinued = (pageFlags & 0x01u) != 0;
        const bool isBos = (pageFlags & 0x02u) != 0;
        const bool isEos = (pageFlags & 0x04u) != 0;

        if (isBos) {
            // Chaining detection: if previous stream(s) ended, increment chain index.
            if (anyActiveStreamEnded_) {
                bool allEnded = true;
                for (const auto& [sId, st] : streams_) {
                    if (!st.seenEos) {
                        allEnded = false;
                        break;
                    }
                }
                if (allEnded) {
                    streams_.clear();
                    ++chainIndex_;
                    anyActiveStreamEnded_ = false;
                }
            }
            LogicalStream st{};
            st.serial = serial;
            st.chainIndex = chainIndex_;
            st.expectedSequence = sequence + 1;
            st.seenBos = true;
            streams_[serial] = std::move(st);
        }

        auto it = streams_.find(serial);
        if (it == streams_.end()) {
            // Mid-stream join without BOS (e.g. live stream joined mid-way): track loosely.
            LogicalStream st{};
            st.serial = serial;
            st.chainIndex = chainIndex_;
            st.expectedSequence = sequence + 1;
            st.seenBos = false;
            it = streams_.emplace(serial, std::move(st)).first;
        } else if (!isBos) {
            if (sequence != it->second.expectedSequence) {
                // Lost page(s) in network stream: discard incomplete partial packet.
                it->second.partialPacket.clear();
            }
            it->second.expectedSequence = sequence + 1;
        }

        LogicalStream& stream = it->second;
        if (isContinued && stream.partialPacket.empty()) {
            // Continuation without prior fragment: skip leading continued packet segments.
            size_t bodyOff = kOggHeaderSize + segCount;
            size_t seg = 0;
            while (seg < segCount) {
                const uint8_t l = ptr[kOggHeaderSize + seg];
                bodyOff += l;
                ++seg;
                if (l < 255) break;
            }
            // Process remaining segments on this page normally.
            size_t completedOnPage = 0;
            for (size_t s = seg; s < segCount; ++s) {
                if (ptr[kOggHeaderSize + s] < 255) ++completedOnPage;
            }
            size_t completedIdx = 0;
            for (size_t s = seg; s < segCount; ++s) {
                const uint8_t l = ptr[kOggHeaderSize + s];
                if (l > kMaxOggPacketBytes - stream.partialPacket.size()) {
                    return makeUnexpected(AudioError{"Ogg packet exceeds 64 MiB safety limit", 0});
                }
                stream.partialPacket.insert(stream.partialPacket.end(), ptr + bodyOff, ptr + bodyOff + l);
                bodyOff += l;
                if (l < 255) {
                    ++completedIdx;
                    const bool isLastOnPage = (completedIdx == completedOnPage);
                    OggPacket pkt{};
                    pkt.data = std::move(stream.partialPacket);
                    stream.partialPacket.clear();
                    pkt.serialNumber = serial;
                    pkt.chainIndex = stream.chainIndex;
                    pkt.packetNumber = stream.packetCount++;
                    pkt.granulePosition = isLastOnPage ? granulePosition : kUnspecifiedGranule;
                    pkt.codec = stream.codec;
                    pkt.isBos = false;
                    pkt.isEos = isEos && isLastOnPage;
                    packets_.push_back(std::move(pkt));
                }
            }
        } else {
            if (!isContinued && !stream.partialPacket.empty()) {
                // Spec violation or lost tail: drop stale fragment cleanly.
                stream.partialPacket.clear();
            }

            size_t completedOnPage = 0;
            for (size_t s = 0; s < segCount; ++s) {
                if (ptr[kOggHeaderSize + s] < 255) ++completedOnPage;
            }

            size_t bodyOff = kOggHeaderSize + segCount;
            size_t completedIdx = 0;
            for (size_t s = 0; s < segCount; ++s) {
                const uint8_t l = ptr[kOggHeaderSize + s];
                if (l > kMaxOggPacketBytes - stream.partialPacket.size()) {
                    return makeUnexpected(AudioError{"Ogg packet exceeds 64 MiB safety limit", 0});
                }
                stream.partialPacket.insert(stream.partialPacket.end(), ptr + bodyOff, ptr + bodyOff + l);
                bodyOff += l;
                if (l < 255) {
                    ++completedIdx;
                    const bool isLastOnPage = (completedIdx == completedOnPage);
                    const bool pktBos = isBos && (stream.packetCount == 0);
                    if (pktBos) {
                        stream.codec = identifyBosCodec(stream.partialPacket);
                    }
                    OggPacket pkt{};
                    pkt.data = std::move(stream.partialPacket);
                    stream.partialPacket.clear();
                    pkt.serialNumber = serial;
                    pkt.chainIndex = stream.chainIndex;
                    pkt.packetNumber = stream.packetCount++;
                    pkt.granulePosition = isLastOnPage ? granulePosition : kUnspecifiedGranule;
                    pkt.codec = stream.codec;
                    pkt.isBos = pktBos;
                    pkt.isEos = isEos && isLastOnPage;
                    packets_.push_back(std::move(pkt));
                }
            }
        }

        if (isEos) {
            stream.seenEos = true;
            anyActiveStreamEnded_ = true;
        }

        readOffset_ += pageSize;
    }

    if (readOffset_ == buffer_.size()) {
        buffer_.clear();
        readOffset_ = 0;
    }

    return packets_.size() - initialPackets;
}

bool OggStreamDemuxer::popPacket(OggPacket& outPacket) {
    if (packets_.empty()) return false;
    outPacket = std::move(packets_.front());
    packets_.pop_front();
    return true;
}

// ============================================================================
// OggStreamMuxer
// ============================================================================

OggStreamMuxer::OggStreamMuxer(uint32_t serialNumber)
    : serialNumber_(serialNumber), pageSequence_(0) {}

void OggStreamMuxer::beginStream(uint32_t serialNumber) {
    serialNumber_ = serialNumber;
    pageSequence_ = 0;
}

Expected<bool, AudioError> OggStreamMuxer::writePacket(
    std::span<const uint8_t> packet,
    uint64_t granulePosition,
    bool bos,
    bool eos,
    std::vector<uint8_t>& outBytes)
{
    if (packet.size() > kMaxOggPacketBytes) {
        return makeUnexpected(AudioError{"Ogg muxer packet exceeds 64 MiB limit", 0});
    }

    size_t offset = 0;
    bool firstPage = true;
    bool packetDone = false;

    do {
        std::array<uint8_t, 255> lacing{};
        size_t lacingCount = 0;
        const size_t bodyStartOffset = offset;
        size_t bodyBytes = 0;

        while (lacingCount < 255 && offset < packet.size()) {
            const size_t seg = std::min<size_t>(255, packet.size() - offset);
            lacing[lacingCount++] = static_cast<uint8_t>(seg);
            offset += seg;
            bodyBytes += seg;
        }

        if (offset == packet.size()) {
            if (lacingCount == 0 || lacing[lacingCount - 1] == 255) {
                if (lacingCount < 255) {
                    lacing[lacingCount++] = 0;
                    packetDone = true;
                }
                // Otherwise: 255 segments of 255 bytes filled this page; emit an empty
                // continuation page with a single 0x00 lace on the next iteration.
            } else {
                packetDone = true;
            }
        }

        uint8_t flags = firstPage ? 0x00u : 0x01u;
        if (firstPage && bos) flags |= 0x02u;
        if (packetDone && eos) flags |= 0x04u;

        const uint64_t pageGranule = packetDone ? granulePosition : kUnspecifiedGranule;
        const size_t pageStart = outBytes.size();
        outBytes.reserve(pageStart + kOggHeaderSize + lacingCount + bodyBytes);

        outBytes.insert(outBytes.end(), {'O', 'g', 'g', 'S', 0x00, flags});
        appendLe64(outBytes, pageGranule);
        appendLe32(outBytes, serialNumber_);
        appendLe32(outBytes, pageSequence_++);
        appendLe32(outBytes, 0u); // CRC placeholder
        outBytes.push_back(static_cast<uint8_t>(lacingCount));
        outBytes.insert(outBytes.end(), lacing.begin(),
                        lacing.begin() + static_cast<std::ptrdiff_t>(lacingCount));
        if (bodyBytes > 0) {
            outBytes.insert(outBytes.end(),
                            packet.begin() + static_cast<std::ptrdiff_t>(bodyStartOffset),
                            packet.begin() + static_cast<std::ptrdiff_t>(bodyStartOffset + bodyBytes));
        }

        const uint32_t crc = computePageCrc(
            std::span<const uint8_t>(outBytes.data() + pageStart, outBytes.size() - pageStart));
        outBytes[pageStart + 22] = static_cast<uint8_t>(crc & 0xFFu);
        outBytes[pageStart + 23] = static_cast<uint8_t>((crc >> 8) & 0xFFu);
        outBytes[pageStart + 24] = static_cast<uint8_t>((crc >> 16) & 0xFFu);
        outBytes[pageStart + 25] = static_cast<uint8_t>((crc >> 24) & 0xFFu);

        firstPage = false;
    } while (!packetDone);

    return true;
}

// ============================================================================
// Vorbis Comments & Lossless Ogg Metadata Rewriting
// ============================================================================

Expected<ParsedVorbisComments, AudioError> parseVorbisCommentPacket(
    std::span<const uint8_t> packet,
    VorbisCommentFraming framing)
{
    size_t pos = 0;
    if (framing == VorbisCommentFraming::Vorbis) {
        if (packet.size() < 7 || packet[0] != 0x03 ||
            std::memcmp(packet.data() + 1, "vorbis", 6) != 0) {
            return makeUnexpected(AudioError{"Invalid Vorbis comment packet header", 0});
        }
        pos = 7;
    } else if (framing == VorbisCommentFraming::Opus) {
        if (packet.size() < 8 || std::memcmp(packet.data(), "OpusTags", 8) != 0) {
            return makeUnexpected(AudioError{"Invalid OpusTags packet header", 0});
        }
        pos = 8;
    }

    if (packet.size() - pos < 4) {
        return makeUnexpected(AudioError{"Truncated Vorbis comment vendor length", 0});
    }
    const uint32_t vendorLen = readLe32(packet.data() + pos);
    pos += 4;
    if (vendorLen > packet.size() - pos) {
        return makeUnexpected(AudioError{"Truncated Vorbis comment vendor string", 0});
    }

    ParsedVorbisComments parsed{};
    parsed.vendor.assign(reinterpret_cast<const char*>(packet.data() + pos), vendorLen);
    pos += vendorLen;

    if (packet.size() - pos < 4) {
        return makeUnexpected(AudioError{"Truncated Vorbis comment list count", 0});
    }
    const uint32_t count = readLe32(packet.data() + pos);
    pos += 4;
    if (count > 65536u) {
        return makeUnexpected(AudioError{"Vorbis comment count exceeds safety limit", 0});
    }

    for (uint32_t i = 0; i < count; ++i) {
        if (packet.size() - pos < 4) {
            return makeUnexpected(AudioError{"Truncated Vorbis comment entry length", 0});
        }
        const uint32_t len = readLe32(packet.data() + pos);
        pos += 4;
        if (len > packet.size() - pos) {
            return makeUnexpected(AudioError{"Truncated Vorbis comment entry payload", 0});
        }
        std::string entry(reinterpret_cast<const char*>(packet.data() + pos), len);
        pos += len;

        const size_t eq = entry.find('=');
        if (eq == std::string::npos) continue;
        const std::string rawKey = entry.substr(0, eq);
        const std::string upperKey = toUpperAscii(rawKey);
        const std::string value = entry.substr(eq + 1);

        if (upperKey == "TITLE" && parsed.metadata.title.empty()) {
            parsed.metadata.title = value;
        } else if (upperKey == "ARTIST" && parsed.metadata.artist.empty()) {
            parsed.metadata.artist = value;
        } else if (upperKey == "ALBUM" && parsed.metadata.album.empty()) {
            parsed.metadata.album = value;
        } else if (upperKey == "GENRE" && parsed.metadata.genre.empty()) {
            parsed.metadata.genre = value;
        } else if ((upperKey == "COMMENT" || upperKey == "DESCRIPTION") &&
                   parsed.metadata.comment.empty()) {
            parsed.metadata.comment = value;
        } else if ((upperKey == "LYRICS" || upperKey == "UNSYNCEDLYRICS") &&
                   parsed.metadata.lyrics.empty()) {
            parsed.metadata.lyrics = value;
            auto synced = parseLrcLyrics(value);
            if (!synced.empty()) parsed.metadata.syncedLyrics = std::move(synced);
        } else if ((upperKey == "DATE" || upperKey == "YEAR") && parsed.metadata.year == 0) {
            if (value.size() >= 4) {
                int yr = 0;
                auto res = std::from_chars(value.data(), value.data() + 4, yr);
                if (res.ec == std::errc{} && yr > 0) parsed.metadata.year = yr;
            }
        } else if (upperKey == "TRACKNUMBER" && parsed.metadata.trackNumber == 0) {
            int trk = 0;
            auto res = std::from_chars(value.data(), value.data() + value.size(), trk);
            if (res.ec == std::errc{} && trk > 0) parsed.metadata.trackNumber = trk;
        } else if (upperKey == "METADATA_BLOCK_PICTURE" &&
                   parsed.metadata.coverArtData.empty()) {
            std::vector<uint8_t> decoded;
            if (decodeBase64(value, decoded)) {
                parseFlacPictureBlock(decoded, parsed.metadata.coverArtData,
                                      parsed.metadata.coverArtMimeType);
            }
        } else {
            parsed.unknownComments.emplace_back(rawKey, value);
        }
    }

    if (framing == VorbisCommentFraming::Vorbis) {
        if (pos >= packet.size() || (packet[pos] & 0x01u) == 0) {
            return makeUnexpected(AudioError{"Missing Vorbis comment framing bit", 0});
        }
    }

    return parsed;
}

Expected<std::vector<uint8_t>, AudioError> buildVorbisCommentPacket(
    const AudioMetadata& metadata,
    VorbisCommentFraming framing,
    const std::string& vendor,
    const std::vector<std::pair<std::string, std::string>>& unknownComments)
{
    std::vector<std::pair<std::string, std::string>> fields;
    if (!metadata.title.empty())   fields.emplace_back("TITLE", metadata.title);
    if (!metadata.artist.empty())  fields.emplace_back("ARTIST", metadata.artist);
    if (!metadata.album.empty())   fields.emplace_back("ALBUM", metadata.album);
    if (!metadata.genre.empty())   fields.emplace_back("GENRE", metadata.genre);
    if (!metadata.comment.empty()) fields.emplace_back("COMMENT", metadata.comment);

    std::string lyricsValue = metadata.lyrics;
    if (lyricsValue.empty() && !metadata.syncedLyrics.empty()) {
        lyricsValue = formatLrcLyrics(metadata.syncedLyrics);
    }
    if (!lyricsValue.empty()) fields.emplace_back("LYRICS", lyricsValue);
    if (metadata.year > 0) fields.emplace_back("DATE", std::to_string(metadata.year));
    if (metadata.trackNumber > 0) {
        fields.emplace_back("TRACKNUMBER", std::to_string(metadata.trackNumber));
    }
    if (!metadata.coverArtData.empty()) {
        auto picBlock = buildFlacPictureBlock(metadata.coverArtData, metadata.coverArtMimeType);
        fields.emplace_back("METADATA_BLOCK_PICTURE", encodeBase64(picBlock));
    }
    for (const auto& [k, v] : unknownComments) {
        fields.emplace_back(k, v);
    }

    std::vector<uint8_t> out;
    if (framing == VorbisCommentFraming::Vorbis) {
        out.insert(out.end(), {0x03, 'v', 'o', 'r', 'b', 'i', 's'});
    } else if (framing == VorbisCommentFraming::Opus) {
        out.insert(out.end(), {'O', 'p', 'u', 's', 'T', 'a', 'g', 's'});
    }

    appendLe32(out, static_cast<uint32_t>(vendor.size()));
    out.insert(out.end(), vendor.begin(), vendor.end());
    appendLe32(out, static_cast<uint32_t>(fields.size()));

    for (const auto& [k, v] : fields) {
        const size_t total = k.size() + 1 + v.size();
        if (total > std::numeric_limits<uint32_t>::max()) {
            return makeUnexpected(AudioError{"Vorbis comment field too large", 0});
        }
        appendLe32(out, static_cast<uint32_t>(total));
        out.insert(out.end(), k.begin(), k.end());
        out.push_back('=');
        out.insert(out.end(), v.begin(), v.end());
    }

    if (framing == VorbisCommentFraming::Vorbis) {
        out.push_back(0x01); // Framing bit
    }

    return out;
}

Expected<std::vector<uint8_t>, AudioError> rewriteOggMetadata(
    std::span<const uint8_t> oggBytes,
    const AudioMetadata& metadata,
    const MetadataWritePolicy& policy)
{
    OggStreamDemuxer demuxer;
    auto fed = demuxer.feed(oggBytes);
    if (!fed) return makeUnexpected(fed.error());

    std::vector<OggPacket> packets;
    OggPacket pkt;
    while (demuxer.popPacket(pkt)) {
        packets.push_back(std::move(pkt));
    }
    if (packets.size() < 2) {
        return makeUnexpected(AudioError{"Ogg stream has fewer than two packets", 0});
    }

    const CodecId codec = packets[0].codec;
    VorbisCommentFraming framing = VorbisCommentFraming::Raw;
    if (codec == CodecId::Vorbis) {
        framing = VorbisCommentFraming::Vorbis;
    } else if (codec == CodecId::Opus) {
        framing = VorbisCommentFraming::Opus;
    } else {
        return makeUnexpected(AudioError{
            "rewriteOggMetadata supports Ogg Vorbis and Ogg Opus streams", 0});
    }

    const uint32_t targetSerial = packets[0].serialNumber;
    auto existing = parseVorbisCommentPacket(packets[1].data, framing);
    if (!existing) return makeUnexpected(existing.error());

    if (policy.protectExistingLyrics && !policy.allowOverwriteLyrics &&
        !existing->metadata.lyrics.empty()) {
        std::string incomingLyrics = metadata.lyrics;
        if (incomingLyrics.empty() && !metadata.syncedLyrics.empty()) {
            incomingLyrics = formatLrcLyrics(metadata.syncedLyrics);
        }
        if (incomingLyrics != existing->metadata.lyrics) {
            return makeUnexpected(AudioError{
                "Lyrics conflict: file already contains lyrics (set allowOverwriteLyrics=true to replace)",
                0});
        }
    }

    const auto& unknown = policy.preserveUnknownTags
        ? existing->unknownComments
        : std::vector<std::pair<std::string, std::string>>{};

    auto newComment = buildVorbisCommentPacket(
        metadata, framing,
        existing->vendor.empty() ? std::string("audio-io") : existing->vendor,
        unknown);
    if (!newComment) return makeUnexpected(newComment.error());

    OggStreamMuxer muxer(targetSerial);
    std::vector<uint8_t> out;
    out.reserve(oggBytes.size() + newComment->size());

    for (size_t i = 0; i < packets.size(); ++i) {
        if (packets[i].serialNumber != targetSerial || packets[i].chainIndex != 0) {
            return makeUnexpected(AudioError{
                "Lossless Ogg tag editing requires a single non-chained logical stream", 0});
        }
        const std::span<const uint8_t> payload = (i == 1)
            ? std::span<const uint8_t>(*newComment)
            : std::span<const uint8_t>(packets[i].data);
        auto ok = muxer.writePacket(
            payload,
            packets[i].granulePosition,
            packets[i].isBos,
            packets[i].isEos,
            out);
        if (!ok) return makeUnexpected(ok.error());
    }

    return out;
}

} // namespace audio_io::ogg
