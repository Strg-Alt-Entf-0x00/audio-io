// audio_metadata.h - Unified audio metadata structure
// Part of audio-io-1.0.0
// Windows-native, C++20
//
// Supports:
// - ID3v2.3/2.4 tags (MP3)
// - RIFF INFO chunks (WAV)
// - Common metadata fields across all formats

#pragma once

#include "export.h"
#include <string>
#include <vector>
#include <cstdint>
#include <optional>

namespace audio_io {

struct AUDIO_IO_API BwfMetadata {
    std::string description;
    std::string originator;
    std::string originatorReference;
    std::string originationDate; // YYYY-MM-DD
    std::string originationTime; // HH:MM:SS
    uint64_t timeReference = 0;
    uint16_t version = 0;
    std::string umid; // 64 bytes
    
    bool hasData = false;
};

// Timestamped lyric entry (ID3v2 SYLT, LRC, or Enhanced-LRC)
struct AUDIO_IO_API SyncedLyricLine {
    int64_t timestampMs = 0;
    std::string text;
};

// Controls conflict safety when updating container metadata losslessly
struct AUDIO_IO_API MetadataWritePolicy {
    // If true and the destination file already contains non-empty lyrics while the
    // caller supplies different lyrics (or empty lyrics), return a conflict error
    // instead of silently overwriting user-maintained lyrics.
    bool protectExistingLyrics = true;

    // Explicit opt-in to overwrite existing lyrics when protectExistingLyrics is true.
    bool allowOverwriteLyrics = false;

    // Preserve unknown tags/frames/comments in the container.
    bool preserveUnknownTags = true;
};

// Unified metadata structure for all audio formats
struct AUDIO_IO_API AudioMetadata {
    // Common tags (supported across MP3, WAV, FLAC, Ogg Vorbis, Ogg Opus, M4A)
    std::string title;
    std::string artist;
    std::string album;
    std::string genre;
    std::string comment;
    std::string lyrics; // UTF-8 plaintext, LRC, or Enhanced-LRC
    std::vector<SyncedLyricLine> syncedLyrics;
    
    // Extended metadata
    int year;               // Recording year (0 = unknown)
    int trackNumber;        // Track number (0 = unknown)
    int durationMs;         // Duration in milliseconds (0 = unknown)
    
    // Cover art / album art
    std::vector<uint8_t> coverArtData;
    std::string coverArtMimeType;  // e.g., "image/jpeg", "image/png"
    
    // Broadcast Wave Format extension
    BwfMetadata bwf;

    // Live streaming / station info (e.g. ICY StreamTitle / StreamUrl)
    std::string streamUrl;
    
    // Constructor with defaults
    AudioMetadata() 
        : year(0)
        , trackNumber(0)
        , durationMs(0)
    {}
    
    // Check if metadata has any content
    bool isEmpty() const {
        return title.empty() && 
               artist.empty() && 
               album.empty() && 
               genre.empty() &&
               comment.empty() &&
               lyrics.empty() &&
               syncedLyrics.empty() &&
               year == 0 &&
               trackNumber == 0 &&
               coverArtData.empty() &&
               coverArtMimeType.empty() &&
               durationMs == 0 &&
               !bwf.hasData &&
               streamUrl.empty();
    }
};

// Parse standard LRC ("[mm:ss.xx] line") text into sorted SyncedLyricLine entries.
AUDIO_IO_API std::vector<SyncedLyricLine> parseLrcLyrics(const std::string& lrcText);

// Format SyncedLyricLine entries into standard LRC ("[mm:ss.xx] text\n").
AUDIO_IO_API std::string formatLrcLyrics(const std::vector<SyncedLyricLine>& lines);

} // namespace audio_io
