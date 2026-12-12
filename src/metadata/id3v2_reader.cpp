// id3v2_reader.cpp - ID3v2 Tag Reader Implementation
// Part of audio-io-1.0.0
// Cross-platform, C++20

#include "id3v2_reader.h"
#include "../io/file_reader.h"
#include <cstring>

namespace audio_io {
namespace metadata {

// ID3v2 constants
constexpr uint32_t ID3V2_HEADER_SIZE = 10;
constexpr uint32_t ID3V2_FRAME_HEADER_SIZE = 10;

// ===================================================================
// ID3v2Header Implementation
// ===================================================================

bool Id3v2Reader::Id3v2Header::isValid() const {
    return identifier[0] == 'I' && 
           identifier[1] == 'D' && 
           identifier[2] == '3' &&
           version[0] < 0xFF &&
           version[1] < 0xFF &&
           sizeBytes[0] < 0x80 &&
           sizeBytes[1] < 0x80 &&
           sizeBytes[2] < 0x80 &&
           sizeBytes[3] < 0x80;
}

uint32_t Id3v2Reader::Id3v2Header::getTagSize() const {
    return parseSynchsafeInt(sizeBytes, 4);
}

// ===================================================================
// FrameHeader Implementation
// ===================================================================

bool Id3v2Reader::FrameHeader::isValid() const {
    // Frame ID must be 4 alphanumeric characters (A-Z, 0-9)
    for (int i = 0; i < 4; ++i) {
        char c = frameId[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) {
            return false;
        }
    }
    return size > 0;
}

// ===================================================================
// Synchsafe Integer Parsing
// ===================================================================

uint32_t Id3v2Reader::parseSynchsafeInt(const uint8_t* bytes, int count) {
    uint32_t result = 0;
    for (int i = 0; i < count; ++i) {
        result = (result << 7) | (bytes[i] & 0x7F);
    }
    return result;
}

// ===================================================================
// Text Decoding
// ===================================================================

std::string Id3v2Reader::decodeText(const uint8_t* data, size_t size, TextEncoding encoding) {
    if (size == 0) return "";
    
    switch (encoding) {
        case TextEncoding::ISO_8859_1: {
            // Latin-1: direct conversion
            return std::string(reinterpret_cast<const char*>(data), size);
        }
        
        case TextEncoding::UTF8: {
            return std::string(reinterpret_cast<const char*>(data), size);
        }
        
        case TextEncoding::UTF16_BOM:
        case TextEncoding::UTF16_BE: {
            if (size < 2) return "";
            bool isBigEndian = (encoding == TextEncoding::UTF16_BE);
            if (encoding == TextEncoding::UTF16_BOM && size >= 2) {
                if (data[0] == 0xFE && data[1] == 0xFF) {
                    isBigEndian = true;
                    data += 2;
                    size -= 2;
                } else if (data[0] == 0xFF && data[1] == 0xFE) {
                    isBigEndian = false;
                    data += 2;
                    size -= 2;
                }
            }

            std::string result;
            result.reserve(size);
            const auto appendUtf8 = [&result](uint32_t codePoint) {
                if (codePoint <= 0x7F) {
                    result.push_back(static_cast<char>(codePoint));
                } else if (codePoint <= 0x7FF) {
                    result.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
                    result.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
                } else if (codePoint <= 0xFFFF) {
                    result.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
                    result.push_back(static_cast<char>(
                        0x80 | ((codePoint >> 6) & 0x3F)));
                    result.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
                } else {
                    result.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
                    result.push_back(static_cast<char>(
                        0x80 | ((codePoint >> 12) & 0x3F)));
                    result.push_back(static_cast<char>(
                        0x80 | ((codePoint >> 6) & 0x3F)));
                    result.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
                }
            };

            for (size_t i = 0; i + 1 < size; i += 2) {
                uint32_t codePoint;
                if (isBigEndian) {
                    codePoint = (static_cast<uint32_t>(data[i]) << 8) |
                                data[i + 1];
                } else {
                    codePoint = (static_cast<uint32_t>(data[i + 1]) << 8) |
                                data[i];
                }
                if (codePoint == 0) break;

                if (codePoint >= 0xD800 && codePoint <= 0xDBFF) {
                    if (i + 3 < size) {
                        uint32_t lowSurrogate;
                        if (isBigEndian) {
                            lowSurrogate =
                                (static_cast<uint32_t>(data[i + 2]) << 8) |
                                data[i + 3];
                        } else {
                            lowSurrogate =
                                (static_cast<uint32_t>(data[i + 3]) << 8) |
                                data[i + 2];
                        }
                        if (lowSurrogate >= 0xDC00 && lowSurrogate <= 0xDFFF) {
                            codePoint = 0x10000 +
                                ((codePoint - 0xD800) << 10) +
                                (lowSurrogate - 0xDC00);
                            i += 2;
                        } else {
                            codePoint = 0xFFFD;
                        }
                    } else {
                        codePoint = 0xFFFD;
                    }
                } else if (codePoint >= 0xDC00 && codePoint <= 0xDFFF) {
                    codePoint = 0xFFFD;
                }
                appendUtf8(codePoint);
            }
            return result;
        }
    }
    
    return "";
}

// ===================================================================
// Frame Parsing
// ===================================================================

std::string Id3v2Reader::parseTextFrame(const uint8_t* frameData, uint32_t frameSize) {
    if (frameSize < 1) return "";
    
    TextEncoding encoding = static_cast<TextEncoding>(frameData[0]);
    const uint8_t* textData = frameData + 1;
    uint32_t textSize = frameSize - 1;
    
    std::string result = decodeText(textData, textSize, encoding);
    
    // Remove trailing nulls
    while (!result.empty() && result.back() == '\0') {
        result.pop_back();
    }
    
    return result;
}

std::string Id3v2Reader::parseCommentFrame(
    const uint8_t* frameData, uint32_t frameSize) {
    if (frameSize < 4) return "";

    const TextEncoding encoding = static_cast<TextEncoding>(frameData[0]);
    const uint8_t* textData = frameData + 4;
    const size_t remainingSize = frameSize - 4;
    size_t descriptionSize = 0;

    if (encoding == TextEncoding::UTF16_BOM ||
        encoding == TextEncoding::UTF16_BE) {
        while (descriptionSize + 1 < remainingSize &&
               (textData[descriptionSize] != 0 ||
                textData[descriptionSize + 1] != 0)) {
            descriptionSize += 2;
        }
        if (descriptionSize + 1 >= remainingSize) return "";
        descriptionSize += 2;
    } else if (encoding == TextEncoding::ISO_8859_1 ||
               encoding == TextEncoding::UTF8) {
        while (descriptionSize < remainingSize &&
               textData[descriptionSize] != 0) {
            ++descriptionSize;
        }
        if (descriptionSize == remainingSize) return "";
        ++descriptionSize;
    } else {
        return "";
    }

    std::string result = decodeText(
        textData + descriptionSize, remainingSize - descriptionSize, encoding);
    while (!result.empty() && result.back() == '\0') {
        result.pop_back();
    }
    return result;
}

bool Id3v2Reader::parseCoverArtFrame(const uint8_t* frameData, uint32_t frameSize, 
                                     std::vector<uint8_t>& imageData, std::string& mimeType) {
    if (frameSize < 1) return false;
    
    const uint8_t* ptr = frameData;
    uint32_t remaining = frameSize;
    
    // Read text encoding
    TextEncoding encoding = static_cast<TextEncoding>(*ptr++);
    remaining--;
    
    // Read MIME type (null-terminated)
    std::string mime;
    while (remaining > 0 && *ptr != 0) {
        mime += static_cast<char>(*ptr++);
        remaining--;
    }
    if (remaining > 0) { ptr++; remaining--; } // Skip null terminator
    
    mimeType = mime;
    
    // Read picture type (1 byte)
    if (remaining < 1) return false;
    ptr++; // Skip picture type
    remaining--;
    
    // Read description (null-terminated, encoding-aware)
    while (remaining > 0) {
        if (encoding == TextEncoding::UTF16_BOM || encoding == TextEncoding::UTF16_BE) {
            // UTF-16: look for double null
            if (remaining >= 2 && ptr[0] == 0 && ptr[1] == 0) {
                ptr += 2;
                remaining -= 2;
                break;
            }
            ptr++;
            remaining--;
        } else {
            // 8-bit encoding: look for single null
            if (*ptr == 0) {
                ptr++;
                remaining--;
                break;
            }
            ptr++;
            remaining--;
        }
    }
    
    // Remaining data is image
    if (remaining > 0) {
        imageData.assign(ptr, ptr + remaining);
        return true;
    }
    
    return false;
}

// ===================================================================
// Read from Memory
// ===================================================================

std::optional<AudioMetadata> Id3v2Reader::readFromMemory(const uint8_t* data, size_t dataSize) {
    if (dataSize < ID3V2_HEADER_SIZE) {
        return std::nullopt;
    }
    
    // Parse ID3v2 header
    Id3v2Header header;
    std::memcpy(&header, data, ID3V2_HEADER_SIZE);
    
    if (!header.isValid()) {
        return std::nullopt;
    }
    
    uint32_t tagSize = header.getTagSize();
    int majorVersion = header.getMajorVersion();
    
    // Only support v2.3 and v2.4
    if (majorVersion != 3 && majorVersion != 4) {
        return std::nullopt;
    }
    
    if (dataSize < ID3V2_HEADER_SIZE + tagSize) {
        return std::nullopt;
    }
    
    AudioMetadata metadata;
    
    // Parse frames
    const uint8_t* framePtr = data + ID3V2_HEADER_SIZE;
    const uint8_t* tagEnd = framePtr + tagSize;
    
    while (framePtr + ID3V2_FRAME_HEADER_SIZE <= tagEnd) {
        FrameHeader frameHeader;
        std::memcpy(frameHeader.frameId, framePtr, 4);
        frameHeader.frameId[4] = '\0';
        
        if (majorVersion == 4) {
            frameHeader.size = parseSynchsafeInt(framePtr + 4, 4);
        } else {
            // v2.3 uses normal integer
            frameHeader.size = (framePtr[4] << 24) | (framePtr[5] << 16) | 
                              (framePtr[6] << 8) | framePtr[7];
        }
        
        frameHeader.flags = (framePtr[8] << 8) | framePtr[9];
        
        if (!frameHeader.isValid() || frameHeader.size == 0) {
            break; // Padding or end of frames
        }
        
        const uint8_t* frameData = framePtr + ID3V2_FRAME_HEADER_SIZE;
        
        if (frameData + frameHeader.size > tagEnd) {
            break; // Invalid frame size
        }
        
        // Parse known frames
        std::string frameId(frameHeader.frameId);
        
        if (frameId == "TIT2") {
            metadata.title = parseTextFrame(frameData, frameHeader.size);
        } else if (frameId == "TPE1") {
            metadata.artist = parseTextFrame(frameData, frameHeader.size);
        } else if (frameId == "TALB") {
            metadata.album = parseTextFrame(frameData, frameHeader.size);
        } else if (frameId == "TCON") {
            metadata.genre = parseTextFrame(frameData, frameHeader.size);
        } else if (frameId == "COMM") {
            metadata.comment = parseCommentFrame(frameData, frameHeader.size);
        } else if (frameId == "USLT" && frameHeader.size >= 4) {
            const auto encoding = static_cast<TextEncoding>(frameData[0]);
            if (frameData[0] <= 3) {
                const size_t terminatorSize = (encoding == TextEncoding::UTF16_BOM ||
                    encoding == TextEncoding::UTF16_BE) ? 2 : 1;
                size_t descriptorStart = 4; // encoding + three-byte language
                size_t textStart = descriptorStart;
                while (textStart + terminatorSize <= frameHeader.size) {
                    const bool terminator = terminatorSize == 1
                        ? frameData[textStart] == 0
                        : frameData[textStart] == 0 && frameData[textStart + 1] == 0;
                    if (terminator) break;
                    textStart += terminatorSize == 1 ? 1 : 2;
                }
                if (textStart + terminatorSize <= frameHeader.size) {
                    textStart += terminatorSize;
                    metadata.lyrics = decodeText(frameData + textStart,
                        frameHeader.size - static_cast<uint32_t>(textStart), encoding);
                    if (metadata.syncedLyrics.empty()) {
                        auto parsedLrc = parseLrcLyrics(metadata.lyrics);
                        if (!parsedLrc.empty()) {
                            metadata.syncedLyrics = std::move(parsedLrc);
                        }
                    }
                }
            }
        } else if (frameId == "SYLT" && frameHeader.size >= 6) {
            const uint8_t encByte = frameData[0];
            const uint8_t tsFormat = frameData[4]; // 1 = MPEG frames, 2 = milliseconds
            if (encByte <= 3 && tsFormat == 2) {
                const auto encoding = static_cast<TextEncoding>(encByte);
                const size_t terminatorSize = (encoding == TextEncoding::UTF16_BOM ||
                    encoding == TextEncoding::UTF16_BE) ? 2 : 1;
                size_t pos = 6; // encoding(1) + lang(3) + tsFormat(1) + contentType(1)
                // Skip null-terminated content descriptor
                while (pos + terminatorSize <= frameHeader.size) {
                    const bool term = terminatorSize == 1
                        ? frameData[pos] == 0
                        : (frameData[pos] == 0 && frameData[pos + 1] == 0);
                    pos += terminatorSize;
                    if (term) break;
                }
                std::vector<SyncedLyricLine> lines;
                while (pos + terminatorSize + 4 <= frameHeader.size) {
                    const size_t textBegin = pos;
                    bool foundTerm = false;
                    while (pos + terminatorSize <= frameHeader.size) {
                        const bool term = terminatorSize == 1
                            ? frameData[pos] == 0
                            : (frameData[pos] == 0 && frameData[pos + 1] == 0);
                        if (term) {
                            foundTerm = true;
                            break;
                        }
                        pos += terminatorSize;
                    }
                    if (!foundTerm || pos + terminatorSize + 4 > frameHeader.size) break;
                    std::string lineText = decodeText(
                        frameData + textBegin, pos - textBegin, encoding);
                    pos += terminatorSize;
                    const uint32_t tsMs =
                        (static_cast<uint32_t>(frameData[pos]) << 24) |
                        (static_cast<uint32_t>(frameData[pos + 1]) << 16) |
                        (static_cast<uint32_t>(frameData[pos + 2]) << 8) |
                        static_cast<uint32_t>(frameData[pos + 3]);
                    pos += 4;
                    lines.push_back(SyncedLyricLine{tsMs, std::move(lineText)});
                }
                if (!lines.empty()) {
                    metadata.syncedLyrics = std::move(lines);
                }
            }
        } else if (frameId == "TLEN") {
            std::string durationStr = parseTextFrame(frameData, frameHeader.size);
            if (!durationStr.empty()) {
                char* endPtr = nullptr;
                long durVal = std::strtol(durationStr.c_str(), &endPtr, 10);
                if (endPtr != durationStr.c_str() && durVal > 0) {
                    metadata.durationMs = static_cast<int>(durVal);
                }
            }
        } else if (frameId == "TYER" || frameId == "TDRC") {
            // TYER (v2.3) or TDRC (v2.4) = recording year
            std::string yearStr = parseTextFrame(frameData, frameHeader.size);
            if (yearStr.size() >= 4) {
                std::string yearSub = yearStr.substr(0, 4);
                char* endPtr = nullptr;
                long yearVal = std::strtol(yearSub.c_str(), &endPtr, 10);
                if (endPtr != yearSub.c_str() && yearVal > 0) {
                    metadata.year = static_cast<int>(yearVal);
                }
            }
        } else if (frameId == "TRCK") {
            std::string trackStr = parseTextFrame(frameData, frameHeader.size);
            if (!trackStr.empty()) {
                size_t slashPos = trackStr.find('/');
                std::string trackSub = (slashPos != std::string::npos) ? trackStr.substr(0, slashPos) : trackStr;
                char* endPtr = nullptr;
                long trackVal = std::strtol(trackSub.c_str(), &endPtr, 10);
                if (endPtr != trackSub.c_str() && trackVal > 0) {
                    metadata.trackNumber = static_cast<int>(trackVal);
                }
            }
        } else if (frameId == "APIC") {
            parseCoverArtFrame(frameData, frameHeader.size, 
                             metadata.coverArtData, metadata.coverArtMimeType);
        }
        
        framePtr = frameData + frameHeader.size;
    }
    
    return metadata;
}

// ===================================================================
// Read from File
// ===================================================================

std::optional<AudioMetadata> Id3v2Reader::readFromFile(const std::filesystem::path& filePath) {
    // Read file using portable I/O
    auto fileDataResult = io::readEntireFile(filePath);
    
    if (!fileDataResult) {
        return std::nullopt;
    }
    
    const auto& fileData = *fileDataResult;
    return readFromMemory(fileData.data(), fileData.size());
}

} // namespace metadata
} // namespace audio_io
