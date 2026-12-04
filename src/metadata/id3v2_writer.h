// id3v2_writer.h - ID3v2.3 Tag Writer
// Part of audio-io-1.0.0
// Cross-platform, C++20
//
// Writes ID3v2.3 tags and prepends them to a raw MP3 byte stream.
// Text values are UTF-8 at the API boundary and UTF-16 with BOM in ID3v2.3.
// Supported frames: TIT2, TPE1, TALB, TCON, TYER, TRCK, TLEN, COMM, and APIC.

#pragma once

#include "audio_io/audio_metadata.h"
#include "audio_io/expected.h"

#include <cstdint>
#include <string>
#include <vector>

namespace audio_io {
namespace metadata {

class Id3v2Writer {
public:
    // Prepend a standards-encoded ID3v2.3 tag to a raw MP3 byte stream.
    // Returns the complete .mp3 file bytes (ID3 header + original MP3 data).
    // If metadata.isEmpty(), the original mp3 bytes are returned unchanged.
    static Expected<std::vector<uint8_t>, std::string> prependTag(
        const std::vector<uint8_t>& mp3,
        const AudioMetadata& metadata
    );

private:
    static void writeTextFrame(
        std::vector<uint8_t>& buf, const char id[4],
        const std::vector<uint8_t>& utf16Text);

    static void writeCommentFrame(
        std::vector<uint8_t>& buf,
        const std::vector<uint8_t>& utf16Comment);

    static void writeApicFrame(
        std::vector<uint8_t>& buf,
        const std::string& mimeType,
        const std::vector<uint8_t>& imageData);

    // Encode a 32-bit size as a 4-byte synchsafe integer (ID3v2 spec)
    static void writeSynchsafeInt(std::vector<uint8_t>& buf, uint32_t value);

    // Write a big-endian uint32
    static void writeUint32BE(std::vector<uint8_t>& buf, uint32_t value);
};

} // namespace metadata
} // namespace audio_io
