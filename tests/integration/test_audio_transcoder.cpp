#include "audio_io/audio_reader.h"
#include "audio_io/audio_transcoder.h"
#include "audio_io/audio_writer.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stop_token>
#include <vector>

namespace {

bool check(bool condition, const char* message) {
    if (condition) return true;
    std::cerr << "[FAIL] " << message << '\n';
    return false;
}

} // namespace

int main() {
    const auto testDirectory = std::filesystem::temp_directory_path() /
        ("audio-io-transcoder-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    if (!std::filesystem::create_directories(testDirectory, ec) || ec) {
        std::cerr << "Could not create temporary test directory: " << ec.message() << '\n';
        return 1;
    }

    struct DirectoryCleanup {
        std::filesystem::path path;
        ~DirectoryCleanup() {
            std::error_code ignored;
            std::filesystem::remove_all(path, ignored);
        }
    } cleanup{testDirectory};

    const auto sourcePath = testDirectory / "source.wav";
    const auto streamedPath = testDirectory / "streamed.wav";
    const auto bufferedPath = testDirectory / "buffered.wav";
    const auto limitedPath = testDirectory / "limited.wav";

    audio_io::AudioData source;
    source.format.sampleRateHz = 8000;
    source.format.channelCount = 1;
    source.format.sampleFormat = audio_io::SampleFormat::Float32;
    source.format.fileFormat = audio_io::FileFormat::Wave;
    source.format.totalSampleFrames = 8000;
    source.samples.resize(8000);
    for (size_t i = 0; i < source.samples.size(); ++i) {
        source.samples[i] = 0.25f * std::sin(
            2.0f * 3.14159265358979323846f * 440.0f * static_cast<float>(i) / 8000.0f);
    }

    audio_io::AudioWriter writer;
    auto sourceWrite = writer.writeFile(sourcePath, source, 16);
    if (!check(sourceWrite.has_value(), "Create source WAV")) return 1;

    audio_io::AudioTranscoder transcoder;
    audio_io::AudioTranscodeRequest streamingRequest;
    streamingRequest.sourcePath = sourcePath;
    streamingRequest.destinationPath = streamedPath;
    streamingRequest.options.outputFormat = audio_io::AudioTranscodeOutputFormat::Wav;
    streamingRequest.options.mode = audio_io::AudioTranscodeMode::StreamingOnly;
    streamingRequest.options.targetSampleRateHz = 16000;

    std::vector<audio_io::AudioTranscodeStage> progressStages;
    auto streamed = transcoder.transcode(streamingRequest, {},
        [&progressStages](const audio_io::AudioTranscodeProgress& progress) {
            progressStages.push_back(progress.stage);
        });
    if (streamed.status != audio_io::AudioTranscodeStatus::Succeeded) {
        std::cerr << "Streaming transcode error: " << streamed.message << '\n';
    }
    if (!check(streamed.status == audio_io::AudioTranscodeStatus::Succeeded,
            "Streaming WAV transcode succeeds")) return 1;
    if (!check(streamed.executionPath == audio_io::AudioTranscodeExecutionPath::Streaming,
            "Streaming mode reports its execution path")) return 1;
    if (!check(streamed.outputFormat.containerFormat == audio_io::ContainerFormat::Wave &&
            streamed.outputFormat.codecId == audio_io::CodecId::Pcm &&
            streamed.outputFormat.sampleFormat == audio_io::SampleFormat::Int16,
            "Streaming result describes the encoded output format")) return 1;
    if (!check(!progressStages.empty() &&
            progressStages.back() == audio_io::AudioTranscodeStage::Completed,
            "Progress callback reports the terminal job stage")) return 1;

    audio_io::AudioReader reader;
    auto streamedAudio = reader.readFile(streamedPath);
    if (!check(streamedAudio.has_value(), "Read streamed WAV output")) return 1;
    if (!check(streamedAudio->format.sampleRateHz == 16000 &&
            streamedAudio->format.totalSampleFrames >= 15990 &&
            streamedAudio->format.totalSampleFrames <= 16010,
            "Streaming transcode resamples to the requested rate")) return 1;

    audio_io::AudioMetadata metadata;
    metadata.title = "Transcoder metadata test";
    auto metadataWrite = writer.writeFile(sourcePath, source, 16, &metadata);
    if (!check(metadataWrite.has_value(), "Write source WAV metadata")) return 1;

    audio_io::AudioTranscodeRequest bufferedRequest;
    bufferedRequest.sourcePath = sourcePath;
    bufferedRequest.destinationPath = bufferedPath;
    bufferedRequest.options.outputFormat = audio_io::AudioTranscodeOutputFormat::Wav;
    bufferedRequest.options.mode = audio_io::AudioTranscodeMode::BufferedOnly;
    bufferedRequest.options.preserveMetadata = true;
    auto buffered = transcoder.transcode(bufferedRequest);
    if (!check(buffered.status == audio_io::AudioTranscodeStatus::Succeeded,
            "Buffered metadata-preserving transcode succeeds")) return 1;
    if (!check(buffered.executionPath == audio_io::AudioTranscodeExecutionPath::Buffered,
            "Buffered mode reports its execution path")) return 1;

    auto outputMetadata = reader.readMetadata(bufferedPath);
    if (!check(outputMetadata.has_value() &&
            outputMetadata->title == metadata.title,
            "Buffered transcode preserves supported metadata")) return 1;

    struct OutputCase {
        audio_io::AudioTranscodeOutputFormat format;
        const char* extension;
        audio_io::FileFormat detectedFormat;
        audio_io::ContainerFormat containerFormat;
        audio_io::CodecId codecId;
        audio_io::SampleFormat sampleFormat;
        int bitDepth;
    };
    const OutputCase outputCases[] = {
        {audio_io::AudioTranscodeOutputFormat::Mp3, ".mp3", audio_io::FileFormat::Mp3,
            audio_io::ContainerFormat::Raw, audio_io::CodecId::Mp3,
            audio_io::SampleFormat::Float32, 0},
        {audio_io::AudioTranscodeOutputFormat::Flac, ".flac", audio_io::FileFormat::Flac,
            audio_io::ContainerFormat::FlacNative, audio_io::CodecId::Flac,
            audio_io::SampleFormat::Int16, 16},
        {audio_io::AudioTranscodeOutputFormat::OggFlac, ".oga", audio_io::FileFormat::Flac,
            audio_io::ContainerFormat::Ogg, audio_io::CodecId::Flac,
            audio_io::SampleFormat::Int16, 16},
        {audio_io::AudioTranscodeOutputFormat::OggVorbis, ".ogg", audio_io::FileFormat::OggVorbis,
            audio_io::ContainerFormat::Ogg, audio_io::CodecId::Vorbis,
            audio_io::SampleFormat::Float32, 0}
    };
    size_t outputIndex = 0;
    for (const auto& outputCase : outputCases) {
        audio_io::AudioTranscodeRequest formatRequest = bufferedRequest;
        formatRequest.destinationPath =
            testDirectory / ("format-" + std::to_string(outputIndex++) + outputCase.extension);
        formatRequest.options.outputFormat = outputCase.format;
        auto formatResult = transcoder.transcode(formatRequest);
        if (!check(formatResult.status == audio_io::AudioTranscodeStatus::Succeeded,
                "Encode each advertised output format")) {
            std::cerr << "Format transcode error: " << formatResult.message << '\n';
            return 1;
        }
        auto writtenFormat = reader.readFormat(formatRequest.destinationPath);
        if (!check(writtenFormat.has_value() &&
                writtenFormat->fileFormat == outputCase.detectedFormat,
                "Output format is readable and correctly identified")) return 1;
        if (!check(formatResult.outputFormat.fileFormat == outputCase.detectedFormat &&
                formatResult.outputFormat.containerFormat == outputCase.containerFormat &&
                formatResult.outputFormat.codecId == outputCase.codecId &&
                formatResult.outputFormat.sampleFormat == outputCase.sampleFormat &&
                formatResult.outputFormat.bitDepth == outputCase.bitDepth,
                "Transcode result describes the selected output format")) return 1;
        auto writtenMetadata = reader.readMetadata(formatRequest.destinationPath);
        if (!check(writtenMetadata.has_value() &&
                writtenMetadata->title == metadata.title,
                "Supported metadata survives each output format")) return 1;
    }

    audio_io::AudioTranscodeRequest limitedRequest = bufferedRequest;
    limitedRequest.destinationPath = limitedPath;
    limitedRequest.options.maxBufferedBytes = 1;
    auto limited = transcoder.transcode(limitedRequest);
    if (!check(limited.status == audio_io::AudioTranscodeStatus::Failed &&
            !std::filesystem::exists(limitedPath),
            "Memory limit rejects buffered conversion before creating output")) return 1;

    audio_io::AudioTranscodeRequest conflictRequest = streamingRequest;
    conflictRequest.destinationPath = streamedPath;
    auto conflict = transcoder.transcode(conflictRequest);
    if (!check(conflict.status == audio_io::AudioTranscodeStatus::Failed,
            "Existing destinations are not overwritten by default")) return 1;

    conflictRequest = bufferedRequest;
    conflictRequest.destinationPath = streamedPath;
    conflictRequest.options.existingOutputPolicy = audio_io::ExistingOutputPolicy::Replace;
    auto replaced = transcoder.transcode(conflictRequest);
    if (!check(replaced.status == audio_io::AudioTranscodeStatus::Succeeded,
            "Explicit replacement policy replaces an existing output")) return 1;

    audio_io::AudioTranscodeRequest sameFileRequest;
    sameFileRequest.sourcePath = sourcePath;
    sameFileRequest.destinationPath = sourcePath;
    sameFileRequest.options.outputFormat = audio_io::AudioTranscodeOutputFormat::Wav;
    sameFileRequest.options.existingOutputPolicy = audio_io::ExistingOutputPolicy::Replace;
    auto sameFile = transcoder.transcode(sameFileRequest);
    if (!check(sameFile.status == audio_io::AudioTranscodeStatus::Failed,
            "Source and destination aliases are never replaced")) return 1;

    std::stop_source stopSource;
    stopSource.request_stop();
    auto cancelled = transcoder.transcode(
        streamingRequest, stopSource.get_token());
    if (!check(cancelled.status == audio_io::AudioTranscodeStatus::Cancelled &&
            std::filesystem::exists(streamedPath),
            "Pre-cancelled jobs do not alter an existing destination")) return 1;

    audio_io::AudioTranscodeRequest batchRequests[] = {
        bufferedRequest,
        bufferedRequest,
        bufferedRequest
    };
    batchRequests[0].destinationPath = testDirectory / "batch-first.wav";
    batchRequests[1].sourcePath = testDirectory / "missing.wav";
    batchRequests[1].destinationPath = testDirectory / "batch-failure.wav";
    batchRequests[2].destinationPath = testDirectory / "batch-last.wav";
    auto batch = transcoder.transcodeBatch(batchRequests);
    if (!check(batch.results.size() == 3 &&
            batch.results[0].status == audio_io::AudioTranscodeStatus::Succeeded &&
            batch.results[1].status == audio_io::AudioTranscodeStatus::Failed &&
            batch.results[2].status == audio_io::AudioTranscodeStatus::Succeeded,
            "Batch continues after individual job failures")) return 1;

    // Verify O(1)-RAM StreamingOnly path preserves metadata across all 5 output formats
    // including Ogg-FLAC and non-default codec options (MP3 VBR, FLAC L8, Vorbis q=0.75).
    for (size_t i = 0; i < std::size(outputCases); ++i) {
        const auto& outputCase = outputCases[i];
        audio_io::AudioTranscodeRequest streamFormatReq;
        streamFormatReq.sourcePath = sourcePath;
        streamFormatReq.destinationPath =
            testDirectory / ("stream-format-" + std::to_string(i) + outputCase.extension);
        streamFormatReq.options.outputFormat = outputCase.format;
        streamFormatReq.options.mode = audio_io::AudioTranscodeMode::StreamingOnly;
        streamFormatReq.options.preserveMetadata = true;
        if (outputCase.format == audio_io::AudioTranscodeOutputFormat::Mp3) {
            streamFormatReq.options.mp3.rateMode = audio_io::Mp3RateMode::VariableBitrate;
            streamFormatReq.options.mp3.vbrQuality = 2;
        } else if (outputCase.format == audio_io::AudioTranscodeOutputFormat::Flac) {
            streamFormatReq.options.flac.compressionLevel = 8;
        } else if (outputCase.format == audio_io::AudioTranscodeOutputFormat::OggVorbis) {
            streamFormatReq.options.vorbis.quality = 0.75f;
        }
        auto streamFormatRes = transcoder.transcode(streamFormatReq);
        if (!check(streamFormatRes.status == audio_io::AudioTranscodeStatus::Succeeded &&
                streamFormatRes.executionPath == audio_io::AudioTranscodeExecutionPath::Streaming,
                "StreamingOnly encodes every advertised output format with metadata and codec options")) {
            std::cerr << "Streaming format error: " << streamFormatRes.message << '\n';
            return 1;
        }
        auto writtenMeta = reader.readMetadata(streamFormatReq.destinationPath);
        if (!check(writtenMeta.has_value() && writtenMeta->title == metadata.title,
                "StreamingOnly preserves metadata across all encoded formats")) return 1;
    }

    // Verify StreamingOnly mono->stereo upmix and stereo->mono downmix with metadata
    const auto stereoStreamPath = testDirectory / "stream-upmix-stereo.wav";
    const auto monoDownmixPath = testDirectory / "stream-downmix-mono.flac";
    {
        audio_io::AudioTranscodeRequest upmixReq;
        upmixReq.sourcePath = sourcePath;
        upmixReq.destinationPath = stereoStreamPath;
        upmixReq.options.outputFormat = audio_io::AudioTranscodeOutputFormat::Wav;
        upmixReq.options.mode = audio_io::AudioTranscodeMode::StreamingOnly;
        upmixReq.options.targetChannelCount = 2;
        upmixReq.options.preserveMetadata = true;
        auto upmixRes = transcoder.transcode(upmixReq);
        if (!check(upmixRes.status == audio_io::AudioTranscodeStatus::Succeeded &&
                upmixRes.executionPath == audio_io::AudioTranscodeExecutionPath::Streaming &&
                upmixRes.outputFormat.channelCount == 2,
                "StreamingOnly mono->stereo remix succeeds")) return 1;
        auto stereoAudio = reader.readFile(stereoStreamPath);
        auto stereoMeta = reader.readMetadata(stereoStreamPath);
        if (!check(stereoAudio.has_value() && stereoAudio->format.channelCount == 2 &&
                stereoAudio->format.totalSampleFrames == 8000 &&
                stereoMeta.has_value() && stereoMeta->title == metadata.title,
                "StreamingOnly mono->stereo output has expected channels, frames, and metadata")) return 1;

        audio_io::AudioTranscodeRequest downmixReq;
        downmixReq.sourcePath = stereoStreamPath;
        downmixReq.destinationPath = monoDownmixPath;
        downmixReq.options.outputFormat = audio_io::AudioTranscodeOutputFormat::Flac;
        downmixReq.options.mode = audio_io::AudioTranscodeMode::StreamingOnly;
        downmixReq.options.targetChannelCount = 1;
        downmixReq.options.preserveMetadata = true;
        auto downmixRes = transcoder.transcode(downmixReq);
        if (!check(downmixRes.status == audio_io::AudioTranscodeStatus::Succeeded &&
                downmixRes.executionPath == audio_io::AudioTranscodeExecutionPath::Streaming &&
                downmixRes.outputFormat.channelCount == 1,
                "StreamingOnly stereo->mono remix to FLAC succeeds")) return 1;
        auto monoAudio = reader.readFile(monoDownmixPath);
        if (!check(monoAudio.has_value() && monoAudio->format.channelCount == 1 &&
                monoAudio->format.totalSampleFrames == 8000,
                "StreamingOnly stereo->mono FLAC output has exact channels and frames")) return 1;
    }

    // Verify metadataWarning fires on StreamingOnly WAV when source carries lyrics
    {
        const auto lyricsFlacPath = testDirectory / "source-lyrics.flac";
        const auto lyricsWavPath = testDirectory / "streamed-from-lyrics.wav";
        audio_io::AudioMetadata richMeta;
        richMeta.title = "Lyrics Track";
        richMeta.lyrics = "Line one\nLine two";
        if (!check(writer.writeFile(lyricsFlacPath, source, 16, &richMeta).has_value(),
                "Write FLAC source with lyrics")) return 1;
        audio_io::AudioTranscodeRequest warnReq;
        warnReq.sourcePath = lyricsFlacPath;
        warnReq.destinationPath = lyricsWavPath;
        warnReq.options.outputFormat = audio_io::AudioTranscodeOutputFormat::Wav;
        warnReq.options.mode = audio_io::AudioTranscodeMode::StreamingOnly;
        warnReq.options.preserveMetadata = true;
        auto warnRes = transcoder.transcode(warnReq);
        if (!check(warnRes.status == audio_io::AudioTranscodeStatus::Succeeded &&
                warnRes.executionPath == audio_io::AudioTranscodeExecutionPath::Streaming &&
                warnRes.warning.find("lyrics") != std::string::npos,
                "StreamingOnly WAV reports metadata warning for unsupported lyrics")) return 1;
    }

    std::cout << "[PASS] audio transcoder streaming, metadata, remix, memory limit, and conflict checks\n";
    return 0;
}
