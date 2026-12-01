// audio_stream.h - Streaming audio decoder for large files
// Part of audio-io-1.0.0
// C++20 chunk-based streaming interface
//
// Decodes audio into chunks; memory and seek costs depend on the input container

#pragma once

#include "audio_format.h"
#include "audio_reader.h"
#include "expected.h"
#include "export.h"
#include <memory>
#include <cstdint>
#include <filesystem>

namespace audio_io {

// Streaming audio decoder configuration
struct AudioStreamConfig {
    size_t chunkSizeFrames;  // Positive sample frames per chunk (default: 4096)
    size_t bufferChunks;     // FLAC decoded-chunk queue capacity (default: 3)
    int targetSampleRateHz;  // Output sample rate (0 = source rate)
    
    AudioStreamConfig() 
        : chunkSizeFrames(4096)
        , bufferChunks(3)
        , targetSampleRateHz(0)
    {}
};

// Streaming audio decoder class
// Returns decoded data in chunks; memory and seek costs vary by format.
class AUDIO_IO_API AudioStream {
public:
    AudioStream();
    ~AudioStream();
    
    // Delete copy, allow move
    AudioStream(const AudioStream&) = delete;
    AudioStream& operator=(const AudioStream&) = delete;
    AudioStream(AudioStream&&) noexcept;
    AudioStream& operator=(AudioStream&&) noexcept;
    
    // Open audio file for streaming. FLAC starts a background decoder; Ogg-FLAC
    // may buffer compressed input during demuxing.
    Expected<bool, AudioError> open(const std::filesystem::path& filePath, 
                                    const AudioStreamConfig& config = AudioStreamConfig{});
    Expected<bool, AudioError> open(const std::string& utf8Path,
                                    const AudioStreamConfig& config = AudioStreamConfig{}) {
        return open(std::filesystem::path{utf8Path}, config);
    }

    // Windows compatibility: wchar_t* overloads (optional, for legacy code)
#ifdef _WIN32
    Expected<bool, AudioError> open(const wchar_t* filePathUtf16, 
                                    const AudioStreamConfig& config = AudioStreamConfig{}) {
        return open(std::filesystem::path{filePathUtf16}, config);
    }
    Expected<bool, AudioError> open(const std::wstring& filePath,
                                    const AudioStreamConfig& config = AudioStreamConfig{}) {
        return open(std::filesystem::path{filePath}, config);
    }
#endif
    
    // Read next chunk of audio data
    // Returns samples as interleaved float [-1.0, 1.0]
    // Returns empty vector at end of stream
    Expected<std::vector<float>, AudioError> readChunk();
    
    // Seek to a sample frame position in the output stream. When resampling,
    // position and format frame counts use targetSampleRateHz.
    // MP3 seeking is approximate due to frame boundaries.
    Expected<bool, AudioError> seek(int64_t sampleFrame);
    
    // Get current position in sample frames
    int64_t getCurrentPosition() const;
    
    // Get the output audio format (channels, sample rate, etc.).
    const AudioFormat& getFormat() const { return format_; }
    
    // Check if stream is open
    bool isOpen() const { return isOpen_; }
    
    // Check if end of stream reached
    bool isEndOfStream() const { return isEof_; }
    
    // Close stream and free resources
    void close();
    
private:
    struct StreamImpl;  // Forward declaration for PIMPL pattern
    std::unique_ptr<StreamImpl> impl_;
    
    AudioFormat format_;
    AudioStreamConfig config_;
    bool isOpen_ = false;
    bool isEof_ = false;
    int64_t currentPosition_ = 0;
};

} // namespace audio_io
