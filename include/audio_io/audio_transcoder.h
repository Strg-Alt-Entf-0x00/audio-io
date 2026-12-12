#pragma once

#include "audio_io/audio_writer.h"
#include <cstdint>
#include <functional>
#include <span>
#include <stop_token>
#include <vector>

namespace audio_io {

enum class AudioTranscodeOutputFormat : uint8_t {
    Wav,
    Mp3,
    Flac,
    OggFlac,
    OggVorbis
};

enum class AudioTranscodeMode : uint8_t {
    Automatic,
    BufferedOnly,
    StreamingOnly
};

enum class AudioTranscodeExecutionPath : uint8_t {
    None,
    Buffered,
    Streaming
};

enum class AudioTranscodeStatus : uint8_t {
    Succeeded,
    Failed,
    Cancelled
};

enum class AudioTranscodeStage : uint8_t {
    Started,
    Reading,
    Encoding,
    Writing,
    Completed,
    Failed,
    Cancelled
};

enum class ExistingOutputPolicy : uint8_t {
    FailIfExists,
    Replace
};

struct AudioTranscodeOptions {
    // The output format also determines the required destination extension.
    AudioTranscodeOutputFormat outputFormat = AudioTranscodeOutputFormat::Wav;
    // Automatic prefers streaming and otherwise uses the bounded buffered path.
    AudioTranscodeMode mode = AudioTranscodeMode::Automatic;
    ExistingOutputPolicy existingOutputPolicy = ExistingOutputPolicy::FailIfExists;
    // Zero retains the source sample rate or channel count.
    int targetSampleRateHz = 0;
    int targetChannelCount = 0;
    int wavBitDepth = 16;
    int flacBitDepth = 16;
    Mp3EncodeOptions mp3;
    flac::FlacEncodeOptions flac;
    vorbis::VorbisEncodeOptions vorbis;
    // Unsupported metadata is reported in AudioTranscodeResult::warning.
    bool preserveMetadata = true;
    bool createDestinationDirectories = false;
    // Bounds the estimated peak memory of the buffered path. Zero disables the limit.
    uint64_t maxBufferedBytes = 1024ull * 1024ull * 1024ull;
};

struct AudioTranscodeRequest {
    std::filesystem::path sourcePath;
    std::filesystem::path destinationPath;
    AudioTranscodeOptions options;
};

struct AudioTranscodeProgress {
    // Job indices are one-based. Terminal stages indicate success, failure, or cancellation.
    size_t jobIndex = 0;
    size_t jobCount = 0;
    std::filesystem::path sourcePath;
    AudioTranscodeStage stage = AudioTranscodeStage::Started;
    AudioTranscodeExecutionPath executionPath = AudioTranscodeExecutionPath::None;
    // Streaming frame counts refer to the output sample rate. Buffered-path
    // callbacks report phase and job progress, so these values remain zero.
    uint64_t framesProcessed = 0;
    uint64_t totalFrames = 0;
};

struct AudioTranscodeResult {
    AudioTranscodeStatus status = AudioTranscodeStatus::Failed;
    AudioTranscodeExecutionPath executionPath = AudioTranscodeExecutionPath::None;
    std::filesystem::path sourcePath;
    std::filesystem::path destinationPath;
    AudioFormat sourceFormat;
    AudioFormat outputFormat;
    std::string message;
    std::string warning;
};

struct AudioTranscodeBatchResult {
    std::vector<AudioTranscodeResult> results;
    bool cancelled = false;
};

using AudioTranscodeProgressCallback =
    std::function<void(const AudioTranscodeProgress&)>;

class AUDIO_IO_API AudioTranscoder {
public:
    // Returns the output formats implemented by the current AudioWriter backends.
    static std::span<const AudioTranscodeOutputFormat> supportedOutputFormats() noexcept;

    AudioTranscodeResult transcode(
        const AudioTranscodeRequest& request,
        std::stop_token stopToken = {},
        const AudioTranscodeProgressCallback& progress = {}) const;

    AudioTranscodeBatchResult transcodeBatch(
        std::span<const AudioTranscodeRequest> requests,
        std::stop_token stopToken = {},
        const AudioTranscodeProgressCallback& progress = {}) const;
};

} // namespace audio_io
