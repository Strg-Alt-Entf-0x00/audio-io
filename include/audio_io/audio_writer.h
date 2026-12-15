// audio_writer.h - Audio file writing and encoding API
// Part of audio-io-1.0.0
// Cross-platform, C++20

#pragma once

#include "audio_format.h"
#include "audio_metadata.h"
#include "audio_reader.h"
#include "flac.h"
#include "vorbis.h"
#include "expected.h"
#include "export.h"
#include <vector>
#include <cstdint>
#include <filesystem>

namespace audio_io {

// Rewrites container metadata while copying encoded audio frames unchanged.
// Supports MP3 (ID3v2), native FLAC, WAV (RIFF INFO), and Ogg-Vorbis / Ogg-Opus.
AUDIO_IO_API Expected<bool, AudioError> updateMetadataLossless(
    const std::filesystem::path& filePath,
    const AudioMetadata& metadata);

// Policy-controlled lossless metadata rewrite (supports lyrics conflict protection).
AUDIO_IO_API Expected<bool, AudioError> updateMetadataLossless(
    const std::filesystem::path& filePath,
    const AudioMetadata& metadata,
    const MetadataWritePolicy& policy);

enum class Mp3RateMode : uint8_t {
    ConstantBitrate = 0,
    VariableBitrate = 1,
    AverageBitrate = 2
};

struct AUDIO_IO_API Mp3EncodeOptions {
    // CBR bitrate, ABR average target, or VBR maximum. Zero selects a default.
    int bitrateKbps = 0;
    // Protects audio frames; the generated Xing/Info frame is unprotected.
    bool enableCrc = false;
    Mp3RateMode rateMode = Mp3RateMode::ConstantBitrate;
    // VBR scale: 0 is the highest bit budget, 9 the lowest.
    int vbrQuality = 4;
    // Embed a Xing/Info frame for stream counts and seeking.
    bool writeXingHeader = true;
    // Store encoder delay and padding; requires writeXingHeader.
    bool writeGaplessInfo = true;
};

// Audio file writer class
class AUDIO_IO_API AudioWriter {
public:
    AudioWriter() = default;
    ~AudioWriter() = default;
    
    // Delete copy, allow move
    AudioWriter(const AudioWriter&) = delete;
    AudioWriter& operator=(const AudioWriter&) = delete;
    AudioWriter(AudioWriter&&) noexcept = default;
    AudioWriter& operator=(AudioWriter&&) noexcept = default;
    
    // MP3 ENCODING
    // Encode PCM samples to MP3 format
    // Returns MP3 file bytes ready to write to disk.
    // If metadata is provided, an ID3v2.3 tag block is prepended automatically.
    //
    // Parameters:
    //   pcmSamples: Float samples normalized to [-1.0, 1.0], interleaved (L,R,L,R for stereo)
    //   sampleFrameCount: Number of sample frames (stereo frame = 2 samples)
    //   sampleRateHz: Standard MPEG-1, MPEG-2, or MPEG-2.5 sample rate
    //   channelCount: 1 (mono) or 2 (stereo)
    //   bitrateKbps: CBR bitrate valid for the selected MPEG version
    //   metadata: Optional tags to embed (title, artist, album, genre, comment, year, track)
    Expected<std::vector<uint8_t>, AudioError> encodeMp3(
        const float* pcmSamples,
        int64_t sampleFrameCount,
        int sampleRateHz,
        int channelCount,
        int bitrateKbps,
        const AudioMetadata* metadata = nullptr
    );

    // Encode MP3 with explicit rate-control and frame options.
    Expected<std::vector<uint8_t>, AudioError> encodeMp3(
        const float* pcmSamples,
        int64_t sampleFrameCount,
        int sampleRateHz,
        int channelCount,
        const Mp3EncodeOptions& options,
        const AudioMetadata* metadata = nullptr
    );

    // Without an explicit bitrate, uses 320 kbit/s for MPEG-1 and
    // 128 kbit/s for MPEG-2/2.5.
    Expected<std::vector<uint8_t>, AudioError> encodeMp3(
        const float* pcmSamples,
        int64_t sampleFrameCount,
        int sampleRateHz,
        int channelCount,
        const AudioMetadata* metadata = nullptr
    );

    // Convenience: encode from AudioData
    Expected<std::vector<uint8_t>, AudioError> encodeMp3(
        const AudioData& audioData,
        int bitrateKbps,
        const AudioMetadata* metadata = nullptr
    );

    Expected<std::vector<uint8_t>, AudioError> encodeMp3(
        const AudioData& audioData,
        const Mp3EncodeOptions& options,
        const AudioMetadata* metadata = nullptr
    );

    // Uses the same version-appropriate default bitrate as the PCM overload.
    Expected<std::vector<uint8_t>, AudioError> encodeMp3(
        const AudioData& audioData,
        const AudioMetadata* metadata = nullptr
    );

    // WAV ENCODING
    // Encode PCM samples to WAV format.
    // Returns WAV file bytes ready to write to disk.
    // If metadata is provided, RIFF INFO and supported BWF chunks are inserted
    // before audio data and the RIFF header size is updated automatically.
    //
    // bitDepth: 16 (default, standard PCM) or 32 (IEEE float)
    // metadata: Optional tags to embed (INAM, IART, IPRD, IGNR, ICMT, ICRD, ITRK)
    Expected<std::vector<uint8_t>, AudioError> encodeWav(
        const float* pcmSamples,
        int64_t sampleFrameCount,
        int sampleRateHz,
        int channelCount,
        int bitDepth = 16,
        const AudioMetadata* metadata = nullptr
    );

    // Convenience: encode from AudioData
    Expected<std::vector<uint8_t>, AudioError> encodeWav(
        const AudioData& audioData,
        int bitDepth = 16,
        const AudioMetadata* metadata = nullptr
    );

    // Encode FLAC. The float overload quantizes to the requested integer
    // depth; use FlacCodec::encodePcm to preserve existing integer PCM exactly.
    Expected<std::vector<uint8_t>, AudioError> encodeFlac(
        const float* pcmSamples,
        int64_t sampleFrameCount,
        int sampleRateHz,
        int channelCount,
        int bitDepth = 16,
        const AudioMetadata* metadata = nullptr,
        flac::FlacEncodeOptions options = {}
    );

    Expected<std::vector<uint8_t>, AudioError> encodeFlac(
        const AudioData& audioData,
        int bitDepth = 16,
        const AudioMetadata* metadata = nullptr,
        flac::FlacEncodeOptions options = {}
    );

    // VORBIS ENCODING
    // Encode normalized float PCM into an Ogg-Vorbis stream.
    Expected<std::vector<uint8_t>, AudioError> encodeVorbis(
        const float* pcmSamples,
        int64_t sampleFrameCount,
        int sampleRateHz,
        int channelCount,
        const vorbis::VorbisEncodeOptions& options = vorbis::VorbisEncodeOptions{},
        const AudioMetadata* metadata = nullptr
    );

    Expected<std::vector<uint8_t>, AudioError> encodeVorbis(
        const AudioData& audioData,
        const vorbis::VorbisEncodeOptions& options = vorbis::VorbisEncodeOptions{},
        const AudioMetadata* metadata = nullptr
    );

    // FILE WRITING
    // Write audio data to file. Format is determined by the file extension:
    // WAV (.wav/.wave), MP3 (.mp3), FLAC (.flac), Ogg-FLAC (.oga), or Ogg-Vorbis (.ogg).
    // quality: MP3 bitrate; WAV depth (16/24-bit PCM or 32-bit float); FLAC
    // integer depth (4-32 bits); Vorbis quality (0..10 mapped to 0.0..1.0 or bitrate >= 32 kbps).
    // The overload without quality chooses a format-appropriate default
    // (MP3: 192 kbit/s for MPEG-1, 128 kbit/s for MPEG-2/2.5; Vorbis: q=0.5).
    Expected<bool, AudioError> writeFile(
        const std::filesystem::path& filePath,
        const AudioData& audioData,
        int quality,
        const AudioMetadata* metadata = nullptr
    );

    Expected<bool, AudioError> writeFile(
        const std::filesystem::path& filePath,
        const AudioData& audioData,
        const AudioMetadata* metadata = nullptr
    );

    Expected<bool, AudioError> writeFile(
        const std::string& utf8Path,
        const AudioData& audioData,
        int quality,
        const AudioMetadata* metadata = nullptr
    ) {
        return writeFile(std::filesystem::path{utf8Path}, audioData, quality, metadata);
    }

    Expected<bool, AudioError> writeFile(
        const std::string& utf8Path,
        const AudioData& audioData,
        const AudioMetadata* metadata = nullptr
    ) {
        return writeFile(std::filesystem::path{utf8Path}, audioData, metadata);
    }

    Expected<bool, AudioError> writeFile(
        const char* utf8Path,
        const AudioData& audioData,
        int quality,
        const AudioMetadata* metadata = nullptr
    ) {
        return writeFile(std::filesystem::path{utf8Path}, audioData, quality, metadata);
    }

    Expected<bool, AudioError> writeFile(
        const char* utf8Path,
        const AudioData& audioData,
        const AudioMetadata* metadata = nullptr
    ) {
        return writeFile(std::filesystem::path{utf8Path}, audioData, metadata);
    }

    Expected<bool, AudioError> writeToFile(
        const std::filesystem::path& filePath,
        const std::vector<uint8_t>& fileData
    );

    // Windows compatibility: wchar_t* overloads (optional, for legacy code)
#ifdef _WIN32
    Expected<bool, AudioError> writeFile(
        const wchar_t* filePathUtf16,
        const AudioData& audioData,
        int quality,
        const AudioMetadata* metadata = nullptr
    ) {
        return writeFile(std::filesystem::path{filePathUtf16}, audioData, quality, metadata);
    }

    Expected<bool, AudioError> writeFile(
        const wchar_t* filePathUtf16,
        const AudioData& audioData,
        const AudioMetadata* metadata = nullptr
    ) {
        return writeFile(std::filesystem::path{filePathUtf16}, audioData, metadata);
    }

    Expected<bool, AudioError> writeFile(
        const std::wstring& filePath,
        const AudioData& audioData,
        int quality,
        const AudioMetadata* metadata = nullptr
    ) {
        return writeFile(std::filesystem::path{filePath}, audioData, quality, metadata);
    }

    Expected<bool, AudioError> writeFile(
        const std::wstring& filePath,
        const AudioData& audioData,
        const AudioMetadata* metadata = nullptr
    ) {
        return writeFile(std::filesystem::path{filePath}, audioData, metadata);
    }

    Expected<bool, AudioError> writeToFile(
        const std::wstring& filePath,
        const std::vector<uint8_t>& fileData
    ) {
        return writeToFile(std::filesystem::path{filePath}, fileData);
    }
#endif
};

// ============================================================================
// STREAMING WRITER
// ============================================================================

// Full codec & container configuration for O(1)-RAM streaming output.
struct AUDIO_IO_API AudioWriteStreamOptions {
    FileFormat format = FileFormat::Wave;
    int sampleRateHz = 44100;
    int channelCount = 2;
    int wavBitDepth = 16;   // 16, 24, or 32 (IEEE float)
    int flacBitDepth = 16;  // 4..32
    Mp3EncodeOptions mp3;
    flac::FlacEncodeOptions flac;
    vorbis::VorbisEncodeOptions vorbis;
};

// Stream audio directly to disk in chunks with O(1) memory usage.
// Supports WAV, MP3 (CBR/ABR/VBR/CRC), Native FLAC, Ogg-FLAC, and Ogg-Vorbis,
// including container metadata (RIFF INFO/BWF, ID3v2, VorbisComment/PICTURE).
class AUDIO_IO_API AudioWriteStream {
public:
    AudioWriteStream();
    ~AudioWriteStream();
    
    // Delete copy, allow move
    AudioWriteStream(const AudioWriteStream&) = delete;
    AudioWriteStream& operator=(const AudioWriteStream&) = delete;
    AudioWriteStream(AudioWriteStream&&) noexcept;
    AudioWriteStream& operator=(AudioWriteStream&&) noexcept;

    // Open a streaming session with full format/codec options and optional metadata.
    Expected<bool, AudioError> open(
        const std::filesystem::path& filePath,
        const AudioWriteStreamOptions& options,
        const AudioMetadata* metadata = nullptr
    );
    
    // Open a streaming session with a compact quality/bit-depth parameter.
    // format: Wave, Mp3, Flac, or OggVorbis
    // bitDepth_or_bitrate:
    //   - For WAV: 16, 24, or 32 (IEEE float)
    //   - For MP3: Target bitrate in kbps (e.g. 128, 192, 256, 320)
    //   - For FLAC: Bit depth 4-32 (e.g. 16 or 24)
    //   - For OggVorbis: Target bitrate in kbps (>= 32) or quality 0..10
    Expected<bool, AudioError> open(
        const std::filesystem::path& filePath,
        FileFormat format,
        int sampleRateHz,
        int channelCount,
        int bitDepth_or_bitrate,
        const AudioMetadata* metadata = nullptr
    );

    // Windows compatibility
#ifdef _WIN32
    Expected<bool, AudioError> open(
        const std::wstring& filePath,
        const AudioWriteStreamOptions& options,
        const AudioMetadata* metadata = nullptr
    ) {
        return open(std::filesystem::path{filePath}, options, metadata);
    }

    Expected<bool, AudioError> open(
        const std::wstring& filePath,
        FileFormat format,
        int sampleRateHz,
        int channelCount,
        int bitDepth_or_bitrate,
        const AudioMetadata* metadata = nullptr
    ) {
        return open(std::filesystem::path{filePath}, format, sampleRateHz, channelCount, bitDepth_or_bitrate, metadata);
    }
#endif
    
    // Write a chunk of PCM samples
    Expected<bool, AudioError> writeChunk(const float* pcmSamples, size_t sampleFrameCount);
    
    // Finalize the file (write tail headers, patch RIFF sizes, close handle)
    Expected<bool, AudioError> close();
    
    // Check if stream is currently open
    bool isOpen() const;

private:
    struct Impl;
    Impl* m_impl;
};

} // namespace audio_io
