#include "audio_io/audio_transcoder.h"

#include "audio_io/audio_stream.h"
#include "audio_io/expected.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <limits>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace audio_io {
namespace {

constexpr std::array<AudioTranscodeOutputFormat, 5> kOutputFormats{
    AudioTranscodeOutputFormat::Wav,
    AudioTranscodeOutputFormat::Mp3,
    AudioTranscodeOutputFormat::Flac,
    AudioTranscodeOutputFormat::OggFlac,
    AudioTranscodeOutputFormat::OggVorbis
};

AudioTranscodeResult failure(
    const AudioTranscodeRequest& request,
    const std::string& message,
    AudioTranscodeExecutionPath path = AudioTranscodeExecutionPath::None)
{
    AudioTranscodeResult result;
    result.status = AudioTranscodeStatus::Failed;
    result.executionPath = path;
    result.sourcePath = request.sourcePath;
    result.destinationPath = request.destinationPath;
    result.message = message;
    return result;
}

AudioTranscodeResult cancelled(
    const AudioTranscodeRequest& request,
    AudioTranscodeExecutionPath path)
{
    AudioTranscodeResult result;
    result.status = AudioTranscodeStatus::Cancelled;
    result.executionPath = path;
    result.sourcePath = request.sourcePath;
    result.destinationPath = request.destinationPath;
    result.message = "Transcoding was cancelled";
    return result;
}

std::string lowercaseExtension(const std::filesystem::path& path) {
    auto extension = path.extension().string();
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return extension;
}

const char* expectedExtension(AudioTranscodeOutputFormat format) {
    switch (format) {
        case AudioTranscodeOutputFormat::Wav: return ".wav";
        case AudioTranscodeOutputFormat::Mp3: return ".mp3";
        case AudioTranscodeOutputFormat::Flac: return ".flac";
        case AudioTranscodeOutputFormat::OggFlac: return ".oga";
        case AudioTranscodeOutputFormat::OggVorbis: return ".ogg";
    }
    return "";
}

bool extensionMatches(
    const std::string& extension,
    AudioTranscodeOutputFormat format)
{
    if (format == AudioTranscodeOutputFormat::Wav) {
        return extension == ".wav" || extension == ".wave";
    }
    return extension == expectedExtension(format);
}

FileFormat fileFormat(AudioTranscodeOutputFormat format) {
    switch (format) {
        case AudioTranscodeOutputFormat::Wav: return FileFormat::Wave;
        case AudioTranscodeOutputFormat::Mp3: return FileFormat::Mp3;
        case AudioTranscodeOutputFormat::Flac:
        case AudioTranscodeOutputFormat::OggFlac: return FileFormat::Flac;
        case AudioTranscodeOutputFormat::OggVorbis: return FileFormat::OggVorbis;
    }
    return FileFormat::Unknown;
}

bool validOutputFormat(AudioTranscodeOutputFormat format) {
    return std::find(kOutputFormats.begin(), kOutputFormats.end(), format) != kOutputFormats.end();
}

bool isStreamableInput(FileFormat format) {
    return format == FileFormat::Wave || format == FileFormat::Mp3 ||
        format == FileFormat::Flac || format == FileFormat::OggVorbis;
}

bool checkedAdd(uint64_t a, uint64_t b, uint64_t& result) {
    if (b > (std::numeric_limits<uint64_t>::max)() - a) return false;
    result = a + b;
    return true;
}

bool checkedMultiply(uint64_t a, uint64_t b, uint64_t& result) {
    if (a != 0 && b > (std::numeric_limits<uint64_t>::max)() / a) return false;
    result = a * b;
    return true;
}

bool estimateBufferedBytes(
    const AudioFormat& source,
    const std::filesystem::path& sourcePath,
    const AudioTranscodeOptions& options,
    uint64_t& estimate,
    std::string& error)
{
    if (options.maxBufferedBytes == 0) return true;
    if (source.sampleRateHz <= 0 || source.channelCount <= 0 ||
        source.totalSampleFrames <= 0) {
        error = "Cannot safely estimate buffered memory for a source with unknown duration or format";
        return false;
    }

    std::error_code ec;
    const auto compressedBytes = std::filesystem::file_size(sourcePath, ec);
    if (ec) {
        error = "Cannot determine source file size: " + ec.message();
        return false;
    }

    const uint64_t sourceFrames = static_cast<uint64_t>(source.totalSampleFrames);
    const uint64_t sourceChannels = static_cast<uint64_t>(source.channelCount);
    const int targetRate = options.targetSampleRateHz == 0
        ? source.sampleRateHz : options.targetSampleRateHz;
    const int targetChannels = options.targetChannelCount == 0
        ? source.channelCount : options.targetChannelCount;
    if (targetRate <= 0 || targetChannels <= 0) {
        error = "Target sample rate and channel count must be positive";
        return false;
    }

    const long double scaledFrames =
        static_cast<long double>(sourceFrames) * targetRate / source.sampleRateHz;
    if (scaledFrames > static_cast<long double>((std::numeric_limits<uint64_t>::max)() - 1)) {
        error = "Estimated output frame count overflows";
        return false;
    }
    const uint64_t targetFrames = static_cast<uint64_t>(std::ceil(scaledFrames)) + 1;
    uint64_t sourceSamples = 0;
    uint64_t targetSamples = 0;
    uint64_t sourcePcmBytes = 0;
    uint64_t targetPcmBytes = 0;
    uint64_t twiceTargetBytes = 0;
    if (!checkedMultiply(sourceFrames, sourceChannels, sourceSamples) ||
        !checkedMultiply(targetFrames, static_cast<uint64_t>(targetChannels), targetSamples) ||
        !checkedMultiply(sourceSamples, sizeof(float), sourcePcmBytes) ||
        !checkedMultiply(targetSamples, sizeof(float), targetPcmBytes) ||
        !checkedMultiply(targetPcmBytes, 2, twiceTargetBytes) ||
        !checkedAdd(compressedBytes, sourcePcmBytes, estimate) ||
        !checkedAdd(estimate, twiceTargetBytes, estimate)) {
        error = "Estimated buffered memory size overflows";
        return false;
    }
    if (estimate > options.maxBufferedBytes) {
        error = "Buffered transcode memory estimate exceeds maxBufferedBytes";
        return false;
    }
    return true;
}

bool streamQualitySupported(
    AudioTranscodeOutputFormat format,
    const AudioTranscodeOptions& options)
{
    switch (format) {
        case AudioTranscodeOutputFormat::Wav:
            return options.wavBitDepth == 16 || options.wavBitDepth == 24 ||
                options.wavBitDepth == 32;
        case AudioTranscodeOutputFormat::Mp3:
            return options.mp3.rateMode == Mp3RateMode::ConstantBitrate &&
                !options.mp3.enableCrc && options.mp3.writeXingHeader &&
                options.mp3.writeGaplessInfo;
        case AudioTranscodeOutputFormat::Flac:
            return options.flac.threadCount == 0 &&
                options.flac.blockSize == flac::kFlacDefaultBlockSize &&
                options.flac.compressionLevel == flac::kFlacDefaultCompressionLevel;
        case AudioTranscodeOutputFormat::OggVorbis: {
            if (options.vorbis.targetBitrateKbps != 0 ||
                !options.vorbis.enableCoupling ||
                options.vorbis.serialNumber != 0x564F5242u) return false;
            const float scaledQuality = options.vorbis.quality * 10.0f;
            return scaledQuality >= 0.0f && scaledQuality <= 10.0f &&
                std::abs(scaledQuality - std::round(scaledQuality)) < 0.0001f;
        }
        case AudioTranscodeOutputFormat::OggFlac:
            return false;
    }
    return false;
}

int streamQuality(
    AudioTranscodeOutputFormat format,
    const AudioTranscodeOptions& options,
    int sampleRateHz)
{
    switch (format) {
        case AudioTranscodeOutputFormat::Wav:
            return options.wavBitDepth;
        case AudioTranscodeOutputFormat::Mp3:
            return options.mp3.bitrateKbps == 0
                ? (sampleRateHz >= 32000 ? 320 : 128)
                : options.mp3.bitrateKbps;
        case AudioTranscodeOutputFormat::Flac:
            return options.flacBitDepth;
        case AudioTranscodeOutputFormat::OggVorbis:
            return options.vorbis.targetBitrateKbps != 0
                ? options.vorbis.targetBitrateKbps
                : static_cast<int>(std::lround(options.vorbis.quality * 10.0f));
        case AudioTranscodeOutputFormat::OggFlac:
            break;
    }
    return 0;
}

AudioFormat describeOutputFormat(
    AudioFormat format,
    const AudioTranscodeOptions& options)
{
    format.fileFormat = fileFormat(options.outputFormat);
    format.bitrateKbps = 0;
    format.isVbr = false;
    switch (options.outputFormat) {
        case AudioTranscodeOutputFormat::Wav:
            format.containerFormat = ContainerFormat::Wave;
            format.codecId = CodecId::Pcm;
            format.bitDepth = options.wavBitDepth;
            format.sampleFormat = options.wavBitDepth == 32
                ? SampleFormat::Float32
                : (options.wavBitDepth == 24 ? SampleFormat::Int24 : SampleFormat::Int16);
            break;
        case AudioTranscodeOutputFormat::Mp3:
            format.containerFormat = ContainerFormat::Raw;
            format.codecId = CodecId::Mp3;
            format.sampleFormat = SampleFormat::Float32;
            format.bitDepth = 0;
            format.isVbr = options.mp3.rateMode != Mp3RateMode::ConstantBitrate;
            if (options.mp3.rateMode != Mp3RateMode::VariableBitrate) {
                format.bitrateKbps = options.mp3.bitrateKbps != 0
                    ? options.mp3.bitrateKbps
                    : (format.sampleRateHz >= 32000 ? 320 : 128);
            }
            break;
        case AudioTranscodeOutputFormat::Flac:
        case AudioTranscodeOutputFormat::OggFlac:
            format.containerFormat = options.outputFormat == AudioTranscodeOutputFormat::Flac
                ? ContainerFormat::FlacNative : ContainerFormat::Ogg;
            format.codecId = CodecId::Flac;
            format.bitDepth = options.flacBitDepth;
            format.sampleFormat = options.flacBitDepth <= 8 ? SampleFormat::Int8
                : options.flacBitDepth <= 16 ? SampleFormat::Int16
                : options.flacBitDepth <= 24 ? SampleFormat::Int24
                                             : SampleFormat::Int32;
            break;
        case AudioTranscodeOutputFormat::OggVorbis:
            format.containerFormat = ContainerFormat::Ogg;
            format.codecId = CodecId::Vorbis;
            format.sampleFormat = SampleFormat::Float32;
            format.bitDepth = 0;
            format.bitrateKbps = options.vorbis.targetBitrateKbps;
            format.isVbr = options.vorbis.targetBitrateKbps == 0;
            break;
    }
    return format;
}

bool hasStreamableMetadata(const AudioMetadata& metadata) {
    return !metadata.title.empty() || !metadata.artist.empty() ||
        !metadata.album.empty() || !metadata.genre.empty() ||
        !metadata.comment.empty() || !metadata.lyrics.empty() ||
        !metadata.syncedLyrics.empty() || metadata.year != 0 ||
        metadata.trackNumber != 0 || !metadata.coverArtData.empty() ||
        !metadata.coverArtMimeType.empty() || metadata.bwf.hasData ||
        !metadata.streamUrl.empty();
}

std::string metadataWarning(
    AudioTranscodeOutputFormat format,
    const AudioMetadata& metadata)
{
    std::vector<std::string> unsupported;
    const auto add = [&unsupported](bool present, const char* field) {
        if (present) unsupported.emplace_back(field);
    };
    switch (format) {
        case AudioTranscodeOutputFormat::Wav:
            add(!metadata.lyrics.empty(), "lyrics");
            add(!metadata.syncedLyrics.empty(), "synced lyrics");
            add(!metadata.coverArtData.empty() || !metadata.coverArtMimeType.empty(),
                "cover art");
            add(!metadata.streamUrl.empty(), "stream URL");
            break;
        case AudioTranscodeOutputFormat::Mp3:
            add(!metadata.streamUrl.empty(), "stream URL");
            break;
        case AudioTranscodeOutputFormat::Flac:
        case AudioTranscodeOutputFormat::OggFlac:
            add(!metadata.syncedLyrics.empty(), "synced lyrics");
            add(metadata.coverArtData.empty() && !metadata.coverArtMimeType.empty(),
                "cover-art MIME type without image data");
            add(!metadata.streamUrl.empty(), "stream URL");
            break;
        case AudioTranscodeOutputFormat::OggVorbis:
            add(metadata.bwf.hasData, "BWF metadata");
            add(metadata.coverArtData.empty() && !metadata.coverArtMimeType.empty(),
                "cover-art MIME type without image data");
            add(!metadata.streamUrl.empty(), "stream URL");
            add(!metadata.lyrics.empty() && !metadata.syncedLyrics.empty(),
                "synced lyrics when plain lyrics are also present");
            break;
    }
    if (unsupported.empty()) return {};

    std::string warning = "Output format cannot represent: ";
    for (size_t i = 0; i < unsupported.size(); ++i) {
        if (i != 0) warning += ", ";
        warning += unsupported[i];
    }
    return warning;
}

void appendWarning(std::string& destination, const std::string& warning) {
    if (warning.empty()) return;
    if (!destination.empty()) destination += "; ";
    destination += warning;
}

bool supportsStreaming(
    const AudioFormat& source,
    const AudioTranscodeOptions& options,
    const AudioMetadata& metadata)
{
    if (!isStreamableInput(source.fileFormat) ||
        options.outputFormat == AudioTranscodeOutputFormat::OggFlac ||
        !streamQualitySupported(options.outputFormat, options) ||
        (options.preserveMetadata && hasStreamableMetadata(metadata))) {
        return false;
    }
    const int targetChannels = options.targetChannelCount;
    if (targetChannels != 0 && targetChannels != source.channelCount) return false;
    if (options.outputFormat == AudioTranscodeOutputFormat::Mp3 &&
        (source.channelCount < 1 || source.channelCount > 2)) return false;
    return true;
}

std::filesystem::path makeTemporaryPath(const std::filesystem::path& destination) {
    static std::atomic<uint64_t> sequence{0};
#ifdef _WIN32
    const auto processId = static_cast<unsigned long long>(GetCurrentProcessId());
#else
    const auto processId = static_cast<unsigned long long>(::getpid());
#endif
    auto temporary = destination.parent_path();
    temporary /= ".audio-io-transcode-" + std::to_string(processId) + "-" +
        std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)) + ".tmp";
    return temporary;
}

class TemporaryFile {
public:
    explicit TemporaryFile(std::filesystem::path path) : path_(std::move(path)) {}
    ~TemporaryFile() {
        if (!committed_) {
            std::error_code ignored;
            std::filesystem::remove(path_, ignored);
        }
    }
    const std::filesystem::path& path() const noexcept { return path_; }
    void markCommitted() noexcept { committed_ = true; }
private:
    std::filesystem::path path_;
    bool committed_ = false;
};

Expected<bool, AudioError> commitTemporaryFile(
    const std::filesystem::path& temporary,
    const std::filesystem::path& destination,
    ExistingOutputPolicy policy,
    std::string& warning)
{
#ifdef _WIN32
    (void)warning;
#endif
    if (policy == ExistingOutputPolicy::Replace) {
#ifdef _WIN32
        if (!MoveFileExW(temporary.c_str(), destination.c_str(),
                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            return makeUnexpected(AudioError{
                "Could not atomically replace destination file",
                static_cast<int>(GetLastError())});
        }
#else
        std::error_code ec;
        std::filesystem::rename(temporary, destination, ec);
        if (ec) {
            return makeUnexpected(AudioError{
                "Could not atomically replace destination file: " + ec.message(), ec.value()});
        }
#endif
        return true;
    }

#ifdef _WIN32
    if (!MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) {
        const DWORD error = GetLastError();
        return makeUnexpected(AudioError{
            error == ERROR_ALREADY_EXISTS || error == ERROR_FILE_EXISTS
                ? "Destination already exists"
                : "Could not move completed output to destination",
            static_cast<int>(error)});
    }
#else
    std::error_code ec;
    std::filesystem::create_hard_link(temporary, destination, ec);
    if (ec) {
        return makeUnexpected(AudioError{
            ec == std::errc::file_exists
                ? "Destination already exists"
                : "Could not create destination without replacing an existing file: " + ec.message(),
            ec.value()});
    }
    std::filesystem::remove(temporary, ec);
    if (ec) {
        warning = "Destination was created, but the temporary file could not be removed: " + ec.message();
    }
#endif
    return true;
}

void reportProgress(
    const AudioTranscodeProgressCallback& callback,
    size_t jobIndex,
    size_t jobCount,
    const AudioTranscodeRequest& request,
    AudioTranscodeStage stage,
    AudioTranscodeExecutionPath path,
    uint64_t processed = 0,
    uint64_t total = 0)
{
    if (!callback) return;
    callback(AudioTranscodeProgress{
        jobIndex, jobCount, request.sourcePath, stage, path, processed, total});
}

AudioTranscodeStage terminalStage(AudioTranscodeStatus status) {
    switch (status) {
        case AudioTranscodeStatus::Succeeded: return AudioTranscodeStage::Completed;
        case AudioTranscodeStatus::Failed: return AudioTranscodeStage::Failed;
        case AudioTranscodeStatus::Cancelled: return AudioTranscodeStage::Cancelled;
    }
    return AudioTranscodeStage::Failed;
}

AudioTranscodeResult transcodeOne(
    const AudioTranscodeRequest& request,
    std::stop_token stopToken,
    const AudioTranscodeProgressCallback& progress,
    size_t jobIndex,
    size_t jobCount)
{
    const auto& options = request.options;
    if (request.sourcePath.empty() || request.destinationPath.empty()) {
        return failure(request, "Source and destination paths must not be empty");
    }
    if (!validOutputFormat(options.outputFormat)) {
        return failure(request, "Unsupported output format");
    }
    if (options.mode != AudioTranscodeMode::Automatic &&
        options.mode != AudioTranscodeMode::BufferedOnly &&
        options.mode != AudioTranscodeMode::StreamingOnly) {
        return failure(request, "Unsupported transcode mode");
    }
    if (options.existingOutputPolicy != ExistingOutputPolicy::FailIfExists &&
        options.existingOutputPolicy != ExistingOutputPolicy::Replace) {
        return failure(request, "Unsupported existing-output policy");
    }
    if (!extensionMatches(lowercaseExtension(request.destinationPath), options.outputFormat)) {
        return failure(request, "Destination extension does not match the selected output format");
    }
    if (options.targetSampleRateHz < 0 ||
        options.targetChannelCount < 0 || options.targetChannelCount > 8) {
        return failure(request, "Target sample rate or channel count is invalid");
    }
    if (stopToken.stop_requested()) return cancelled(request, AudioTranscodeExecutionPath::None);

    std::error_code ec;
    if (!std::filesystem::is_regular_file(request.sourcePath, ec) || ec) {
        return failure(request, "Source is not a readable regular file" +
            (ec ? ": " + ec.message() : std::string{}));
    }
    const auto parent = request.destinationPath.parent_path().empty()
        ? std::filesystem::path{"."}
        : request.destinationPath.parent_path();
    if (options.createDestinationDirectories) {
        std::filesystem::create_directories(parent, ec);
        if (ec) return failure(request, "Cannot create destination directory: " + ec.message());
    }
    if (!std::filesystem::is_directory(parent, ec) || ec) {
        return failure(request, "Destination directory does not exist" +
            (ec ? ": " + ec.message() : std::string{}));
    }
    const bool destinationExists = std::filesystem::exists(request.destinationPath, ec);
    if (ec) return failure(request, "Cannot inspect destination: " + ec.message());
    if (destinationExists) {
        const bool sameFile = std::filesystem::equivalent(
            request.sourcePath, request.destinationPath, ec);
        if (ec) return failure(request, "Cannot compare source and destination: " + ec.message());
        if (sameFile) {
            return failure(request, "Source and destination must be different files");
        }
    }
    if (destinationExists && options.existingOutputPolicy == ExistingOutputPolicy::FailIfExists) {
        return failure(request, "Destination already exists");
    }

    reportProgress(progress, jobIndex, jobCount, request,
        AudioTranscodeStage::Started, AudioTranscodeExecutionPath::None);
    if (stopToken.stop_requested()) {
        return cancelled(request, AudioTranscodeExecutionPath::None);
    }

    AudioReader reader;
    auto sourceFormat = reader.readFormat(request.sourcePath);
    if (!sourceFormat) return failure(request, sourceFormat.error().message);
    if (sourceFormat->sampleRateHz <= 0 || sourceFormat->channelCount <= 0 ||
        sourceFormat->channelCount > 8 ||
        sourceFormat->totalSampleFrames < 0) {
        return failure(request, "Source reports an invalid audio format");
    }

    AudioMetadata metadata;
    if (options.preserveMetadata) {
        auto readMetadata = reader.readMetadata(request.sourcePath);
        if (!readMetadata) return failure(request, readMetadata.error().message);
        metadata = std::move(*readMetadata);
    }
    if (stopToken.stop_requested()) return cancelled(request, AudioTranscodeExecutionPath::None);

    const bool canStream = supportsStreaming(*sourceFormat, options, metadata);
    if (options.mode == AudioTranscodeMode::StreamingOnly && !canStream) {
        return failure(request,
            "This source, metadata, or option combination cannot use the streaming path");
    }
    const bool useStreaming =
        options.mode != AudioTranscodeMode::BufferedOnly && canStream;
    const auto executionPath = useStreaming
        ? AudioTranscodeExecutionPath::Streaming
        : AudioTranscodeExecutionPath::Buffered;

    uint64_t memoryEstimate = 0;
    std::string memoryEstimateError;
    if (!useStreaming &&
        !estimateBufferedBytes(
            *sourceFormat, request.sourcePath, options, memoryEstimate, memoryEstimateError)) {
        return failure(request, memoryEstimateError, executionPath);
    }
    (void)memoryEstimate;
    if (stopToken.stop_requested()) return cancelled(request, executionPath);

    auto temporaryPath = makeTemporaryPath(request.destinationPath);
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (!std::filesystem::exists(temporaryPath, ec) && !ec) break;
        if (ec) return failure(request, "Cannot inspect temporary output path: " + ec.message(), executionPath);
        temporaryPath = makeTemporaryPath(request.destinationPath);
    }
    if (std::filesystem::exists(temporaryPath, ec) || ec) {
        return failure(request, "Could not allocate a unique temporary output path", executionPath);
    }
    TemporaryFile temporary(temporaryPath);

    reportProgress(progress, jobIndex, jobCount, request,
        AudioTranscodeStage::Reading, executionPath);
    if (stopToken.stop_requested()) return cancelled(request, executionPath);

    if (useStreaming) {
        AudioStream input;
        AudioStreamConfig streamConfig;
        streamConfig.targetSampleRateHz = options.targetSampleRateHz;
        auto openedInput = input.open(request.sourcePath, streamConfig);
        if (!openedInput) return failure(request, openedInput.error().message, executionPath);
        const auto outputStreamFormat = fileFormat(options.outputFormat);
        AudioWriteStream output;
        auto openedOutput = output.open(
            temporary.path(), outputStreamFormat,
            input.getFormat().sampleRateHz, input.getFormat().channelCount,
            streamQuality(options.outputFormat, options, input.getFormat().sampleRateHz));
        if (!openedOutput) return failure(request, openedOutput.error().message, executionPath);

        const uint64_t totalFrames = input.getFormat().totalSampleFrames > 0
            ? static_cast<uint64_t>(input.getFormat().totalSampleFrames) : 0;
        uint64_t processedFrames = 0;
        while (!stopToken.stop_requested()) {
            auto chunk = input.readChunk();
            if (!chunk) {
                if (output.isOpen()) {
                    auto closeResult = output.close();
                    if (!closeResult) {
                        return failure(request, chunk.error().message + "; output finalization failed: " +
                            closeResult.error().message, executionPath);
                    }
                }
                return failure(request, chunk.error().message, executionPath);
            }
            if (chunk->empty()) break;
            const auto channels = static_cast<size_t>(input.getFormat().channelCount);
            if (channels == 0 || chunk->size() % channels != 0) {
                const std::string message = "Decoded stream returned an invalid interleaved chunk";
                if (output.isOpen()) {
                    auto closeResult = output.close();
                    if (!closeResult) {
                        return failure(request, message + "; output finalization failed: " +
                            closeResult.error().message, executionPath);
                    }
                }
                return failure(request, message, executionPath);
            }
            const auto frameCount = chunk->size() / channels;
            auto written = output.writeChunk(chunk->data(), frameCount);
            if (!written) {
                std::string message = written.error().message;
                if (output.isOpen()) {
                    auto closeResult = output.close();
                    if (!closeResult) {
                        message += "; output finalization failed: " + closeResult.error().message;
                    }
                }
                return failure(request, message, executionPath);
            }
            processedFrames += frameCount;
            reportProgress(progress, jobIndex, jobCount, request,
                AudioTranscodeStage::Writing, executionPath, processedFrames, totalFrames);
        }

        if (stopToken.stop_requested()) {
            if (output.isOpen()) {
                auto closeResult = output.close();
                if (!closeResult) {
                    auto result = cancelled(request, executionPath);
                    result.warning = "Partial output finalization failed: " + closeResult.error().message;
                    return result;
                }
            }
            return cancelled(request, executionPath);
        }
        auto closed = output.close();
        if (!closed) return failure(request, closed.error().message, executionPath);
        const AudioFormat outputFormat =
            describeOutputFormat(input.getFormat(), options);

        if (stopToken.stop_requested()) return cancelled(request, executionPath);
        std::string warning;
        auto committed = commitTemporaryFile(
            temporary.path(), request.destinationPath, options.existingOutputPolicy,
            warning);
        if (!committed) return failure(request, committed.error().message, executionPath);
        temporary.markCommitted();

        AudioTranscodeResult result;
        result.status = AudioTranscodeStatus::Succeeded;
        result.executionPath = executionPath;
        result.sourcePath = request.sourcePath;
        result.destinationPath = request.destinationPath;
        result.sourceFormat = *sourceFormat;
        result.outputFormat = outputFormat;
        result.warning = std::move(warning);
        return result;
    }

    ReadOptions readOptions;
    readOptions.targetSampleRateHz = options.targetSampleRateHz;
    readOptions.targetChannelCount = options.targetChannelCount;
    auto audio = reader.readFile(request.sourcePath, readOptions);
    if (!audio) return failure(request, audio.error().message, executionPath);
    if (stopToken.stop_requested()) return cancelled(request, executionPath);

    reportProgress(progress, jobIndex, jobCount, request,
        AudioTranscodeStage::Encoding, executionPath);
    if (stopToken.stop_requested()) return cancelled(request, executionPath);
    AudioWriter writer;
    const AudioMetadata* metadataPtr =
        options.preserveMetadata && !metadata.isEmpty() ? &metadata : nullptr;
    Expected<std::vector<uint8_t>, AudioError> encoded =
        makeUnexpected(AudioError{"Unsupported output format", 0});
    auto flacOptions = options.flac;
    flacOptions.container = options.outputFormat == AudioTranscodeOutputFormat::OggFlac
        ? flac::FlacContainer::Ogg : flac::FlacContainer::Native;
    switch (options.outputFormat) {
        case AudioTranscodeOutputFormat::Wav:
            encoded = writer.encodeWav(*audio, options.wavBitDepth, metadataPtr);
            break;
        case AudioTranscodeOutputFormat::Mp3:
            encoded = writer.encodeMp3(*audio, options.mp3, metadataPtr);
            break;
        case AudioTranscodeOutputFormat::Flac:
        case AudioTranscodeOutputFormat::OggFlac:
            encoded = writer.encodeFlac(
                *audio, options.flacBitDepth, metadataPtr, flacOptions);
            break;
        case AudioTranscodeOutputFormat::OggVorbis:
            encoded = writer.encodeVorbis(*audio, options.vorbis, metadataPtr);
            break;
    }
    if (!encoded) return failure(request, encoded.error().message, executionPath);
    if (stopToken.stop_requested()) return cancelled(request, executionPath);

    reportProgress(progress, jobIndex, jobCount, request,
        AudioTranscodeStage::Writing, executionPath);
    if (stopToken.stop_requested()) return cancelled(request, executionPath);
    auto written = writer.writeToFile(temporary.path(), *encoded);
    if (!written) return failure(request, written.error().message, executionPath);
    if (stopToken.stop_requested()) return cancelled(request, executionPath);

    std::string warning;
    auto committed = commitTemporaryFile(
        temporary.path(), request.destinationPath, options.existingOutputPolicy, warning);
    if (!committed) return failure(request, committed.error().message, executionPath);
    temporary.markCommitted();

    AudioTranscodeResult result;
    result.status = AudioTranscodeStatus::Succeeded;
    result.executionPath = executionPath;
    result.sourcePath = request.sourcePath;
    result.destinationPath = request.destinationPath;
    result.sourceFormat = *sourceFormat;
    result.outputFormat = describeOutputFormat(audio->format, options);
    if (options.preserveMetadata) {
        appendWarning(result.warning, metadataWarning(options.outputFormat, metadata));
    }
    appendWarning(result.warning, warning);
    return result;
}

} // namespace

std::span<const AudioTranscodeOutputFormat> AudioTranscoder::supportedOutputFormats() noexcept {
    return kOutputFormats;
}

AudioTranscodeResult AudioTranscoder::transcode(
    const AudioTranscodeRequest& request,
    std::stop_token stopToken,
    const AudioTranscodeProgressCallback& progress) const
{
    auto result = transcodeOne(request, stopToken, progress, 1, 1);
    if (progress) {
        reportProgress(progress, 1, 1, request,
            terminalStage(result.status), result.executionPath);
    }
    return result;
}

AudioTranscodeBatchResult AudioTranscoder::transcodeBatch(
    std::span<const AudioTranscodeRequest> requests,
    std::stop_token stopToken,
    const AudioTranscodeProgressCallback& progress) const
{
    AudioTranscodeBatchResult batch;
    batch.results.reserve(requests.size());
    for (size_t i = 0; i < requests.size(); ++i) {
        if (stopToken.stop_requested()) {
            batch.cancelled = true;
            for (; i < requests.size(); ++i) {
                auto result = cancelled(requests[i], AudioTranscodeExecutionPath::None);
                reportProgress(progress, i + 1, requests.size(), requests[i],
                    terminalStage(result.status), result.executionPath);
                batch.results.push_back(std::move(result));
            }
            break;
        }
        auto result = transcodeOne(requests[i], stopToken, progress, i + 1, requests.size());
        reportProgress(progress, i + 1, requests.size(), requests[i],
            terminalStage(result.status), result.executionPath);
        if (result.status == AudioTranscodeStatus::Cancelled) {
            batch.cancelled = true;
            batch.results.push_back(std::move(result));
            for (++i; i < requests.size(); ++i) {
                auto pending = cancelled(requests[i], AudioTranscodeExecutionPath::None);
                reportProgress(progress, i + 1, requests.size(), requests[i],
                    terminalStage(pending.status), pending.executionPath);
                batch.results.push_back(std::move(pending));
            }
            break;
        }
        batch.results.push_back(std::move(result));
    }
    return batch;
}

} // namespace audio_io
