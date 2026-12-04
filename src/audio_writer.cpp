// audio_writer.cpp - Audio file writing and encoding implementation
// Part of audio-io-1.0.0
// Cross-platform, C++20

#include "audio_io/audio_writer.h"
#include "io/file_writer.h"
#include "metadata/id3v2_writer.h"
#include "metadata/riff_info_writer.h"
#include "metadata/flac_metadata_adapter.h"
#include "audio_io/flac.h"
#include "mp3/mpeg_layer3_codec.h"
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fstream>
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

namespace audio_io {
namespace {

AudioError toAudioError(const flac::FlacError& error) {
    return AudioError{error.message, error.systemErrorCode};
}

std::string lowercaseExtension(const std::filesystem::path& filePath) {
    std::string extension = filePath.extension().string();
    if (!extension.empty() && extension.front() == '.') {
        extension.erase(extension.begin());
    }
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return extension;
}

uint32_t defaultChannelMaskForChannels(int channelCount) {
    switch (channelCount) {
        case 1: return 0x00000004u; // FC
        case 2: return 0x00000003u; // FL | FR
        case 3: return 0x00000007u; // FL | FR | FC
        case 4: return 0x00000033u; // FL | FR | BL | BR
        case 5: return 0x00000037u; // FL | FR | FC | BL | BR
        case 6: return 0x0000003Fu; // FL | FR | FC | LFE | BL | BR (5.1)
        case 7: return 0x0000070Fu; // 6.1
        case 8: return 0x0000063Fu; // FL | FR | FC | LFE | BL | BR | SL | SR (7.1)
        default: return 0u;
    }
}

void encodeUint16LE(uint8_t* dst, uint16_t value) {
    dst[0] = static_cast<uint8_t>(value & 0xFFu);
    dst[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
}

void encodeUint32LE(uint8_t* dst, uint32_t value) {
    dst[0] = static_cast<uint8_t>(value & 0xFFu);
    dst[1] = static_cast<uint8_t>((value >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((value >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((value >> 24) & 0xFFu);
}

std::optional<std::string> validateBwfMetadata(const BwfMetadata& metadata) {
    if (!metadata.hasData) return std::nullopt;
    if (metadata.version > 1) {
        return "WAV BWF writing supports versions 0 and 1 only";
    }

    const auto validTextField = [](const std::string& value, size_t maxSize) {
        if (value.size() > maxSize) return false;
        for (unsigned char ch : value) {
            if (ch < 0x20 || ch > 0x7E) return false;
        }
        return true;
    };
    if (!validTextField(metadata.description, 256) ||
        !validTextField(metadata.originator, 32) ||
        !validTextField(metadata.originatorReference, 32)) {
        return "WAV BWF text fields must be ASCII and fit their fixed-width fields";
    }

    const auto validDate = [](const std::string& value) {
        if (value.empty()) return true;
        if (value.size() != 10 || value[4] != '-' || value[7] != '-')
            return false;
        for (size_t i = 0; i < value.size(); ++i) {
            if (i != 4 && i != 7 &&
                (value[i] < '0' || value[i] > '9')) return false;
        }
        const int year = (value[0] - '0') * 1000
            + (value[1] - '0') * 100
            + (value[2] - '0') * 10
            + value[3] - '0';
        const int month = (value[5] - '0') * 10 + value[6] - '0';
        const int day = (value[8] - '0') * 10 + value[9] - '0';
        if (year == 0 || month < 1 || month > 12 || day < 1)
            return false;
        static constexpr int daysPerMonth[] = {
            31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
        };
        const bool leapYear =
            year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
        const int maximumDay =
            daysPerMonth[month - 1] + (month == 2 && leapYear ? 1 : 0);
        return day <= maximumDay;
    };
    const auto validTime = [](const std::string& value) {
        if (value.empty()) return true;
        if (value.size() != 8 || value[2] != ':' || value[5] != ':')
            return false;
        for (size_t i = 0; i < value.size(); ++i) {
            if (i != 2 && i != 5 &&
                (value[i] < '0' || value[i] > '9')) return false;
        }
        const int hour = (value[0] - '0') * 10 + value[1] - '0';
        const int minute = (value[3] - '0') * 10 + value[4] - '0';
        const int second = (value[6] - '0') * 10 + value[7] - '0';
        return hour < 24 && minute < 60 && second < 60;
    };
    if (!validDate(metadata.originationDate) ||
        !validTime(metadata.originationTime)) {
        return "WAV BWF origination date/time must use YYYY-MM-DD and HH:MM:SS";
    }
    if (metadata.umid.size() > 64 ||
        (metadata.version == 0 && !metadata.umid.empty())) {
        return "WAV BWF UMID requires version 1 and must fit 64 bytes";
    }
    return std::nullopt;
}

int defaultMp3BitrateForSampleRate(int sampleRateHz)
{
    return sampleRateHz >= 32000 ? 320 : 128;
}

void convertFloatChunkToPcm(
    const float* pcmSamples,
    size_t totalSamples,
    int bitDepth,
    uint8_t* outPtr,
    uint32_t& rngState)
{
    if (bitDepth == 16) {
#if defined(__x86_64__) || defined(_M_X64)
        size_t i = 0;
        __m128i rng = _mm_set_epi32(
            static_cast<int>(rngState ^ 0x12345678u),
            static_cast<int>(rngState ^ 0x9ABCDEF0u),
            static_cast<int>(rngState ^ 0x0FEDCBA9u),
            static_cast<int>(rngState ^ 0x87654321u));
        __m128 scale32k = _mm_set1_ps(32768.0f);
        __m128 norm = _mm_set1_ps(1.0f / 65535.0f);
        __m128 offset = _mm_set1_ps(-0.5f);
        __m128i mask = _mm_set1_epi32(0xFFFF);

        for (; i + 4 <= totalSamples; i += 4) {
            rng = _mm_xor_si128(rng, _mm_slli_epi32(rng, 13));
            rng = _mm_xor_si128(rng, _mm_srli_epi32(rng, 17));
            rng = _mm_xor_si128(rng, _mm_slli_epi32(rng, 5));
            __m128i r1_int = _mm_and_si128(rng, mask);
            __m128 r1_flt = _mm_add_ps(_mm_mul_ps(_mm_cvtepi32_ps(r1_int), norm), offset);

            rng = _mm_xor_si128(rng, _mm_slli_epi32(rng, 13));
            rng = _mm_xor_si128(rng, _mm_srli_epi32(rng, 17));
            rng = _mm_xor_si128(rng, _mm_slli_epi32(rng, 5));
            __m128i r2_int = _mm_and_si128(rng, mask);
            __m128 r2_flt = _mm_add_ps(_mm_mul_ps(_mm_cvtepi32_ps(r2_int), norm), offset);

            __m128 tpdf = _mm_add_ps(r1_flt, r2_flt);
            __m128 floats = _mm_loadu_ps(&pcmSamples[i]);
            __m128 scaled = _mm_add_ps(_mm_mul_ps(floats, scale32k), tpdf);
            __m128i ints = _mm_cvtps_epi32(scaled);
            __m128i pcm16 = _mm_packs_epi32(ints, ints);
            _mm_storel_epi64(reinterpret_cast<__m128i*>(outPtr), pcm16);
            outPtr += 8;
        }
        rngState = static_cast<uint32_t>(_mm_cvtsi128_si32(rng));

        for (; i < totalSamples; ++i) {
            float sample = pcmSamples[i];
            rngState ^= rngState << 13; rngState ^= rngState >> 17; rngState ^= rngState << 5;
            float r1 = static_cast<float>(rngState & 0xFFFFu) * (1.0f / 65535.0f) - 0.5f;
            rngState ^= rngState << 13; rngState ^= rngState >> 17; rngState ^= rngState << 5;
            float r2 = static_cast<float>(rngState & 0xFFFFu) * (1.0f / 65535.0f) - 0.5f;
            float val = sample * 32768.0f + (r1 + r2);
            int16_t pcm16;
            if (val >= 32767.0f) pcm16 = 32767;
            else if (val <= -32768.0f) pcm16 = -32768;
            else pcm16 = static_cast<int16_t>(val);
            std::memcpy(outPtr, &pcm16, 2);
            outPtr += 2;
        }
#else
        for (size_t i = 0; i < totalSamples; ++i) {
            float sample = pcmSamples[i];
            rngState ^= rngState << 13; rngState ^= rngState >> 17; rngState ^= rngState << 5;
            float r1 = static_cast<float>(rngState & 0xFFFFu) * (1.0f / 65535.0f) - 0.5f;
            rngState ^= rngState << 13; rngState ^= rngState >> 17; rngState ^= rngState << 5;
            float r2 = static_cast<float>(rngState & 0xFFFFu) * (1.0f / 65535.0f) - 0.5f;
            float val = sample * 32768.0f + (r1 + r2);
            int16_t pcm16;
            if (val >= 32767.0f) pcm16 = 32767;
            else if (val <= -32768.0f) pcm16 = -32768;
            else pcm16 = static_cast<int16_t>(val);
            std::memcpy(outPtr, &pcm16, 2);
            outPtr += 2;
        }
#endif
    } else if (bitDepth == 24) {
        const float max_val = 8388607.0f;
        const float min_val = -8388608.0f;
        for (size_t i = 0; i < totalSamples; ++i) {
            float sample = pcmSamples[i];
            rngState ^= rngState << 13; rngState ^= rngState >> 17; rngState ^= rngState << 5;
            float r1 = static_cast<float>(rngState & 0xFFFFu) * (1.0f / 65535.0f) - 0.5f;
            rngState ^= rngState << 13; rngState ^= rngState >> 17; rngState ^= rngState << 5;
            float r2 = static_cast<float>(rngState & 0xFFFFu) * (1.0f / 65535.0f) - 0.5f;
            float val = sample * 8388608.0f + (r1 + r2);
            int32_t pcm24;
            if (val >= max_val) pcm24 = 8388607;
            else if (val <= min_val) pcm24 = -8388608;
            else pcm24 = static_cast<int32_t>(val);
            outPtr[0] = static_cast<uint8_t>(pcm24 & 0xFF);
            outPtr[1] = static_cast<uint8_t>((pcm24 >> 8) & 0xFF);
            outPtr[2] = static_cast<uint8_t>((pcm24 >> 16) & 0xFF);
            outPtr += 3;
        }
    } else if (totalSamples != 0) {
        std::memcpy(outPtr, pcmSamples, totalSamples * sizeof(float));
    }
}

Expected<std::vector<uint8_t>, AudioError> encodeWavInternal(
    const float* pcmSamples,
    int64_t sampleFrameCount,
    int sampleRateHz,
    int channelCount,
    int bitDepth,
    uint32_t channelMask,
    const AudioMetadata* metadata
) try {
    if (bitDepth != 16 && bitDepth != 24 && bitDepth != 32) {
        return makeUnexpected(AudioError{"Only 16-bit, 24-bit, and 32-bit (float) WAV supported", 0});
    }
    if (sampleFrameCount < 0 || sampleRateHz < 8000 || sampleRateHz > 192000 ||
        channelCount < 1 || channelCount > 8) {
        return makeUnexpected(AudioError{"Invalid WAV input dimensions or sample rate", 0});
    }
    if (sampleFrameCount > 0 && pcmSamples == nullptr) {
        return makeUnexpected(AudioError{"WAV input samples are null", 0});
    }
    if (metadata != nullptr) {
        auto bwfError = validateBwfMetadata(metadata->bwf);
        if (bwfError) return makeUnexpected(AudioError{*bwfError, 0});
    }

    const bool useExtensible = (channelCount > 2) || (channelMask != 0);
    const uint32_t effectiveMask = useExtensible
        ? (channelMask != 0 ? channelMask : defaultChannelMaskForChannels(channelCount))
        : 0u;

    const size_t bytesPerSample = static_cast<size_t>(bitDepth / 8);
    const uint64_t frameCount = static_cast<uint64_t>(sampleFrameCount);
    const uint64_t channels = static_cast<uint64_t>(channelCount);
    const uint32_t fmtChunkSize = useExtensible ? 40u : 16u;
    const uint64_t riffSizeOverhead = 20u + fmtChunkSize;
    const size_t wavHeaderSize = 28u + fmtChunkSize;
    if (frameCount > (std::numeric_limits<size_t>::max)() / channels) {
        return makeUnexpected(AudioError{"WAV input sample count overflows", 0});
    }
    const size_t totalSamples = static_cast<size_t>(frameCount * channels);
    constexpr uint64_t maxRiffChunkSize = (std::numeric_limits<uint32_t>::max)();
    if (static_cast<uint64_t>(totalSamples) > maxRiffChunkSize / bytesPerSample) {
        return makeUnexpected(AudioError{"WAV input exceeds RIFF size limits", 0});
    }
    const uint64_t dataBytes = static_cast<uint64_t>(totalSamples) * bytesPerSample;
    const uint64_t dataPadding = dataBytes & 1u;
    if (riffSizeOverhead + dataBytes + dataPadding > maxRiffChunkSize ||
        dataBytes > (std::numeric_limits<size_t>::max)() -
            wavHeaderSize - static_cast<size_t>(dataPadding)) {
        return makeUnexpected(AudioError{"WAV input exceeds RIFF size limits", 0});
    }
    if (bitDepth != 32) {
        for (size_t i = 0; i < totalSamples; ++i) {
            if (!std::isfinite(pcmSamples[i])) {
                return makeUnexpected(AudioError{"WAV PCM input contains a non-finite value", 0});
            }
        }
    }

    std::vector<uint8_t> wavData;
    const uint32_t dataSize = static_cast<uint32_t>(dataBytes);
    const uint32_t byteRate = static_cast<uint32_t>(
        static_cast<uint64_t>(sampleRateHz) * channels * bytesPerSample);
    const uint16_t blockAlign = static_cast<uint16_t>(channels * bytesPerSample);
    const uint32_t chunkSize = static_cast<uint32_t>(
        riffSizeOverhead + dataBytes + dataPadding);

    wavData.reserve(wavHeaderSize + static_cast<size_t>(dataSize) + static_cast<size_t>(dataPadding));

    uint8_t headerBuf[68]{};
    std::memcpy(headerBuf + 0, "RIFF", 4);
    encodeUint32LE(headerBuf + 4, chunkSize);
    std::memcpy(headerBuf + 8, "WAVE", 4);
    std::memcpy(headerBuf + 12, "fmt ", 4);
    encodeUint32LE(headerBuf + 16, fmtChunkSize);

    const uint16_t subFormatCode = (bitDepth == 32) ? 3u : 1u;
    const uint16_t audioFormat = useExtensible ? 0xFFFEu : subFormatCode;
    encodeUint16LE(headerBuf + 20, audioFormat);
    encodeUint16LE(headerBuf + 22, static_cast<uint16_t>(channelCount));
    encodeUint32LE(headerBuf + 24, static_cast<uint32_t>(sampleRateHz));
    encodeUint32LE(headerBuf + 28, byteRate);
    encodeUint16LE(headerBuf + 32, blockAlign);
    encodeUint16LE(headerBuf + 34, static_cast<uint16_t>(bitDepth));

    size_t pos = 36;
    if (useExtensible) {
        encodeUint16LE(headerBuf + 36, 22u);
        encodeUint16LE(headerBuf + 38, static_cast<uint16_t>(bitDepth));
        encodeUint32LE(headerBuf + 40, effectiveMask);
        const uint8_t subFormat[16] = {
            static_cast<uint8_t>(subFormatCode), 0, 0, 0,
            0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71
        };
        std::memcpy(headerBuf + 44, subFormat, 16);
        pos = 60;
    }
    std::memcpy(headerBuf + pos, "data", 4);
    encodeUint32LE(headerBuf + pos + 4, dataSize);
    pos += 8;

    wavData.resize(pos + dataSize);
    std::memcpy(wavData.data(), headerBuf, pos);

    uint32_t rngState = 123456789u;
    convertFloatChunkToPcm(pcmSamples, totalSamples, bitDepth, wavData.data() + pos, rngState);
    if (dataPadding != 0) wavData.push_back(0);

    if (metadata && !metadata->isEmpty()) {
        auto result = metadata::RiffInfoWriter::insertMetadataChunks(wavData, *metadata);
        if (!result) {
            return makeUnexpected(AudioError{
                "Unable to insert WAV metadata into the RIFF chunk layout", 0});
        }
        return std::move(*result);
    }
    return wavData;
} catch (const std::bad_alloc&) {
    return makeUnexpected(AudioError{"Insufficient memory while encoding WAV", 0});
} catch (const std::length_error&) {
    return makeUnexpected(AudioError{"WAV output exceeds container limits", 0});
}

} // namespace

// Encode PCM to MP3 (with optional metadata)
Expected<std::vector<uint8_t>, AudioError> AudioWriter::encodeMp3(
    const float* pcmSamples,
    int64_t sampleFrameCount,
    int sampleRateHz,
    int channelCount,
    int bitrateKbps,
    const AudioMetadata* metadata
) {
    return encodeMp3(
        pcmSamples, sampleFrameCount, sampleRateHz, channelCount,
        Mp3EncodeOptions{bitrateKbps, false}, metadata);
}

Expected<std::vector<uint8_t>, AudioError> AudioWriter::encodeMp3(
    const float* pcmSamples,
    int64_t sampleFrameCount,
    int sampleRateHz,
    int channelCount,
    const Mp3EncodeOptions& options,
    const AudioMetadata* metadata
) {
    mp3::Mp3Codec codec;
    int bitrateKbps = options.bitrateKbps;
    mp3::Mp3RateControlMode rateMode;
    if (options.rateMode == Mp3RateMode::ConstantBitrate) {
        rateMode = mp3::Mp3RateControlMode::ConstantBitrate;
        if (bitrateKbps == 0)
            bitrateKbps = defaultMp3BitrateForSampleRate(sampleRateHz);
    } else if (options.rateMode == Mp3RateMode::AverageBitrate) {
        rateMode = mp3::Mp3RateControlMode::AverageBitrate;
        if (bitrateKbps == 0)
            bitrateKbps = sampleRateHz >= 32000 ? 192 : 128;
    } else if (options.rateMode == Mp3RateMode::VariableBitrate) {
        rateMode = mp3::Mp3RateControlMode::VariableBitrate;
        if (bitrateKbps == 0)
            bitrateKbps = sampleRateHz >= 32000 ? 320 : 160;
    } else {
        return makeUnexpected(AudioError{"Unsupported MP3 rate mode", 0});
    }
    if (options.writeGaplessInfo && !options.writeXingHeader) {
        return makeUnexpected(AudioError{
            "MP3 gapless metadata requires a Xing/Info header", 0});
    }
    auto result = codec.encode(
        pcmSamples, sampleFrameCount, sampleRateHz, channelCount,
        bitrateKbps, options.enableCrc, rateMode, options.vbrQuality,
        options.writeXingHeader, options.writeGaplessInfo);
    if (!result) return result;
    
    if (metadata && !metadata->isEmpty()) {
        auto tagged = metadata::Id3v2Writer::prependTag(result.value(), *metadata);
        if (!tagged) {
            return makeUnexpected(AudioError{tagged.error(), 0});
        }
        return std::move(*tagged);
    }
    
    return result;
}

Expected<std::vector<uint8_t>, AudioError> AudioWriter::encodeMp3(
    const float* pcmSamples,
    int64_t sampleFrameCount,
    int sampleRateHz,
    int channelCount,
    const AudioMetadata* metadata
) {
    return encodeMp3(
        pcmSamples, sampleFrameCount, sampleRateHz, channelCount,
        defaultMp3BitrateForSampleRate(sampleRateHz), metadata);
}

Expected<std::vector<uint8_t>, AudioError> AudioWriter::encodeMp3(
    const AudioData& audioData,
    int bitrateKbps,
    const AudioMetadata* metadata
) {
    return encodeMp3(
        audioData, Mp3EncodeOptions{bitrateKbps, false}, metadata);
}

Expected<std::vector<uint8_t>, AudioError> AudioWriter::encodeMp3(
    const AudioData& audioData,
    const Mp3EncodeOptions& options,
    const AudioMetadata* metadata
) {
    int64_t sampleFrameCount = audioData.format.totalSampleFrames;
    if (sampleFrameCount <= 0 && !audioData.samples.empty() && audioData.format.channelCount > 0) {
        sampleFrameCount = static_cast<int64_t>(audioData.samples.size()) / audioData.format.channelCount;
    }
    
    return encodeMp3(
        audioData.samples.data(),
        sampleFrameCount,
        audioData.format.sampleRateHz,
        audioData.format.channelCount,
        options,
        metadata
    );
}

Expected<std::vector<uint8_t>, AudioError> AudioWriter::encodeMp3(
    const AudioData& audioData,
    const AudioMetadata* metadata
) {
    return encodeMp3(
        audioData, defaultMp3BitrateForSampleRate(
            audioData.format.sampleRateHz), metadata);
}

Expected<std::vector<uint8_t>, AudioError> AudioWriter::encodeWav(
    const float* pcmSamples,
    int64_t sampleFrameCount,
    int sampleRateHz,
    int channelCount,
    int bitDepth,
    const AudioMetadata* metadata
) {
    return encodeWavInternal(
        pcmSamples, sampleFrameCount, sampleRateHz, channelCount, bitDepth, 0u, metadata);
}

Expected<std::vector<uint8_t>, AudioError> AudioWriter::encodeWav(
    const AudioData& audioData,
    int bitDepth,
    const AudioMetadata* metadata
) {
    int64_t sampleFrameCount = audioData.format.totalSampleFrames;
    if (sampleFrameCount <= 0 && !audioData.samples.empty() && audioData.format.channelCount > 0) {
        sampleFrameCount = static_cast<int64_t>(audioData.samples.size()) / audioData.format.channelCount;
    }
    return encodeWavInternal(
        audioData.samples.data(),
        sampleFrameCount,
        audioData.format.sampleRateHz,
        audioData.format.channelCount,
        bitDepth,
        audioData.format.channelMask,
        metadata
    );
}

Expected<std::vector<uint8_t>, AudioError> AudioWriter::encodeFlac(
    const float* pcmSamples,
    int64_t sampleFrameCount,
    int sampleRateHz,
    int channelCount,
    int bitDepth,
    const AudioMetadata* metadata,
    flac::FlacEncodeOptions options
) try {
    if (sampleFrameCount < 0 || channelCount < 1 || channelCount > 8) {
        return makeUnexpected(AudioError{"Invalid FLAC input dimensions", 0});
    }
    const uint64_t frameCount = static_cast<uint64_t>(sampleFrameCount);
    if (frameCount > (std::numeric_limits<size_t>::max)()
            / static_cast<size_t>(channelCount)) {
        return makeUnexpected(AudioError{"FLAC input sample count overflows", 0});
    }
    const size_t sampleCount = static_cast<size_t>(frameCount)
        * static_cast<size_t>(channelCount);
    if (sampleCount != 0 && pcmSamples == nullptr) {
        return makeUnexpected(AudioError{"FLAC input samples are null", 0});
    }

    flac::FlacAudio audio;
    audio.format.sampleRateHz = sampleRateHz;
    audio.format.channelCount = channelCount;
    audio.format.bitDepth = bitDepth;
    if (sampleCount != 0) {
        audio.samples.assign(pcmSamples, pcmSamples + sampleCount);
    }

    flac::FlacMetadata flacMetadata;
    const flac::FlacMetadata* metadataPointer = nullptr;
    if (metadata != nullptr) {
        auto converted = metadata::toFlacMetadata(*metadata);
        if (!converted) return makeUnexpected(converted.error());
        flacMetadata = std::move(*converted);
        metadataPointer = &flacMetadata;
    }

    flac::FlacCodec codec;
    auto encoded = codec.encode(audio, bitDepth, metadataPointer, options);
    if (!encoded) return makeUnexpected(toAudioError(encoded.error()));
    return std::move(*encoded);
} catch (const std::bad_alloc&) {
    return makeUnexpected(AudioError{"Insufficient memory while preparing FLAC input", 0});
} catch (const std::length_error&) {
    return makeUnexpected(AudioError{"FLAC input exceeds container limits", 0});
}

Expected<std::vector<uint8_t>, AudioError> AudioWriter::encodeFlac(
    const AudioData& audioData,
    int bitDepth,
    const AudioMetadata* metadata,
    flac::FlacEncodeOptions options
) try {
    const int channelCount = audioData.format.channelCount;
    if (channelCount <= 0
        || audioData.samples.size() % static_cast<size_t>(channelCount) != 0) {
        return makeUnexpected(AudioError{
            "FLAC audio sample count is not divisible by channel count", 0});
    }
    const size_t frameCount = audioData.samples.size()
        / static_cast<size_t>(channelCount);
    if (frameCount > static_cast<size_t>((std::numeric_limits<int64_t>::max)())) {
        return makeUnexpected(AudioError{"FLAC input has too many sample frames", 0});
    }
    return encodeFlac(
        audioData.samples.data(), static_cast<int64_t>(frameCount),
        audioData.format.sampleRateHz, channelCount, bitDepth, metadata, options);
} catch (const std::bad_alloc&) {
    return makeUnexpected(AudioError{"Insufficient memory while preparing FLAC input", 0});
} catch (const std::length_error&) {
    return makeUnexpected(AudioError{"FLAC input exceeds container limits", 0});
}

Expected<bool, AudioError> AudioWriter::writeFile(
    const std::filesystem::path& filePath,
    const AudioData& audioData,
    int quality,
    const AudioMetadata* metadata
) {
    const std::string extension = lowercaseExtension(filePath);
    Expected<std::vector<uint8_t>, AudioError> encodeResult =
        makeUnexpected(AudioError{"Unsupported output format", 0});
    if (extension == "mp3") {
        encodeResult = encodeMp3(audioData, quality, metadata);
    } else if (extension == "flac" || extension == "oga" || extension == "ogg") {
        flac::FlacEncodeOptions options;
        options.container = extension == "flac"
            ? flac::FlacContainer::Native : flac::FlacContainer::Ogg;
        encodeResult = encodeFlac(audioData, quality, metadata, options);
    } else if (extension == "wav" || extension == "wave" || extension.empty()) {
        encodeResult = encodeWav(audioData, quality, metadata);
    } else {
        return makeUnexpected(AudioError{"Unsupported output file extension", 0});
    }

    if (!encodeResult) {
        return makeUnexpected(encodeResult.error());
    }
    
    const auto& fileData = *encodeResult;
    auto writeResult = io::writeEntireFile(filePath, std::span<const uint8_t>{fileData});
    if (!writeResult) {
        return makeUnexpected(writeResult.error());
    }
    
    return true;
}

Expected<bool, AudioError> AudioWriter::writeFile(
    const std::filesystem::path& filePath,
    const AudioData& audioData,
    const AudioMetadata* metadata
) {
    const std::string extension = lowercaseExtension(filePath);
    const int defaultQuality = extension == "mp3"
        ? (audioData.format.sampleRateHz >= 32000 ? 192 : 128)
        : 16;
    return writeFile(filePath, audioData, defaultQuality, metadata);
}

Expected<bool, AudioError> AudioWriter::writeToFile(
    const std::filesystem::path& filePath,
    const std::vector<uint8_t>& fileData
) {
    return io::writeEntireFile(filePath, std::span<const uint8_t>{fileData});
}

// ============================================================================
// AudioWriteStream - Unified Cross-Platform Streaming Writer (WAV, MP3, FLAC)
// ============================================================================
// WAV:  incremental chunked PCM write, patches RIFF/data sizes on close().
// MP3:  incremental chunked encoding via Mp3StreamEncoder, patches Xing+gapless on close().
// FLAC: validates chunks, encodes native FLAC on close().

struct AudioWriteStream::Impl {
    std::fstream file;
    bool open = false;
    FileFormat format = FileFormat::Unknown;
    int sampleRate = 0;
    int channels = 0;
    int bitDepth = 0;
    int mp3Bitrate = 0;
    size_t wavHeaderSize = 44;
    int64_t totalSamplesWritten = 0;
    uint32_t rngState = 123456789u;

    // MP3 incremental encoder
    mp3::Mp3StreamEncoder mp3Encoder;
    size_t xingPlaceholderBytes = 0;

    // FLAC PCM accumulator
    std::vector<float> flacPcmBuffer;
};

AudioWriteStream::AudioWriteStream() : m_impl(new Impl()) {}

AudioWriteStream::~AudioWriteStream() {
    if (m_impl) {
        if (m_impl->open) {
            close();
        }
        delete m_impl;
    }
}

AudioWriteStream::AudioWriteStream(AudioWriteStream&& other) noexcept
    : m_impl(other.m_impl) {
    other.m_impl = nullptr;
}

AudioWriteStream& AudioWriteStream::operator=(AudioWriteStream&& other) noexcept {
    if (this != &other) {
        if (m_impl) {
            if (m_impl->open) close();
            delete m_impl;
        }
        m_impl = other.m_impl;
        other.m_impl = nullptr;
    }
    return *this;
}

bool AudioWriteStream::isOpen() const {
    return m_impl && m_impl->open;
}

Expected<bool, AudioError> AudioWriteStream::open(
    const std::filesystem::path& filePath,
    FileFormat format,
    int sampleRateHz,
    int channelCount,
    int bitDepth_or_bitrate,
    const AudioMetadata* metadata
) {
    if (!m_impl) return makeUnexpected(AudioError{"Stream object moved-from", 0});
    if (m_impl->open) {
        return makeUnexpected(AudioError{"Stream already open", 0});
    }
    if (metadata != nullptr && !metadata->isEmpty()) {
        return makeUnexpected(AudioError{
            "AudioWriteStream does not support metadata; use AudioWriter::writeFile()", 0});
    }

    if (format == FileFormat::Wave) {
        if (sampleRateHz < 8000 || sampleRateHz > 192000 ||
            channelCount < 1 || channelCount > 8) {
            return makeUnexpected(AudioError{
                "WAV stream sample rate or channel count is invalid", 0});
        }
        if (bitDepth_or_bitrate != 16 && bitDepth_or_bitrate != 24 &&
            bitDepth_or_bitrate != 32) {
            return makeUnexpected(AudioError{
                "WAV stream bitDepth must be 16, 24, or 32", 0});
        }
    } else if (format == FileFormat::Mp3) {
        auto encInit = m_impl->mp3Encoder.open(
            sampleRateHz, channelCount, bitDepth_or_bitrate);
        if (!encInit) {
            return makeUnexpected(encInit.error());
        }
    } else if (format == FileFormat::Flac) {
        if (sampleRateHz < 1 || sampleRateHz > 655350 ||
            channelCount < 1 || channelCount > 8 ||
            bitDepth_or_bitrate < 4 || bitDepth_or_bitrate > 32) {
            return makeUnexpected(AudioError{
                "FLAC stream sample rate, channels, or bit depth is invalid", 0});
        }
    } else {
        return makeUnexpected(AudioError{
            "AudioWriteStream: unsupported format (supported: Wave, Mp3, Flac)", 0});
    }

    errno = 0;
    m_impl->file.open(filePath, std::ios::binary | std::ios::out | std::ios::trunc);
    if (!m_impl->file.is_open()) {
        const int err = errno;
        m_impl->mp3Encoder.reset();
        return makeUnexpected(AudioError{"Cannot create output file", err});
    }

    m_impl->format = format;
    m_impl->sampleRate = sampleRateHz;
    m_impl->channels = channelCount;
    m_impl->totalSamplesWritten = 0;
    m_impl->rngState = 123456789u;
    m_impl->flacPcmBuffer.clear();

    if (format == FileFormat::Wave) {
        m_impl->bitDepth = bitDepth_or_bitrate;
        const bool useExtensible = channelCount > 2;
        const uint32_t fmtSize = useExtensible ? 40u : 16u;
        m_impl->wavHeaderSize = 28u + fmtSize;

        uint8_t header[68]{};
        const uint32_t bytesPerSample = static_cast<uint32_t>(m_impl->bitDepth / 8);
        const uint32_t byteRate = static_cast<uint32_t>(sampleRateHz) *
                                  static_cast<uint32_t>(channelCount) * bytesPerSample;
        const uint16_t blockAlign = static_cast<uint16_t>(channelCount * bytesPerSample);
        const uint16_t subFormatCode = (m_impl->bitDepth == 32) ? 3u : 1u;
        const uint16_t audioFormat = useExtensible ? 0xFFFEu : subFormatCode;

        std::memcpy(header + 0, "RIFF", 4);
        std::memcpy(header + 8, "WAVE", 4);
        std::memcpy(header + 12, "fmt ", 4);
        encodeUint32LE(header + 16, fmtSize);
        encodeUint16LE(header + 20, audioFormat);
        encodeUint16LE(header + 22, static_cast<uint16_t>(channelCount));
        encodeUint32LE(header + 24, static_cast<uint32_t>(sampleRateHz));
        encodeUint32LE(header + 28, byteRate);
        encodeUint16LE(header + 32, blockAlign);
        encodeUint16LE(header + 34, static_cast<uint16_t>(m_impl->bitDepth));
        size_t pos = 36;
        if (useExtensible) {
            encodeUint16LE(header + 36, 22u);
            encodeUint16LE(header + 38, static_cast<uint16_t>(m_impl->bitDepth));
            encodeUint32LE(header + 40, defaultChannelMaskForChannels(channelCount));
            const uint8_t subFormat[16] = {
                static_cast<uint8_t>(subFormatCode), 0, 0, 0,
                0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71
            };
            std::memcpy(header + 44, subFormat, 16);
            pos = 60;
        }
        std::memcpy(header + pos, "data", 4);
        // Size fields at [4..7] and [wavHeaderSize-4..wavHeaderSize-1] patched on close()

        m_impl->file.write(reinterpret_cast<const char*>(header),
                           static_cast<std::streamsize>(m_impl->wavHeaderSize));
        if (!m_impl->file) {
            m_impl->file.close();
            return makeUnexpected(AudioError{"Failed to write WAV stream header", errno});
        }
    } else if (format == FileFormat::Mp3) {
        m_impl->mp3Bitrate = bitDepth_or_bitrate;
        m_impl->xingPlaceholderBytes = m_impl->mp3Encoder.xingPlaceholderBytes();
        if (m_impl->xingPlaceholderBytes > 0) {
            std::vector<uint8_t> placeholder(m_impl->xingPlaceholderBytes, 0);
            m_impl->file.write(reinterpret_cast<const char*>(placeholder.data()),
                               static_cast<std::streamsize>(placeholder.size()));
            if (!m_impl->file) {
                m_impl->file.close();
                m_impl->mp3Encoder.reset();
                return makeUnexpected(AudioError{"Failed to write MP3 stream header placeholder", errno});
            }
        }
    } else if (format == FileFormat::Flac) {
        m_impl->bitDepth = bitDepth_or_bitrate;
    }

    m_impl->open = true;
    return true;
}

Expected<bool, AudioError> AudioWriteStream::writeChunk(
    const float* pcmSamples,
    size_t sampleFrameCount
) {
    if (!m_impl || !m_impl->open) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }
    if (sampleFrameCount == 0) return true;
    if (!pcmSamples) {
        return makeUnexpected(AudioError{"AudioWriteStream samples are null", 0});
    }

    const size_t channelCount = static_cast<size_t>(m_impl->channels);
    if (sampleFrameCount > (std::numeric_limits<size_t>::max)() / channelCount) {
        return makeUnexpected(AudioError{"AudioWriteStream sample count overflows", 0});
    }
    const size_t totalSampleCount = sampleFrameCount * channelCount;
    if (totalSampleCount > static_cast<size_t>((std::numeric_limits<int>::max)())) {
        return makeUnexpected(AudioError{"AudioWriteStream chunk exceeds the supported size", 0});
    }

    if (m_impl->format == FileFormat::Wave) {
        const size_t bytesPerSample = static_cast<size_t>(m_impl->bitDepth / 8);
        const uint64_t frameBytes = static_cast<uint64_t>(channelCount) * bytesPerSample;
        const uint64_t headerOverhead = static_cast<uint64_t>(m_impl->wavHeaderSize - 8);
        const uint64_t currentFrames = static_cast<uint64_t>(m_impl->totalSamplesWritten);
        const uint64_t maxFrames =
            ((std::numeric_limits<uint32_t>::max)() - headerOverhead) / frameBytes;
        if (m_impl->totalSamplesWritten < 0 ||
            currentFrames > maxFrames ||
            static_cast<uint64_t>(sampleFrameCount) > maxFrames - currentFrames) {
            return makeUnexpected(AudioError{"WAV stream exceeds RIFF size limits", 0});
        }
        const uint64_t resultingDataBytes =
            (currentFrames + static_cast<uint64_t>(sampleFrameCount)) * frameBytes;
        if (headerOverhead + resultingDataBytes + (resultingDataBytes & 1ull) >
            (std::numeric_limits<uint32_t>::max)()) {
            return makeUnexpected(AudioError{"WAV stream exceeds RIFF size limits", 0});
        }
        if (totalSampleCount > (std::numeric_limits<size_t>::max)() / bytesPerSample) {
            return makeUnexpected(AudioError{"WAV stream chunk size overflows", 0});
        }
        const size_t chunkBytes = totalSampleCount * bytesPerSample;
        if (m_impl->bitDepth != 32) {
            for (size_t i = 0; i < totalSampleCount; ++i) {
                if (!std::isfinite(pcmSamples[i])) {
                    return makeUnexpected(AudioError{"WAV PCM stream contains a non-finite value", 0});
                }
            }
        }

        constexpr size_t kStackLimit = 4096;
        uint8_t stackBuf[kStackLimit];
        std::vector<uint8_t> heapBuf;
        uint8_t* outBuf = stackBuf;
        if (chunkBytes > kStackLimit) {
            try {
                heapBuf.resize(chunkBytes);
            } catch (const std::bad_alloc&) {
                return makeUnexpected(AudioError{"Insufficient memory for WAV stream chunk", 0});
            } catch (const std::length_error&) {
                return makeUnexpected(AudioError{"WAV stream chunk exceeds container limits", 0});
            }
            outBuf = heapBuf.data();
        }

        convertFloatChunkToPcm(pcmSamples, totalSampleCount, m_impl->bitDepth, outBuf, m_impl->rngState);

        m_impl->file.write(reinterpret_cast<const char*>(outBuf),
                           static_cast<std::streamsize>(chunkBytes));
        if (!m_impl->file) {
            const int err = errno;
            m_impl->file.close();
            m_impl->open = false;
            return makeUnexpected(AudioError{"Failed to write WAV stream chunk", err});
        }
        m_impl->totalSamplesWritten += static_cast<int64_t>(sampleFrameCount);
    } else if (m_impl->format == FileFormat::Mp3) {
        auto encoded = m_impl->mp3Encoder.encodeChunk(pcmSamples, sampleFrameCount);
        if (!encoded) {
            return makeUnexpected(encoded.error());
        }
        if (!encoded->empty()) {
            m_impl->file.write(reinterpret_cast<const char*>(encoded->data()),
                               static_cast<std::streamsize>(encoded->size()));
            if (!m_impl->file) {
                const int err = errno;
                m_impl->file.close();
                m_impl->mp3Encoder.reset();
                m_impl->open = false;
                return makeUnexpected(AudioError{"Failed to write MP3 stream chunk", err});
            }
        }
        m_impl->totalSamplesWritten += static_cast<int64_t>(sampleFrameCount);
    } else if (m_impl->format == FileFormat::Flac) {
        for (size_t i = 0; i < totalSampleCount; ++i) {
            if (!std::isfinite(pcmSamples[i])) {
                return makeUnexpected(AudioError{"FLAC PCM stream contains a non-finite value", 0});
            }
        }
        if (static_cast<uint64_t>(sampleFrameCount) >
            static_cast<uint64_t>((std::numeric_limits<int64_t>::max)() - m_impl->totalSamplesWritten) ||
            totalSampleCount > m_impl->flacPcmBuffer.max_size() - m_impl->flacPcmBuffer.size()) {
            return makeUnexpected(AudioError{"FLAC stream sample count overflows", 0});
        }
        try {
            m_impl->flacPcmBuffer.insert(
                m_impl->flacPcmBuffer.end(), pcmSamples, pcmSamples + totalSampleCount);
        } catch (const std::bad_alloc&) {
            return makeUnexpected(AudioError{"Insufficient memory for FLAC stream buffer", 0});
        }
        m_impl->totalSamplesWritten += static_cast<int64_t>(sampleFrameCount);
    }

    return true;
}

Expected<bool, AudioError> AudioWriteStream::close() {
    if (!m_impl || !m_impl->open) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }

    const auto closeWithError = [this](const char* message, int err) {
        m_impl->file.close();
        m_impl->mp3Encoder.reset();
        m_impl->flacPcmBuffer.clear();
        m_impl->open = false;
        return makeUnexpected(AudioError{message, err});
    };

    if (m_impl->format == FileFormat::Wave) {
        const uint64_t bytesPerFrame =
            static_cast<uint64_t>(m_impl->channels) * static_cast<uint64_t>(m_impl->bitDepth / 8);
        const uint64_t headerOverhead = static_cast<uint64_t>(m_impl->wavHeaderSize - 8);
        if (m_impl->totalSamplesWritten < 0) {
            return closeWithError("Invalid WAV stream frame count", 0);
        }
        const uint64_t frameCount = static_cast<uint64_t>(m_impl->totalSamplesWritten);
        if (frameCount > ((std::numeric_limits<uint32_t>::max)() - headerOverhead) / bytesPerFrame) {
            return closeWithError("WAV stream exceeds RIFF size limits", 0);
        }
        const uint64_t dataSize = frameCount * bytesPerFrame;
        const uint64_t dataPadding = dataSize & 1u;
        const uint64_t riffSize = headerOverhead + dataSize + dataPadding;
        if (dataSize > (std::numeric_limits<uint32_t>::max)() ||
            riffSize > (std::numeric_limits<uint32_t>::max)()) {
            return closeWithError("WAV stream exceeds RIFF size limits", 0);
        }

        if (dataPadding != 0) {
            const char pad = 0;
            m_impl->file.write(&pad, 1);
            if (!m_impl->file) {
                return closeWithError("Failed to pad WAV stream data", errno);
            }
        }

        uint8_t sizeBytes[4];
        encodeUint32LE(sizeBytes, static_cast<uint32_t>(riffSize));
        m_impl->file.seekp(4, std::ios::beg);
        m_impl->file.write(reinterpret_cast<const char*>(sizeBytes), 4);
        if (!m_impl->file) {
            return closeWithError("Failed to patch WAV RIFF size", errno);
        }

        encodeUint32LE(sizeBytes, static_cast<uint32_t>(dataSize));
        m_impl->file.seekp(static_cast<std::streamoff>(m_impl->wavHeaderSize - 4), std::ios::beg);
        m_impl->file.write(reinterpret_cast<const char*>(sizeBytes), 4);
        if (!m_impl->file) {
            return closeWithError("Failed to patch WAV data size", errno);
        }
    } else if (m_impl->format == FileFormat::Mp3) {
        if (m_impl->totalSamplesWritten > 0) {
            auto flushed = m_impl->mp3Encoder.flush();
            if (!flushed) {
                m_impl->file.close();
                m_impl->mp3Encoder.reset();
                m_impl->open = false;
                return makeUnexpected(flushed.error());
            }
            if (!flushed->empty()) {
                m_impl->file.write(reinterpret_cast<const char*>(flushed->data()),
                                   static_cast<std::streamsize>(flushed->size()));
                if (!m_impl->file) {
                    return closeWithError("Failed to write final MP3 stream frames", errno);
                }
            }
            if (m_impl->xingPlaceholderBytes > 0) {
                auto xing = m_impl->mp3Encoder.buildXingFrame();
                if (xing && xing->size() == m_impl->xingPlaceholderBytes) {
                    m_impl->file.seekp(0, std::ios::beg);
                    m_impl->file.write(reinterpret_cast<const char*>(xing->data()),
                                       static_cast<std::streamsize>(xing->size()));
                    if (!m_impl->file) {
                        return closeWithError("Failed to patch MP3 Xing/Info header", errno);
                    }
                }
            }
        }
        m_impl->mp3Encoder.reset();
    } else if (m_impl->format == FileFormat::Flac) {
        flac::FlacAudio audio;
        audio.format.sampleRateHz = m_impl->sampleRate;
        audio.format.channelCount = m_impl->channels;
        audio.format.bitDepth = m_impl->bitDepth;
        audio.samples = std::move(m_impl->flacPcmBuffer);
        m_impl->flacPcmBuffer.clear();

        flac::FlacCodec codec;
        auto encoded = codec.encode(audio, m_impl->bitDepth);
        if (!encoded) {
            m_impl->file.close();
            m_impl->open = false;
            return makeUnexpected(toAudioError(encoded.error()));
        }
        if (!encoded->empty()) {
            m_impl->file.write(reinterpret_cast<const char*>(encoded->data()),
                               static_cast<std::streamsize>(encoded->size()));
            if (!m_impl->file) {
                return closeWithError("Failed to write FLAC stream data", errno);
            }
        }
    }

    m_impl->file.flush();
    if (!m_impl->file) {
        return closeWithError("Failed to flush output stream", errno);
    }
    m_impl->file.close();
    m_impl->open = false;
    return true;
}

} // namespace audio_io
