#include "metadata/flac_metadata_adapter.h"
#include <limits>
#include <new>
#include <stdexcept>

namespace audio_io::metadata {

Expected<flac::FlacMetadata, AudioError> toFlacMetadata(
    const AudioMetadata& metadata) try {
    if (metadata.bwf.hasData) {
        return makeUnexpected(AudioError{
            "FLAC does not support BWF metadata through the common metadata API",
            0
        });
    }

    flac::FlacMetadata result;
    result.title = metadata.title;
    result.artist = metadata.artist;
    result.album = metadata.album;
    result.genre = metadata.genre;
    result.comment = metadata.comment;
    result.lyrics = metadata.lyrics;
    result.year = metadata.year;
    result.trackNumber = metadata.trackNumber;
    result.durationMs = metadata.durationMs;
    result.coverArtData = metadata.coverArtData;
    result.coverArtMimeType = metadata.coverArtMimeType;
    return result;
} catch (const std::bad_alloc&) {
    return makeUnexpected(AudioError{"Insufficient memory while mapping FLAC metadata", 0});
} catch (const std::length_error&) {
    return makeUnexpected(AudioError{"FLAC metadata exceeds container limits", 0});
}

Expected<AudioMetadata, AudioError> fromFlacMetadata(
    const flac::FlacMetadata& metadata) try {
    AudioMetadata result;
    result.title = metadata.title;
    result.artist = metadata.artist;
    result.album = metadata.album;
    result.genre = metadata.genre;
    result.comment = metadata.comment;
    result.lyrics = metadata.lyrics;
    result.year = metadata.year;
    result.trackNumber = metadata.trackNumber;
    if (metadata.durationMs > 0
        && metadata.durationMs <= std::numeric_limits<int>::max()) {
        result.durationMs = static_cast<int>(metadata.durationMs);
    }
    result.coverArtData = metadata.coverArtData;
    result.coverArtMimeType = metadata.coverArtMimeType;
    return result;
} catch (const std::bad_alloc&) {
    return makeUnexpected(AudioError{"Insufficient memory while mapping FLAC metadata", 0});
} catch (const std::length_error&) {
    return makeUnexpected(AudioError{"FLAC metadata exceeds container limits", 0});
}

} // namespace audio_io::metadata
