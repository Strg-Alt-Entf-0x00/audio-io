// riff_info_writer.h - RIFF INFO Chunk Writer for WAV
// Part of audio-io-1.0.0
// Windows-native, C++20
//
// Inserts RIFF INFO and BWF metadata chunks before the WAV data chunk.
// INFO chunk fields used:
//   INAM = title
//   IART = artist
//   IPRD = album
//   IGNR = genre
//   ICMT = comment
//   ICRD = year (as string)
//   ITRK = track number (as string)

#pragma once

#include "audio_io/audio_metadata.h"
#include <cstdint>
#include <optional>
#include <vector>

namespace audio_io {
namespace metadata {

class RiffInfoWriter {
public:
    // Insert metadata before the audio data and update RIFF sizes.
    // Returns nullopt if the WAV chunk layout cannot be safely updated.
    static std::optional<std::vector<uint8_t>> insertMetadataChunks(
        const std::vector<uint8_t>& wav,
        const AudioMetadata& metadata
    );

private:
    // Write a single 4-byte fourCC + padded data subchunk
    static void writeInfoSubchunk(std::vector<uint8_t>& buf, const char id[4], const std::string& value);

    // Write the fixed BWF bext fields supported by BwfMetadata.
    static void writeBextChunk(std::vector<uint8_t>& buf, const BwfMetadata& metadata);

    // Write a little-endian uint32
    static void writeUint32LE(std::vector<uint8_t>& buf, uint32_t value);

    // Patch an existing little-endian uint32 in-place at a given byte offset
    static void patchUint32LE(std::vector<uint8_t>& buf, size_t offset, uint32_t value);
};

} // namespace metadata
} // namespace audio_io
