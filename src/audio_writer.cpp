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
#include <cmath>
#include <cstring>  // For memcpy, memset
#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif
#include <limits>
#include <new>
#include <stdexcept>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>  // For AudioWriteStream HANDLE (Windows-only for now)
#endif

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

} // namespace

namespace {

int defaultMp3BitrateForSampleRate(int sampleRateHz)
{
    return sampleRateHz >= 32000 ? 320 : 128;
}

}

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

// Convenience wrapper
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
    // SAFETY: totalSampleFrames might not be set correctly, derive from samples vector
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

// Encode PCM to WAV (with optional RIFF INFO metadata)
Expected<std::vector<uint8_t>, AudioError> AudioWriter::encodeWav(
    const float* pcmSamples,
    int64_t sampleFrameCount,
    int sampleRateHz,
    int channelCount,
    int bitDepth,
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

    const size_t bytesPerSample = static_cast<size_t>(bitDepth / 8);
    const uint64_t frameCount = static_cast<uint64_t>(sampleFrameCount);
    const uint64_t channels = static_cast<uint64_t>(channelCount);
    const uint32_t fmtChunkSize = channelCount > 2 ? 40u : 16u;
    const uint64_t riffSizeOverhead = 20u + fmtChunkSize;
    const size_t wavHeaderSize = 28u + fmtChunkSize;
    if (frameCount > (std::numeric_limits<size_t>::max)() / channels) {
        return makeUnexpected(AudioError{"WAV input sample count overflows", 0});
    }
    const size_t totalSamples = static_cast<size_t>(frameCount * channels);
    constexpr uint64_t maxRiffChunkSize =
        (std::numeric_limits<uint32_t>::max)();
    if (static_cast<uint64_t>(totalSamples) >
        maxRiffChunkSize / bytesPerSample) {
        return makeUnexpected(AudioError{"WAV input exceeds RIFF size limits", 0});
    }
    const uint64_t dataBytes =
        static_cast<uint64_t>(totalSamples) * bytesPerSample;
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
    
    // Calculate sizes
    const uint32_t dataSize = static_cast<uint32_t>(dataBytes);
    const uint32_t byteRate = static_cast<uint32_t>(
        static_cast<uint64_t>(sampleRateHz) * channels * bytesPerSample);
    const uint16_t blockAlign = static_cast<uint16_t>(channels * bytesPerSample);
    const uint32_t chunkSize = static_cast<uint32_t>(
        riffSizeOverhead + dataBytes + dataPadding);
    
    wavData.reserve(
        wavHeaderSize + static_cast<size_t>(dataSize) +
        static_cast<size_t>(dataPadding));
    
    // RIFF chunk descriptor
    wavData.insert(wavData.end(), {'R', 'I', 'F', 'F'});
    wavData.insert(wavData.end(), reinterpret_cast<const uint8_t*>(&chunkSize), reinterpret_cast<const uint8_t*>(&chunkSize) + 4);
    wavData.insert(wavData.end(), {'W', 'A', 'V', 'E'});
    
    // fmt sub-chunk
    const uint16_t subFormatCode = (bitDepth == 32) ? 3 : 1;
    const uint16_t audioFormat = channelCount > 2 ? 0xFFFE : subFormatCode;
    const uint16_t numChannels = static_cast<uint16_t>(channelCount);
    
    wavData.insert(wavData.end(), {'f', 'm', 't', ' '});
    wavData.insert(wavData.end(), reinterpret_cast<const uint8_t*>(&fmtChunkSize), reinterpret_cast<const uint8_t*>(&fmtChunkSize) + 4);
    wavData.insert(wavData.end(), reinterpret_cast<const uint8_t*>(&audioFormat), reinterpret_cast<const uint8_t*>(&audioFormat) + 2);
    wavData.insert(wavData.end(), reinterpret_cast<const uint8_t*>(&numChannels), reinterpret_cast<const uint8_t*>(&numChannels) + 2);
    wavData.insert(wavData.end(), reinterpret_cast<const uint8_t*>(&sampleRateHz), reinterpret_cast<const uint8_t*>(&sampleRateHz) + 4);
    wavData.insert(wavData.end(), reinterpret_cast<const uint8_t*>(&byteRate), reinterpret_cast<const uint8_t*>(&byteRate) + 4);
    wavData.insert(wavData.end(), reinterpret_cast<const uint8_t*>(&blockAlign), reinterpret_cast<const uint8_t*>(&blockAlign) + 2);
    const uint16_t bitsPerSample = static_cast<uint16_t>(bitDepth);
    wavData.insert(wavData.end(), reinterpret_cast<const uint8_t*>(&bitsPerSample), reinterpret_cast<const uint8_t*>(&bitsPerSample) + 2);
    if (channelCount > 2) {
        const uint16_t extensionSize = 22;
        const uint16_t validBitsPerSample = static_cast<uint16_t>(bitDepth);
        const uint32_t channelMask = 0;
        const uint8_t subFormat[16] = {
            static_cast<uint8_t>(subFormatCode), 0, 0, 0,
            0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71
        };
        wavData.insert(wavData.end(),
            reinterpret_cast<const uint8_t*>(&extensionSize),
            reinterpret_cast<const uint8_t*>(&extensionSize) + 2);
        wavData.insert(wavData.end(),
            reinterpret_cast<const uint8_t*>(&validBitsPerSample),
            reinterpret_cast<const uint8_t*>(&validBitsPerSample) + 2);
        wavData.insert(wavData.end(),
            reinterpret_cast<const uint8_t*>(&channelMask),
            reinterpret_cast<const uint8_t*>(&channelMask) + 4);
        wavData.insert(wavData.end(), subFormat, subFormat + sizeof(subFormat));
    }
    
    // data sub-chunk
    wavData.insert(wavData.end(), {'d', 'a', 't', 'a'});
    wavData.insert(wavData.end(), reinterpret_cast<const uint8_t*>(&dataSize), reinterpret_cast<const uint8_t*>(&dataSize) + 4);
    
    // Write audio data
    size_t headerSize = wavData.size();
    wavData.resize(headerSize + dataSize);
    uint8_t* outPtr = wavData.data() + headerSize;
    
    if (bitDepth == 16) {
        // TPDF Dithering: Triangular Probability Density Function
        // Eliminates quantization distortion when converting Float to Int16
        uint32_t rng_state = 123456789;
        
#if defined(__x86_64__) || defined(_M_X64)
        size_t i = 0;
        __m128i rng = _mm_set_epi32(rng_state ^ 0x12345678, rng_state ^ 0x9ABCDEF0, 
                                    rng_state ^ 0x0FEDCBA9, rng_state ^ 0x87654321);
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
            _mm_storel_epi64((__m128i*)outPtr, pcm16);
            outPtr += 8;
        }
        
        rng_state = _mm_cvtsi128_si32(rng);
        
        for (; i < totalSamples; ++i) {
            float sample = pcmSamples[i];
            rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
            float r1 = (float)(rng_state & 0xFFFF) * (1.0f / 65535.0f) - 0.5f;
            rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
            float r2 = (float)(rng_state & 0xFFFF) * (1.0f / 65535.0f) - 0.5f;
            float val = sample * 32768.0f + (r1 + r2);
            short pcm16;
            if (val >= 32767.0f) pcm16 = 32767;
            else if (val <= -32768.0f) pcm16 = -32768;
            else pcm16 = static_cast<short>(val);
            std::memcpy(outPtr, &pcm16, 2);
            outPtr += 2;
        }
#else
        for (size_t i = 0; i < totalSamples; ++i) {
            float sample = pcmSamples[i];
            rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
            float r1 = (float)(rng_state & 0xFFFF) * (1.0f / 65535.0f) - 0.5f;
            rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
            float r2 = (float)(rng_state & 0xFFFF) * (1.0f / 65535.0f) - 0.5f;
            float val = sample * 32768.0f + (r1 + r2);
            short pcm16;
            if (val >= 32767.0f) pcm16 = 32767;
            else if (val <= -32768.0f) pcm16 = -32768;
            else pcm16 = static_cast<short>(val);
            std::memcpy(outPtr, &pcm16, 2);
            outPtr += 2;
        }
#endif
    } else if (bitDepth == 24) {
        // TPDF Dithering for 24-bit
        uint32_t rng_state = 123456789;
        const float max_val = 8388607.0f; // 2^23 - 1
        const float min_val = -8388608.0f;
        
        for (size_t i = 0; i < totalSamples; ++i) {
            float sample = pcmSamples[i];
            
            rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
            float r1 = (float)(rng_state & 0xFFFF) * (1.0f / 65535.0f) - 0.5f;
            rng_state ^= rng_state << 13; rng_state ^= rng_state >> 17; rng_state ^= rng_state << 5;
            float r2 = (float)(rng_state & 0xFFFF) * (1.0f / 65535.0f) - 0.5f;
            
            float dither = r1 + r2;
            float val = sample * 8388608.0f + dither;
            
            int pcm24;
            if (val >= max_val) pcm24 = 8388607;
            else if (val <= min_val) pcm24 = -8388608;
            else pcm24 = static_cast<int>(val);
            
            // Write 3 bytes little-endian
            outPtr[0] = static_cast<uint8_t>(pcm24 & 0xFF);
            outPtr[1] = static_cast<uint8_t>((pcm24 >> 8) & 0xFF);
            outPtr[2] = static_cast<uint8_t>((pcm24 >> 16) & 0xFF);
            outPtr += 3;
        }
    } else {
        if (totalSamples != 0) {
            std::memcpy(outPtr, pcmSamples, totalSamples * sizeof(float));
        }
    }
    if (dataPadding != 0) wavData.push_back(0);
    
    if (metadata && !metadata->isEmpty()) {
        auto result = metadata::RiffInfoWriter::insertMetadataChunks(
            wavData, *metadata);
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

// Convenience wrapper
Expected<std::vector<uint8_t>, AudioError> AudioWriter::encodeWav(
    const AudioData& audioData,
    int bitDepth,
    const AudioMetadata* metadata
) {
    // SAFETY: derive sampleFrameCount from samples vector if totalSampleFrames is wrong
    int64_t sampleFrameCount = audioData.format.totalSampleFrames;
    if (sampleFrameCount <= 0 && !audioData.samples.empty() && audioData.format.channelCount > 0) {
        sampleFrameCount = static_cast<int64_t>(audioData.samples.size()) / audioData.format.channelCount;
    }
    
    return encodeWav(
        audioData.samples.data(),
        sampleFrameCount,
        audioData.format.sampleRateHz,
        audioData.format.channelCount,
        bitDepth,
        metadata
    );
}

// Write to file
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
    
    // Write to file using portable I/O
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

// writeToFile - properly scoped as AudioWriter member
Expected<bool, AudioError> AudioWriter::writeToFile(
    const std::filesystem::path& filePath,
    const std::vector<uint8_t>& fileData
) {
    return io::writeEntireFile(filePath, std::span<const uint8_t>{fileData});
}

// ============================================================================
// AudioWriteStream - Full Implementation
// ============================================================================
// WAV: writes header on open(), streams PCM chunks, patches sizes on close().
// MP3: accumulates PCM in memory, encodes all at once on close() via Mp3Codec.
//      (mp3enc.h cannot be included here due to windows.h <cmath> collision)

#include "mp3/mpeg_layer3_codec.h"

#ifdef _WIN32
// ============================================================================
// WINDOWS IMPLEMENTATION
// ============================================================================

namespace {

bool writeHandleExactly(
    HANDLE fileHandle,
    const void* data,
    size_t size,
    DWORD& error)
{
    const auto* cursor = static_cast<const uint8_t*>(data);
    while (size != 0) {
        const DWORD requested = static_cast<DWORD>(
            (std::min)(size,
                static_cast<size_t>((std::numeric_limits<DWORD>::max)())));
        DWORD written = 0;
        if (!WriteFile(fileHandle, cursor, requested, &written, nullptr)) {
            error = GetLastError();
            return false;
        }
        if (written == 0) {
            error = ERROR_WRITE_FAULT;
            return false;
        }
        cursor += written;
        size -= written;
    }
    return true;
}

bool writeHandleAt(
    HANDLE fileHandle,
    LONGLONG offset,
    const void* data,
    size_t size,
    DWORD& error)
{
    LARGE_INTEGER position;
    position.QuadPart = offset;
    if (!SetFilePointerEx(fileHandle, position, nullptr, FILE_BEGIN)) {
        error = GetLastError();
        return false;
    }
    return writeHandleExactly(fileHandle, data, size, error);
}

void encodeUint32LE(uint8_t* destination, uint32_t value) {
    destination[0] = static_cast<uint8_t>(value & 0xFF);
    destination[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
    destination[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
    destination[3] = static_cast<uint8_t>((value >> 24) & 0xFF);
}

} // namespace

struct AudioWriteStream::Impl {
    HANDLE    fileHandle = INVALID_HANDLE_VALUE;
    bool      isWav      = false;
    int       sampleRate = 0;
    int       channels   = 0;
    int       bitDepth   = 0;  // WAV only: 16, 24, or 32
    int64_t   totalSamplesWritten = 0;

    // MP3-specific: buffer all PCM, encode on close()
    int                    mp3Bitrate = 0;
    std::vector<float>     mp3PcmBuffer;

    // TPDF dither PRNG state (persistent across chunks for determinism)
    uint32_t  rngState = 123456789;
};

AudioWriteStream::AudioWriteStream() : m_impl(new Impl()) {}

AudioWriteStream::~AudioWriteStream() {
    if (m_impl) {
        if (m_impl->fileHandle != INVALID_HANDLE_VALUE) {
            close(); // best-effort finalize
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
            if (m_impl->fileHandle != INVALID_HANDLE_VALUE) close();
            delete m_impl;
        }
        m_impl = other.m_impl;
        other.m_impl = nullptr;
    }
    return *this;
}

bool AudioWriteStream::isOpen() const {
    return m_impl && m_impl->fileHandle != INVALID_HANDLE_VALUE;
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
    if (m_impl->fileHandle != INVALID_HANDLE_VALUE) {
        return makeUnexpected(AudioError{"Stream already open", 0});
    }
    if (metadata != nullptr && !metadata->isEmpty()) {
        return makeUnexpected(AudioError{
            "AudioWriteStream does not support metadata; use AudioWriter::writeFile()",
            0});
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
        if (sampleRateHz < 8000 || sampleRateHz > 48000 ||
            channelCount < 1 || channelCount > 2 ||
            bitDepth_or_bitrate < 8 || bitDepth_or_bitrate > 320) {
            return makeUnexpected(AudioError{
                "MP3 stream sample rate, channels, or bitrate is invalid", 0});
        }
    } else {
        return makeUnexpected(AudioError{
            "AudioWriteStream: unsupported format", 0});
    }

#ifdef _WIN32
    HANDLE hFile = CreateFileW(
        filePath.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        return makeUnexpected(AudioError{
            "Cannot create output file", static_cast<int>(GetLastError())
        });
    }
#else
    // AudioWriteStream is Windows-only (uses HANDLE-based I/O for performance)
    // On Linux/macOS, use AudioWriter::writeFile() for complete file writing
    return makeUnexpected(AudioError{"AudioWriteStream not yet implemented on this platform", 0});
#endif
    
    m_impl->fileHandle  = hFile;
    m_impl->sampleRate  = sampleRateHz;
    m_impl->channels    = channelCount;
    m_impl->totalSamplesWritten = 0;

    if (format == FileFormat::Wave) {
        m_impl->isWav    = true;
        m_impl->bitDepth = bitDepth_or_bitrate;

        // Write a WAV header with placeholder sizes (patched in close())
        uint8_t header[44];
        memset(header, 0, 44);

        int bytesPerSample = m_impl->bitDepth / 8;
        int byteRate       = sampleRateHz * channelCount * bytesPerSample;
        short blockAlign   = static_cast<short>(channelCount * bytesPerSample);
        short audioFormat  = (m_impl->bitDepth == 32) ? 3 : 1; // IEEE float or PCM
        short numChannels  = static_cast<short>(channelCount);
        short bitsPerSamp  = static_cast<short>(m_impl->bitDepth);

        memcpy(header + 0, "RIFF", 4);
        memcpy(header + 8, "WAVE", 4);
        memcpy(header + 12, "fmt ", 4);
        int fmtSize = 16;
        memcpy(header + 16, &fmtSize, 4);
        memcpy(header + 20, &audioFormat, 2);
        memcpy(header + 22, &numChannels, 2);
        memcpy(header + 24, &sampleRateHz, 4);
        memcpy(header + 28, &byteRate, 4);
        memcpy(header + 32, &blockAlign, 2);
        memcpy(header + 34, &bitsPerSamp, 2);
        memcpy(header + 36, "data", 4);
        // header[4..7] and header[40..43] are zero (patched in close())

        DWORD writeError = ERROR_SUCCESS;
        if (!writeHandleExactly(hFile, header, sizeof(header), writeError)) {
            CloseHandle(hFile);
            m_impl->fileHandle = INVALID_HANDLE_VALUE;
            return makeUnexpected(AudioError{
                "Failed to write WAV stream header",
                static_cast<int>(writeError)});
        }
    } else if (format == FileFormat::Mp3) {
        m_impl->isWav      = false;
        m_impl->mp3Bitrate = bitDepth_or_bitrate;
        m_impl->mp3PcmBuffer.clear();
    }

    return true;
}

Expected<bool, AudioError> AudioWriteStream::writeChunk(
    const float* pcmSamples,
    size_t sampleFrameCount
) {
    if (!m_impl || m_impl->fileHandle == INVALID_HANDLE_VALUE) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }
    if (sampleFrameCount == 0) return true;
    if (!pcmSamples) {
        return makeUnexpected(AudioError{
            "AudioWriteStream samples are null", 0});
    }

    int ch = m_impl->channels;
    const size_t channelCount = static_cast<size_t>(ch);
    if (sampleFrameCount >
        (std::numeric_limits<size_t>::max)() / channelCount) {
        return makeUnexpected(AudioError{
            "AudioWriteStream sample count overflows", 0});
    }
    const size_t totalSampleCount = sampleFrameCount * channelCount;
    if (totalSampleCount >
        static_cast<size_t>((std::numeric_limits<int>::max)())) {
        return makeUnexpected(AudioError{
            "AudioWriteStream chunk exceeds the supported size", 0});
    }
    const int totalSamples = static_cast<int>(totalSampleCount);

    if (m_impl->isWav) {
        // Convert float PCM to target bit depth and write directly to disk
        int bytesPerSample = m_impl->bitDepth / 8;
        const uint64_t frameBytes =
            static_cast<uint64_t>(channelCount) * bytesPerSample;
        const uint64_t currentFrames =
            static_cast<uint64_t>(m_impl->totalSamplesWritten);
        const uint64_t maxFrames =
            ((std::numeric_limits<uint32_t>::max)() - 36ull) / frameBytes;
        if (m_impl->totalSamplesWritten < 0 ||
            currentFrames > maxFrames ||
            static_cast<uint64_t>(sampleFrameCount) >
                maxFrames - currentFrames) {
            return makeUnexpected(AudioError{
                "WAV stream exceeds RIFF size limits", 0});
        }
        const uint64_t resultingDataBytes =
            (currentFrames + static_cast<uint64_t>(sampleFrameCount))
            * frameBytes;
        if (36ull + resultingDataBytes + (resultingDataBytes & 1ull) >
            (std::numeric_limits<uint32_t>::max)()) {
            return makeUnexpected(AudioError{
                "WAV stream exceeds RIFF size limits", 0});
        }

        if (totalSampleCount >
            (std::numeric_limits<size_t>::max)() /
                static_cast<size_t>(bytesPerSample)) {
            return makeUnexpected(AudioError{
                "WAV stream chunk size overflows", 0});
        }
        const size_t chunkBytes =
            totalSampleCount * static_cast<size_t>(bytesPerSample);
        if (chunkBytes >
            static_cast<size_t>((std::numeric_limits<DWORD>::max)())) {
            return makeUnexpected(AudioError{
                "WAV stream chunk exceeds the Windows write limit", 0});
        }
        if (m_impl->bitDepth != 32) {
            for (size_t i = 0; i < totalSampleCount; ++i) {
                if (!std::isfinite(pcmSamples[i])) {
                    return makeUnexpected(AudioError{
                        "WAV PCM stream contains a non-finite value", 0});
                }
            }
        }
        // Use stack buffer for small chunks, heap for large
        constexpr size_t STACK_LIMIT = 4096;
        uint8_t stackBuf[STACK_LIMIT];
        std::vector<uint8_t> heapBuf;
        uint8_t* outBuf;

        if (chunkBytes <= STACK_LIMIT) {
            outBuf = stackBuf;
        } else {
            try {
                heapBuf.resize(chunkBytes);
            } catch (const std::bad_alloc&) {
                return makeUnexpected(AudioError{
                    "Insufficient memory for WAV stream chunk", 0});
            } catch (const std::length_error&) {
                return makeUnexpected(AudioError{
                    "WAV stream chunk exceeds container limits", 0});
            }
            outBuf = heapBuf.data();
        }

        uint8_t* ptr = outBuf;

        if (m_impl->bitDepth == 16) {
#if defined(__x86_64__) || defined(_M_X64)
            // SSE2 SIMD implementation (4 samples at once)
            int i = 0;
            // Seed 4 separate PRNG streams based on the single rngState
            __m128i rng = _mm_set_epi32(m_impl->rngState ^ 0x12345678, m_impl->rngState ^ 0x9ABCDEF0, 
                                        m_impl->rngState ^ 0x0FEDCBA9, m_impl->rngState ^ 0x87654321);
            __m128 scale32k = _mm_set1_ps(32768.0f);
            __m128 norm = _mm_set1_ps(1.0f / 65535.0f);
            __m128 offset = _mm_set1_ps(-0.5f);
            __m128i mask = _mm_set1_epi32(0xFFFF);
            
            for (; i <= totalSamples - 4; i += 4) {
                // TPDF requires 2 random numbers per sample
                // R1
                rng = _mm_xor_si128(rng, _mm_slli_epi32(rng, 13));
                rng = _mm_xor_si128(rng, _mm_srli_epi32(rng, 17));
                rng = _mm_xor_si128(rng, _mm_slli_epi32(rng, 5));
                __m128i r1_int = _mm_and_si128(rng, mask);
                __m128 r1_flt = _mm_add_ps(_mm_mul_ps(_mm_cvtepi32_ps(r1_int), norm), offset);
                
                // R2
                rng = _mm_xor_si128(rng, _mm_slli_epi32(rng, 13));
                rng = _mm_xor_si128(rng, _mm_srli_epi32(rng, 17));
                rng = _mm_xor_si128(rng, _mm_slli_epi32(rng, 5));
                __m128i r2_int = _mm_and_si128(rng, mask);
                __m128 r2_flt = _mm_add_ps(_mm_mul_ps(_mm_cvtepi32_ps(r2_int), norm), offset);
                
                __m128 tpdf = _mm_add_ps(r1_flt, r2_flt);
                
                // Load 4 floats
                __m128 floats = _mm_loadu_ps(&pcmSamples[i]);
                // Scale by 32768 and add TPDF dither
                __m128 scaled = _mm_add_ps(_mm_mul_ps(floats, scale32k), tpdf);
                // Convert to int32 (truncates/rounds depending on CSR)
                __m128i ints = _mm_cvtps_epi32(scaled);
                // Saturating pack to int16 (takes 2 __m128i, we just duplicate to fill)
                __m128i pcm16 = _mm_packs_epi32(ints, ints);
                // Store lower 64 bits (4 x 16-bit)
                _mm_storel_epi64((__m128i*)ptr, pcm16);
                ptr += 8;
            }
            
            // Save state back (just take one channel's state)
            m_impl->rngState = _mm_cvtsi128_si32(rng);
            
            // Scalar fallback for remaining samples
            for (; i < totalSamples; ++i) {
                float sample = pcmSamples[i];
                m_impl->rngState ^= m_impl->rngState << 13;
                m_impl->rngState ^= m_impl->rngState >> 17;
                m_impl->rngState ^= m_impl->rngState << 5;
                float r1 = (float)(m_impl->rngState & 0xFFFF) * (1.0f / 65535.0f) - 0.5f;
                m_impl->rngState ^= m_impl->rngState << 13;
                m_impl->rngState ^= m_impl->rngState >> 17;
                m_impl->rngState ^= m_impl->rngState << 5;
                float r2 = (float)(m_impl->rngState & 0xFFFF) * (1.0f / 65535.0f) - 0.5f;
                float val = sample * 32768.0f + (r1 + r2);

                short pcm16;
                if (val >= 32767.0f) pcm16 = 32767;
                else if (val <= -32768.0f) pcm16 = -32768;
                else pcm16 = static_cast<short>(val);

                memcpy(ptr, &pcm16, 2);
                ptr += 2;
            }
#else
            for (int i = 0; i < totalSamples; ++i) {
                float sample = pcmSamples[i];
                // TPDF dither
                m_impl->rngState ^= m_impl->rngState << 13;
                m_impl->rngState ^= m_impl->rngState >> 17;
                m_impl->rngState ^= m_impl->rngState << 5;
                float r1 = (float)(m_impl->rngState & 0xFFFF) * (1.0f / 65535.0f) - 0.5f;
                m_impl->rngState ^= m_impl->rngState << 13;
                m_impl->rngState ^= m_impl->rngState >> 17;
                m_impl->rngState ^= m_impl->rngState << 5;
                float r2 = (float)(m_impl->rngState & 0xFFFF) * (1.0f / 65535.0f) - 0.5f;
                float val = sample * 32768.0f + (r1 + r2);

                short pcm16;
                if (val >= 32767.0f) pcm16 = 32767;
                else if (val <= -32768.0f) pcm16 = -32768;
                else pcm16 = static_cast<short>(val);

                memcpy(ptr, &pcm16, 2);
                ptr += 2;
            }
#endif
        } else if (m_impl->bitDepth == 24) {
            for (int i = 0; i < totalSamples; ++i) {
                float sample = pcmSamples[i];
                m_impl->rngState ^= m_impl->rngState << 13;
                m_impl->rngState ^= m_impl->rngState >> 17;
                m_impl->rngState ^= m_impl->rngState << 5;
                float r1 = (float)(m_impl->rngState & 0xFFFF) * (1.0f / 65535.0f) - 0.5f;
                m_impl->rngState ^= m_impl->rngState << 13;
                m_impl->rngState ^= m_impl->rngState >> 17;
                m_impl->rngState ^= m_impl->rngState << 5;
                float r2 = (float)(m_impl->rngState & 0xFFFF) * (1.0f / 65535.0f) - 0.5f;
                float val = sample * 8388608.0f + (r1 + r2);

                int pcm24;
                if (val >= 8388607.0f) pcm24 = 8388607;
                else if (val <= -8388608.0f) pcm24 = -8388608;
                else pcm24 = static_cast<int>(val);

                ptr[0] = static_cast<uint8_t>(pcm24 & 0xFF);
                ptr[1] = static_cast<uint8_t>((pcm24 >> 8) & 0xFF);
                ptr[2] = static_cast<uint8_t>((pcm24 >> 16) & 0xFF);
                ptr += 3;
            }
        } else { // 32-bit float: direct copy
            memcpy(ptr, pcmSamples, totalSamples * sizeof(float));
        }

        DWORD writeError = ERROR_SUCCESS;
        if (!writeHandleExactly(
                m_impl->fileHandle, outBuf, chunkBytes, writeError)) {
            CloseHandle(m_impl->fileHandle);
            m_impl->fileHandle = INVALID_HANDLE_VALUE;
            return makeUnexpected(AudioError{
                "Failed to write WAV stream chunk",
                static_cast<int>(writeError)});
        }
        m_impl->totalSamplesWritten += static_cast<int64_t>(sampleFrameCount);

    } else {
        // MP3: accumulate interleaved PCM (encode all at once in close())
        if (static_cast<uint64_t>(sampleFrameCount) >
            static_cast<uint64_t>((std::numeric_limits<int64_t>::max)()
                - m_impl->totalSamplesWritten)) {
            return makeUnexpected(AudioError{
                "MP3 stream sample count overflows", 0});
        }
        if (totalSampleCount >
            m_impl->mp3PcmBuffer.max_size() - m_impl->mp3PcmBuffer.size()) {
            return makeUnexpected(AudioError{
                "MP3 stream buffer exceeds container limits", 0});
        }
        try {
            m_impl->mp3PcmBuffer.insert(
                m_impl->mp3PcmBuffer.end(),
                pcmSamples, pcmSamples + totalSampleCount);
        } catch (const std::bad_alloc&) {
            return makeUnexpected(AudioError{
                "Insufficient memory for MP3 stream buffer", 0});
        } catch (const std::length_error&) {
            return makeUnexpected(AudioError{
                "MP3 stream buffer exceeds container limits", 0});
        }
        m_impl->totalSamplesWritten += static_cast<int64_t>(sampleFrameCount);
    }

    return true;
}

Expected<bool, AudioError> AudioWriteStream::close() {
    if (!m_impl || m_impl->fileHandle == INVALID_HANDLE_VALUE) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }

    const auto closeWithError = [this](const char* message, DWORD error) {
        CloseHandle(m_impl->fileHandle);
        m_impl->fileHandle = INVALID_HANDLE_VALUE;
        return makeUnexpected(AudioError{message, static_cast<int>(error)});
    };

    if (m_impl->isWav) {
        const uint64_t bytesPerFrame =
            static_cast<uint64_t>(m_impl->channels) *
            static_cast<uint64_t>(m_impl->bitDepth / 8);
        if (m_impl->totalSamplesWritten < 0) {
            return closeWithError("Invalid WAV stream frame count", ERROR_INVALID_DATA);
        }
        const uint64_t frameCount =
            static_cast<uint64_t>(m_impl->totalSamplesWritten);
        if (frameCount >
            (static_cast<uint64_t>((std::numeric_limits<uint32_t>::max)()) -
             36u) / bytesPerFrame) {
            return closeWithError(
                "WAV stream exceeds RIFF size limits", ERROR_FILE_TOO_LARGE);
        }
        const uint64_t dataSize = frameCount * bytesPerFrame;
        const uint64_t dataPadding = dataSize & 1u;
        const uint64_t riffSize = 36u + dataSize + dataPadding;
        if (dataSize > (std::numeric_limits<uint32_t>::max)() ||
            riffSize > (std::numeric_limits<uint32_t>::max)()) {
            return closeWithError("WAV stream exceeds RIFF size limits", ERROR_FILE_TOO_LARGE);
        }

        DWORD writeError = ERROR_SUCCESS;
        const uint8_t padding = 0;
        if (dataPadding != 0 &&
            !writeHandleExactly(m_impl->fileHandle, &padding, 1, writeError)) {
            return closeWithError("Failed to pad WAV stream data", writeError);
        }

        uint8_t sizeBytes[4];
        encodeUint32LE(sizeBytes, static_cast<uint32_t>(riffSize));
        if (!writeHandleAt(m_impl->fileHandle, 4, sizeBytes, sizeof(sizeBytes), writeError)) {
            return closeWithError("Failed to patch WAV RIFF size", writeError);
        }
        encodeUint32LE(sizeBytes, static_cast<uint32_t>(dataSize));
        if (!writeHandleAt(m_impl->fileHandle, 40, sizeBytes, sizeof(sizeBytes), writeError)) {
            return closeWithError("Failed to patch WAV data size", writeError);
        }

    } else if (!m_impl->mp3PcmBuffer.empty()) {
        // Encode all accumulated PCM via Mp3Codec (compiled in its own TU)
        mp3::Mp3Codec codec;
        auto result = codec.encode(
            m_impl->mp3PcmBuffer.data(),
            m_impl->totalSamplesWritten,
            m_impl->sampleRate,
            m_impl->channels,
            m_impl->mp3Bitrate
        );
        if (!result) {
            CloseHandle(m_impl->fileHandle);
            m_impl->fileHandle = INVALID_HANDLE_VALUE;
            m_impl->mp3PcmBuffer.clear();
            return makeUnexpected(result.error());
        }
        const auto& mp3Data = result.value();
        DWORD writeError = ERROR_SUCCESS;
        if (!writeHandleExactly(
                m_impl->fileHandle, mp3Data.data(),
                mp3Data.size(), writeError)) {
            m_impl->mp3PcmBuffer.clear();
            return closeWithError("Failed to write MP3 stream data", writeError);
        }
        m_impl->mp3PcmBuffer.clear();
    }

    if (!FlushFileBuffers(m_impl->fileHandle)) {
        return closeWithError(
            "Failed to flush output stream", GetLastError());
    }
    if (!CloseHandle(m_impl->fileHandle)) {
        const DWORD closeError = GetLastError();
        m_impl->fileHandle = INVALID_HANDLE_VALUE;
        return makeUnexpected(AudioError{
            "Failed to close output stream", static_cast<int>(closeError)});
    }
    m_impl->fileHandle = INVALID_HANDLE_VALUE;
    return true;
}

#else
// ============================================================================
// LINUX/MACOS STUB IMPLEMENTATION
// ============================================================================

struct AudioWriteStream::Impl {
    bool dummy = false;
};

AudioWriteStream::AudioWriteStream() : m_impl(new Impl()) {}

AudioWriteStream::~AudioWriteStream() {
    delete m_impl;
}

AudioWriteStream::AudioWriteStream(AudioWriteStream&& other) noexcept
    : m_impl(other.m_impl) {
    other.m_impl = nullptr;
}

AudioWriteStream& AudioWriteStream::operator=(AudioWriteStream&& other) noexcept {
    if (this != &other) {
        delete m_impl;
        m_impl = other.m_impl;
        other.m_impl = nullptr;
    }
    return *this;
}

bool AudioWriteStream::isOpen() const {
    return false;
}

Expected<bool, AudioError> AudioWriteStream::open(
    const std::filesystem::path& /*filePath*/,
    FileFormat /*format*/,
    int /*sampleRateHz*/,
    int /*channelCount*/,
    int /*bitDepth_or_bitrate*/,
    const AudioMetadata* /*metadata*/
) {
    return makeUnexpected(AudioError{
        "AudioWriteStream not implemented on this platform. Use AudioWriter::writeFile() instead.", 0
    });
}

Expected<bool, AudioError> AudioWriteStream::writeChunk(
    const float* /*pcmSamples*/,
    size_t /*sampleFrameCount*/
) {
    return makeUnexpected(AudioError{"AudioWriteStream not implemented on this platform", 0});
}

Expected<bool, AudioError> AudioWriteStream::close() {
    return makeUnexpected(AudioError{"AudioWriteStream not implemented on this platform", 0});
}

#endif

} // namespace audio_io
