// audio_reader.h - Main audio file reading API
// Part of audio-io-1.0.0
// Cross-platform, C++20

#pragma once

#include "audio_format.h"
#include "audio_metadata.h"
#include "expected.h"
#include "export.h"
#include <memory>
#include <span>
#include <vector>
#include <string>
#include <filesystem>

namespace audio_io {

// Error information for audio operations
struct AUDIO_IO_API AudioError {
    std::string message;
    int systemErrorCode = 0;  // Windows GetLastError() or errno or 0
};

// Audio data container - samples interleaved (L,R,L,R,... for stereo)
struct AUDIO_IO_API AudioData {
    std::vector<float> samples;  // Normalized float samples [-1.0, 1.0]
    AudioFormat format;
};

// Options for readFile() / readMemory() - controls on-the-fly format conversion.
// All conversions happen inside audio-io; the caller always receives
// clean, normalized float32 samples in the requested format.
struct AUDIO_IO_API ReadOptions {
    // Target sample rate after reading.
    // 0 = keep native sample rate (no resampling).
    // Example: 44100, 48000, 16000
    int targetSampleRateHz = 0;

    // Target channel count after reading.
    // 0 = keep native channel count.
    // Supported conversions: stereo->mono, mono->stereo, and ITU-R BS.775
    // surround downmix (3.0/4.0/5.0/5.1/6.1/7.1 -> stereo or mono).
    int targetChannelCount = 0;
};

// Main audio reader class
class AUDIO_IO_API AudioReader {
public:
    AudioReader() = default;
    ~AudioReader() = default;

    // Delete copy, allow move
    AudioReader(const AudioReader&) = delete;
    AudioReader& operator=(const AudioReader&) = delete;
    AudioReader(AudioReader&&) noexcept = default;
    AudioReader& operator=(AudioReader&&) noexcept = default;

    // Sniff container/codec format from magic bytes (RIFF/RF64 WAVE, fLaC, OggS, ID3/MP3).
    static FileFormat detectFormat(std::span<const uint8_t> headerBytes);

    // Read entire audio file into memory.
    // Format is detected from file magic bytes (with extension fallback).
    // Applies channel conversion and resampling if requested via opts.
    Expected<AudioData, AudioError> readFile(const std::filesystem::path& filePath,
                                              const ReadOptions& opts = ReadOptions{});
    Expected<AudioData, AudioError> readFile(const std::string& utf8Path,
                                              const ReadOptions& opts = ReadOptions{}) {
        return readFile(std::filesystem::path{utf8Path}, opts);
    }
    Expected<AudioData, AudioError> readFile(const char* utf8Path,
                                              const ReadOptions& opts = ReadOptions{}) {
        return readFile(std::filesystem::path{utf8Path}, opts);
    }

    // Decode audio directly from an in-memory buffer (WAV/RF64, MP3, FLAC, Ogg-FLAC).
    Expected<AudioData, AudioError> readMemory(std::span<const uint8_t> data,
                                                const ReadOptions& opts = ReadOptions{});

    // Get audio format without loading samples (fast metadata read)
    Expected<AudioFormat, AudioError> readFormat(const std::filesystem::path& filePath);
    Expected<AudioFormat, AudioError> readFormat(const std::string& utf8Path) {
        return readFormat(std::filesystem::path{utf8Path});
    }
    Expected<AudioFormat, AudioError> readFormat(const char* utf8Path) {
        return readFormat(std::filesystem::path{utf8Path});
    }
    Expected<AudioFormat, AudioError> readFormat(std::span<const uint8_t> data);

    // Read common metadata tags (ID3v2 for MP3, RIFF INFO/BWF for WAV, Vorbis
    // comments and PICTURE data for FLAC).
    Expected<AudioMetadata, AudioError> readMetadata(const std::filesystem::path& filePath);
    Expected<AudioMetadata, AudioError> readMetadata(const std::string& utf8Path) {
        return readMetadata(std::filesystem::path{utf8Path});
    }
    Expected<AudioMetadata, AudioError> readMetadata(const char* utf8Path) {
        return readMetadata(std::filesystem::path{utf8Path});
    }
    Expected<AudioMetadata, AudioError> readMetadata(std::span<const uint8_t> data);

    // Windows compatibility: wchar_t* overloads (optional, for legacy code)
#ifdef _WIN32
    Expected<AudioData, AudioError> readFile(const wchar_t* filePathUtf16,
                                              const ReadOptions& opts = ReadOptions{}) {
        return readFile(std::filesystem::path{filePathUtf16}, opts);
    }
    Expected<AudioData, AudioError> readFile(const std::wstring& filePath,
                                              const ReadOptions& opts = ReadOptions{}) {
        return readFile(std::filesystem::path{filePath}, opts);
    }
    Expected<AudioFormat, AudioError> readFormat(const wchar_t* filePathUtf16) {
        return readFormat(std::filesystem::path{filePathUtf16});
    }
    Expected<AudioFormat, AudioError> readFormat(const std::wstring& filePath) {
        return readFormat(std::filesystem::path{filePath});
    }
    Expected<AudioMetadata, AudioError> readMetadata(const wchar_t* filePathUtf16) {
        return readMetadata(std::filesystem::path{filePathUtf16});
    }
    Expected<AudioMetadata, AudioError> readMetadata(const std::wstring& filePath) {
        return readMetadata(std::filesystem::path{filePath});
    }
#endif

private:
    // Format detection (magic bytes first, extension fallback)
    FileFormat detectFileFormat(const std::filesystem::path& filePath);

    // Format-specific readers (return native format, no conversion)
    Expected<AudioData, AudioError> readWaveFile(const std::filesystem::path& filePath);
    Expected<AudioData, AudioError> readMp3File(const std::filesystem::path& filePath);
    Expected<AudioData, AudioError> readFlacFile(const std::filesystem::path& filePath);

    Expected<AudioFormat, AudioError> readWaveFormat(const std::filesystem::path& filePath);
    Expected<AudioFormat, AudioError> readMp3Format(const std::filesystem::path& filePath);
    Expected<AudioFormat, AudioError> readFlacFormat(const std::filesystem::path& filePath);

    // Apply ReadOptions (channel conversion + resampling) to decoded audio.
    // Modifies audioData in-place.
    AudioError applyReadOptions(AudioData& audioData, const ReadOptions& opts);
};

} // namespace audio_io
