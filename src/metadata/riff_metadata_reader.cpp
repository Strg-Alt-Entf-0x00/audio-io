// riff_metadata_reader.cpp - RIFF/WAV Metadata Reader Implementation
// Part of audio-io-1.0.0
// Cross-platform, C++20

#include "riff_metadata_reader.h"
#include "../io/file_reader.h"
#include <cstring>

namespace audio_io {
namespace metadata {

// ===================================================================
// ChunkHeader Implementation
// ===================================================================

bool RiffMetadataReader::ChunkHeader::isValid() const {
    // Chunk ID should be printable ASCII
    for (int i = 0; i < 4; ++i) {
        if (id[i] < 0x20 || id[i] > 0x7E) {
            return false;
        }
    }
    return size > 0 && size < 0x7FFFFFFF;  // Reasonable size limit
}

// ===================================================================
// Helper Functions
// ===================================================================

// Read 32-bit little-endian integer
static uint32_t readUInt32LE(const uint8_t* data) {
    return static_cast<uint32_t>(data[0])
        | (static_cast<uint32_t>(data[1]) << 8)
        | (static_cast<uint32_t>(data[2]) << 16)
        | (static_cast<uint32_t>(data[3]) << 24);
}

// Compare chunk ID
static bool chunkIdEquals(const char* id1, const char* id2) {
    return std::memcmp(id1, id2, 4) == 0;
}

// ===================================================================
// RIFF Parsing
// ===================================================================

bool RiffMetadataReader::parseRiffHeader(const uint8_t* data, size_t dataSize, size_t& offset) {
    if (!data || dataSize < 12) {
        return false;  // Too small for RIFF/RF64 header
    }

    // Check RIFF or RF64 signature
    if (!chunkIdEquals(reinterpret_cast<const char*>(data), "RIFF") &&
        !chunkIdEquals(reinterpret_cast<const char*>(data), "RF64")) {
        return false;
    }

    // Check WAVE format
    if (!chunkIdEquals(reinterpret_cast<const char*>(data + 8), "WAVE")) {
        return false;
    }

    offset = 12;  // Start after RIFF/RF64 header
    return true;
}

bool RiffMetadataReader::findChunk(const uint8_t* data, size_t dataSize, 
                                   const char* chunkId, size_t& chunkOffset, uint32_t& chunkSize) {
    if (!data || !chunkId || dataSize < 12) return false;
    const bool isRf64 = chunkIdEquals(reinterpret_cast<const char*>(data), "RF64");
    bool hasDs64 = false;
    uint64_t ds64DataSize = 0;
    size_t offset = 12;  // Start after RIFF/RF64 header

    while (offset <= dataSize && dataSize - offset >= 8) {
        ChunkHeader header;
        std::memcpy(header.id, data + offset, 4);
        header.size = readUInt32LE(data + offset + 4);
        const size_t chunkDataOffset = offset + 8;

        uint64_t effectiveSize = header.size;
        if (isRf64 && !hasDs64 && chunkIdEquals(header.id, "ds64") &&
            header.size >= 28 && header.size <= dataSize - chunkDataOffset) {
            hasDs64 = true;
            ds64DataSize = static_cast<uint64_t>(readUInt32LE(data + chunkDataOffset + 8)) |
                (static_cast<uint64_t>(readUInt32LE(data + chunkDataOffset + 12)) << 32);
        } else if (isRf64 && hasDs64 && header.size == 0xFFFFFFFFu &&
                   chunkIdEquals(header.id, "data")) {
            effectiveSize = ds64DataSize;
        }

        if (chunkIdEquals(header.id, chunkId)) {
            if (effectiveSize > 0xFFFFFFFFu) return false;
            chunkOffset = chunkDataOffset;
            chunkSize = static_cast<uint32_t>(effectiveSize);
            return true;
        }

        if (effectiveSize > dataSize - chunkDataOffset) return false;
        const size_t chunkEnd = chunkDataOffset + static_cast<size_t>(effectiveSize);
        const size_t padding = static_cast<size_t>(effectiveSize & 1u);
        if (padding > dataSize - chunkEnd) return false;
        offset = chunkEnd + padding;
    }

    return false;
}

// ===================================================================
// INFO List Parsing
// ===================================================================

std::string RiffMetadataReader::parseInfoString(const uint8_t* data, uint32_t size) {
    if (size == 0) return "";
    
    // INFO strings are null-terminated ASCII/UTF-8
    std::string result(reinterpret_cast<const char*>(data), size);
    
    // Remove trailing nulls
    while (!result.empty() && result.back() == '\0') {
        result.pop_back();
    }
    
    return result;
}

void RiffMetadataReader::parseInfoListChunk(const uint8_t* data, size_t dataSize,
                                            size_t offset, uint32_t size, AudioMetadata& metadata) {
    if (!data || offset > dataSize || size > dataSize - offset) {
        return;
    }
    
    const uint8_t* listData = data + offset;
    const uint8_t* listEnd = listData + size;
    
    // First 4 bytes should be "INFO"
    if (size < 4 || !chunkIdEquals(reinterpret_cast<const char*>(listData), "INFO")) {
        return;
    }
    
    const uint8_t* ptr = listData + 4;
    
    while (ptr <= listEnd && static_cast<size_t>(listEnd - ptr) >= 8) {
        ChunkHeader header;
        std::memcpy(header.id, ptr, 4);
        header.size = readUInt32LE(ptr + 4);
        
        const uint8_t* chunkData = ptr + 8;
        
        if (header.size > static_cast<size_t>(listEnd - chunkData)) {
            break;  // Invalid chunk
        }
        
        // Parse known INFO items
        if (chunkIdEquals(header.id, INFO_TITLE)) {
            metadata.title = parseInfoString(chunkData, header.size);
        } else if (chunkIdEquals(header.id, INFO_ARTIST)) {
            metadata.artist = parseInfoString(chunkData, header.size);
        } else if (chunkIdEquals(header.id, INFO_ALBUM)) {
            metadata.album = parseInfoString(chunkData, header.size);
        } else if (chunkIdEquals(header.id, INFO_GENRE)) {
            metadata.genre = parseInfoString(chunkData, header.size);
        } else if (chunkIdEquals(header.id, INFO_COMMENT)) {
            metadata.comment = parseInfoString(chunkData, header.size);
        } else if (chunkIdEquals(header.id, INFO_DATE)) {
            // Try to parse year from date string (e.g., "2024", "2024-06-29")
            std::string dateStr = parseInfoString(chunkData, header.size);
            if (dateStr.size() >= 4) {
                std::string yearStr = dateStr.substr(0, 4);
                char* endPtr = nullptr;
                long yearVal = std::strtol(yearStr.c_str(), &endPtr, 10);
                if (endPtr != yearStr.c_str() && yearVal > 0) {
                    metadata.year = static_cast<int>(yearVal);
                }
            }
        } else if (chunkIdEquals(header.id, INFO_TRACK)) {
            std::string trackStr = parseInfoString(chunkData, header.size);
            if (!trackStr.empty()) {
                char* endPtr = nullptr;
                long trackVal = std::strtol(trackStr.c_str(), &endPtr, 10);
                if (endPtr != trackStr.c_str() && trackVal > 0) {
                    metadata.trackNumber = static_cast<int>(trackVal);
                }
            }
        }
        
        // Move to next chunk (word-aligned)
        ptr = chunkData + header.size;
        if (header.size & 1) {
            if (ptr == listEnd) break;
            ptr++;  // Skip padding byte
        }
    }
}

// ===================================================================
// Read from Memory
// ===================================================================

std::optional<AudioMetadata> RiffMetadataReader::readFromMemory(const uint8_t* data, size_t dataSize) {
    if (!data) return std::nullopt;
    size_t offset = 0;
    
    // Parse RIFF header
    if (!parseRiffHeader(data, dataSize, offset)) {
        return std::nullopt;
    }
    
    AudioMetadata metadata;
    
    // Find LIST chunk with INFO
    size_t listOffset = 0;
    uint32_t listSize = 0;
    
    // Search for chunks
    offset = 12;
    while (offset <= dataSize && dataSize - offset >= 8) {
        ChunkHeader header;
        std::memcpy(header.id, data + offset, 4);
        header.size = readUInt32LE(data + offset + 4);
        const size_t chunkDataOffset = offset + 8;
        if (header.size > dataSize - chunkDataOffset) break;
        const size_t chunkEnd = chunkDataOffset + header.size;
        
        if (chunkIdEquals(header.id, "LIST")) {
            // Check if this is an INFO list
            const uint8_t* listData = data + chunkDataOffset;
            if (header.size >= 4 && chunkIdEquals(reinterpret_cast<const char*>(listData), "INFO")) {
                listOffset = chunkDataOffset;
                listSize = header.size;
            }
        } else if (chunkIdEquals(header.id, "bext")) {
            // Parse Broadcast Wave Format chunk
            if (header.size >= 602) {
                const uint8_t* bextData = data + chunkDataOffset;
                
                auto readStr = [](const uint8_t* src, size_t maxLen) {
                    size_t len = 0;
                    while (len < maxLen && src[len] != '\0') len++;
                    return std::string(reinterpret_cast<const char*>(src), len);
                };
                
                metadata.bwf.description = readStr(bextData, 256);
                metadata.bwf.originator = readStr(bextData + 256, 32);
                metadata.bwf.originatorReference = readStr(bextData + 288, 32);
                metadata.bwf.originationDate = readStr(bextData + 320, 10);
                metadata.bwf.originationTime = readStr(bextData + 330, 8);
                
                uint32_t timeRefLow = readUInt32LE(bextData + 338);
                uint32_t timeRefHigh = readUInt32LE(bextData + 342);
                metadata.bwf.timeReference = (static_cast<uint64_t>(timeRefHigh) << 32) | timeRefLow;
                
                metadata.bwf.version = bextData[346] | (bextData[347] << 8);
                metadata.bwf.umid.assign(
                    reinterpret_cast<const char*>(bextData + 348), 64);
                while (!metadata.bwf.umid.empty() &&
                       metadata.bwf.umid.back() == '\0') {
                    metadata.bwf.umid.pop_back();
                }
                
                metadata.bwf.hasData = true;
            }
        }
        
        const size_t padding = header.size & 1u;
        if (padding > dataSize - chunkEnd) break;
        offset = chunkEnd + padding;
    }
    
    if (listOffset > 0) {
        parseInfoListChunk(data, dataSize, listOffset, listSize, metadata);
    }
    
    // Return metadata even if empty (caller can check isEmpty())
    return metadata;
}

// ===================================================================
// Read from File
// ===================================================================
// ===================================================================
// Read from File
// ===================================================================

std::optional<AudioMetadata> RiffMetadataReader::readFromFile(const std::filesystem::path& filePath) {
    // Read file using portable I/O
    auto fileDataResult = io::readEntireFile(filePath);
    
    if (!fileDataResult) {
        return std::nullopt;
    }
    
    const auto& fileData = *fileDataResult;
    
    if (fileData.size() < 12) {
        return std::nullopt;
    }
    
    return readFromMemory(fileData.data(), fileData.size());
}

} // namespace metadata
} // namespace audio_io
