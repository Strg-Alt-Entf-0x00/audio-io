// wave_decoder.cpp - WAV/WAVE file decoder implementation
// Part of audio-io-1.0.0
// Cross-platform, C++20

#include "wave_decoder.h"
#include "../io/file_reader.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <limits>
#include <utility>
#include <new>
#include <stdexcept>
#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <immintrin.h>
#elif defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif
#endif

namespace audio_io {
namespace wave {

namespace {

uint16_t readUint16LE(const uint8_t* data) {
    return static_cast<uint16_t>(data[0])
        | static_cast<uint16_t>(static_cast<uint16_t>(data[1]) << 8);
}

uint32_t readUint32LE(const uint8_t* data) {
    return static_cast<uint32_t>(data[0])
        | (static_cast<uint32_t>(data[1]) << 8)
        | (static_cast<uint32_t>(data[2]) << 16)
        | (static_cast<uint32_t>(data[3]) << 24);
}

uint64_t readUint64LE(const uint8_t* data) {
    return static_cast<uint64_t>(readUint32LE(data))
        | (static_cast<uint64_t>(readUint32LE(data + 4)) << 32);
}

} // namespace

// Read entire file into memory using portable I/O
Expected<std::vector<uint8_t>, AudioError> WaveDecoder::readEntireFile(const std::filesystem::path& filePath) {
    return io::readEntireFile(filePath);
}

// Find chunk in WAVE/RF64 file
bool WaveDecoder::findChunk(const uint8_t* fileData, size_t fileSize,
                           const char* chunkId, size_t* offsetOut, size_t* sizeOut) {
    if (!fileData || !chunkId || !offsetOut || !sizeOut || fileSize < 12) {
        return false;
    }

    const bool isRf64 = std::memcmp(fileData, "RF64", 4) == 0;
    bool hasDs64 = false;
    uint64_t ds64DataSize = 0;
    const uint8_t* ds64TablePtr = nullptr;
    uint32_t ds64TableEntries = 0;

    // Skip RIFF/RF64 header (12 bytes)
    size_t offset = 12;

    while (offset <= fileSize && fileSize - offset >= sizeof(ChunkHeader)) {
        ChunkHeader header;
        std::memcpy(&header, fileData + offset, sizeof(ChunkHeader));
        header.chunkSize = readUint32LE(fileData + offset + 4);
        const size_t dataOffset = offset + sizeof(ChunkHeader);

        uint64_t effectiveSize = header.chunkSize;
        if (isRf64 && !hasDs64 && std::memcmp(header.chunkId, "ds64", 4) == 0) {
            if (header.chunkSize >= 28 && header.chunkSize <= fileSize - dataOffset) {
                hasDs64 = true;
                ds64DataSize = readUint64LE(fileData + dataOffset + 8);
                const uint32_t tableLen = readUint32LE(fileData + dataOffset + 24);
                const uint64_t tableBytes = static_cast<uint64_t>(tableLen) * 12u;
                if (28u + tableBytes <= header.chunkSize) {
                    ds64TablePtr = fileData + dataOffset + 28;
                    ds64TableEntries = tableLen;
                }
            }
        } else if (isRf64 && hasDs64 && header.chunkSize == 0xFFFFFFFFu) {
            if (std::memcmp(header.chunkId, "data", 4) == 0) {
                effectiveSize = ds64DataSize;
            } else if (ds64TablePtr != nullptr) {
                for (uint32_t i = 0; i < ds64TableEntries; ++i) {
                    const uint8_t* entry = ds64TablePtr + static_cast<size_t>(i) * 12;
                    if (std::memcmp(entry, header.chunkId, 4) == 0) {
                        effectiveSize = readUint64LE(entry + 4);
                        break;
                    }
                }
            }
        }

        if (effectiveSize > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
            return false;
        }
        const size_t chunkSize = static_cast<size_t>(effectiveSize);

        // Check if this is the chunk we're looking for
        if (std::memcmp(header.chunkId, chunkId, 4) == 0) {
            *offsetOut = dataOffset;
            *sizeOut = chunkSize;
            return true;
        }

        // A preceding chunk must be complete before its next header can be read.
        if (chunkSize > fileSize - dataOffset) return false;
        const size_t remaining = fileSize - dataOffset - chunkSize;
        const size_t padding = chunkSize & 1u;
        if (padding > remaining) return false;
        offset = dataOffset + chunkSize + padding;
    }

    return false;
}

// Parse fmt chunk and extract audio format
Expected<AudioFormat, AudioError> WaveDecoder::parseFmtChunk(
    const uint8_t* fmtData, size_t fmtSize) {
    
    if (fmtSize < sizeof(WaveFmtChunkPcm)) {
        return makeUnexpected(AudioError{
            "WAV fmt chunk too small",
            0
        });
    }
    
    AudioFormat format = {};
    format.fileFormat = FileFormat::Wave;
    
    const uint16_t formatTag = readUint16LE(fmtData);
    const uint16_t channelCount = readUint16LE(fmtData + 2);
    const uint32_t sampleRate = readUint32LE(fmtData + 4);
    const uint16_t bitsPerSample = readUint16LE(fmtData + 14);
    uint16_t audioFormat = formatTag;

    if (formatTag == kWaveFormatExtensible) {
        static constexpr uint8_t pcmGuid[16] = {
            1, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71
        };
        static constexpr uint8_t floatGuid[16] = {
            3, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71
        };
        if (fmtSize < sizeof(WaveFmtChunkExtended)) {
            return makeUnexpected(AudioError{"Truncated WAVE_FORMAT_EXTENSIBLE fmt chunk", 0});
        }
        const uint16_t extensionSize = readUint16LE(fmtData + 16);
        if (extensionSize < 22 || extensionSize > fmtSize - 18) {
            return makeUnexpected(AudioError{"Invalid WAVE_FORMAT_EXTENSIBLE extension size", 0});
        }
        format.channelMask = readUint32LE(fmtData + 20);
        const uint8_t* subFormat = fmtData + 24;
        if (std::memcmp(subFormat, pcmGuid, sizeof(pcmGuid)) == 0) {
            audioFormat = kWaveFormatPcm;
        } else if (std::memcmp(subFormat, floatGuid, sizeof(floatGuid)) == 0) {
            audioFormat = kWaveFormatIeeeFloat;
        }
    }

    if (sampleRate > static_cast<uint32_t>((std::numeric_limits<int>::max)())) {
        return makeUnexpected(AudioError{"Invalid WAV sample rate", 0});
    }
    format.sampleRateHz = static_cast<int>(sampleRate);
    format.channelCount = static_cast<int>(channelCount);
    format.bitDepth = static_cast<int>(bitsPerSample);
    
    // Map audio format to SampleFormat
    if (audioFormat == kWaveFormatPcm) {
        switch (format.bitDepth) {
            case 8:  format.sampleFormat = SampleFormat::Int8; break;
            case 16: format.sampleFormat = SampleFormat::Int16; break;
            case 24: format.sampleFormat = SampleFormat::Int24; break;
            case 32: format.sampleFormat = SampleFormat::Int32; break;
            default:
                return makeUnexpected(AudioError{
                    "Unsupported WAV bit depth for PCM",
                    0
                });
        }
    } else if (audioFormat == kWaveFormatIeeeFloat) {
        switch (format.bitDepth) {
            case 32: format.sampleFormat = SampleFormat::Float32; break;
            case 64: format.sampleFormat = SampleFormat::Float64; break;
            default:
                return makeUnexpected(AudioError{
                    "Unsupported WAV bit depth for IEEE float",
                    0
                });
        }
    } else {
        return makeUnexpected(AudioError{
            "Unsupported WAV audio format (not PCM or IEEE float)",
            0
        });
    }
    
    // Validate format
    if (format.sampleRateHz < 8000 || format.sampleRateHz > 192000) {
        return makeUnexpected(AudioError{
            "Invalid WAV sample rate (must be 8000-192000 Hz)",
            0
        });
    }
    
    if (format.channelCount < 1 || format.channelCount > 8) {
        return makeUnexpected(AudioError{
            "Invalid WAV channel count (must be 1-8)",
            0
        });
    }
    
    return format;
}

// Read format only (fast)
Expected<AudioFormat, AudioError> WaveDecoder::readFormat(std::span<const uint8_t> fileData) {
    // Verify RIFF/RF64 + WAVE header
    if (fileData.size() < 12) {
        return makeUnexpected(AudioError{"File too small to be valid WAV", 0});
    }

    RiffChunkHeader riffHeader;
    std::memcpy(&riffHeader, fileData.data(), sizeof(RiffChunkHeader));

    const bool isRiff = std::memcmp(riffHeader.chunkId, "RIFF", 4) == 0;
    const bool isRf64 = std::memcmp(riffHeader.chunkId, "RF64", 4) == 0;
    if (!isRiff && !isRf64) {
        return makeUnexpected(AudioError{"Not a valid WAV file (missing RIFF/RF64)", 0});
    }

    if (std::memcmp(riffHeader.format, "WAVE", 4) != 0) {
        return makeUnexpected(AudioError{"Not a valid WAV file (missing WAVE)", 0});
    }

    // Find fmt chunk
    size_t fmtOffset = 0, fmtSize = 0;
    if (!findChunk(fileData.data(), fileData.size(), "fmt ", &fmtOffset, &fmtSize)) {
        return makeUnexpected(AudioError{"WAV file missing fmt chunk", 0});
    }
    if (fmtOffset > fileData.size() || fmtSize > fileData.size() - fmtOffset) {
        return makeUnexpected(AudioError{"Truncated WAV fmt chunk", 0});
    }

    // Parse fmt chunk
    auto formatResult = parseFmtChunk(fileData.data() + fmtOffset, fmtSize);
    if (!formatResult) {
        return makeUnexpected(formatResult.error());
    }

    AudioFormat format = *formatResult;

    // Find data chunk to get sample count
    size_t dataOffset = 0, dataSize = 0;
    if (!findChunk(fileData.data(), fileData.size(), "data", &dataOffset, &dataSize)) {
        return makeUnexpected(AudioError{"WAV file missing data chunk", 0});
    }
    if (dataOffset > fileData.size() || dataSize > fileData.size() - dataOffset) {
        return makeUnexpected(AudioError{"Truncated WAV data chunk", 0});
    }

    // Calculate total sample frames
    int bytesPerFrame = format.bytesPerSampleFrame();
    if (bytesPerFrame == 0) {
        return makeUnexpected(AudioError{"Invalid WAV format", 0});
    }
    if (dataSize % static_cast<size_t>(bytesPerFrame) != 0) {
        return makeUnexpected(AudioError{
            "WAV data chunk ends with an incomplete sample frame", 0});
    }

    format.totalSampleFrames = static_cast<int64_t>(dataSize) / bytesPerFrame;

    return format;
}

Expected<AudioFormat, AudioError> WaveDecoder::readFormat(const std::filesystem::path& filePath) {
    std::ifstream file(filePath, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        return makeUnexpected(AudioError{"Failed to open WAV file: " + filePath.string(), 0});
    }
    const std::streamoff endPos = file.tellg();
    if (endPos < 12) {
        return makeUnexpected(AudioError{"File too small to be valid WAV", 0});
    }
    const uint64_t fileSize = static_cast<uint64_t>(endPos);
    file.seekg(0, std::ios::beg);

    uint8_t riffBuf[12]{};
    if (!file.read(reinterpret_cast<char*>(riffBuf), 12) || file.gcount() != 12) {
        return makeUnexpected(AudioError{"Failed to read WAV header", 0});
    }
    const bool isRiff = std::memcmp(riffBuf, "RIFF", 4) == 0;
    const bool isRf64 = std::memcmp(riffBuf, "RF64", 4) == 0;
    if (!isRiff && !isRf64) {
        return makeUnexpected(AudioError{"Not a valid WAV file (missing RIFF/RF64)", 0});
    }
    if (std::memcmp(riffBuf + 8, "WAVE", 4) != 0) {
        return makeUnexpected(AudioError{"Not a valid WAV file (missing WAVE)", 0});
    }

    uint64_t ds64DataSize = 0;
    bool hasDs64 = false;
    std::vector<std::pair<std::array<char, 4>, uint64_t>> ds64Table;

    bool foundFmt = false;
    AudioFormat format{};
    bool foundData = false;
    uint64_t dataChunkOffset = 0;
    uint64_t dataChunkSize = 0;

    uint64_t offset = 12;
    while (offset + 8 <= fileSize) {
        file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
        uint8_t hdr[8]{};
        if (!file.read(reinterpret_cast<char*>(hdr), 8) || file.gcount() != 8) {
            break;
        }
        const uint32_t rawSize = readUint32LE(hdr + 4);
        const uint64_t payloadOffset = offset + 8;
        uint64_t effectiveSize = static_cast<uint64_t>(rawSize);

        if (isRf64 && !hasDs64 && std::memcmp(hdr, "ds64", 4) == 0 && rawSize >= 28 &&
            payloadOffset + rawSize <= fileSize) {
            const size_t readLen = static_cast<size_t>(std::min<uint64_t>(rawSize, 65536u));
            std::vector<uint8_t> dsBuf(readLen);
            if (file.read(reinterpret_cast<char*>(dsBuf.data()), static_cast<std::streamsize>(readLen)) &&
                static_cast<size_t>(file.gcount()) == readLen) {
                ds64DataSize = readUint64LE(dsBuf.data() + 8);
                const uint32_t tableLen = readUint32LE(dsBuf.data() + 24);
                size_t tableOff = 28;
                for (uint32_t ti = 0; ti < tableLen && tableOff + 12 <= readLen; ++ti, tableOff += 12) {
                    std::array<char, 4> tid{};
                    std::memcpy(tid.data(), dsBuf.data() + tableOff, 4);
                    ds64Table.emplace_back(tid, readUint64LE(dsBuf.data() + tableOff + 4));
                }
                hasDs64 = true;
            }
        } else if (isRf64 && hasDs64 && rawSize == 0xFFFFFFFFu) {
            if (std::memcmp(hdr, "data", 4) == 0) {
                effectiveSize = ds64DataSize;
            } else {
                for (const auto& entry : ds64Table) {
                    if (std::memcmp(hdr, entry.first.data(), 4) == 0) {
                        effectiveSize = entry.second;
                        break;
                    }
                }
            }
        }

        if (!foundFmt && std::memcmp(hdr, "fmt ", 4) == 0) {
            if (effectiveSize > fileSize - payloadOffset) {
                return makeUnexpected(AudioError{"Truncated WAV fmt chunk", 0});
            }
            if (effectiveSize > 1024u * 1024u) {
                return makeUnexpected(AudioError{"WAV fmt chunk unexpectedly large", 0});
            }
            std::vector<uint8_t> fmtBuf(static_cast<size_t>(effectiveSize));
            if (effectiveSize > 0 &&
                (!file.read(reinterpret_cast<char*>(fmtBuf.data()), static_cast<std::streamsize>(effectiveSize)) ||
                 static_cast<uint64_t>(file.gcount()) != effectiveSize)) {
                return makeUnexpected(AudioError{"Failed to read WAV fmt chunk", 0});
            }
            auto fmtRes = parseFmtChunk(fmtBuf.data(), fmtBuf.size());
            if (!fmtRes) {
                return makeUnexpected(fmtRes.error());
            }
            format = *fmtRes;
            foundFmt = true;
        } else if (!foundData && std::memcmp(hdr, "data", 4) == 0) {
            dataChunkOffset = payloadOffset;
            dataChunkSize = effectiveSize;
            foundData = true;
        }

        if (foundFmt && foundData) {
            break;
        }
        if (effectiveSize > fileSize - payloadOffset) {
            break;
        }
        const uint64_t padding = effectiveSize & 1u;
        if (padding > fileSize - (payloadOffset + effectiveSize)) {
            break;
        }
        offset = payloadOffset + effectiveSize + padding;
    }

    if (!foundFmt) {
        return makeUnexpected(AudioError{"WAV file missing fmt chunk", 0});
    }
    if (!foundData) {
        return makeUnexpected(AudioError{"WAV file missing data chunk", 0});
    }
    if (dataChunkOffset > fileSize || dataChunkSize > fileSize - dataChunkOffset) {
        return makeUnexpected(AudioError{"Truncated WAV data chunk", 0});
    }

    const int bytesPerFrame = format.bytesPerSampleFrame();
    if (bytesPerFrame == 0) {
        return makeUnexpected(AudioError{"Invalid WAV format", 0});
    }
    if (dataChunkSize % static_cast<uint64_t>(bytesPerFrame) != 0) {
        return makeUnexpected(AudioError{
            "WAV data chunk ends with an incomplete sample frame", 0});
    }
    if (dataChunkSize / static_cast<uint64_t>(bytesPerFrame) >
        static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
        return makeUnexpected(AudioError{"WAV data chunk frame count overflow", 0});
    }

    format.totalSampleFrames = static_cast<int64_t>(dataChunkSize / static_cast<uint64_t>(bytesPerFrame));
    return format;
}

// Convert samples to normalized float
std::vector<float> WaveDecoder::convertSamplesToFloat(
    const uint8_t* sampleData, size_t sampleDataSize,
    const AudioFormat& format) {
    
    int bytesPerSample = format.bitDepth / 8;
    size_t totalSamples = sampleDataSize / bytesPerSample;
    
    std::vector<float> outputSamples(totalSamples);
    
    switch (format.sampleFormat) {
        case SampleFormat::Int8:
            convertInt8ToFloat(sampleData, outputSamples.data(), totalSamples);
            break;
        case SampleFormat::Int16:
            convertInt16ToFloat(sampleData, outputSamples.data(), totalSamples);
            break;
        case SampleFormat::Int24:
            convertInt24ToFloat(sampleData, outputSamples.data(), totalSamples);
            break;
        case SampleFormat::Int32:
            convertInt32ToFloat(sampleData, outputSamples.data(), totalSamples);
            break;
        case SampleFormat::Float32:
            convertFloat32ToFloat(sampleData, outputSamples.data(), totalSamples);
            break;
        case SampleFormat::Float64:
            convertFloat64ToFloat(sampleData, outputSamples.data(), totalSamples);
            break;
        default:
            break;
    }
    
    return outputSamples;
}

Expected<std::vector<float>, AudioError> WaveDecoder::decodeSampleData(
    const uint8_t* sampleData,
    size_t sampleDataSize,
    const AudioFormat& format) try {
    const int bytesPerFrame = format.bytesPerSampleFrame();
    const int bytesPerSample = format.bitDepth / 8;
    int expectedBitDepth = 0;
    switch (format.sampleFormat) {
        case SampleFormat::Int8: expectedBitDepth = 8; break;
        case SampleFormat::Int16: expectedBitDepth = 16; break;
        case SampleFormat::Int24: expectedBitDepth = 24; break;
        case SampleFormat::Int32:
        case SampleFormat::Float32: expectedBitDepth = 32; break;
        case SampleFormat::Float64: expectedBitDepth = 64; break;
        default:
            return makeUnexpected(
                AudioError{"Unsupported WAV sample format", 0});
    }

    if (format.channelCount <= 0 || bytesPerFrame <= 0 ||
        bytesPerSample <= 0 || format.bitDepth != expectedBitDepth ||
        sampleDataSize % static_cast<size_t>(bytesPerSample) != 0 ||
        sampleDataSize % static_cast<size_t>(bytesPerFrame) != 0 ||
        (sampleDataSize > 0 && sampleData == nullptr)) {
        return makeUnexpected(
            AudioError{"Invalid WAV sample data or format", 0});
    }

    return convertSamplesToFloat(sampleData, sampleDataSize, format);
} catch (const std::bad_alloc&) {
    return makeUnexpected(AudioError{
        "Insufficient memory while converting WAV sample data", 0});
} catch (const std::length_error&) {
    return makeUnexpected(AudioError{
        "WAV sample data exceeds supported limits", 0});
}

// 8-bit PCM: unsigned 0-255, center at 128
void WaveDecoder::convertInt8ToFloat(const uint8_t* input, float* output, size_t sampleCount) {
    for (size_t i = 0; i < sampleCount; ++i) {
        int8_t sample = static_cast<int8_t>(input[i] - 128);  // Convert to signed
        output[i] = static_cast<float>(sample) / 128.0f;
    }
}

// 16-bit PCM: signed -32768 to 32767
void WaveDecoder::convertInt16ToFloat(const uint8_t* input, float* output, size_t sampleCount) {
#if defined(__x86_64__) || defined(_M_X64) || defined(__SSE2__) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
    size_t i = 0;
    __m128 scale = _mm_set1_ps(1.0f / 32768.0f);
    
    // Process 8 samples at a time
    for (; i + 7 < sampleCount; i += 8) {
        __m128i in16 = _mm_loadu_si128(
            reinterpret_cast<const __m128i*>(input + i * sizeof(int16_t)));
        
        // Unpack and sign-extend 16-bit to 32-bit
        __m128i lo = _mm_unpacklo_epi16(in16, in16);
        lo = _mm_srai_epi32(lo, 16);
        
        __m128i hi = _mm_unpackhi_epi16(in16, in16);
        hi = _mm_srai_epi32(hi, 16);
        
        __m128 f_lo = _mm_cvtepi32_ps(lo);
        __m128 f_hi = _mm_cvtepi32_ps(hi);
        
        _mm_storeu_ps(&output[i], _mm_mul_ps(f_lo, scale));
        _mm_storeu_ps(&output[i + 4], _mm_mul_ps(f_hi, scale));
    }
    
    // Scalar fallback for remaining
    for (; i < sampleCount; ++i) {
        const uint16_t raw = readUint16LE(input + i * sizeof(uint16_t));
        const int32_t sample = raw < 0x8000u
            ? static_cast<int32_t>(raw)
            : static_cast<int32_t>(raw) - 0x10000;
        output[i] = static_cast<float>(sample) * (1.0f / 32768.0f);
    }
#elif defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
    size_t i = 0;
    const float32x4_t scale = vdupq_n_f32(1.0f / 32768.0f);
    for (; i + 15 < sampleCount; i += 16) {
        int16x8_t in0, in1;
        std::memcpy(&in0, input + i * sizeof(int16_t), sizeof(in0));
        std::memcpy(&in1, input + (i + 8) * sizeof(int16_t), sizeof(in1));
        const float32x4_t f0 = vmulq_f32(vcvtq_f32_s32(vmovl_s16(vget_low_s16(in0))), scale);
        const float32x4_t f1 = vmulq_f32(vcvtq_f32_s32(vmovl_s16(vget_high_s16(in0))), scale);
        const float32x4_t f2 = vmulq_f32(vcvtq_f32_s32(vmovl_s16(vget_low_s16(in1))), scale);
        const float32x4_t f3 = vmulq_f32(vcvtq_f32_s32(vmovl_s16(vget_high_s16(in1))), scale);
        vst1q_f32(output + i + 0, f0);
        vst1q_f32(output + i + 4, f1);
        vst1q_f32(output + i + 8, f2);
        vst1q_f32(output + i + 12, f3);
    }
    for (; i + 7 < sampleCount; i += 8) {
        int16x8_t in16;
        std::memcpy(&in16, input + i * sizeof(int16_t), sizeof(in16));
        vst1q_f32(output + i + 0, vmulq_f32(vcvtq_f32_s32(vmovl_s16(vget_low_s16(in16))), scale));
        vst1q_f32(output + i + 4, vmulq_f32(vcvtq_f32_s32(vmovl_s16(vget_high_s16(in16))), scale));
    }
    for (; i < sampleCount; ++i) {
        const uint16_t raw = readUint16LE(input + i * sizeof(uint16_t));
        const int32_t sample = raw < 0x8000u
            ? static_cast<int32_t>(raw)
            : static_cast<int32_t>(raw) - 0x10000;
        output[i] = static_cast<float>(sample) * (1.0f / 32768.0f);
    }
#else
    for (size_t i = 0; i < sampleCount; ++i) {
        const uint16_t raw = readUint16LE(input + i * sizeof(uint16_t));
        const int32_t sample = raw < 0x8000u
            ? static_cast<int32_t>(raw)
            : static_cast<int32_t>(raw) - 0x10000;
        output[i] = static_cast<float>(sample) * (1.0f / 32768.0f);
    }
#endif
}

// 24-bit PCM: signed, 3 bytes little-endian
void WaveDecoder::convertInt24ToFloat(const uint8_t* input, float* output, size_t sampleCount) {
    for (size_t i = 0; i < sampleCount; ++i) {
        // Read 3 bytes and sign-extend to 32-bit
        const uint32_t raw = static_cast<uint32_t>(input[i * 3])
            | (static_cast<uint32_t>(input[i * 3 + 1]) << 8)
            | (static_cast<uint32_t>(input[i * 3 + 2]) << 16);
        const int32_t sample = (raw & 0x800000u) != 0
            ? static_cast<int32_t>(raw) - 0x1000000
            : static_cast<int32_t>(raw);
        
        output[i] = static_cast<float>(sample) / 8388608.0f;  // 2^23
    }
}

// 32-bit PCM: signed -2147483648 to 2147483647
void WaveDecoder::convertInt32ToFloat(const uint8_t* input, float* output, size_t sampleCount) {
#if defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
    size_t i = 0;
    const float32x4_t scale = vdupq_n_f32(1.0f / 2147483648.0f);
    for (; i + 7 < sampleCount; i += 8) {
        int32x4_t in0, in1;
        std::memcpy(&in0, input + i * sizeof(int32_t), sizeof(in0));
        std::memcpy(&in1, input + (i + 4) * sizeof(int32_t), sizeof(in1));
        vst1q_f32(output + i + 0, vmulq_f32(vcvtq_f32_s32(in0), scale));
        vst1q_f32(output + i + 4, vmulq_f32(vcvtq_f32_s32(in1), scale));
    }
    for (; i < sampleCount; ++i) {
        const uint32_t raw = readUint32LE(input + i * sizeof(uint32_t));
        const int64_t sample = raw < 0x80000000u
            ? static_cast<int64_t>(raw)
            : static_cast<int64_t>(raw) - 0x100000000ll;
        output[i] = static_cast<float>(sample) / 2147483648.0f;
    }
#else
    for (size_t i = 0; i < sampleCount; ++i) {
        const uint32_t raw = readUint32LE(input + i * sizeof(uint32_t));
        const int64_t sample = raw < 0x80000000u
            ? static_cast<int64_t>(raw)
            : static_cast<int64_t>(raw) - 0x100000000ll;
        output[i] = static_cast<float>(sample) / 2147483648.0f;
    }
#endif
}

// 32-bit IEEE float: already float, just copy
void WaveDecoder::convertFloat32ToFloat(const uint8_t* input, float* output, size_t sampleCount) {
#if (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__) || defined(_WIN32)
    if (sampleCount > 0) {
        std::memcpy(output, input, sampleCount * sizeof(float));
    }
#else
    for (size_t i = 0; i < sampleCount; ++i) {
        const uint32_t raw = readUint32LE(input + i * sizeof(uint32_t));
        std::memcpy(&output[i], &raw, sizeof(raw));
    }
#endif
}

// 64-bit IEEE double: convert to float
void WaveDecoder::convertFloat64ToFloat(const uint8_t* input, float* output, size_t sampleCount) {
    for (size_t i = 0; i < sampleCount; ++i) {
        const uint64_t raw = readUint64LE(input + i * sizeof(uint64_t));
        double sample;
        std::memcpy(&sample, &raw, sizeof(raw));
        output[i] = static_cast<float>(sample);
    }
}

// Decode entire WAV buffer (supports RIFF and RF64)
Expected<AudioData, AudioError> WaveDecoder::decode(std::span<const uint8_t> fileData) {
    // Verify RIFF/RF64 + WAVE header
    if (fileData.size() < 12) {
        return makeUnexpected(AudioError{"File too small to be valid WAV", 0});
    }

    RiffChunkHeader riffHeader;
    std::memcpy(&riffHeader, fileData.data(), sizeof(RiffChunkHeader));

    const bool isRiff = std::memcmp(riffHeader.chunkId, "RIFF", 4) == 0;
    const bool isRf64 = std::memcmp(riffHeader.chunkId, "RF64", 4) == 0;
    if ((!isRiff && !isRf64) || std::memcmp(riffHeader.format, "WAVE", 4) != 0) {
        return makeUnexpected(AudioError{"Not a valid WAV file", 0});
    }

    // Find and parse fmt chunk
    size_t fmtOffset = 0, fmtSize = 0;
    if (!findChunk(fileData.data(), fileData.size(), "fmt ", &fmtOffset, &fmtSize)) {
        return makeUnexpected(AudioError{"WAV file missing fmt chunk", 0});
    }
    if (fmtOffset > fileData.size() || fmtSize > fileData.size() - fmtOffset) {
        return makeUnexpected(AudioError{"Truncated WAV fmt chunk", 0});
    }

    auto formatResult = parseFmtChunk(fileData.data() + fmtOffset, fmtSize);
    if (!formatResult) {
        return makeUnexpected(formatResult.error());
    }

    AudioFormat format = *formatResult;

    // Find data chunk
    size_t dataOffset = 0, dataSize = 0;
    if (!findChunk(fileData.data(), fileData.size(), "data", &dataOffset, &dataSize)) {
        return makeUnexpected(AudioError{"WAV file missing data chunk", 0});
    }
    if (dataOffset > fileData.size() || dataSize > fileData.size() - dataOffset) {
        return makeUnexpected(AudioError{"Truncated WAV data chunk", 0});
    }
    const int bytesPerFrame = format.bytesPerSampleFrame();
    if (bytesPerFrame <= 0 ||
        dataSize % static_cast<size_t>(bytesPerFrame) != 0) {
        return makeUnexpected(AudioError{
            "WAV data chunk ends with an incomplete sample frame", 0});
    }

    // Convert samples to float
    std::vector<float> samples = convertSamplesToFloat(
        fileData.data() + dataOffset,
        dataSize,
        format
    );

    // Return audio data
    AudioData audioData;
    audioData.samples = std::move(samples);
    format.totalSampleFrames = static_cast<int64_t>(audioData.samples.size() / static_cast<size_t>(format.channelCount));
    audioData.format = format;

    return audioData;
}

// Decode entire WAV file
Expected<AudioData, AudioError> WaveDecoder::decode(const std::filesystem::path& filePath) {
    auto fileDataResult = readEntireFile(filePath);
    if (!fileDataResult) {
        return makeUnexpected(fileDataResult.error());
    }
    return decode(std::span<const uint8_t>{*fileDataResult});
}

} // namespace wave
} // namespace audio_io

