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
#include <array>
#include <cerrno>
#include <cctype>
#include <cmath>
#include <cstring>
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
    switch (flacFormat.channelCount) {
        case 1: format.channelMask = 0x04u; break;
        case 2: format.channelMask = 0x03u; break;
        case 3: format.channelMask = 0x07u; break;
        case 4: format.channelMask = 0x33u; break;
        case 5: format.channelMask = 0x37u; break;
        case 6: format.channelMask = 0x3Fu; break;
        case 7: format.channelMask = 0x70Fu; break;
        case 8: format.channelMask = 0x63Fu; break;
        default: format.channelMask = 0u; break;
    }
    return format;
}

AudioError toAudioError(const flac::FlacError& error) {
    return AudioError{error.message, error.systemErrorCode};
}

bool parseMpegLayer3HeaderLength(const uint8_t* data, size_t avail, size_t& frameBytesOut) {
    if (avail < 4) return false;
    const uint32_t hdr = (static_cast<uint32_t>(data[0]) << 24) |
                         (static_cast<uint32_t>(data[1]) << 16) |
                         (static_cast<uint32_t>(data[2]) << 8) |
                         static_cast<uint32_t>(data[3]);
    if ((hdr & 0xFFE00000u) != 0xFFE00000u) return false;
    const int version = static_cast<int>((hdr >> 19) & 0x3u);
    const int layer = static_cast<int>((hdr >> 17) & 0x3u);
    const int brIdx = static_cast<int>((hdr >> 12) & 0xFu);
    const int srIdx = static_cast<int>((hdr >> 10) & 0x3u);
    if (version == 1 || layer != 1 || brIdx == 0 || brIdx == 15 || srIdx == 3) return false;

    static constexpr int kBaseSr[] = {44100, 48000, 32000};
    int sr = kBaseSr[srIdx];
    if (version == 2) sr /= 2;
    else if (version == 0) sr /= 4;

    static constexpr int kBr1[] = {32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
    static constexpr int kBr2[] = {8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
    const int br = (version == 3) ? kBr1[brIdx - 1] : kBr2[brIdx - 1];
    const int coeff = (version == 3) ? 144000 : 72000;
    const int pad = static_cast<int>((hdr >> 9) & 1u);
    const size_t frameBytes = static_cast<size_t>(coeff * br / sr + pad);
    if (frameBytes < 4) return false;
    frameBytesOut = frameBytes;
    return true;
}

FileFormat detectFormatFromExtension(const std::filesystem::path& filePath) {
    std::string ext = filePath.extension().string();
    if (ext.empty()) return FileFormat::Unknown;
    if (ext[0] == '.') ext = ext.substr(1);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == "wav" || ext == "wave") return FileFormat::Wave;
    if (ext == "mp3")                  return FileFormat::Mp3;
    if (ext == "flac" || ext == "oga" || ext == "ogg") return FileFormat::Flac;
    return FileFormat::Unknown;
}

// ITU-R BS.775 multi-channel downmix to stereo (unity-peak safe normalization).
std::vector<float> downmixSurroundToStereo(
    const float* input,
    size_t frameCount,
    int channels)
{
    constexpr float kInvSqrt2 = 0.7071067811865475f;
    std::vector<float> stereo(frameCount * 2);

    if (channels == 3) {
        // 3.0: L, R, C
        const float norm = 1.0f / (1.0f + kInvSqrt2);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * 3;
            const float c = kInvSqrt2 * s[2];
            stereo[f * 2 + 0] = (s[0] + c) * norm;
            stereo[f * 2 + 1] = (s[1] + c) * norm;
        }
    } else if (channels == 4) {
        // Quad: L, R, Ls, Rs
        const float norm = 1.0f / (1.0f + kInvSqrt2);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * 4;
            stereo[f * 2 + 0] = (s[0] + kInvSqrt2 * s[2]) * norm;
            stereo[f * 2 + 1] = (s[1] + kInvSqrt2 * s[3]) * norm;
        }
    } else if (channels == 5) {
        // 5.0: L, R, C, Ls, Rs
        const float norm = 1.0f / (1.0f + 2.0f * kInvSqrt2);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * 5;
            const float c = kInvSqrt2 * s[2];
            stereo[f * 2 + 0] = (s[0] + c + kInvSqrt2 * s[3]) * norm;
            stereo[f * 2 + 1] = (s[1] + c + kInvSqrt2 * s[4]) * norm;
        }
    } else if (channels == 6) {
        // 5.1: L, R, C, LFE, Ls, Rs (ITU-R BS.775 excludes LFE by default)
        const float norm = 1.0f / (1.0f + 2.0f * kInvSqrt2);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * 6;
            const float c = kInvSqrt2 * s[2];
            stereo[f * 2 + 0] = (s[0] + c + kInvSqrt2 * s[4]) * norm;
            stereo[f * 2 + 1] = (s[1] + c + kInvSqrt2 * s[5]) * norm;
        }
    } else if (channels == 7) {
        // 6.1: L, R, C, LFE, Bc, Ls, Rs
        const float norm = 1.0f / (1.0f + 2.0f * kInvSqrt2 + 0.5f);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * 7;
            const float c = kInvSqrt2 * s[2] + 0.5f * s[4];
            stereo[f * 2 + 0] = (s[0] + c + kInvSqrt2 * s[5]) * norm;
            stereo[f * 2 + 1] = (s[1] + c + kInvSqrt2 * s[6]) * norm;
        }
    } else if (channels == 8) {
        // 7.1: L, R, C, LFE, Lb, Rb, Ls, Rs
        const float norm = 1.0f / (1.0f + 3.0f * kInvSqrt2);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * 8;
            const float c = kInvSqrt2 * s[2];
            stereo[f * 2 + 0] = (s[0] + c + kInvSqrt2 * (s[4] + s[6])) * norm;
            stereo[f * 2 + 1] = (s[1] + c + kInvSqrt2 * (s[5] + s[7])) * norm;
        }
    } else {
        // Generic N-channel folddown
        const float invN = 1.0f / static_cast<float>(channels);
        for (size_t f = 0; f < frameCount; ++f) {
            const float* s = input + f * static_cast<size_t>(channels);
            float sumL = 0.0f;
            float sumR = 0.0f;
            for (int c = 0; c < channels; ++c) {
                if ((c & 1) == 0) sumL += s[c];
                else sumR += s[c];
            }
            stereo[f * 2 + 0] = sumL * (2.0f * invN);
            stereo[f * 2 + 1] = sumR * (2.0f * invN);
        }
    }
    return stereo;
}

} // namespace

// Detect container/codec from magic bytes
FileFormat AudioReader::detectFormat(std::span<const uint8_t> headerBytes) {
    const size_t n = headerBytes.size();
    const uint8_t* p = headerBytes.data();
    if (!p || n < 3) return FileFormat::Unknown;

    if (n >= 12 &&
        (std::memcmp(p, "RIFF", 4) == 0 || std::memcmp(p, "RF64", 4) == 0) &&
        std::memcmp(p + 8, "WAVE", 4) == 0) {
        return FileFormat::Wave;
    }
    if (n >= 4 && std::memcmp(p, "fLaC", 4) == 0) {
        return FileFormat::Flac;
    }
    if (n >= 4 && std::memcmp(p, "OggS", 4) == 0) {
        return FileFormat::Flac;
    }
    if (p[0] == 'I' && p[1] == 'D' && p[2] == '3') {
        return FileFormat::Mp3;
    }

    // Check for raw MPEG Layer III frame sync (verify 2 consecutive frames if buffer permits)
    const size_t scanLimit = std::min<size_t>(n, 4096);
    for (size_t off = 0; off + 4 <= scanLimit; ++off) {
        size_t frameLen = 0;
        if (!parseMpegLayer3HeaderLength(p + off, n - off, frameLen)) {
            continue;
        }
        if (off + frameLen + 4 <= n) {
            size_t nextLen = 0;
            if (parseMpegLayer3HeaderLength(p + off + frameLen, n - off - frameLen, nextLen)) {
                return FileFormat::Mp3;
            }
        } else if (off == 0 && frameLen <= n) {
            return FileFormat::Mp3;
        }
    }

    return FileFormat::Unknown;
}

// Detect file format from magic bytes first, then fallback to extension
FileFormat AudioReader::detectFileFormat(const std::filesystem::path& filePath) {
    std::ifstream file(filePath, std::ios::binary);
    if (file) {
        std::array<uint8_t, 4096> header{};
        file.read(reinterpret_cast<char*>(header.data()),
                  static_cast<std::streamsize>(header.size()));
        const std::streamsize got = file.gcount();
        if (got >= 3) {
            const FileFormat detected = detectFormat(
                std::span<const uint8_t>{header.data(), static_cast<size_t>(got)});
            if (detected != FileFormat::Unknown) {
                return detected;
            }
        }
    }
    return detectFormatFromExtension(filePath);
}

// Apply ReadOptions to decoded AudioData
AudioError AudioReader::applyReadOptions(AudioData& audioData, const ReadOptions& opts) {
    const int native_channels   = audioData.format.channelCount;
    const int native_rate       = audioData.format.sampleRateHz;
    const int target_channels   = (opts.targetChannelCount > 0) ? opts.targetChannelCount : native_channels;
    const int target_rate       = (opts.targetSampleRateHz > 0) ? opts.targetSampleRateHz : native_rate;

    // Step 1: Channel conversion (before resampling = cheaper)
    if (target_channels != native_channels) {
        const size_t frame_count = native_channels > 0
            ? audioData.samples.size() / static_cast<size_t>(native_channels)
            : 0;
        if (native_channels == 2 && target_channels == 1) {
            // Stereo -> Mono
            audioData.samples = resampler::stereo_to_mono(audioData.samples.data(), frame_count);
            audioData.format.channelCount = 1;
            audioData.format.channelMask = 0x04u;
            audioData.format.totalSampleFrames = static_cast<int64_t>(frame_count);
        } else if (native_channels == 1 && target_channels == 2) {
            // Mono -> Stereo
            audioData.samples = resampler::mono_to_stereo(audioData.samples.data(), frame_count);
            audioData.format.channelCount = 2;
            audioData.format.channelMask = 0x03u;
            audioData.format.totalSampleFrames = static_cast<int64_t>(frame_count);
        } else if (native_channels > 2 && target_channels == 2) {
            // Surround (3.0/4.0/5.0/5.1/6.1/7.1) -> Stereo via ITU-R BS.775
            audioData.samples = downmixSurroundToStereo(
                audioData.samples.data(), frame_count, native_channels);
            audioData.format.channelCount = 2;
            audioData.format.channelMask = 0x03u;
            audioData.format.totalSampleFrames = static_cast<int64_t>(frame_count);
        } else if (native_channels > 2 && target_channels == 1) {
            // Surround -> Stereo (ITU-R BS.775) -> Mono
            auto stereo = downmixSurroundToStereo(
                audioData.samples.data(), frame_count, native_channels);
            audioData.samples = resampler::stereo_to_mono(stereo.data(), frame_count);
            audioData.format.channelCount = 1;
            audioData.format.channelMask = 0x04u;
            audioData.format.totalSampleFrames = static_cast<int64_t>(frame_count);
        } else {
            return AudioError{
                "Unsupported channel conversion: " +
                std::to_string(native_channels) + " -> " +
                std::to_string(target_channels) +
                " (supported: stereo<->mono, surround->stereo/mono)",
                0
            };
        }
    }

    // Step 2: Resampling
    if (target_rate != audioData.format.sampleRateHz) {
        const int channels = audioData.format.channelCount;
        const size_t frames_in = static_cast<size_t>(audioData.format.totalSampleFrames);

        if (channels == 1) {
            audioData.samples = resampler::resample_mono(
                audioData.samples.data(), frames_in, audioData.format.sampleRateHz, target_rate);
        } else if (channels == 2) {
            resampler::StreamingSincResampler stereoResampler(
                audioData.format.sampleRateHz, target_rate, 2);
            if (stereoResampler.isValid()) {
                audioData.samples = stereoResampler.process(
                    audioData.samples.data(), frames_in, true);
            } else {
                std::vector<float> deinterleaved_ch(frames_in);
                std::vector<std::vector<float>> resampled_channels(2);
                for (int ch = 0; ch < 2; ++ch) {
                    for (size_t f = 0; f < frames_in; ++f) {
                        deinterleaved_ch[f] = audioData.samples[f * 2 + static_cast<size_t>(ch)];
                    }
                    resampled_channels[static_cast<size_t>(ch)] = resampler::resample_mono(
                        deinterleaved_ch.data(), frames_in, audioData.format.sampleRateHz, target_rate);
                }
                const size_t frames_out = resampled_channels[0].size();
                std::vector<float> resampled(frames_out * 2);
                for (size_t f = 0; f < frames_out; ++f) {
                    resampled[f * 2 + 0] = resampled_channels[0][f];
                    resampled[f * 2 + 1] = resampled_channels[1][f];
                }
                audioData.samples = std::move(resampled);
            }
        } else {
            // Multi-channel: resample each channel independently, re-interleave
            std::vector<float> deinterleaved_ch(frames_in);
            std::vector<std::vector<float>> resampled_channels(static_cast<size_t>(channels));

            for (int ch = 0; ch < channels; ++ch) {
                for (size_t f = 0; f < frames_in; ++f) {
                    deinterleaved_ch[f] = audioData.samples[f * static_cast<size_t>(channels) + static_cast<size_t>(ch)];
                }
                resampled_channels[static_cast<size_t>(ch)] = resampler::resample_mono(
                    deinterleaved_ch.data(), frames_in, audioData.format.sampleRateHz, target_rate);
            }

            const size_t frames_out = resampled_channels[0].size();
            std::vector<float> resampled(frames_out * static_cast<size_t>(channels));
            for (int ch = 0; ch < channels; ++ch) {
                for (size_t f = 0; f < frames_out; ++f) {
                    resampled[f * static_cast<size_t>(channels) + static_cast<size_t>(ch)] =
                        resampled_channels[static_cast<size_t>(ch)][f];
                }
            }
            audioData.samples = std::move(resampled);
        }

        audioData.format.sampleRateHz = target_rate;
        audioData.format.totalSampleFrames =
            static_cast<int64_t>(audioData.samples.size() / static_cast<size_t>(channels));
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

Expected<AudioFormat, AudioError> AudioReader::readFormat(std::span<const uint8_t> data) {
    const FileFormat format = detectFormat(data);
    switch (format) {
        case FileFormat::Wave: {
            wave::WaveDecoder decoder;
            return decoder.readFormat(data);
        }
        case FileFormat::Mp3: {
            mp3::Mp3Codec decoder;
            return decoder.readFormat(data);
        }
        case FileFormat::Flac: {
            flac::FlacCodec decoder;
            auto result = decoder.readFormat(data);
            if (!result) return makeUnexpected(toAudioError(result.error()));
            return makeFlacAudioFormat(*result);
        }
        default:
            return makeUnexpected(AudioError{
                "Unrecognized audio buffer format (supported: WAV, MP3, FLAC)", 0});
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

Expected<AudioData, AudioError> AudioReader::readMemory(
    std::span<const uint8_t> data,
    const ReadOptions& opts)
{
    const FileFormat fmt = detectFormat(data);
    Expected<AudioData, AudioError> result = makeUnexpected(
        AudioError{"Unrecognized audio buffer format (supported: WAV, MP3, FLAC)", 0});

    switch (fmt) {
        case FileFormat::Wave: {
            wave::WaveDecoder decoder;
            result = decoder.decode(data);
            break;
        }
        case FileFormat::Mp3: {
            mp3::Mp3Codec decoder;
            result = decoder.decode(data);
            break;
        }
        case FileFormat::Flac: {
            flac::FlacCodec decoder;
            auto decoded = decoder.decode(data);
            if (!decoded) {
                result = makeUnexpected(toAudioError(decoded.error()));
            } else {
                AudioData audio;
                audio.samples = std::move(decoded->samples);
                audio.format = makeFlacAudioFormat(decoded->format);
                result = std::move(audio);
            }
            break;
        }
        default:
            return result;
    }

    if (!result.has_value()) return result;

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

Expected<AudioMetadata, AudioError> AudioReader::readMetadata(std::span<const uint8_t> data) {
    const FileFormat format = detectFormat(data);
    AudioMetadata metadata{};

    switch (format) {
        case FileFormat::Mp3: {
            auto metadataOpt = metadata::Id3v2Reader::readFromMemory(data.data(), data.size());
            if (metadataOpt) metadata = *metadataOpt;
            break;
        }
        case FileFormat::Wave: {
            auto metadataOpt = metadata::RiffMetadataReader::readFromMemory(data.data(), data.size());
            if (metadataOpt) metadata = *metadataOpt;
            break;
        }
        case FileFormat::Flac: {
            flac::FlacCodec codec;
            auto flacMetadata = codec.readMetadata(data);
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
                "Unsupported buffer format for metadata reading", 0});
    }

    if (metadata.durationMs == 0) {
        auto formatResult = readFormat(data);
        if (formatResult.has_value()) {
            const double durationMs = formatResult.value().durationSeconds() * 1000.0;
            if (std::isfinite(durationMs) && durationMs >= 0.0
                && durationMs <= std::numeric_limits<int>::max()) {
                metadata.durationMs = static_cast<int>(durationMs);
            }
        }
    }

    return metadata;
}

Expected<AudioMetadata, AudioError> AudioReader::readMetadata(const std::filesystem::path& filePath) {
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

    FileFormat format = detectFileFormat(filePath);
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
