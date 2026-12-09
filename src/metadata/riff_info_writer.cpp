// riff_info_writer.cpp - RIFF INFO Chunk Writer for WAV
// Part of audio-io-1.0.0

#include "riff_info_writer.h"
#include <algorithm>
#include <cstring>
#include <limits>
#include <string>

namespace audio_io {
namespace metadata {

namespace {

uint32_t readUint32LE(const uint8_t* data) {
    return static_cast<uint32_t>(data[0])
        | (static_cast<uint32_t>(data[1]) << 8)
        | (static_cast<uint32_t>(data[2]) << 16)
        | (static_cast<uint32_t>(data[3]) << 24);
}

bool findDataChunk(
    const std::vector<uint8_t>& wav,
    size_t& dataHeaderOffset,
    size_t& dataEnd,
    uint32_t& dataSize,
    uint32_t& riffSize)
{
    if (wav.size() < 12 ||
        std::memcmp(wav.data(), "RIFF", 4) != 0 ||
        std::memcmp(wav.data() + 8, "WAVE", 4) != 0) {
        return false;
    }

    riffSize = readUint32LE(wav.data() + 4);
    if (riffSize < 4 || riffSize > wav.size() - 8 ||
        static_cast<size_t>(riffSize) + 8 != wav.size()) {
        return false;
    }

    const size_t riffEnd = static_cast<size_t>(riffSize) + 8;
    size_t offset = 12;
    while (offset <= riffEnd && riffEnd - offset >= 8) {
        const uint32_t chunkSize = readUint32LE(wav.data() + offset + 4);
        const size_t chunkDataOffset = offset + 8;
        if (static_cast<size_t>(chunkSize) > riffEnd - chunkDataOffset) {
            return false;
        }
        const size_t chunkEnd = chunkDataOffset + chunkSize;

        if (std::memcmp(wav.data() + offset, "data", 4) == 0) {
            dataHeaderOffset = offset;
            dataEnd = chunkEnd;
            dataSize = chunkSize;
            return true;
        }

        const size_t padding = chunkSize & 1u;
        if (padding > riffEnd - chunkEnd) {
            return false;
        }
        offset = chunkEnd + padding;
    }
    return false;
}

void copyFixedField(
    uint8_t* destination,
    size_t width,
    const std::string& value)
{
    const size_t count = (std::min)(width, value.size());
    if (count != 0) std::memcpy(destination, value.data(), count);
}

} // namespace

// ============================================================================
// Private helpers
// ============================================================================

void RiffInfoWriter::writeUint32LE(std::vector<uint8_t>& buf, uint32_t value) {
    buf.push_back(static_cast<uint8_t>(value & 0xFF));
    buf.push_back(static_cast<uint8_t>((value >> 8)  & 0xFF));
    buf.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
    buf.push_back(static_cast<uint8_t>((value >> 24) & 0xFF));
}

void RiffInfoWriter::writeBextChunk(
    std::vector<uint8_t>& buf,
    const BwfMetadata& metadata)
{
    constexpr uint32_t bextSize = 602;
    buf.insert(buf.end(), {'b', 'e', 'x', 't'});
    writeUint32LE(buf, bextSize);
    const size_t dataOffset = buf.size();
    buf.resize(dataOffset + bextSize, 0);
    uint8_t* data = buf.data() + dataOffset;

    copyFixedField(data, 256, metadata.description);
    copyFixedField(data + 256, 32, metadata.originator);
    copyFixedField(data + 288, 32, metadata.originatorReference);
    copyFixedField(data + 320, 10, metadata.originationDate);
    copyFixedField(data + 330, 8, metadata.originationTime);
    for (int i = 0; i < 8; ++i) {
        data[338 + i] = static_cast<uint8_t>(
            (metadata.timeReference >> (i * 8)) & 0xFF);
    }
    data[346] = static_cast<uint8_t>(metadata.version & 0xFF);
    data[347] = static_cast<uint8_t>((metadata.version >> 8) & 0xFF);
    if (metadata.version == 1)
        copyFixedField(data + 348, 64, metadata.umid);
}

void RiffInfoWriter::patchUint32LE(std::vector<uint8_t>& buf, size_t offset, uint32_t value) {
    buf[offset + 0] = static_cast<uint8_t>(value & 0xFF);
    buf[offset + 1] = static_cast<uint8_t>((value >> 8)  & 0xFF);
    buf[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    buf[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xFF);
}

void RiffInfoWriter::writeInfoSubchunk(std::vector<uint8_t>& buf, const char id[4], const std::string& value) {
    if (value.empty()) return;

    // Each INFO subchunk: 4-byte ID + 4-byte size (LE) + data + optional padding byte
    uint32_t dataSize = static_cast<uint32_t>(value.size()) + 1; // +1 for null terminator
    bool needsPad = (dataSize % 2) != 0;                         // RIFF chunks must be word-aligned

    buf.push_back(static_cast<uint8_t>(id[0]));
    buf.push_back(static_cast<uint8_t>(id[1]));
    buf.push_back(static_cast<uint8_t>(id[2]));
    buf.push_back(static_cast<uint8_t>(id[3]));
    writeUint32LE(buf, dataSize);
    for (char c : value) buf.push_back(static_cast<uint8_t>(c));
    buf.push_back(0x00); // null terminator

    if (needsPad) buf.push_back(0x00); // padding byte for word alignment
}

// ============================================================================
// Public API
// ============================================================================

std::optional<std::vector<uint8_t>> RiffInfoWriter::insertMetadataChunks(
    const std::vector<uint8_t>& wav,
    const AudioMetadata& metadata)
{
    if (metadata.isEmpty()) return wav;

    // Build the metadata chunks independently so they can be placed before
    // audio data, where bounded metadata readers can find them.
    std::vector<uint8_t> metadataChunks;
    std::vector<uint8_t> subchunks;
    subchunks.reserve(256);

    writeInfoSubchunk(subchunks, "INAM", metadata.title);
    writeInfoSubchunk(subchunks, "IART", metadata.artist);
    writeInfoSubchunk(subchunks, "IPRD", metadata.album);
    writeInfoSubchunk(subchunks, "IGNR", metadata.genre);
    writeInfoSubchunk(subchunks, "ICMT", metadata.comment);

    if (metadata.year > 0) {
        writeInfoSubchunk(subchunks, "ICRD", std::to_string(metadata.year));
    }
    if (metadata.trackNumber > 0) {
        writeInfoSubchunk(subchunks, "ITRK", std::to_string(metadata.trackNumber));
    }

    if (metadata.bwf.hasData) writeBextChunk(metadataChunks, metadata.bwf);

    if (!subchunks.empty()) {
        if (subchunks.size() > (std::numeric_limits<uint32_t>::max)() - 4u)
            return std::nullopt;
        const uint32_t listPayloadSize =
            4u + static_cast<uint32_t>(subchunks.size());
        metadataChunks.insert(metadataChunks.end(), {'L', 'I', 'S', 'T'});
        writeUint32LE(metadataChunks, listPayloadSize);
        metadataChunks.insert(metadataChunks.end(), {'I', 'N', 'F', 'O'});
        metadataChunks.insert(
            metadataChunks.end(), subchunks.begin(), subchunks.end());
    }

    if (metadataChunks.empty()) return wav;

    size_t dataHeaderOffset = 0;
    size_t dataEnd = 0;
    uint32_t dataSize = 0;
    uint32_t originalRiffSize = 0;
    if (!findDataChunk(
            wav, dataHeaderOffset, dataEnd, dataSize, originalRiffSize)) {
        return std::nullopt;
    }

    // Replace an earlier LIST/INFO block instead of adding duplicate fields
    // that different readers may interpret in different orders.
    std::vector<uint8_t> base = wav;
    std::vector<uint8_t> prefix;
    prefix.insert(prefix.end(), wav.begin(), wav.begin() + 12);
    size_t cursor = 12;
    while (cursor < dataHeaderOffset) {
        if (cursor + 8 > dataHeaderOffset) return std::nullopt;
        const uint32_t chunkSize = uint32_t(wav[cursor+4]) | (uint32_t(wav[cursor+5]) << 8)
            | (uint32_t(wav[cursor+6]) << 16) | (uint32_t(wav[cursor+7]) << 24);
        const size_t paddedSize = static_cast<size_t>(chunkSize) + (chunkSize & 1u);
        if (paddedSize > dataHeaderOffset - cursor - 8) return std::nullopt;
        const bool oldInfo = std::memcmp(wav.data()+cursor,"LIST",4)==0 && chunkSize>=4
            && std::memcmp(wav.data()+cursor+8,"INFO",4)==0;
        if (!oldInfo) prefix.insert(prefix.end(),wav.begin()+static_cast<std::ptrdiff_t>(cursor),
                                    wav.begin()+static_cast<std::ptrdiff_t>(cursor+8+paddedSize));
        cursor += 8 + paddedSize;
    }
    prefix.insert(prefix.end(),wav.begin()+static_cast<std::ptrdiff_t>(dataHeaderOffset),wav.end());
    if (prefix.size() != wav.size()) {
        if (wav.size() - prefix.size() > originalRiffSize) return std::nullopt;
        patchUint32LE(prefix,4,originalRiffSize-static_cast<uint32_t>(wav.size()-prefix.size()));
        base = std::move(prefix);
        if (!findDataChunk(base,dataHeaderOffset,dataEnd,dataSize,originalRiffSize)) return std::nullopt;
    }

    const bool addDataPadding =
        (dataSize & 1u) != 0 &&
        dataEnd == static_cast<size_t>(originalRiffSize) + 8;
    const uint64_t addedSize =
        static_cast<uint64_t>(metadataChunks.size()) +
        static_cast<uint64_t>(addDataPadding ? 1 : 0);
    if (addedSize > (std::numeric_limits<uint32_t>::max)() - originalRiffSize ||
        addedSize > (std::numeric_limits<size_t>::max)() - base.size()) {
        return std::nullopt;
    }

    std::vector<uint8_t> result;
    result.reserve(base.size() + static_cast<size_t>(addedSize));
    result.insert(result.end(), base.begin(), base.begin() + dataHeaderOffset);
    result.insert(result.end(), metadataChunks.begin(), metadataChunks.end());
    result.insert(result.end(), base.begin() + dataHeaderOffset, base.end());
    if (addDataPadding) result.push_back(0);
    patchUint32LE(
        result, 4, originalRiffSize + static_cast<uint32_t>(addedSize));

    return result;
}

} // namespace metadata
} // namespace audio_io
