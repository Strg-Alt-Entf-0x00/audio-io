// id3v2_writer.cpp - ID3v2.3 Tag Writer Implementation
// Part of audio-io-1.0.0

#include "id3v2_writer.h"

#include <limits>

namespace audio_io {
namespace metadata {

namespace {

constexpr size_t kMaxId3TagSize = 0x0FFFFFFF;

Expected<std::vector<uint8_t>, std::string> encodeUtf8AsUtf16Le(
    const std::string& value) {
    if (value.size() > (kMaxId3TagSize - 18) / 2) {
        return makeUnexpected(std::string("ID3v2 tag exceeds the supported size"));
    }

    std::vector<uint8_t> encoded;
    encoded.reserve(2 + value.size() * 2);
    encoded.push_back(0xFF);
    encoded.push_back(0xFE);

    const auto appendCodeUnit = [&encoded](uint16_t codeUnit) {
        encoded.push_back(static_cast<uint8_t>(codeUnit & 0xFF));
        encoded.push_back(static_cast<uint8_t>(codeUnit >> 8));
    };

    size_t index = 0;
    while (index < value.size()) {
        const uint8_t first = static_cast<uint8_t>(value[index]);
        uint32_t codePoint = 0;
        size_t continuationCount = 0;

        if (first <= 0x7F) {
            codePoint = first;
        } else if (first >= 0xC2 && first <= 0xDF) {
            codePoint = first & 0x1F;
            continuationCount = 1;
        } else if (first >= 0xE0 && first <= 0xEF) {
            codePoint = first & 0x0F;
            continuationCount = 2;
        } else if (first >= 0xF0 && first <= 0xF4) {
            codePoint = first & 0x07;
            continuationCount = 3;
        } else {
            return makeUnexpected(std::string("MP3 metadata is not valid UTF-8"));
        }

        if (continuationCount > value.size() - index - 1) {
            return makeUnexpected(std::string("MP3 metadata is not valid UTF-8"));
        }
        for (size_t offset = 1; offset <= continuationCount; ++offset) {
            const uint8_t continuation =
                static_cast<uint8_t>(value[index + offset]);
            if ((continuation & 0xC0) != 0x80) {
                return makeUnexpected(std::string("MP3 metadata is not valid UTF-8"));
            }
            if (offset == 1 &&
                ((first == 0xE0 && continuation < 0xA0) ||
                 (first == 0xED && continuation >= 0xA0) ||
                 (first == 0xF0 && continuation < 0x90) ||
                 (first == 0xF4 && continuation >= 0x90))) {
                return makeUnexpected(std::string("MP3 metadata is not valid UTF-8"));
            }
            codePoint = (codePoint << 6) | (continuation & 0x3F);
        }
        index += continuationCount + 1;

        if (codePoint == 0) {
            return makeUnexpected(std::string(
                "MP3 metadata must not contain embedded null characters"));
        }

        if (codePoint <= 0xFFFF) {
            appendCodeUnit(static_cast<uint16_t>(codePoint));
        } else {
            codePoint -= 0x10000;
            appendCodeUnit(static_cast<uint16_t>(0xD800 + (codePoint >> 10)));
            appendCodeUnit(static_cast<uint16_t>(0xDC00 + (codePoint & 0x3FF)));
        }
    }

    return encoded;
}

} // namespace

// ============================================================================
// Private helpers
// ============================================================================

void Id3v2Writer::writeUint32BE(std::vector<uint8_t>& buf, uint32_t value) {
    buf.push_back(static_cast<uint8_t>((value >> 24) & 0xFF));
    buf.push_back(static_cast<uint8_t>((value >> 16) & 0xFF));
    buf.push_back(static_cast<uint8_t>((value >> 8)  & 0xFF));
    buf.push_back(static_cast<uint8_t>(value & 0xFF));
}

void Id3v2Writer::writeSynchsafeInt(std::vector<uint8_t>& buf, uint32_t value) {
    // Synchsafe: each byte stores 7 bits, MSB is always 0
    buf.push_back(static_cast<uint8_t>((value >> 21) & 0x7F));
    buf.push_back(static_cast<uint8_t>((value >> 14) & 0x7F));
    buf.push_back(static_cast<uint8_t>((value >> 7)  & 0x7F));
    buf.push_back(static_cast<uint8_t>(value & 0x7F));
}

void Id3v2Writer::writeTextFrame(
    std::vector<uint8_t>& buf, const char id[4],
    const std::vector<uint8_t>& utf16Text) {
    const uint32_t contentSize =
        1 + static_cast<uint32_t>(utf16Text.size());

    // Frame ID (4 bytes)
    buf.push_back(static_cast<uint8_t>(id[0]));
    buf.push_back(static_cast<uint8_t>(id[1]));
    buf.push_back(static_cast<uint8_t>(id[2]));
    buf.push_back(static_cast<uint8_t>(id[3]));
    // Frame size (4 bytes, big-endian, NOT synchsafe for v2.3)
    writeUint32BE(buf, contentSize);
    // Frame flags (2 bytes, all zero)
    buf.push_back(0x00);
    buf.push_back(0x00);
    buf.push_back(0x01);
    buf.insert(buf.end(), utf16Text.begin(), utf16Text.end());
}

void Id3v2Writer::writeCommentFrame(
    std::vector<uint8_t>& buf,
    const std::vector<uint8_t>& utf16Comment) {
    const uint32_t contentSize =
        1 + 3 + 2 + 2 + static_cast<uint32_t>(utf16Comment.size());

    buf.push_back('C'); buf.push_back('O'); buf.push_back('M'); buf.push_back('M');
    writeUint32BE(buf, contentSize);
    buf.push_back(0x00); buf.push_back(0x00);
    buf.push_back(0x01);
    buf.push_back('e'); buf.push_back('n'); buf.push_back('g');
    buf.push_back(0xFF); buf.push_back(0xFE);
    buf.push_back(0x00); buf.push_back(0x00);
    buf.insert(buf.end(), utf16Comment.begin(), utf16Comment.end());
}

void Id3v2Writer::writeApicFrame(
    std::vector<uint8_t>& buf,
    const std::string& mimeType,
    const std::vector<uint8_t>& imageData) {
    // Payload: encoding(1) + mime + NUL(1) + pictureType(1=Front Cover) + desc NUL(1) + imageData
    const uint32_t contentSize = static_cast<uint32_t>(
        1 + mimeType.size() + 1 + 1 + 1 + imageData.size());

    buf.push_back('A'); buf.push_back('P'); buf.push_back('I'); buf.push_back('C');
    writeUint32BE(buf, contentSize);
    buf.push_back(0x00); buf.push_back(0x00);  // Flags
    buf.push_back(0x00);                        // ISO-8859-1 encoding
    buf.insert(buf.end(), mimeType.begin(), mimeType.end());
    buf.push_back(0x00);                        // MIME NUL terminator
    buf.push_back(0x03);                        // Picture type: Cover (front)
    buf.push_back(0x00);                        // Empty description NUL terminator
    buf.insert(buf.end(), imageData.begin(), imageData.end());
}

// ============================================================================
// Public API
// ============================================================================

Expected<std::vector<uint8_t>, std::string> Id3v2Writer::prependTag(
    const std::vector<uint8_t>& mp3,
    const AudioMetadata& metadata)
{
    if (metadata.isEmpty()) return mp3;

    if (metadata.bwf.hasData) {
        return makeUnexpected(std::string(
            "MP3 ID3v2 encoding does not support BWF metadata"));
    }
    if (metadata.coverArtData.empty() && !metadata.coverArtMimeType.empty()) {
        return makeUnexpected(std::string(
            "MP3 ID3v2 cover art MIME type requires non-empty image data"));
    }

    constexpr size_t maxTagSize = kMaxId3TagSize;
    size_t tagPayloadSize = 0;
    const auto accountFrame = [&tagPayloadSize](size_t valueSize,
                                                 size_t overhead) {
        if (valueSize > maxTagSize - overhead) return false;
        const size_t frameSize = valueSize + overhead;
        if (tagPayloadSize > maxTagSize - frameSize) return false;
        tagPayloadSize += frameSize;
        return true;
    };

    const auto isWithinInputLimit = [](const std::string& value) {
        return value.size() <= (kMaxId3TagSize - 18) / 2;
    };
    if (!isWithinInputLimit(metadata.title) ||
        !isWithinInputLimit(metadata.artist) ||
        !isWithinInputLimit(metadata.album) ||
        !isWithinInputLimit(metadata.genre) ||
        !isWithinInputLimit(metadata.comment)) {
        return makeUnexpected(std::string("ID3v2 tag exceeds the supported size"));
    }

    // Build all frames into a buffer
    std::vector<uint8_t> frames;
    std::string encodingError;
    const auto appendTextFrame = [&](const char id[4],
                                     const std::string& value) {
        if (value.empty()) return true;
        auto encoded = encodeUtf8AsUtf16Le(value);
        if (!encoded) {
            encodingError = encoded.error();
            return false;
        }
        if (!accountFrame(encoded->size(), 11)) {
            encodingError = "ID3v2 tag exceeds the supported size";
            return false;
        }
        writeTextFrame(frames, id, *encoded);
        return true;
    };
    if (!appendTextFrame("TIT2", metadata.title) ||
        !appendTextFrame("TPE1", metadata.artist) ||
        !appendTextFrame("TALB", metadata.album) ||
        !appendTextFrame("TCON", metadata.genre)) {
        return makeUnexpected(encodingError);
    }

    if (!metadata.comment.empty()) {
        auto encoded = encodeUtf8AsUtf16Le(metadata.comment);
        if (!encoded) return makeUnexpected(encoded.error());
        if (!accountFrame(encoded->size(), 18)) {
            return makeUnexpected(std::string(
                "ID3v2 tag exceeds the supported size"));
        }
        writeCommentFrame(frames, *encoded);
    }

    if (!metadata.lyrics.empty()) {
        auto encoded = encodeUtf8AsUtf16Le(metadata.lyrics);
        if (!encoded) return makeUnexpected(encoded.error());
        constexpr size_t overhead = 18;
        if (!accountFrame(encoded->size(), overhead)) {
            return makeUnexpected(std::string("ID3v2 tag exceeds the supported size"));
        }
        const uint32_t contentSize = static_cast<uint32_t>(overhead - 10 + encoded->size());
        frames.insert(frames.end(), {'U','S','L','T'});
        writeUint32BE(frames, contentSize);
        frames.insert(frames.end(), {0, 0, 1, 'u', 'n', 'd', 0xFF, 0xFE, 0, 0});
        frames.insert(frames.end(), encoded->begin(), encoded->end());
    }

    if (!metadata.syncedLyrics.empty()) {
        std::vector<uint8_t> syltPayload;
        // encoding(1=UTF16 BOM), lang("und"), tsFormat(2=ms), contentType(1=lyrics), empty UTF16LE descriptor
        syltPayload.insert(syltPayload.end(), {1, 'u', 'n', 'd', 2, 1, 0xFF, 0xFE, 0x00, 0x00});
        for (const auto& line : metadata.syncedLyrics) {
            if (line.timestampMs < 0 ||
                line.timestampMs > std::numeric_limits<uint32_t>::max()) {
                return makeUnexpected(std::string(
                    "ID3v2 synchronized lyric timestamp is out of range"));
            }
            auto encoded = encodeUtf8AsUtf16Le(line.text);
            if (!encoded) return makeUnexpected(encoded.error());
            syltPayload.insert(syltPayload.end(), encoded->begin(), encoded->end());
            syltPayload.push_back(0x00);
            syltPayload.push_back(0x00);
            writeUint32BE(syltPayload, static_cast<uint32_t>(line.timestampMs));
        }
        if (!accountFrame(syltPayload.size(), 10)) {
            return makeUnexpected(std::string("ID3v2 tag exceeds the supported size"));
        }
        frames.insert(frames.end(), {'S','Y','L','T'});
        writeUint32BE(frames, static_cast<uint32_t>(syltPayload.size()));
        frames.push_back(0x00);
        frames.push_back(0x00);
        frames.insert(frames.end(), syltPayload.begin(), syltPayload.end());
    }

    if (metadata.year > 0) {
        if (!appendTextFrame("TYER", std::to_string(metadata.year))) {
            return makeUnexpected(encodingError);
        }
    }
    if (metadata.trackNumber > 0) {
        if (!appendTextFrame("TRCK", std::to_string(metadata.trackNumber))) {
            return makeUnexpected(encodingError);
        }
    }
    if (metadata.durationMs > 0) {
        if (!appendTextFrame("TLEN", std::to_string(metadata.durationMs))) {
            return makeUnexpected(encodingError);
        }
    }

    if (!metadata.coverArtData.empty()) {
        const std::string mimeType = metadata.coverArtMimeType.empty()
            ? std::string("image/jpeg")
            : metadata.coverArtMimeType;
        for (unsigned char ch : mimeType) {
            if (ch < 0x20 || ch > 0x7E) {
                return makeUnexpected(std::string(
                    "MP3 cover art MIME type must be printable ASCII"));
            }
        }
        if (mimeType.size() > maxTagSize - 14 ||
            !accountFrame(metadata.coverArtData.size(), 14 + mimeType.size())) {
            return makeUnexpected(std::string(
                "ID3v2 tag with cover art exceeds the supported size"));
        }
        writeApicFrame(frames, mimeType, metadata.coverArtData);
    }

    if (frames.empty()) return mp3;

    // Build the ID3v2.3 header (10 bytes)
    if (frames.size() != tagPayloadSize) {
        return makeUnexpected(std::string("ID3v2 tag size calculation mismatch"));
    }

    std::vector<uint8_t> result;
    const size_t headerAndTagSize = 10 + tagPayloadSize;
    if (mp3.size() > result.max_size() - headerAndTagSize) {
        return makeUnexpected(std::string("MP3 file with ID3v2 tag exceeds the supported size"));
    }
    result.reserve(headerAndTagSize + mp3.size());

    // ID3 identifier
    result.push_back('I'); result.push_back('D'); result.push_back('3');
    // Version: 2.3.0
    result.push_back(0x03); result.push_back(0x00);
    // Flags: none
    result.push_back(0x00);
    // Tag size as synchsafe integer
    writeSynchsafeInt(result, static_cast<uint32_t>(tagPayloadSize));

    // Append frames
    result.insert(result.end(), frames.begin(), frames.end());
    // Append original MP3 stream
    result.insert(result.end(), mp3.begin(), mp3.end());

    return result;
}

} // namespace metadata
} // namespace audio_io
