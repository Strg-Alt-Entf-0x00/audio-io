// audio_reader.cpp - Main audio reader implementation
// Part of audio-io-1.0.0
// Cross-platform, C++20

#include "audio_io/audio_reader.h"
#include "resampler/sinc_resampler.h"
#include "wave/wave_decoder.h"
#include "mp3/mpeg_layer3_codec.h"
#include "metadata/id3v2_reader.h"
#include "metadata/riff_metadata_reader.h"
#include "metadata/flac_metadata_adapter.h"
#include "audio_io/flac.h"
#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cmath>
#include <fstream>
#include <limits>
#include <utility>

namespace audio_io {
namespace {

AudioFormat makeFlacAudioFormat(const flac::FlacFormat& flacFormat) {
    AudioFormat format{};
    format.sampleRateHz = flacFormat.sampleRateHz;
    format.channelCount = flacFormat.channelCount;
    format.sampleFormat = flacFormat.bitDepth <= 8 ? SampleFormat::Int8
        : flacFormat.bitDepth <= 16 ? SampleFormat::Int16
        : flacFormat.bitDepth <= 24 ? SampleFormat::Int24
                                    : SampleFormat::Int32;
    format.fileFormat = FileFormat::Flac;
    format.bitDepth = flacFormat.bitDepth;
    format.bitrateKbps = 0;
    format.isVbr = false;
    format.totalSampleFrames = static_cast<int64_t>(flacFormat.totalSampleFrames);
    return format;
}

AudioError toAudioError(const flac::FlacError& error) {
    return AudioError{error.message, error.systemErrorCode};
}

} // namespace

// Detect file format from extension
FileFormat AudioReader::detectFileFormat(const std::filesystem::path& filePath) {
    std::string ext = filePath.extension().string();
    
    if (ext.empty()) {
        return FileFormat::Unknown;
    }

    // Remove leading dot and convert to lowercase
    if (ext[0] == '.') {
        ext = ext.substr(1);
    }
    
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

    if (ext == "wav" || ext == "wave") return FileFormat::Wave;
    if (ext == "mp3")                   return FileFormat::Mp3;
    if (ext == "flac" || ext == "oga" || ext == "ogg") return FileFormat::Flac;

    return FileFormat::Unknown;
}

// Apply ReadOptions to decoded AudioData
AudioError AudioReader::applyReadOptions(AudioData& audioData, const ReadOptions& opts) {
    const int native_channels   = audioData.format.channelCount;
    const int native_rate       = audioData.format.sampleRateHz;
    const int target_channels   = (opts.targetChannelCount > 0) ? opts.targetChannelCount : native_channels;
    const int target_rate       = (opts.targetSampleRateHz > 0) ? opts.targetSampleRateHz : native_rate;

    // Step 1: Channel conversion (before resampling = cheaper)
    if (target_channels != native_channels) {
        if (native_channels == 2 && target_channels == 1) {
            // Stereo -> Mono
            const size_t frame_count = audioData.samples.size() / 2;
            audioData.samples = resampler::stereo_to_mono(audioData.samples.data(), frame_count);
            audioData.format.channelCount = 1;
            audioData.format.totalSampleFrames = static_cast<int64_t>(frame_count);
        } else if (native_channels == 1 && target_channels == 2) {
            // Mono -> Stereo
            const size_t frame_count = audioData.samples.size();
            audioData.samples = resampler::mono_to_stereo(audioData.samples.data(), frame_count);
            audioData.format.channelCount = 2;
            audioData.format.totalSampleFrames = static_cast<int64_t>(frame_count);
        } else {
            return AudioError{
                "Unsupported channel conversion: " +
                std::to_string(native_channels) + " -> " +
                std::to_string(target_channels) +
                " (supported: stereo->mono, mono->stereo)",
                0
            };
        }
    }

    // Step 2: Resampling
    if (target_rate != audioData.format.sampleRateHz) {
        const int channels = audioData.format.channelCount;
        const size_t frames_in = static_cast<size_t>(audioData.format.totalSampleFrames);

        if (channels == 1) {
            // Mono: resample directly
            audioData.samples = resampler::resample_mono(
                audioData.samples.data(), frames_in, audioData.format.sampleRateHz, target_rate);
        } else {
            // Multi-channel: resample each channel independently, re-interleave
            std::vector<float> deinterleaved_ch(frames_in);
            std::vector<std::vector<float>> resampled_channels(channels);

            for (int ch = 0; ch < channels; ++ch) {
                for (size_t f = 0; f < frames_in; ++f) {
                    deinterleaved_ch[f] = audioData.samples[f * channels + ch];
                }
                resampled_channels[ch] = resampler::resample_mono(
                    deinterleaved_ch.data(), frames_in, audioData.format.sampleRateHz, target_rate);
            }

            const size_t frames_out = resampled_channels[0].size();
            std::vector<float> resampled(frames_out * channels);
            for (int ch = 0; ch < channels; ++ch) {
                for (size_t f = 0; f < frames_out; ++f) {
                    resampled[f * channels + ch] = resampled_channels[ch][f];
                }
            }
            audioData.samples = std::move(resampled);
        }

        audioData.format.sampleRateHz = target_rate;
        audioData.format.totalSampleFrames = static_cast<int64_t>(audioData.samples.size() / channels);
    }

    return AudioError{"", 0};  // Success
}

// ============================================================================
// Public API
// ============================================================================

Expected<AudioFormat, AudioError> AudioReader::readFormat(const std::filesystem::path& filePath) {
    FileFormat format = detectFileFormat(filePath);
    
    switch (format) {
        case FileFormat::Wave: return readWaveFormat(filePath);
        case FileFormat::Mp3:  return readMp3Format(filePath);
        case FileFormat::Flac: return readFlacFormat(filePath);
        default:
            return makeUnexpected(AudioError{
                "Unsupported audio file format (supported: WAV, MP3, FLAC)", 0});
    }
}

Expected<AudioData, AudioError> AudioReader::readFile(
    const std::filesystem::path& filePath,
    const ReadOptions& opts)
{
    FileFormat fmt = detectFileFormat(filePath);

    Expected<AudioData, AudioError> result = makeUnexpected(
        AudioError{"Unsupported audio file format (supported: WAV, MP3, FLAC)", 0});

    switch (fmt) {
        case FileFormat::Wave: result = readWaveFile(filePath); break;
        case FileFormat::Mp3:  result = readMp3File(filePath);  break;
        case FileFormat::Flac: result = readFlacFile(filePath); break;
        default: return result;
    }

    if (!result.has_value()) return result;

    // Apply channel conversion and resampling if requested
    const bool needs_channel = (opts.targetChannelCount > 0 &&
                                opts.targetChannelCount != result.value().format.channelCount);
    const bool needs_resample = (opts.targetSampleRateHz > 0 &&
                                 opts.targetSampleRateHz != result.value().format.sampleRateHz);

    if (needs_channel || needs_resample) {
        AudioError err = applyReadOptions(result.value(), opts);
        if (!err.message.empty()) {
            return makeUnexpected(err);
        }
    }

    return result;
}

// ============================================================================
// Format-specific readers (delegates)
// ============================================================================

Expected<AudioData, AudioError> AudioReader::readWaveFile(const std::filesystem::path& filePath) {
    wave::WaveDecoder decoder;
    return decoder.decode(filePath);
}

Expected<AudioFormat, AudioError> AudioReader::readWaveFormat(const std::filesystem::path& filePath) {
    wave::WaveDecoder decoder;
    return decoder.readFormat(filePath);
}

Expected<AudioData, AudioError> AudioReader::readMp3File(const std::filesystem::path& filePath) {
    mp3::Mp3Codec decoder;
    return decoder.decode(filePath);
}

Expected<AudioFormat, AudioError> AudioReader::readMp3Format(const std::filesystem::path& filePath) {
    mp3::Mp3Codec decoder;
    return decoder.readFormat(filePath);
}

Expected<AudioData, AudioError> AudioReader::readFlacFile(
    const std::filesystem::path& filePath) {
    flac::FlacCodec decoder;
    auto result = decoder.decode(filePath);
    if (!result) return makeUnexpected(toAudioError(result.error()));

    AudioData audio;
    audio.samples = std::move(result->samples);
    audio.format = makeFlacAudioFormat(result->format);
    return audio;
}

Expected<AudioFormat, AudioError> AudioReader::readFlacFormat(
    const std::filesystem::path& filePath) {
    flac::FlacCodec decoder;
    auto result = decoder.readFormat(filePath);
    if (!result) return makeUnexpected(toAudioError(result.error()));
    return makeFlacAudioFormat(*result);
}

// ============================================================================
// Metadata
// ============================================================================

Expected<AudioMetadata, AudioError> AudioReader::readMetadata(const std::filesystem::path& filePath) {
    FileFormat format = detectFileFormat(filePath);

    std::error_code fileStatusError;
    if (!std::filesystem::is_regular_file(filePath, fileStatusError)) {
        return makeUnexpected(AudioError{
            fileStatusError
                ? "Unable to inspect audio file for metadata"
                : "Metadata input is not a regular file",
            fileStatusError.value()});
    }

    {
        errno = 0;
        std::ifstream input(filePath, std::ios::binary);
        if (!input) {
            return makeUnexpected(AudioError{
                "Unable to open audio file for metadata reading", errno});
        }
    }

    AudioMetadata metadata{};

    switch (format) {
        case FileFormat::Mp3: {
            auto metadataOpt = metadata::Id3v2Reader::readFromFile(filePath);
            if (metadataOpt) metadata = *metadataOpt;
            break;
        }
        case FileFormat::Wave: {
            auto metadataOpt = metadata::RiffMetadataReader::readFromFile(filePath);
            if (metadataOpt) metadata = *metadataOpt;
            break;
        }
        case FileFormat::Flac: {
            flac::FlacCodec codec;
            auto flacMetadata = codec.readMetadata(filePath);
            if (!flacMetadata) {
                return makeUnexpected(toAudioError(flacMetadata.error()));
            }
            auto converted = metadata::fromFlacMetadata(*flacMetadata);
            if (!converted) return makeUnexpected(converted.error());
            metadata = std::move(*converted);
            break;
        }
        default:
            return makeUnexpected(AudioError{
                "Unsupported file format for metadata reading", 0});
    }

    // Populate duration from format if not in tags
    if (metadata.durationMs == 0) {
        auto formatResult = readFormat(filePath);
        if (formatResult.has_value()) {
            const double durationMs =
                formatResult.value().durationSeconds() * 1000.0;
            if (std::isfinite(durationMs) && durationMs >= 0.0
                && durationMs <= std::numeric_limits<int>::max()) {
                metadata.durationMs = static_cast<int>(durationMs);
            }
        }
    }

    return metadata;
}

} // namespace audio_io
