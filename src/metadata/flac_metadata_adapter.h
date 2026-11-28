#pragma once

#include "audio_io/audio_metadata.h"
#include "audio_io/flac.h"
#include "audio_io/expected.h"
#include "audio_io/audio_reader.h"

namespace audio_io::metadata {

Expected<flac::FlacMetadata, AudioError> toFlacMetadata(const AudioMetadata& metadata);

Expected<AudioMetadata, AudioError> fromFlacMetadata(
    const flac::FlacMetadata& metadata);

} // namespace audio_io::metadata
