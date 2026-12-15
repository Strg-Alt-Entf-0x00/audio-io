// audio_stream.cpp - Unified Cross-Platform Streaming Audio Decoder
// Part of audio-io-1.0.0
// Cross-platform C++20 true incremental streaming for WAV/RF64, MP3, and FLAC

#include "audio_io/audio_stream.h"
#include "audio_io/audio_reader.h"
#include "wave/wave_decoder.h"
#include "mp3/mpeg_layer3_codec.h"
#include "resampler/sinc_resampler.h"
#include "audio_io/flac.h"
#include "audio_io/ogg.h"
#include "audio_io/vorbis.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <limits>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace audio_io {

namespace {

uint32_t readU32LE(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t readU64LE(const uint8_t* p) {
    return static_cast<uint64_t>(readU32LE(p)) |
           (static_cast<uint64_t>(readU32LE(p + 4)) << 32);
}

bool readExactAt(std::ifstream& file, uint64_t offset, uint8_t* out, size_t size) {
    if (offset > static_cast<uint64_t>(std::numeric_limits<std::streamoff>::max())) {
        return false;
    }
    file.clear();
    file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!file) return false;
    file.read(reinterpret_cast<char*>(out), static_cast<std::streamsize>(size));
    return static_cast<size_t>(file.gcount()) == size;
}

// Incrementally scan WAV/RF64 chunks without loading audio data into RAM.
Expected<bool, AudioError> scanWavStreamHeader(
    std::ifstream& file,
    uint64_t fileSize,
    AudioFormat& outFormat,
    int64_t& outDataOffset,
    int64_t& outDataSize)
{
    if (fileSize < 12) {
        return makeUnexpected(AudioError{"File too small to be valid WAV", 0});
    }
    uint8_t riffHeader[12];
    if (!readExactAt(file, 0, riffHeader, sizeof(riffHeader))) {
        return makeUnexpected(AudioError{"Failed to read WAV header", errno});
    }
    const bool isRiff = std::memcmp(riffHeader, "RIFF", 4) == 0;
    const bool isRf64 = std::memcmp(riffHeader, "RF64", 4) == 0;
    if ((!isRiff && !isRf64) || std::memcmp(riffHeader + 8, "WAVE", 4) != 0) {
        return makeUnexpected(AudioError{"Invalid RIFF/RF64 WAVE header", 0});
    }

    uint64_t containerEnd = fileSize;
    if (isRiff) {
        const uint64_t riffEnd = static_cast<uint64_t>(readU32LE(riffHeader + 4)) + 8u;
        if (riffEnd < 12 || riffEnd > fileSize) {
            return makeUnexpected(AudioError{"Invalid RIFF chunk size", 0});
        }
        containerEnd = riffEnd;
    }

    bool hasDs64 = false;
    uint64_t ds64DataSize = 0;
    std::vector<std::pair<std::array<char, 4>, uint64_t>> ds64Table;

    bool hasFmt = false;
    bool hasData = false;
    std::vector<uint8_t> fmtBytes;
    uint64_t dataOffset = 0;
    uint64_t dataSize = 0;

    uint64_t offset = 12;
    while (offset <= containerEnd && containerEnd - offset >= 8) {
        uint8_t chunkHdr[8];
        if (!readExactAt(file, offset, chunkHdr, 8)) {
            return makeUnexpected(AudioError{"Truncated WAV chunk header", 0});
        }
        const uint32_t rawSize = readU32LE(chunkHdr + 4);
        const uint64_t payloadOffset = offset + 8;

        uint64_t chunkSize = rawSize;
        if (isRf64 && !hasDs64 && std::memcmp(chunkHdr, "ds64", 4) == 0) {
            if (rawSize < 28 || rawSize > containerEnd - payloadOffset) {
                return makeUnexpected(AudioError{"Truncated RF64 ds64 chunk", 0});
            }
            std::vector<uint8_t> ds64(rawSize);
            if (!readExactAt(file, payloadOffset, ds64.data(), rawSize)) {
                return makeUnexpected(AudioError{"Failed to read RF64 ds64 chunk", errno});
            }
            hasDs64 = true;
            const uint64_t riffSize64 = readU64LE(ds64.data() + 0);
            ds64DataSize = readU64LE(ds64.data() + 8);
            const uint32_t tableLen = readU32LE(ds64.data() + 24);
            if (riffSize64 <= std::numeric_limits<uint64_t>::max() - 8u) {
                const uint64_t rf64End = riffSize64 + 8u;
                if (rf64End <= fileSize && rf64End >= 12) {
                    containerEnd = rf64End;
                }
            }
            if (static_cast<uint64_t>(tableLen) * 12u + 28u <= rawSize) {
                ds64Table.reserve(tableLen);
                for (uint32_t i = 0; i < tableLen; ++i) {
                    std::array<char, 4> id{};
                    std::memcpy(id.data(), ds64.data() + 28 + static_cast<size_t>(i) * 12, 4);
                    const uint64_t sz = readU64LE(ds64.data() + 28 + static_cast<size_t>(i) * 12 + 4);
                    ds64Table.emplace_back(id, sz);
                }
            }
        } else if (isRf64 && hasDs64 && rawSize == 0xFFFFFFFFu) {
            if (std::memcmp(chunkHdr, "data", 4) == 0) {
                chunkSize = ds64DataSize;
            } else {
                for (const auto& entry : ds64Table) {
                    if (std::memcmp(entry.first.data(), chunkHdr, 4) == 0) {
                        chunkSize = entry.second;
                        break;
                    }
                }
            }
        }

        if (chunkSize > containerEnd - payloadOffset) {
            return makeUnexpected(AudioError{"WAV chunk exceeds container bounds", 0});
        }

        if (std::memcmp(chunkHdr, "fmt ", 4) == 0 && !hasFmt) {
            if (chunkSize > 65536) {
                return makeUnexpected(AudioError{"WAV fmt chunk exceeds supported size", 0});
            }
            fmtBytes.resize(static_cast<size_t>(chunkSize));
            if (!readExactAt(file, payloadOffset, fmtBytes.data(), fmtBytes.size())) {
                return makeUnexpected(AudioError{"Failed to read WAV fmt chunk", errno});
            }
            hasFmt = true;
        } else if (std::memcmp(chunkHdr, "data", 4) == 0 && !hasData) {
            dataOffset = payloadOffset;
            dataSize = chunkSize;
            hasData = true;
            if (hasFmt) break;
        }

        const uint64_t pad = chunkSize & 1u;
        if (pad > containerEnd - payloadOffset - chunkSize) {
            return makeUnexpected(AudioError{"Truncated WAV chunk padding", 0});
        }
        offset = payloadOffset + chunkSize + pad;
    }

    if (!hasFmt) return makeUnexpected(AudioError{"WAV file missing fmt chunk", 0});
    if (!hasData) return makeUnexpected(AudioError{"WAV file missing data chunk", 0});

    // Build a tiny synthetic WAV header (fmt + empty data) to reuse WaveDecoder's exact validation
    std::vector<uint8_t> miniWav;
    const uint32_t fmtSz = static_cast<uint32_t>(fmtBytes.size());
    const uint32_t fmtPad = fmtSz & 1u;
    const uint32_t riffSz = 4u + 8u + fmtSz + fmtPad + 8u;
    miniWav.resize(12 + 8 + fmtSz + fmtPad + 8, 0);
    std::memcpy(miniWav.data() + 0, "RIFF", 4);
    miniWav[4] = static_cast<uint8_t>(riffSz & 0xFFu);
    miniWav[5] = static_cast<uint8_t>((riffSz >> 8) & 0xFFu);
    miniWav[6] = static_cast<uint8_t>((riffSz >> 16) & 0xFFu);
    miniWav[7] = static_cast<uint8_t>((riffSz >> 24) & 0xFFu);
    std::memcpy(miniWav.data() + 8, "WAVE", 4);
    std::memcpy(miniWav.data() + 12, "fmt ", 4);
    miniWav[16] = static_cast<uint8_t>(fmtSz & 0xFFu);
    miniWav[17] = static_cast<uint8_t>((fmtSz >> 8) & 0xFFu);
    miniWav[18] = static_cast<uint8_t>((fmtSz >> 16) & 0xFFu);
    miniWav[19] = static_cast<uint8_t>((fmtSz >> 24) & 0xFFu);
    std::memcpy(miniWav.data() + 20, fmtBytes.data(), fmtSz);
    std::memcpy(miniWav.data() + 20 + fmtSz + fmtPad, "data", 4);

    wave::WaveDecoder decoder;
    auto fmtResult = decoder.readFormat(std::span<const uint8_t>{miniWav});
    if (!fmtResult) return makeUnexpected(fmtResult.error());

    AudioFormat fmt = *fmtResult;
    const int bytesPerFrame = fmt.bytesPerSampleFrame();
    if (bytesPerFrame <= 0) {
        return makeUnexpected(AudioError{"Invalid WAV format", 0});
    }
    if (dataSize % static_cast<uint64_t>(bytesPerFrame) != 0) {
        return makeUnexpected(AudioError{"WAV data chunk ends with an incomplete sample frame", 0});
    }
    const uint64_t totalFrames = dataSize / static_cast<uint64_t>(bytesPerFrame);
    if (dataOffset > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ||
        dataSize > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) ||
        totalFrames > static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
        return makeUnexpected(AudioError{"WAV stream dimensions exceed supported limits", 0});
    }

    fmt.totalSampleFrames = static_cast<int64_t>(totalFrames);
    outFormat = fmt;
    outDataOffset = static_cast<int64_t>(dataOffset);
    outDataSize = static_cast<int64_t>(dataSize);
    return true;
}

FileFormat detectStreamFormat(const std::filesystem::path& filePath) {
    std::ifstream file(filePath, std::ios::binary);
    if (file) {
        std::array<uint8_t, 4096> header{};
        file.read(reinterpret_cast<char*>(header.data()),
                  static_cast<std::streamsize>(header.size()));
        const std::streamsize got = file.gcount();
        if (got >= 3) {
            const FileFormat detected = AudioReader::detectFormat(
                std::span<const uint8_t>{header.data(), static_cast<size_t>(got)});
            if (detected != FileFormat::Unknown) return detected;
        }
    }
    std::string ext = filePath.extension().string();
    if (!ext.empty() && ext[0] == '.') ext = ext.substr(1);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (ext == "wav" || ext == "wave") return FileFormat::Wave;
    if (ext == "mp3")                  return FileFormat::Mp3;
    if (ext == "flac" || ext == "oga") return FileFormat::Flac;
    if (ext == "ogg")                  return FileFormat::OggVorbis;
    return FileFormat::Unknown;
}

struct ScannedOggPage {
    uint64_t offset = 0;
    uint64_t nextOffset = 0;
    uint64_t granule = ~uint64_t{0};
    uint32_t serial = 0;
    uint8_t flags = 0;
    std::vector<uint8_t> bytes;
};

// Locate the first valid CRC-checked Ogg page starting in [startOffset, endOffset)
// (matching targetSerial when filterSerial is true).
bool findNextOggPageInFile(
    std::ifstream& file,
    uint64_t fileSize,
    uint64_t startOffset,
    uint64_t endOffset,
    bool filterSerial,
    uint32_t targetSerial,
    bool captureBytes,
    ScannedOggPage& outPage)
{
    const uint64_t scanLimit = std::min(endOffset, fileSize);
    if (startOffset >= scanLimit || scanLimit - startOffset < 27) return false;

    constexpr size_t kReadBlock = 16384;
    constexpr size_t kMaxOggPageSize = 27 + 255 + 255 * 255; // 65307 bytes
    std::vector<uint8_t> buf;
    buf.reserve(kReadBlock + 4096);
    uint64_t bufStart = startOffset;
    uint64_t fileReadPos = startOffset;

    while (true) {
        if (buf.size() < 27 && fileReadPos < fileSize) {
            const size_t toRead = static_cast<size_t>(
                std::min<uint64_t>(kReadBlock, fileSize - fileReadPos));
            const size_t oldSz = buf.size();
            buf.resize(oldSz + toRead);
            if (!readExactAt(file, fileReadPos, buf.data() + oldSz, toRead)) {
                return false;
            }
            fileReadPos += toRead;
        }

        size_t pos = 0;
        bool needMore = false;
        while (pos + 27 <= buf.size()) {
            const uint64_t absPos = bufStart + pos;
            if (absPos >= scanLimit) return false;

            if (std::memcmp(buf.data() + pos, "OggS", 4) != 0 || buf[pos + 4] != 0) {
                ++pos;
                continue;
            }
            const uint8_t segCount = buf[pos + 26];
            const size_t hdrLen = 27 + static_cast<size_t>(segCount);
            if (pos + hdrLen > buf.size()) {
                needMore = true;
                break;
            }
            size_t bodyLen = 0;
            for (size_t s = 0; s < segCount; ++s) bodyLen += buf[pos + 27 + s];
            const size_t pageLen = hdrLen + bodyLen;
            if (pageLen > kMaxOggPageSize) {
                ++pos;
                continue;
            }
            if (pos + pageLen > buf.size()) {
                needMore = true;
                break;
            }

            const uint32_t storedCrc = readU32LE(buf.data() + pos + 22);
            if (ogg::computePageCrc(std::span<const uint8_t>(buf.data() + pos, pageLen))
                == storedCrc) {
                const uint32_t serial = readU32LE(buf.data() + pos + 14);
                if (!filterSerial || serial == targetSerial) {
                    outPage.offset = absPos;
                    outPage.nextOffset = absPos + pageLen;
                    outPage.granule = readU64LE(buf.data() + pos + 6);
                    outPage.serial = serial;
                    outPage.flags = buf[pos + 5];
                    if (captureBytes) {
                        outPage.bytes.assign(buf.data() + pos, buf.data() + pos + pageLen);
                    } else {
                        outPage.bytes.clear();
                    }
                    return true;
                }
                pos += pageLen;
                continue;
            }
            ++pos;
        }

        if (pos > 0) {
            buf.erase(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(pos));
            bufStart += pos;
        }
        if (bufStart >= scanLimit) return false;
        if (fileReadPos >= fileSize) {
            if (!needMore) return false;
            return false;
        }
        const size_t toRead = static_cast<size_t>(
            std::min<uint64_t>(kReadBlock, fileSize - fileReadPos));
        const size_t oldSz = buf.size();
        buf.resize(oldSz + toRead);
        if (!readExactAt(file, fileReadPos, buf.data() + oldSz, toRead)) {
            return false;
        }
        fileReadPos += toRead;
    }
}

} // namespace

// ============================================================================
// Unified Cross-Platform Streaming Structures
// ============================================================================

struct WavStreamData {
    AudioFormat format{};
    int64_t dataOffset = 0;
    int64_t dataSize = 0;
    int64_t currentPosition = 0;
    std::ifstream file;
};

struct Mp3StreamData {
    std::filesystem::path filePath;
    AudioFormat format{};
    int64_t currentPosition = 0;
    std::ifstream file;
    mp3::Mp3Decoder decoder;
    mp3::Mp3SeekIndex seekIndex;
    bool seekIndexBuilt = false;
    std::vector<uint8_t> readBuffer;
    std::vector<float> overflowPcm;
    std::vector<float> gaplessTailPcm;
    size_t leadingTrimFramesRemaining = 0;
    size_t trailingTrimFrames = 0;
    bool trimInfoInitialized = false;
    bool decoderFinished = false;

    Mp3StreamData() { readBuffer.resize(16384); }
};

struct FlacStreamData {
    std::filesystem::path filePath;
    AudioFormat format{};
    int64_t currentPosition = 0;
    size_t chunkSizeFrames = 0;
    size_t bufferChunks = 0;
    std::mutex mutex;
    std::condition_variable queueNotEmpty;
    std::condition_variable queueNotFull;
    std::deque<std::vector<float>> chunks;
    std::vector<float> overflowPcm;
    size_t overflowOffset = 0;
    std::optional<AudioError> error;
    std::thread worker;
    bool cancelled = false;
    bool finished = false;
};

struct VorbisStreamData {
    AudioFormat format{};
    uint64_t fileSize = 0;
    uint64_t firstAudioPageOffset = 0;
    int64_t currentPosition = 0;
    std::ifstream file;
    ogg::OggStreamDemuxer demuxer;
    vorbis::VorbisPacketDecoder decoder;
    std::vector<uint8_t> readBuffer;
    std::vector<float> overflowPcm;
    size_t overflowOffset = 0;
    uint32_t targetSerial = 0;
    bool hasSerial = false;
    bool eosReached = false;

    VorbisStreamData() { readBuffer.resize(16384); }
};

struct AudioStream::StreamImpl {
    FileFormat fileFormat = FileFormat::Unknown;
    WavStreamData wavData;
    Mp3StreamData mp3Data;
    FlacStreamData flacData;
    VorbisStreamData vorbisData;
    std::unique_ptr<resampler::StreamingSincResampler> resampler;
    std::vector<float> resampledPcm;
    size_t resampledOffset = 0;
    bool sourceEof = false;

    Expected<std::vector<float>, AudioError> readChunkWav(size_t chunkSizeFrames);
    Expected<bool, AudioError> seekWav(int64_t sampleFrame);
    void closeWav();

    Expected<std::vector<float>, AudioError> readChunkMp3(size_t chunkSizeFrames);
    Expected<bool, AudioError> seekMp3(int64_t sampleFrame);
    void closeMp3();

    Expected<bool, AudioError> startFlacWorker(int64_t startFrame);
    Expected<std::vector<float>, AudioError> readChunkFlac(size_t chunkSizeFrames);
    Expected<bool, AudioError> seekFlac(int64_t sampleFrame);
    void stopFlacWorker();
    void closeFlac();

    Expected<std::vector<float>, AudioError> readChunkVorbis(size_t chunkSizeFrames);
    Expected<bool, AudioError> seekVorbis(int64_t sampleFrame);
    void closeVorbis();
};

// ============================================================================
// WAV Streaming Methods
// ============================================================================

Expected<std::vector<float>, AudioError> AudioStream::StreamImpl::readChunkWav(size_t chunkSizeFrames) {
    if (!wavData.file.is_open()) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }

    const AudioFormat& format = wavData.format;
    const int bytesPerFrameValue = format.bytesPerSampleFrame();
    if (format.channelCount <= 0 || bytesPerFrameValue <= 0) {
        return makeUnexpected(AudioError{"Invalid WAV stream format", 0});
    }
    const size_t bytesPerFrame = static_cast<size_t>(bytesPerFrameValue);
    if (chunkSizeFrames > std::numeric_limits<size_t>::max() / bytesPerFrame) {
        return makeUnexpected(AudioError{"WAV stream chunk size is too large", 0});
    }
    if (wavData.currentPosition < 0 ||
        wavData.currentPosition >
            std::numeric_limits<int64_t>::max() / static_cast<int64_t>(bytesPerFrame)) {
        return makeUnexpected(AudioError{"Invalid WAV stream position", 0});
    }

    const int64_t bytesRemaining =
        wavData.dataSize - wavData.currentPosition * static_cast<int64_t>(bytesPerFrame);
    if (bytesRemaining <= 0) {
        return std::vector<float>{};
    }

    size_t bytesToRead = std::min<size_t>(
        chunkSizeFrames * bytesPerFrame,
        static_cast<size_t>(std::min<int64_t>(
            bytesRemaining, static_cast<int64_t>(std::numeric_limits<std::streamsize>::max()))));
    bytesToRead -= bytesToRead % bytesPerFrame;
    if (bytesToRead == 0) {
        return makeUnexpected(AudioError{"Incomplete WAV sample frame", 0});
    }

    std::vector<uint8_t> pcmData(bytesToRead);
    wavData.file.read(reinterpret_cast<char*>(pcmData.data()),
                      static_cast<std::streamsize>(bytesToRead));
    const size_t bytesRead = static_cast<size_t>(wavData.file.gcount());
    if (bytesRead == 0) {
        if (wavData.file.bad()) {
            return makeUnexpected(AudioError{"Failed to read WAV audio data", errno});
        }
        return std::vector<float>{};
    }
    if (bytesRead % bytesPerFrame != 0) {
        return makeUnexpected(AudioError{"Incomplete WAV sample frame", 0});
    }

    wave::WaveDecoder decoder;
    auto converted = decoder.decodeSampleData(pcmData.data(), bytesRead, format);
    if (!converted) {
        return makeUnexpected(converted.error());
    }

    wavData.currentPosition += static_cast<int64_t>(bytesRead / bytesPerFrame);
    return std::move(*converted);
}

Expected<bool, AudioError> AudioStream::StreamImpl::seekWav(int64_t sampleFrame) {
    if (!wavData.file.is_open()) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }

    const AudioFormat& format = wavData.format;
    const int bytesPerFrame = format.bytesPerSampleFrame();
    if (sampleFrame < 0 ||
        (format.totalSampleFrames >= 0 && sampleFrame > format.totalSampleFrames) ||
        bytesPerFrame <= 0 || wavData.dataOffset < 0 ||
        sampleFrame > (std::numeric_limits<int64_t>::max() - wavData.dataOffset) / bytesPerFrame) {
        return makeUnexpected(AudioError{"Invalid WAV seek position", 0});
    }

    const int64_t byteOffset = wavData.dataOffset + sampleFrame * bytesPerFrame;
    wavData.file.clear();
    wavData.file.seekg(static_cast<std::streamoff>(byteOffset), std::ios::beg);
    if (!wavData.file) {
        return makeUnexpected(AudioError{"WAV seek failed", errno});
    }

    wavData.currentPosition = sampleFrame;
    return true;
}

void AudioStream::StreamImpl::closeWav() {
    if (wavData.file.is_open()) {
        wavData.file.close();
    }
}

// ============================================================================
// MP3 Streaming Methods
// ============================================================================

Expected<std::vector<float>, AudioError> AudioStream::StreamImpl::readChunkMp3(size_t chunkSizeFrames) {
    if (!mp3Data.file.is_open()) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }

    if (mp3Data.format.channelCount <= 0 ||
        chunkSizeFrames > std::numeric_limits<size_t>::max() /
            static_cast<size_t>(mp3Data.format.channelCount)) {
        return makeUnexpected(AudioError{"Invalid MP3 stream chunk size", 0});
    }
    const size_t channels = static_cast<size_t>(mp3Data.format.channelCount);
    const size_t targetSamples = chunkSizeFrames * channels;
    std::vector<float> outPcm;
    outPcm.reserve(targetSamples);

    auto queueDecodedPcm = [this, channels](
        std::vector<float> decoded, bool endOfInput)
        -> Expected<bool, AudioError> {
        if (decoded.size() % channels != 0) {
            return makeUnexpected(AudioError{
                "Decoded MP3 chunk contains an incomplete sample frame", 0});
        }
        if (!mp3Data.trimInfoInitialized && mp3Data.decoder.gaplessInfoReady()) {
            mp3Data.leadingTrimFramesRemaining = mp3Data.decoder.leadingTrimFrames();
            mp3Data.trailingTrimFrames = mp3Data.decoder.trailingTrimFrames();
            mp3Data.trimInfoInitialized = true;
        }
        if (!mp3Data.trimInfoInitialized && endOfInput) {
            mp3Data.trimInfoInitialized = true;
        }

        const size_t decodedFrames = decoded.size() / channels;
        const size_t framesToTrim = std::min(decodedFrames, mp3Data.leadingTrimFramesRemaining);
        const size_t samplesToTrim = framesToTrim * channels;
        if (samplesToTrim > 0) {
            decoded.erase(decoded.begin(),
                          decoded.begin() + static_cast<std::ptrdiff_t>(samplesToTrim));
            mp3Data.leadingTrimFramesRemaining -= framesToTrim;
        }

        if (mp3Data.trailingTrimFrames == 0) {
            if (endOfInput && mp3Data.leadingTrimFramesRemaining != 0) {
                return makeUnexpected(AudioError{"Invalid MP3 gapless trim values", 0});
            }
            if (decoded.size() > mp3Data.overflowPcm.max_size() - mp3Data.overflowPcm.size()) {
                return makeUnexpected(AudioError{"Decoded MP3 output exceeds supported limits", 0});
            }
            mp3Data.overflowPcm.insert(mp3Data.overflowPcm.end(), decoded.begin(), decoded.end());
            return true;
        }

        if (mp3Data.trailingTrimFrames > std::numeric_limits<size_t>::max() / channels) {
            return makeUnexpected(AudioError{"MP3 gapless trim exceeds supported limits", 0});
        }
        if (decoded.size() > mp3Data.gaplessTailPcm.max_size() - mp3Data.gaplessTailPcm.size()) {
            return makeUnexpected(AudioError{"MP3 gapless buffer exceeds supported limits", 0});
        }
        mp3Data.gaplessTailPcm.insert(mp3Data.gaplessTailPcm.end(), decoded.begin(), decoded.end());
        const size_t heldSamples = mp3Data.trailingTrimFrames * channels;
        const size_t releasableSamples =
            mp3Data.gaplessTailPcm.size() > heldSamples
                ? mp3Data.gaplessTailPcm.size() - heldSamples
                : 0;
        if (releasableSamples > 0) {
            if (releasableSamples > mp3Data.overflowPcm.max_size() - mp3Data.overflowPcm.size()) {
                return makeUnexpected(AudioError{"Decoded MP3 output exceeds supported limits", 0});
            }
            mp3Data.overflowPcm.insert(
                mp3Data.overflowPcm.end(),
                mp3Data.gaplessTailPcm.begin(),
                mp3Data.gaplessTailPcm.begin() + static_cast<std::ptrdiff_t>(releasableSamples));
            mp3Data.gaplessTailPcm.erase(
                mp3Data.gaplessTailPcm.begin(),
                mp3Data.gaplessTailPcm.begin() + static_cast<std::ptrdiff_t>(releasableSamples));
        }
        if (endOfInput) {
            if (mp3Data.leadingTrimFramesRemaining != 0 ||
                mp3Data.gaplessTailPcm.size() != heldSamples) {
                return makeUnexpected(AudioError{"Invalid MP3 gapless trim values", 0});
            }
            mp3Data.gaplessTailPcm.clear();
        }
        return true;
    };

    while (outPcm.size() < targetSamples) {
        if (!mp3Data.overflowPcm.empty()) {
            const size_t toCopy = std::min(mp3Data.overflowPcm.size(), targetSamples - outPcm.size());
            outPcm.insert(outPcm.end(), mp3Data.overflowPcm.begin(),
                          mp3Data.overflowPcm.begin() + static_cast<std::ptrdiff_t>(toCopy));
            mp3Data.overflowPcm.erase(mp3Data.overflowPcm.begin(),
                                      mp3Data.overflowPcm.begin() + static_cast<std::ptrdiff_t>(toCopy));
            continue;
        }

        if (mp3Data.decoderFinished) {
            break;
        }

        mp3Data.file.read(reinterpret_cast<char*>(mp3Data.readBuffer.data()),
                          static_cast<std::streamsize>(mp3Data.readBuffer.size()));
        const size_t bytesRead = static_cast<size_t>(mp3Data.file.gcount());
        if (bytesRead == 0) {
            if (mp3Data.file.bad()) {
                return makeUnexpected(AudioError{"Failed to read MP3 data", errno});
            }
            auto tail = mp3Data.decoder.finish();
            if (!tail) return makeUnexpected(tail.error());
            auto queued = queueDecodedPcm(std::move(*tail), true);
            if (!queued) return makeUnexpected(queued.error());
            mp3Data.decoderFinished = true;
            continue;
        }

        auto decoded = mp3Data.decoder.decode(mp3Data.readBuffer.data(), bytesRead);
        if (!decoded) return makeUnexpected(decoded.error());
        if (mp3Data.decoder.channelCount() != 0 &&
            (mp3Data.decoder.channelCount() != mp3Data.format.channelCount ||
             mp3Data.decoder.sampleRateHz() != mp3Data.format.sampleRateHz)) {
            return makeUnexpected(AudioError{
                "Decoded MP3 format differs from the stream header", 0});
        }
        auto queued = queueDecodedPcm(std::move(*decoded), false);
        if (!queued) return makeUnexpected(queued.error());
    }

    const size_t outputFrames = outPcm.size() / channels;
    if (outputFrames > static_cast<size_t>(
            std::numeric_limits<int64_t>::max() - mp3Data.currentPosition)) {
        return makeUnexpected(AudioError{"MP3 stream position exceeds supported limits", 0});
    }
    mp3Data.currentPosition += static_cast<int64_t>(outputFrames);
    return outPcm;
}

Expected<bool, AudioError> AudioStream::StreamImpl::seekMp3(int64_t sampleFrame) {
    if (!mp3Data.file.is_open()) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }
    if (sampleFrame < 0 ||
        (mp3Data.format.totalSampleFrames > 0 &&
         sampleFrame > mp3Data.format.totalSampleFrames)) {
        return makeUnexpected(AudioError{"Invalid MP3 seek position", 0});
    }

    if (sampleFrame == 0) {
        mp3Data.file.clear();
        mp3Data.file.seekg(0, std::ios::beg);
        mp3Data.decoder.reset();
        mp3Data.currentPosition = 0;
        mp3Data.overflowPcm.clear();
        mp3Data.gaplessTailPcm.clear();
        mp3Data.leadingTrimFramesRemaining = 0;
        mp3Data.trailingTrimFrames = 0;
        mp3Data.trimInfoInitialized = false;
        mp3Data.decoderFinished = false;
        return true;
    }

    if (mp3Data.format.totalSampleFrames > 0 &&
        sampleFrame == mp3Data.format.totalSampleFrames) {
        mp3Data.overflowPcm.clear();
        mp3Data.gaplessTailPcm.clear();
        mp3Data.leadingTrimFramesRemaining = 0;
        mp3Data.trailingTrimFrames = 0;
        mp3Data.trimInfoInitialized = true;
        mp3Data.decoderFinished = true;
        mp3Data.currentPosition = sampleFrame;
        return true;
    }

    // Small forward hop (<= 7 MP3 frames): decode straight forward without building index.
    if (sampleFrame >= mp3Data.currentPosition &&
        (sampleFrame - mp3Data.currentPosition) <= 8192) {
        int64_t framesToSkip = sampleFrame - mp3Data.currentPosition;
        while (framesToSkip > 0) {
            const size_t chunk = static_cast<size_t>(std::min<int64_t>(framesToSkip, 4096));
            auto result = readChunkMp3(chunk);
            if (!result) return makeUnexpected(result.error());
            if (result->empty()) break;
            framesToSkip -= static_cast<int64_t>(
                result->size() / static_cast<size_t>(mp3Data.format.channelCount));
        }
        return true;
    }

    // Fast O(log N) random-access seek using lazy frame-offset index + 10-frame bit-reservoir pre-roll.
    if (!mp3Data.seekIndexBuilt) {
        mp3::Mp3Codec codec;
        auto idxResult = codec.buildSeekIndex(mp3Data.filePath);
        if (!idxResult) return makeUnexpected(idxResult.error());
        mp3Data.seekIndex = std::move(*idxResult);
        mp3Data.seekIndexBuilt = true;
    }

    const auto& frames = mp3Data.seekIndex.frames;
    if (frames.empty()) {
        return makeUnexpected(AudioError{"MP3 seek index is empty", 0});
    }

    const int64_t targetRawSample =
        static_cast<int64_t>(mp3Data.seekIndex.leadingTrimFrames) + sampleFrame;
    auto it = std::upper_bound(
        frames.begin(), frames.end(), targetRawSample,
        [](int64_t value, const mp3::Mp3SeekEntry& entry) {
            return value < entry.rawSampleStart;
        });
    size_t frameIdx = (it == frames.begin())
        ? 0
        : static_cast<size_t>(std::distance(frames.begin(), it) - 1);

    // 10 frames (~11,520 samples) completely fills the 511-byte MP3 bit reservoir
    // and settles the 529-sample synthesis filterbank.
    constexpr size_t kMp3PreRollFrames = 10;
    const size_t startIdx = frameIdx > kMp3PreRollFrames ? (frameIdx - kMp3PreRollFrames) : 0;
    const uint64_t seekByte = frames[startIdx].byteOffset;
    if (seekByte > static_cast<uint64_t>(std::numeric_limits<std::streamoff>::max())) {
        return makeUnexpected(AudioError{"MP3 seek offset exceeds stream limits", 0});
    }

    mp3Data.file.clear();
    mp3Data.file.seekg(static_cast<std::streamoff>(seekByte), std::ios::beg);
    if (!mp3Data.file) {
        return makeUnexpected(AudioError{"Failed to seek MP3 stream", errno});
    }

    mp3Data.decoder.resetForSeek();
    mp3Data.overflowPcm.clear();
    mp3Data.gaplessTailPcm.clear();
    mp3Data.decoderFinished = false;
    mp3Data.trimInfoInitialized = true;
    mp3Data.leadingTrimFramesRemaining =
        static_cast<size_t>(targetRawSample - frames[startIdx].rawSampleStart);
    mp3Data.trailingTrimFrames = mp3Data.seekIndex.trailingTrimFrames;
    mp3Data.currentPosition = sampleFrame;
    return true;
}

void AudioStream::StreamImpl::closeMp3() {
    if (mp3Data.file.is_open()) {
        mp3Data.file.close();
    }
}

// ============================================================================
// FLAC Streaming Methods (Bounded-Queue Background Producer)
// ============================================================================

Expected<bool, AudioError> AudioStream::StreamImpl::startFlacWorker(int64_t startFrame) {
    if (startFrame < 0 ||
        (flacData.format.totalSampleFrames > 0 &&
         startFrame > flacData.format.totalSampleFrames)) {
        return makeUnexpected(AudioError{"Invalid FLAC seek position", 0});
    }

    {
        std::lock_guard<std::mutex> lock(flacData.mutex);
        flacData.chunks.clear();
        flacData.overflowPcm.clear();
        flacData.overflowOffset = 0;
        flacData.error.reset();
        flacData.cancelled = false;
        flacData.finished = flacData.format.totalSampleFrames > 0 &&
            startFrame == flacData.format.totalSampleFrames;
        flacData.currentPosition = startFrame;
    }
    if (flacData.finished) return true;

    try {
        flacData.worker = std::thread([this, startFrame]() {
            flac::FlacCodec codec;
            uint64_t firstFrameSample = 0;
            uint64_t framesToSkip = static_cast<uint64_t>(startFrame);
            bool skipInitialized = false;
            auto result = codec.decodePcmFramesFromSample(
                flacData.filePath,
                static_cast<uint64_t>(startFrame),
                [this, startFrame, &firstFrameSample, &framesToSkip, &skipInitialized](
                    const flac::FlacPcmAudio& frame)
                    -> Expected<bool, flac::FlacError> {
                    if (!skipInitialized) {
                        const uint64_t target = static_cast<uint64_t>(startFrame);
                        framesToSkip = target >= firstFrameSample ? (target - firstFrameSample) : 0;
                        skipInitialized = true;
                    }
                    const size_t channels = static_cast<size_t>(frame.format.channelCount);
                    if (channels == 0 || frame.samples.size() % channels != 0) {
                        return makeUnexpected(flac::FlacError{
                            "Invalid FLAC frame channel layout", 0});
                    }
                    if (frame.format.channelCount != flacData.format.channelCount ||
                        frame.format.sampleRateHz != flacData.format.sampleRateHz ||
                        frame.format.bitDepth != flacData.format.bitDepth) {
                        return makeUnexpected(flac::FlacError{
                            "Decoded FLAC format differs from the stream header", 0});
                    }

                    const size_t frameCount = frame.samples.size() / channels;
                    if (framesToSkip >= frameCount) {
                        framesToSkip -= frameCount;
                        return true;
                    }

                    size_t offsetFrames = static_cast<size_t>(framesToSkip);
                    framesToSkip = 0;
                    const double scale = static_cast<double>(
                        uint64_t{1} << (frame.format.bitDepth - 1));
                    while (offsetFrames < frameCount) {
                        const size_t chunkFrames = std::min(
                            flacData.chunkSizeFrames, frameCount - offsetFrames);
                        std::vector<float> pcm;
                        pcm.reserve(chunkFrames * channels);
                        const size_t firstSample = offsetFrames * channels;
                        const size_t endSample = (offsetFrames + chunkFrames) * channels;
                        for (size_t sample = firstSample; sample < endSample; ++sample) {
                            pcm.push_back(static_cast<float>(
                                static_cast<double>(frame.samples[sample]) / scale));
                        }

                        std::unique_lock<std::mutex> lock(flacData.mutex);
                        flacData.queueNotFull.wait(lock, [this]() {
                            return flacData.cancelled ||
                                flacData.chunks.size() < flacData.bufferChunks;
                        });
                        if (flacData.cancelled) return false;
                        flacData.chunks.push_back(std::move(pcm));
                        lock.unlock();
                        flacData.queueNotEmpty.notify_one();
                        offsetFrames += chunkFrames;
                    }
                    return true;
                },
                &firstFrameSample);

            std::lock_guard<std::mutex> lock(flacData.mutex);
            if (!flacData.cancelled) {
                if (!result) {
                    flacData.error = AudioError{
                        result.error().message, result.error().systemErrorCode};
                } else {
                    flacData.format.totalSampleFrames =
                        static_cast<int64_t>(result->totalSampleFrames);
                    if (framesToSkip != 0) {
                        flacData.error = AudioError{
                            "FLAC seek position exceeds decoded sample count", 0};
                    }
                }
                flacData.finished = true;
            }
            flacData.queueNotEmpty.notify_all();
            flacData.queueNotFull.notify_all();
        });
    } catch (const std::system_error& error) {
        std::lock_guard<std::mutex> lock(flacData.mutex);
        flacData.finished = true;
        flacData.error = AudioError{
            "Failed to start FLAC decode worker: " + std::string(error.what()),
            error.code().value()};
        return makeUnexpected(*flacData.error);
    }
    return true;
}

Expected<std::vector<float>, AudioError>
AudioStream::StreamImpl::readChunkFlac(size_t chunkSizeFrames) {
    const size_t channels = static_cast<size_t>(flacData.format.channelCount);
    if (channels == 0 || chunkSizeFrames > std::numeric_limits<size_t>::max() / channels) {
        return makeUnexpected(AudioError{"Invalid FLAC stream chunk size", 0});
    }

    const size_t targetSamples = chunkSizeFrames * channels;
    std::vector<float> output;
    output.reserve(targetSamples);
    while (output.size() < targetSamples) {
        if (flacData.overflowOffset < flacData.overflowPcm.size()) {
            const size_t available = flacData.overflowPcm.size() - flacData.overflowOffset;
            const size_t count = std::min(available, targetSamples - output.size());
            output.insert(
                output.end(),
                flacData.overflowPcm.begin() + static_cast<std::ptrdiff_t>(flacData.overflowOffset),
                flacData.overflowPcm.begin() + static_cast<std::ptrdiff_t>(flacData.overflowOffset + count));
            flacData.overflowOffset += count;
            if (flacData.overflowOffset == flacData.overflowPcm.size()) {
                flacData.overflowPcm.clear();
                flacData.overflowOffset = 0;
            }
            continue;
        }

        std::unique_lock<std::mutex> lock(flacData.mutex);
        flacData.queueNotEmpty.wait(lock, [this]() {
            return !flacData.chunks.empty() || flacData.finished ||
                flacData.error.has_value() || flacData.cancelled;
        });
        if (!flacData.chunks.empty()) {
            flacData.overflowPcm = std::move(flacData.chunks.front());
            flacData.chunks.pop_front();
            flacData.overflowOffset = 0;
            lock.unlock();
            flacData.queueNotFull.notify_one();
            continue;
        }
        if (flacData.error.has_value()) {
            if (output.empty()) return makeUnexpected(*flacData.error);
            break;
        }
        if (flacData.finished || flacData.cancelled) {
            break;
        }
    }

    flacData.currentPosition += static_cast<int64_t>(output.size() / channels);
    return output;
}

Expected<bool, AudioError> AudioStream::StreamImpl::seekFlac(int64_t sampleFrame) {
    if (sampleFrame < 0 ||
        (flacData.format.totalSampleFrames > 0 &&
         sampleFrame > flacData.format.totalSampleFrames)) {
        return makeUnexpected(AudioError{"Invalid FLAC seek position", 0});
    }
    stopFlacWorker();
    return startFlacWorker(sampleFrame);
}

void AudioStream::StreamImpl::stopFlacWorker() {
    {
        std::lock_guard<std::mutex> lock(flacData.mutex);
        flacData.cancelled = true;
    }
    flacData.queueNotEmpty.notify_all();
    flacData.queueNotFull.notify_all();
    if (flacData.worker.joinable()) {
        flacData.worker.join();
    }
}

void AudioStream::StreamImpl::closeFlac() {
    stopFlacWorker();
    std::lock_guard<std::mutex> lock(flacData.mutex);
    flacData.chunks.clear();
    flacData.overflowPcm.clear();
    flacData.overflowOffset = 0;
    flacData.error.reset();
    flacData.finished = true;
}

// ============================================================================
// Ogg-Vorbis Streaming Methods
// ============================================================================

Expected<std::vector<float>, AudioError>
AudioStream::StreamImpl::readChunkVorbis(size_t chunkSizeFrames) {
    if (!vorbisData.file.is_open()) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }
    const size_t channels = static_cast<size_t>(vorbisData.format.channelCount);
    if (channels == 0 || chunkSizeFrames > std::numeric_limits<size_t>::max() / channels) {
        return makeUnexpected(AudioError{"Invalid Vorbis stream chunk size", 0});
    }

    const size_t targetSamples = chunkSizeFrames * channels;
    std::vector<float> outPcm;
    outPcm.reserve(targetSamples);

    while (outPcm.size() < targetSamples) {
        if (vorbisData.overflowOffset < vorbisData.overflowPcm.size()) {
            const size_t avail = vorbisData.overflowPcm.size() - vorbisData.overflowOffset;
            const size_t toCopy = std::min(avail, targetSamples - outPcm.size());
            outPcm.insert(
                outPcm.end(),
                vorbisData.overflowPcm.begin() + static_cast<std::ptrdiff_t>(vorbisData.overflowOffset),
                vorbisData.overflowPcm.begin() + static_cast<std::ptrdiff_t>(vorbisData.overflowOffset + toCopy));
            vorbisData.overflowOffset += toCopy;
            if (vorbisData.overflowOffset == vorbisData.overflowPcm.size()) {
                vorbisData.overflowPcm.clear();
                vorbisData.overflowOffset = 0;
            }
            continue;
        }

        if (vorbisData.eosReached) break;

        ogg::OggPacket pkt;
        if (!vorbisData.demuxer.popPacket(pkt)) {
            vorbisData.file.read(
                reinterpret_cast<char*>(vorbisData.readBuffer.data()),
                static_cast<std::streamsize>(vorbisData.readBuffer.size()));
            const size_t bytesRead = static_cast<size_t>(vorbisData.file.gcount());
            if (bytesRead == 0) {
                if (vorbisData.file.bad()) {
                    return makeUnexpected(AudioError{"Failed to read Ogg-Vorbis stream", errno});
                }
                vorbisData.eosReached = true;
                break;
            }
            auto fed = vorbisData.demuxer.feed(
                std::span<const uint8_t>{vorbisData.readBuffer.data(), bytesRead});
            if (!fed) return makeUnexpected(fed.error());
            continue;
        }

        if (!vorbisData.hasSerial) {
            if (!pkt.isBos || pkt.codec != CodecId::Vorbis) continue;
            vorbisData.targetSerial = pkt.serialNumber;
            vorbisData.hasSerial = true;
        }
        if (pkt.serialNumber != vorbisData.targetSerial) continue;

        if (!vorbisData.decoder.headersComplete()) {
            auto hdr = vorbisData.decoder.decodeHeaderPacket(pkt.data);
            if (!hdr) return makeUnexpected(hdr.error());
        } else {
            auto pcm = vorbisData.decoder.decodeAudioPacket(pkt.data);
            if (!pcm) return makeUnexpected(pcm.error());
            if (!pcm->empty()) {
                // Trim final samples to totalSampleFrames if known
                int64_t producedFrames = static_cast<int64_t>(pcm->size() / channels);
                const int64_t bufferedFrames =
                    static_cast<int64_t>((outPcm.size() + (vorbisData.overflowPcm.size() - vorbisData.overflowOffset)) / channels);
                if (vorbisData.format.totalSampleFrames > 0) {
                    const int64_t alreadyAccounted = vorbisData.currentPosition + bufferedFrames;
                    const int64_t remaining = vorbisData.format.totalSampleFrames - alreadyAccounted;
                    if (remaining <= 0) {
                        producedFrames = 0;
                    } else if (producedFrames > remaining) {
                        producedFrames = remaining;
                    }
                    pcm->resize(static_cast<size_t>(producedFrames) * channels);
                }
                if (!pcm->empty()) {
                    vorbisData.overflowPcm.insert(
                        vorbisData.overflowPcm.end(), pcm->begin(), pcm->end());
                }
            }
        }
        if (pkt.isEos) {
            vorbisData.eosReached = true;
        }
    }

    const size_t outFrames = outPcm.size() / channels;
    vorbisData.currentPosition += static_cast<int64_t>(outFrames);
    return outPcm;
}

Expected<bool, AudioError> AudioStream::StreamImpl::seekVorbis(int64_t sampleFrame) {
    if (!vorbisData.file.is_open()) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }
    if (sampleFrame < 0 ||
        (vorbisData.format.totalSampleFrames > 0 &&
         sampleFrame > vorbisData.format.totalSampleFrames)) {
        return makeUnexpected(AudioError{"Invalid Vorbis seek position", 0});
    }

    auto linearSkipFromCurrent = [this](int64_t target) -> Expected<bool, AudioError> {
        int64_t framesToSkip = target - vorbisData.currentPosition;
        const size_t ch = static_cast<size_t>(vorbisData.format.channelCount);
        while (framesToSkip > 0) {
            const size_t chunk = static_cast<size_t>(std::min<int64_t>(framesToSkip, 4096));
            auto res = readChunkVorbis(chunk);
            if (!res) return makeUnexpected(res.error());
            if (res->empty()) break;
            framesToSkip -= static_cast<int64_t>(res->size() / ch);
        }
        return true;
    };

    auto resetToAudioStart = [this]() -> Expected<bool, AudioError> {
        vorbisData.file.clear();
        vorbisData.demuxer.reset();
        vorbisData.overflowPcm.clear();
        vorbisData.overflowOffset = 0;
        vorbisData.eosReached = false;
        vorbisData.currentPosition = 0;
        if (vorbisData.firstAudioPageOffset > 0 && vorbisData.decoder.headersComplete()) {
            vorbisData.file.seekg(
                static_cast<std::streamoff>(vorbisData.firstAudioPageOffset), std::ios::beg);
            vorbisData.decoder.resetSynthesis();
        } else {
            vorbisData.file.seekg(0, std::ios::beg);
            vorbisData.decoder.resetAll();
            vorbisData.hasSerial = false;
        }
        if (!vorbisData.file) {
            return makeUnexpected(AudioError{"Failed to rewind Ogg-Vorbis stream", errno});
        }
        return true;
    };

    if (sampleFrame == 0) {
        return resetToAudioStart();
    }

    if (vorbisData.format.totalSampleFrames > 0 &&
        sampleFrame == vorbisData.format.totalSampleFrames) {
        vorbisData.overflowPcm.clear();
        vorbisData.overflowOffset = 0;
        vorbisData.eosReached = true;
        vorbisData.currentPosition = sampleFrame;
        return true;
    }

    // Short forward jump: decode directly without seeking.
    if (sampleFrame >= vorbisData.currentPosition &&
        (sampleFrame - vorbisData.currentPosition) <= 16384) {
        return linearSkipFromCurrent(sampleFrame);
    }

    // O(log N) Ogg page bisection when headers are pre-parsed and audio start is known.
    const size_t channels = static_cast<size_t>(vorbisData.format.channelCount);
    if (vorbisData.firstAudioPageOffset > 0 &&
        vorbisData.decoder.headersComplete() &&
        vorbisData.hasSerial &&
        vorbisData.fileSize > vorbisData.firstAudioPageOffset + 4096 &&
        channels > 0) {
        constexpr std::array<int64_t, 2> kPreRolls = {8192, 65536};
        for (const int64_t preRoll : kPreRolls) {
            if (sampleFrame <= preRoll) {
                auto rewound = resetToAudioStart();
                if (!rewound) return makeUnexpected(rewound.error());
                return linearSkipFromCurrent(sampleFrame);
            }
            const uint64_t targetPreRoll = static_cast<uint64_t>(sampleFrame - preRoll);

            // Binary search for the last page of targetSerial with granule <= targetPreRoll.
            uint64_t low = vorbisData.firstAudioPageOffset;
            uint64_t high = vorbisData.fileSize;
            uint64_t bestNextOffset = vorbisData.firstAudioPageOffset;
            for (int iter = 0; iter < 32; ++iter) {
                if (high <= low || high - low <= 4096) break;
                const uint64_t mid = low + (high - low) / 2;
                ScannedOggPage page{};
                if (!findNextOggPageInFile(
                        vorbisData.file, vorbisData.fileSize, mid, high,
                        true, vorbisData.targetSerial, false, page)) {
                    high = mid;
                    continue;
                }
                // Advance past any continued pages with unspecified granule (~0ULL).
                while (page.granule == ~uint64_t{0} && page.nextOffset < high) {
                    ScannedOggPage nextP{};
                    if (!findNextOggPageInFile(
                            vorbisData.file, vorbisData.fileSize, page.nextOffset, high,
                            true, vorbisData.targetSerial, false, nextP)) {
                        break;
                    }
                    page = std::move(nextP);
                }
                if (page.granule == ~uint64_t{0}) {
                    high = mid;
                    continue;
                }
                if (page.granule <= targetPreRoll) {
                    bestNextOffset = page.nextOffset;
                    if (page.nextOffset <= low) break;
                    low = page.nextOffset;
                } else {
                    if (page.offset >= high) {
                        high = mid;
                    } else {
                        high = page.offset;
                    }
                }
            }

            if (bestNextOffset <= vorbisData.firstAudioPageOffset) {
                auto rewound = resetToAudioStart();
                if (!rewound) return makeUnexpected(rewound.error());
                return linearSkipFromCurrent(sampleFrame);
            }

            // Start decoding page-by-page from bestNextOffset and anchor on the first
            // non-EOS page with a valid granule that has produced overlap-add samples.
            vorbisData.demuxer.reset();
            vorbisData.decoder.resetSynthesis();
            vorbisData.overflowPcm.clear();
            vorbisData.overflowOffset = 0;
            vorbisData.eosReached = false;

            std::vector<float> accumPcm;
            uint64_t cursor = bestNextOffset;
            bool anchored = false;
            bool retryLargerPreRoll = false;
            while (cursor < vorbisData.fileSize) {
                ScannedOggPage page{};
                if (!findNextOggPageInFile(
                        vorbisData.file, vorbisData.fileSize, cursor, vorbisData.fileSize,
                        true, vorbisData.targetSerial, true, page)) {
                    retryLargerPreRoll = true;
                    break;
                }
                cursor = page.nextOffset;
                auto fed = vorbisData.demuxer.feed(page.bytes);
                if (!fed) return makeUnexpected(fed.error());

                ogg::OggPacket pkt;
                while (vorbisData.demuxer.popPacket(pkt)) {
                    if (pkt.serialNumber != vorbisData.targetSerial) continue;
                    auto pcm = vorbisData.decoder.decodeAudioPacket(pkt.data);
                    if (!pcm) return makeUnexpected(pcm.error());
                    if (!pcm->empty()) {
                        accumPcm.insert(accumPcm.end(), pcm->begin(), pcm->end());
                    }
                }

                const bool isEos = (page.flags & 0x04u) != 0;
                const uint64_t accumFrames = accumPcm.size() / channels;
                if (isEos) {
                    // Avoid anchoring on an EOS page (whose granule may trim the final block).
                    retryLargerPreRoll = true;
                    break;
                }
                if (page.granule != ~uint64_t{0} && accumFrames > 0) {
                    if (page.granule < accumFrames) {
                        retryLargerPreRoll = true;
                        break;
                    }
                    const int64_t accumStart = static_cast<int64_t>(page.granule - accumFrames);
                    const int64_t accumEnd = static_cast<int64_t>(page.granule);
                    if (accumStart > sampleFrame) {
                        retryLargerPreRoll = true;
                        break;
                    }

                    vorbisData.file.clear();
                    vorbisData.file.seekg(static_cast<std::streamoff>(cursor), std::ios::beg);
                    if (!vorbisData.file) {
                        return makeUnexpected(AudioError{"Failed to seek Ogg-Vorbis stream", errno});
                    }
                    if (accumEnd >= sampleFrame) {
                        const size_t skipSamples =
                            static_cast<size_t>(sampleFrame - accumStart) * channels;
                        if (skipSamples < accumPcm.size()) {
                            vorbisData.overflowPcm.assign(
                                accumPcm.begin() + static_cast<std::ptrdiff_t>(skipSamples),
                                accumPcm.end());
                            // Clamp buffered samples if totalSampleFrames is known
                            if (vorbisData.format.totalSampleFrames > 0) {
                                const int64_t maxKeep =
                                    vorbisData.format.totalSampleFrames - sampleFrame;
                                const size_t maxKeepSamples =
                                    maxKeep > 0 ? static_cast<size_t>(maxKeep) * channels : 0;
                                if (vorbisData.overflowPcm.size() > maxKeepSamples) {
                                    vorbisData.overflowPcm.resize(maxKeepSamples);
                                }
                            }
                        }
                        vorbisData.overflowOffset = 0;
                        vorbisData.currentPosition = sampleFrame;
                        return true;
                    }
                    // accumEnd < sampleFrame: advance from accumEnd to sampleFrame.
                    vorbisData.currentPosition = accumEnd;
                    anchored = true;
                    break;
                }
            }

            if (anchored) {
                return linearSkipFromCurrent(sampleFrame);
            }
            if (!retryLargerPreRoll) {
                break;
            }
        }
    }

    // Safe fallback: rewind to first audio page and skip linearly.
    auto rewound = resetToAudioStart();
    if (!rewound) return makeUnexpected(rewound.error());
    return linearSkipFromCurrent(sampleFrame);
}

void AudioStream::StreamImpl::closeVorbis() {
    if (vorbisData.file.is_open()) {
        vorbisData.file.close();
    }
    vorbisData.demuxer.reset();
    vorbisData.decoder.resetAll();
    vorbisData.overflowPcm.clear();
    vorbisData.overflowOffset = 0;
}

// ============================================================================
// AudioStream Public API
// ============================================================================

AudioStream::AudioStream() = default;

AudioStream::~AudioStream() {
    close();
}

AudioStream::AudioStream(AudioStream&& other) noexcept
    : impl_(std::move(other.impl_))
    , format_(std::move(other.format_))
    , config_(other.config_)
    , isOpen_(other.isOpen_)
    , isEof_(other.isEof_)
    , currentPosition_(other.currentPosition_)
{
    other.isOpen_ = false;
    other.isEof_ = false;
    other.currentPosition_ = 0;
}

AudioStream& AudioStream::operator=(AudioStream&& other) noexcept {
    if (this != &other) {
        close();
        impl_ = std::move(other.impl_);
        format_ = std::move(other.format_);
        config_ = other.config_;
        isOpen_ = other.isOpen_;
        isEof_ = other.isEof_;
        currentPosition_ = other.currentPosition_;
        other.isOpen_ = false;
        other.isEof_ = false;
        other.currentPosition_ = 0;
    }
    return *this;
}

Expected<bool, AudioError> AudioStream::open(
    const std::filesystem::path& filePath,
    const AudioStreamConfig& config)
{
    close();

    config_ = config;
    if (config_.chunkSizeFrames == 0) {
        return makeUnexpected(AudioError{"Stream chunk size must be positive", 0});
    }
    if (config_.targetSampleRateHz < 0) {
        return makeUnexpected(AudioError{"Target sample rate must not be negative", 0});
    }

    const FileFormat detected = detectStreamFormat(filePath);

    auto configureResampling = [this]() -> Expected<bool, AudioError> {
        const int sourceRate = format_.sampleRateHz;
        const int targetRate = config_.targetSampleRateHz;
        if (targetRate == 0 || targetRate == sourceRate) return true;
        if (sourceRate <= 0 || targetRate <= 0 || format_.channelCount <= 0) {
            return makeUnexpected(AudioError{
                "Invalid audio format for streaming resampling", 0});
        }
        try {
            auto streamResampler = std::make_unique<resampler::StreamingSincResampler>(
                sourceRate, targetRate, static_cast<size_t>(format_.channelCount));
            if (!streamResampler->isValid()) {
                return makeUnexpected(AudioError{
                    "Unsupported streaming resampling rate ratio", 0});
            }
            if (format_.totalSampleFrames >= 0) {
                const uint64_t inputFrames = static_cast<uint64_t>(format_.totalSampleFrames);
                const uint64_t source = static_cast<uint64_t>(sourceRate);
                const uint64_t target = static_cast<uint64_t>(targetRate);
                const uint64_t quotient = inputFrames / source;
                const uint64_t remainder = inputFrames % source;
                const uint64_t maximum = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
                if (quotient > maximum / target) {
                    return makeUnexpected(AudioError{
                        "Resampled audio duration exceeds stream limits", 0});
                }
                const uint64_t whole = quotient * target;
                const uint64_t remainderProduct = remainder * target;
                const uint64_t extra = remainderProduct / source +
                    (remainderProduct % source != 0 ? 1 : 0);
                if (extra > maximum - whole) {
                    return makeUnexpected(AudioError{
                        "Resampled audio duration exceeds stream limits", 0});
                }
                format_.totalSampleFrames = static_cast<int64_t>(whole + extra);
            }
            impl_->resampler = std::move(streamResampler);
            format_.sampleRateHz = targetRate;
        } catch (const std::bad_alloc&) {
            return makeUnexpected(AudioError{"Failed to allocate streaming resampler", 0});
        }
        return true;
    };

    if (detected == FileFormat::Wave) {
        std::error_code szErr;
        const uint64_t fileSize = std::filesystem::file_size(filePath, szErr);
        if (szErr) {
            return makeUnexpected(AudioError{"Failed to open WAV file for streaming", szErr.value()});
        }

        impl_ = std::make_unique<StreamImpl>();
        impl_->fileFormat = FileFormat::Wave;
        errno = 0;
        impl_->wavData.file.open(filePath, std::ios::binary);
        if (!impl_->wavData.file.is_open()) {
            const int err = errno;
            impl_.reset();
            return makeUnexpected(AudioError{"Failed to open WAV file for streaming", err});
        }

        auto scanned = scanWavStreamHeader(
            impl_->wavData.file, fileSize, format_,
            impl_->wavData.dataOffset, impl_->wavData.dataSize);
        if (!scanned) {
            impl_->closeWav();
            impl_.reset();
            return makeUnexpected(scanned.error());
        }
        impl_->wavData.format = format_;
        auto resamplingResult = configureResampling();
        if (!resamplingResult) {
            impl_->closeWav();
            impl_.reset();
            return makeUnexpected(resamplingResult.error());
        }

        impl_->wavData.currentPosition = 0;
        impl_->wavData.file.clear();
        impl_->wavData.file.seekg(static_cast<std::streamoff>(impl_->wavData.dataOffset), std::ios::beg);
        if (!impl_->wavData.file) {
            const int err = errno;
            impl_->closeWav();
            impl_.reset();
            return makeUnexpected(AudioError{"Failed to seek to WAV data", err});
        }

        isOpen_ = true;
        isEof_ = false;
        currentPosition_ = 0;
        return true;
    }

    if (detected == FileFormat::Mp3) {
        mp3::Mp3Codec mp3Codec;
        auto formatResult = mp3Codec.readFormat(filePath);
        if (!formatResult) return makeUnexpected(formatResult.error());

        format_ = *formatResult;
        impl_ = std::make_unique<StreamImpl>();
        impl_->fileFormat = FileFormat::Mp3;
        impl_->mp3Data.filePath = filePath;
        impl_->mp3Data.format = format_;
        auto resamplingResult = configureResampling();
        if (!resamplingResult) {
            impl_.reset();
            return makeUnexpected(resamplingResult.error());
        }

        errno = 0;
        impl_->mp3Data.file.open(filePath, std::ios::binary);
        if (!impl_->mp3Data.file.is_open()) {
            const int err = errno;
            impl_.reset();
            return makeUnexpected(AudioError{"Failed to open MP3 file for streaming", err});
        }

        isOpen_ = true;
        isEof_ = false;
        currentPosition_ = 0;
        return true;
    }

    if (detected == FileFormat::Flac) {
        if (config_.bufferChunks == 0) {
            return makeUnexpected(AudioError{
                "FLAC streaming buffer count must be positive", 0});
        }

        flac::FlacCodec flacCodec;
        auto formatResult = flacCodec.readFormat(filePath);
        if (!formatResult) {
            return makeUnexpected(AudioError{
                formatResult.error().message, formatResult.error().systemErrorCode});
        }
        if (formatResult->totalSampleFrames >
            static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
            return makeUnexpected(AudioError{"FLAC sample count exceeds AudioStream limits", 0});
        }

        format_ = AudioFormat{};
        format_.sampleRateHz = formatResult->sampleRateHz;
        format_.channelCount = formatResult->channelCount;
        format_.sampleFormat = formatResult->bitDepth <= 8 ? SampleFormat::Int8
            : formatResult->bitDepth <= 16 ? SampleFormat::Int16
            : formatResult->bitDepth <= 24 ? SampleFormat::Int24
                                           : SampleFormat::Int32;
        format_.fileFormat = FileFormat::Flac;
        format_.bitDepth = formatResult->bitDepth;
        format_.bitrateKbps = 0;
        format_.isVbr = false;
        format_.totalSampleFrames = static_cast<int64_t>(formatResult->totalSampleFrames);

        if (format_.channelCount <= 0 ||
            config_.chunkSizeFrames >
                std::numeric_limits<size_t>::max() / static_cast<size_t>(format_.channelCount)) {
            return makeUnexpected(AudioError{
                "FLAC streaming chunk size exceeds supported limits", 0});
        }

        impl_ = std::make_unique<StreamImpl>();
        impl_->fileFormat = FileFormat::Flac;
        impl_->flacData.filePath = filePath;
        impl_->flacData.format = format_;
        auto resamplingResult = configureResampling();
        if (!resamplingResult) {
            impl_.reset();
            return makeUnexpected(resamplingResult.error());
        }
        impl_->flacData.chunkSizeFrames = config_.chunkSizeFrames;
        impl_->flacData.bufferChunks = config_.bufferChunks;
        auto workerResult = impl_->startFlacWorker(0);
        if (!workerResult) {
            impl_->closeFlac();
            impl_.reset();
            return makeUnexpected(workerResult.error());
        }

        isOpen_ = true;
        isEof_ = false;
        currentPosition_ = 0;
        return true;
    }

    if (detected == FileFormat::OggVorbis) {
        vorbis::VorbisCodec vorbisCodec;
        auto formatResult = vorbisCodec.readFormat(filePath);
        if (!formatResult) return makeUnexpected(formatResult.error());

        std::error_code szErr;
        const uint64_t oggFileSize = std::filesystem::file_size(filePath, szErr);
        if (szErr) {
            return makeUnexpected(AudioError{"Failed to inspect Ogg-Vorbis file size", szErr.value()});
        }

        format_ = *formatResult;
        impl_ = std::make_unique<StreamImpl>();
        impl_->fileFormat = FileFormat::OggVorbis;
        impl_->vorbisData.format = format_;
        impl_->vorbisData.fileSize = oggFileSize;
        auto resamplingResult = configureResampling();
        if (!resamplingResult) {
            impl_.reset();
            return makeUnexpected(resamplingResult.error());
        }

        errno = 0;
        impl_->vorbisData.file.open(filePath, std::ios::binary);
        if (!impl_->vorbisData.file.is_open()) {
            const int err = errno;
            impl_.reset();
            return makeUnexpected(AudioError{"Failed to open Ogg-Vorbis file for streaming", err});
        }

        // Pre-parse the 3 Vorbis header packets once at open() and record the exact
        // byte offset of the first audio page so seeking never re-parses codebooks.
        uint64_t scanOff = 0;
        while (!impl_->vorbisData.decoder.headersComplete() && scanOff < oggFileSize) {
            ScannedOggPage page{};
            if (!findNextOggPageInFile(
                    impl_->vorbisData.file, oggFileSize, scanOff, oggFileSize,
                    false, 0, true, page)) {
                break;
            }
            scanOff = page.nextOffset;
            auto fed = impl_->vorbisData.demuxer.feed(page.bytes);
            if (!fed) {
                impl_->closeVorbis();
                impl_.reset();
                return makeUnexpected(fed.error());
            }
            ogg::OggPacket pkt;
            while (!impl_->vorbisData.decoder.headersComplete() &&
                   impl_->vorbisData.demuxer.popPacket(pkt)) {
                if (!impl_->vorbisData.hasSerial) {
                    if (!pkt.isBos || pkt.codec != CodecId::Vorbis) continue;
                    impl_->vorbisData.targetSerial = pkt.serialNumber;
                    impl_->vorbisData.hasSerial = true;
                }
                if (pkt.serialNumber != impl_->vorbisData.targetSerial) continue;
                auto hdr = impl_->vorbisData.decoder.decodeHeaderPacket(pkt.data);
                if (!hdr) {
                    impl_->closeVorbis();
                    impl_.reset();
                    return makeUnexpected(hdr.error());
                }
            }
        }
        if (impl_->vorbisData.decoder.headersComplete() &&
            !impl_->vorbisData.demuxer.hasPacket()) {
            impl_->vorbisData.firstAudioPageOffset = scanOff;
            impl_->vorbisData.demuxer.reset();
            impl_->vorbisData.file.clear();
            impl_->vorbisData.file.seekg(static_cast<std::streamoff>(scanOff), std::ios::beg);
        } else {
            impl_->vorbisData.firstAudioPageOffset = 0;
            impl_->vorbisData.demuxer.reset();
            impl_->vorbisData.decoder.resetAll();
            impl_->vorbisData.hasSerial = false;
            impl_->vorbisData.file.clear();
            impl_->vorbisData.file.seekg(0, std::ios::beg);
        }

        isOpen_ = true;
        isEof_ = false;
        currentPosition_ = 0;
        return true;
    }

    return makeUnexpected(AudioError{"Unsupported file format for streaming", 0});
}

Expected<std::vector<float>, AudioError> AudioStream::readChunk() {
    if (!isOpen_ || !impl_) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }
    if (isEof_) {
        return std::vector<float>{};
    }

    auto readSourceChunk = [this](size_t frames) {
        if (impl_->fileFormat == FileFormat::Wave) return impl_->readChunkWav(frames);
        if (impl_->fileFormat == FileFormat::Mp3)  return impl_->readChunkMp3(frames);
        if (impl_->fileFormat == FileFormat::OggVorbis) return impl_->readChunkVorbis(frames);
        return impl_->readChunkFlac(frames);
    };

    if (impl_->resampler) {
        const size_t channels = static_cast<size_t>(format_.channelCount);
        if (channels == 0 ||
            config_.chunkSizeFrames > std::numeric_limits<size_t>::max() / channels) {
            return makeUnexpected(AudioError{"Invalid resampled stream chunk size", 0});
        }
        const size_t targetSamples = config_.chunkSizeFrames * channels;
        while (impl_->resampledPcm.size() - impl_->resampledOffset < targetSamples &&
               !impl_->sourceEof) {
            const size_t sourceFrames =
                impl_->resampler->recommendedInputFrames(config_.chunkSizeFrames);
            if (sourceFrames == 0) {
                return makeUnexpected(AudioError{
                    "Unable to determine streaming resampler input size", 0});
            }
            auto source = readSourceChunk(sourceFrames);
            if (!source) return makeUnexpected(source.error());
            if (source->size() % channels != 0) {
                return makeUnexpected(AudioError{
                    "Decoded audio chunk contains an incomplete sample frame", 0});
            }

            const bool endOfInput = source->empty();
            if (endOfInput) impl_->sourceEof = true;
            std::vector<float> converted;
            try {
                converted = impl_->resampler->process(
                    source->data(), source->size() / channels, endOfInput);
                if (!converted.empty()) {
                    if (impl_->resampledOffset != 0) {
                        impl_->resampledPcm.erase(
                            impl_->resampledPcm.begin(),
                            impl_->resampledPcm.begin() +
                                static_cast<std::ptrdiff_t>(impl_->resampledOffset));
                        impl_->resampledOffset = 0;
                    }
                    if (converted.size() >
                        impl_->resampledPcm.max_size() - impl_->resampledPcm.size()) {
                        return makeUnexpected(AudioError{
                            "Resampled audio chunk exceeds supported limits", 0});
                    }
                    impl_->resampledPcm.insert(
                        impl_->resampledPcm.end(), converted.begin(), converted.end());
                }
            } catch (const std::exception& error) {
                return makeUnexpected(AudioError{
                    std::string("Streaming resampling failed: ") + error.what(), 0});
            }
        }

        const size_t availableSamples = impl_->resampledPcm.size() - impl_->resampledOffset;
        const size_t outputSamples = std::min(targetSamples, availableSamples);
        if (outputSamples == 0) {
            isEof_ = impl_->sourceEof;
            return std::vector<float>{};
        }
        const size_t outputFrames = outputSamples / channels;
        if (outputSamples % channels != 0 ||
            outputFrames > static_cast<size_t>(
                std::numeric_limits<int64_t>::max() - currentPosition_)) {
            return makeUnexpected(AudioError{
                "Resampled stream position exceeds supported limits", 0});
        }
        const auto first = impl_->resampledPcm.begin() +
            static_cast<std::ptrdiff_t>(impl_->resampledOffset);
        std::vector<float> output(first, first + static_cast<std::ptrdiff_t>(outputSamples));
        impl_->resampledOffset += outputSamples;
        if (impl_->resampledOffset == impl_->resampledPcm.size()) {
            impl_->resampledPcm.clear();
            impl_->resampledOffset = 0;
        }
        currentPosition_ += static_cast<int64_t>(outputFrames);
        isEof_ = impl_->sourceEof && impl_->resampledPcm.empty();
        return output;
    }

    auto result = readSourceChunk(config_.chunkSizeFrames);
    if (!result) return makeUnexpected(result.error());
    if (result->empty()) isEof_ = true;

    if (impl_->fileFormat == FileFormat::Wave) {
        currentPosition_ = impl_->wavData.currentPosition;
    } else if (impl_->fileFormat == FileFormat::Mp3) {
        currentPosition_ = impl_->mp3Data.currentPosition;
    } else if (impl_->fileFormat == FileFormat::Flac) {
        currentPosition_ = impl_->flacData.currentPosition;
    } else if (impl_->fileFormat == FileFormat::OggVorbis) {
        currentPosition_ = impl_->vorbisData.currentPosition;
    }
    return result;
}

Expected<bool, AudioError> AudioStream::seek(int64_t sampleFrame) {
    if (!isOpen_ || !impl_) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }

    if (sampleFrame < 0 ||
        (format_.totalSampleFrames >= 0 && sampleFrame > format_.totalSampleFrames)) {
        return makeUnexpected(AudioError{"Invalid stream seek position", 0});
    }

    auto seekSource = [this](int64_t pos) {
        if (impl_->fileFormat == FileFormat::Wave) return impl_->seekWav(pos);
        if (impl_->fileFormat == FileFormat::Mp3)  return impl_->seekMp3(pos);
        if (impl_->fileFormat == FileFormat::OggVorbis) return impl_->seekVorbis(pos);
        return impl_->seekFlac(pos);
    };

    if (impl_->resampler) {
        if (format_.totalSampleFrames >= 0 && sampleFrame == format_.totalSampleFrames) {
            impl_->resampler->reset();
            impl_->resampledPcm.clear();
            impl_->resampledOffset = 0;
            impl_->sourceEof = true;
            currentPosition_ = sampleFrame;
            isEof_ = true;
            return true;
        }

        const uint64_t srcSeekFrame =
            impl_->resampler->seekToOutputFrame(static_cast<uint64_t>(sampleFrame));
        int64_t sourceTotalFrames = -1;
        if (impl_->fileFormat == FileFormat::Wave) {
            sourceTotalFrames = impl_->wavData.format.totalSampleFrames;
        } else if (impl_->fileFormat == FileFormat::Mp3) {
            sourceTotalFrames = impl_->mp3Data.format.totalSampleFrames;
        } else if (impl_->fileFormat == FileFormat::Flac) {
            sourceTotalFrames = impl_->flacData.format.totalSampleFrames;
        } else if (impl_->fileFormat == FileFormat::OggVorbis) {
            sourceTotalFrames = impl_->vorbisData.format.totalSampleFrames;
        }
        if (sourceTotalFrames >= 0 &&
            srcSeekFrame > static_cast<uint64_t>(sourceTotalFrames)) {
            return makeUnexpected(AudioError{"Seek position exceeds decoded audio length", 0});
        }

        auto sourceSeek = seekSource(static_cast<int64_t>(srcSeekFrame));
        if (!sourceSeek) return makeUnexpected(sourceSeek.error());
        if (!*sourceSeek) return false;

        impl_->resampledPcm.clear();
        impl_->resampledOffset = 0;
        impl_->sourceEof = false;
        currentPosition_ = sampleFrame;
        isEof_ = false;
        return true;
    }

    auto result = seekSource(sampleFrame);

    if (result && *result) {
        currentPosition_ = sampleFrame;
        isEof_ = false;
    }
    return result;
}

int64_t AudioStream::getCurrentPosition() const {
    return currentPosition_;
}

void AudioStream::close() {
    if (impl_) {
        if (impl_->fileFormat == FileFormat::Wave) {
            impl_->closeWav();
        } else if (impl_->fileFormat == FileFormat::Mp3) {
            impl_->closeMp3();
        } else if (impl_->fileFormat == FileFormat::Flac) {
            impl_->closeFlac();
        } else if (impl_->fileFormat == FileFormat::OggVorbis) {
            impl_->closeVorbis();
        }
        impl_.reset();
    }
    isOpen_ = false;
    isEof_ = false;
    currentPosition_ = 0;
}

} // namespace audio_io
