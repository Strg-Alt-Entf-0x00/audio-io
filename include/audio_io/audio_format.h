// audio_format.h - Audio format definitions
// Part of audio-io-1.0.0
// Windows-native, C++20

#pragma once

#include <cstdint>

namespace audio_io {

// Audio sample format types
enum class SampleFormat {
    Unknown,
    Int8,           // 8-bit signed integer
    Int16,          // 16-bit signed integer
    Int24,          // 24-bit signed integer (packed)
    Int32,          // 32-bit signed integer
    Float32,        // 32-bit IEEE float
    Float64         // 64-bit IEEE float (double)
};

// Audio container format types (decoupled from CodecId)
enum class ContainerFormat {
    Unknown,
    Raw,            // Elementary bitstream (e.g. raw MP3 frames)
    Wave,           // RIFF WAVE
    Rf64,           // RF64 (>4 GB WAVE)
    FlacNative,     // Native fLaC framing
    Ogg,            // RFC 3533 Ogg container (FLAC, Vorbis, Opus, chained)
    Mp4,            // ISO Base Media File Format (MP4 / M4A / fMP4)
    Adts            // MPEG-2/4 ADTS framing (AAC / HE-AAC)
};

// Audio codec identifiers (decoupled from ContainerFormat)
enum class CodecId {
    Unknown,
    Pcm,            // Uncompressed integer or IEEE float PCM
    Mp3,            // MPEG-1/2/2.5 Layer III
    Flac,           // Free Lossless Audio Codec (RFC 9639)
    Vorbis,         // Xiph Vorbis I
    Opus,           // IETF Opus (RFC 6716)
    Aac,            // MPEG-2/4 AAC-LC / HE-AAC (via optional platform backend)
    Alac,           // Apple Lossless Audio Codec
    Wma             // Windows Media Audio (via optional platform backend)
};

// Audio file format types (high-level convenience classification)
enum class FileFormat {
    Unknown,
    Wave,           // WAV/WAVE (RIFF / RF64)
    Mp3,            // MPEG-1/2/2.5 Layer III
    Flac,           // FLAC codec, in native FLAC or Ogg-FLAC container
    OggVorbis,      // Ogg Vorbis (.ogg / .oga)
    OggOpus,        // Ogg Opus (.opus / .ogg)
    M4a,            // ISO-BMFF MP4/M4A container (AAC / ALAC / FLAC / Opus)
    AacAdts         // Raw ADTS-framed AAC / HE-AAC (.aac / live radio)
};

// Complete audio format description
struct AudioFormat {
    int sampleRateHz = 0;                       // Sample rate in Hz (e.g., 44100, 48000)
    int channelCount = 0;                       // Number of channels (1=mono, 2=stereo, etc.)
    SampleFormat sampleFormat = SampleFormat::Unknown;  // Sample data type
    FileFormat fileFormat = FileFormat::Unknown;        // Source file format
    
    // WAV / FLAC specific
    int bitDepth = 0;                           // Bits per sample (8, 16, 24, 32)
    
    // Compressed stream properties
    int bitrateKbps = 0;                        // Bitrate in kbps (e.g., 320)
    bool isVbr = false;                         // Variable bitrate?
    
    // Duration (-1 or 0 if unknown, e.g. live radio stream)
    int64_t totalSampleFrames = 0;              // Total frames (one frame = one sample per channel)

    // Multi-channel speaker layout bitmask (WAVE_FORMAT_EXTENSIBLE dwChannelMask, 0 = unspecified)
    uint32_t channelMask = 0;

    // Decoupled container and codec metadata
    ContainerFormat containerFormat = ContainerFormat::Unknown;
    CodecId codecId = CodecId::Unknown;
    
    // Calculated properties
    double durationSeconds() const {
        return (sampleRateHz > 0 && totalSampleFrames > 0)
            ? static_cast<double>(totalSampleFrames) / sampleRateHz 
            : 0.0;
    }
    
    int bytesPerSampleFrame() const {
        int bytesPerSample = 0;
        switch (sampleFormat) {
            case SampleFormat::Int8:    bytesPerSample = 1; break;
            case SampleFormat::Int16:   bytesPerSample = 2; break;
            case SampleFormat::Int24:   bytesPerSample = 3; break;
            case SampleFormat::Int32:   bytesPerSample = 4; break;
            case SampleFormat::Float32: bytesPerSample = 4; break;
            case SampleFormat::Float64: bytesPerSample = 8; break;
            default: return 0;
        }
        return bytesPerSample * channelCount;
    }
};

} // namespace audio_io
