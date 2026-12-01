// audio_stream.cpp - Streaming audio decoder implementation
// Part of audio-io-1.0.0
// Cross-platform API, Windows-optimized implementation

#include "audio_io/audio_stream.h"
#include "audio_io/audio_reader.h"
#include "wave/wave_decoder.h"
#include "mp3/mpeg_layer3_codec.h"
#include "resampler/sinc_resampler.h"
#include "io/file_reader.h"
#include "audio_io/flac.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <cctype>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <limits>
#include <mutex>
#include <optional>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#include <algorithm>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif


namespace audio_io {

#ifdef _WIN32
// ============================================================================
// WINDOWS IMPLEMENTATION - Internal streaming structures
// ============================================================================

static Expected<bool, AudioError> findWavDataChunk(
    HANDLE fileHandle,
    int64_t fileSize,
    int64_t* dataOffset,
    int64_t* dataSize)
{
    auto readAt = [fileHandle](
        int64_t offset, uint8_t* output, DWORD size) -> Expected<bool, AudioError> {
        LARGE_INTEGER position;
        position.QuadPart = offset;
        if (!SetFilePointerEx(fileHandle, position, nullptr, FILE_BEGIN)) {
            return makeUnexpected(AudioError{
                "Failed to seek while scanning WAV chunks",
                static_cast<int>(GetLastError())});
        }
        DWORD bytesRead = 0;
        if (!ReadFile(fileHandle, output, size, &bytesRead, nullptr)) {
            return makeUnexpected(AudioError{
                "Failed to read while scanning WAV chunks",
                static_cast<int>(GetLastError())});
        }
        if (bytesRead != size) {
            return makeUnexpected(AudioError{
                "Truncated WAV chunk header", 0});
        }
        return true;
    };

    uint8_t riffHeader[12];
    auto headerRead = readAt(0, riffHeader, sizeof(riffHeader));
    if (!headerRead) return makeUnexpected(headerRead.error());
    if (std::memcmp(riffHeader, "RIFF", 4) != 0 ||
        std::memcmp(riffHeader + 8, "WAVE", 4) != 0) {
        return makeUnexpected(AudioError{"Invalid RIFF/WAVE header", 0});
    }

    const uint64_t riffEnd =
        static_cast<uint64_t>(
            static_cast<uint32_t>(riffHeader[4]) |
            (static_cast<uint32_t>(riffHeader[5]) << 8) |
            (static_cast<uint32_t>(riffHeader[6]) << 16) |
            (static_cast<uint32_t>(riffHeader[7]) << 24)) + 8;
    if (riffEnd < sizeof(riffHeader) ||
        riffEnd > static_cast<uint64_t>(fileSize)) {
        return makeUnexpected(AudioError{"Invalid RIFF chunk size", 0});
    }

    uint64_t offset = sizeof(riffHeader);
    while (offset <= riffEnd && riffEnd - offset >= 8) {
        uint8_t chunkHeader[8];
        auto chunkRead = readAt(
            static_cast<int64_t>(offset), chunkHeader, sizeof(chunkHeader));
        if (!chunkRead) return makeUnexpected(chunkRead.error());

        const uint32_t chunkSize =
            static_cast<uint32_t>(chunkHeader[4]) |
            (static_cast<uint32_t>(chunkHeader[5]) << 8) |
            (static_cast<uint32_t>(chunkHeader[6]) << 16) |
            (static_cast<uint32_t>(chunkHeader[7]) << 24);
        const uint64_t payloadOffset = offset + sizeof(chunkHeader);
        if (chunkSize > riffEnd - payloadOffset) {
            return makeUnexpected(AudioError{"WAV chunk exceeds RIFF bounds", 0});
        }
        if (std::memcmp(chunkHeader, "data", 4) == 0) {
            *dataOffset = static_cast<int64_t>(payloadOffset);
            *dataSize = chunkSize;
            return true;
        }

        offset = payloadOffset + chunkSize + (chunkSize & 1u);
        if (offset > riffEnd) {
            return makeUnexpected(AudioError{"Truncated WAV chunk padding", 0});
        }
    }
    return makeUnexpected(AudioError{"WAV data chunk not found", 0});
}

struct WavStreamData {
    AudioFormat format;
    int64_t dataOffset;
    int64_t dataSize;
    int64_t currentPosition;
    HANDLE fileHandle;
    
    WavStreamData() : dataOffset(0), dataSize(0), currentPosition(0), fileHandle(INVALID_HANDLE_VALUE) {}
};

struct Mp3StreamData {
    AudioFormat format;
    int64_t currentPosition;
    HANDLE fileHandle;
    mp3::Mp3Decoder decoder;
    std::vector<uint8_t> readBuffer;
    std::vector<float> overflowPcm;
    std::vector<float> gaplessTailPcm;
    size_t leadingTrimFramesRemaining = 0;
    size_t trailingTrimFrames = 0;
    bool trimInfoInitialized = false;
    bool decoderFinished;
    
    Mp3StreamData()
        : currentPosition(0),
          fileHandle(INVALID_HANDLE_VALUE),
          decoderFinished(false)
    {
        readBuffer.resize(16384);
    }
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

// ============================================================================
// StreamImpl - internal implementation (Windows)
// ============================================================================

struct AudioStream::StreamImpl {
    FileFormat fileFormat;
    WavStreamData wavData;
    Mp3StreamData mp3Data;
    FlacStreamData flacData;
    std::unique_ptr<resampler::StreamingSincResampler> resampler;
    std::vector<float> resampledPcm;
    size_t resampledOffset = 0;
    bool sourceEof = false;
    std::optional<AudioError> portableError;
    
    StreamImpl() : fileFormat(FileFormat::Unknown) {}
    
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
};
// ============================================================================
// WAV Streaming Methods
// ============================================================================

Expected<std::vector<float>, AudioError> AudioStream::StreamImpl::readChunkWav(size_t chunkSizeFrames) {
    if (wavData.fileHandle == INVALID_HANDLE_VALUE) {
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
            std::numeric_limits<int64_t>::max() /
                static_cast<int64_t>(bytesPerFrame)) {
        return makeUnexpected(AudioError{"Invalid WAV stream position", 0});
    }

    const int64_t bytesRemaining =
        wavData.dataSize - wavData.currentPosition *
            static_cast<int64_t>(bytesPerFrame);
    if (bytesRemaining <= 0) {
        return std::vector<float>{};  // End of stream
    }

    size_t bytesToRead = std::min(
        chunkSizeFrames * bytesPerFrame,
        static_cast<size_t>(bytesRemaining));
    const size_t maxReadBytes =
        static_cast<size_t>(std::numeric_limits<DWORD>::max());
    bytesToRead = std::min(bytesToRead, maxReadBytes);
    bytesToRead -= bytesToRead % bytesPerFrame;
    if (bytesToRead == 0) {
        return makeUnexpected(AudioError{"Incomplete WAV sample frame", 0});
    }

    std::vector<uint8_t> pcmData(bytesToRead);
    DWORD bytesRead = 0;
    
    if (!ReadFile(wavData.fileHandle, pcmData.data(), static_cast<DWORD>(bytesToRead), &bytesRead, nullptr)) {
        return makeUnexpected(AudioError{"Failed to read audio data", static_cast<int>(GetLastError())});
    }
    
    if (bytesRead == 0) {
        return std::vector<float>{};  // End of stream
    }

    if (bytesRead % bytesPerFrame != 0) {
        return makeUnexpected(AudioError{"Incomplete WAV sample frame", 0});
    }

    wave::WaveDecoder decoder;
    auto converted = decoder.decodeSampleData(
        pcmData.data(), bytesRead, format);
    if (!converted) {
        return makeUnexpected(converted.error());
    }

    wavData.currentPosition +=
        static_cast<int64_t>(bytesRead / bytesPerFrame);
    return std::move(*converted);
}

Expected<bool, AudioError> AudioStream::StreamImpl::seekWav(int64_t sampleFrame) {
    if (wavData.fileHandle == INVALID_HANDLE_VALUE) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }

    const AudioFormat& format = wavData.format;
    const int bytesPerFrame = format.bytesPerSampleFrame();
    if (sampleFrame < 0 ||
        (format.totalSampleFrames >= 0 &&
         sampleFrame > format.totalSampleFrames) ||
        bytesPerFrame <= 0 || wavData.dataOffset < 0 ||
        sampleFrame >
            (std::numeric_limits<int64_t>::max() - wavData.dataOffset) /
                bytesPerFrame) {
        return makeUnexpected(AudioError{"Invalid WAV seek position", 0});
    }

    const int64_t byteOffset = wavData.dataOffset +
        sampleFrame * bytesPerFrame;
    
    LARGE_INTEGER offset;
    offset.QuadPart = byteOffset;
    
    if (!SetFilePointerEx(wavData.fileHandle, offset, nullptr, FILE_BEGIN)) {
        return makeUnexpected(AudioError{"Seek failed", static_cast<int>(GetLastError())});
    }
    
    wavData.currentPosition = sampleFrame;
    return true;
}

void AudioStream::StreamImpl::closeWav() {
    if (wavData.fileHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(wavData.fileHandle);
        wavData.fileHandle = INVALID_HANDLE_VALUE;
    }
}

// ============================================================================
// MP3 Streaming Methods
// ============================================================================

Expected<std::vector<float>, AudioError> AudioStream::StreamImpl::readChunkMp3(size_t chunkSizeFrames) {
    if (mp3Data.fileHandle == INVALID_HANDLE_VALUE) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }

    if (mp3Data.format.channelCount <= 0 ||
        chunkSizeFrames > std::numeric_limits<size_t>::max() /
            static_cast<size_t>(mp3Data.format.channelCount)) {
        return makeUnexpected(AudioError{"Invalid MP3 stream chunk size", 0});
    }
    const size_t channels =
        static_cast<size_t>(mp3Data.format.channelCount);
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
        if (!mp3Data.trimInfoInitialized &&
            mp3Data.decoder.gaplessInfoReady()) {
            mp3Data.leadingTrimFramesRemaining =
                mp3Data.decoder.leadingTrimFrames();
            mp3Data.trailingTrimFrames =
                mp3Data.decoder.trailingTrimFrames();
            mp3Data.trimInfoInitialized = true;
        }
        if (!mp3Data.trimInfoInitialized && endOfInput) {
            mp3Data.trimInfoInitialized = true;
        }

        const size_t decodedFrames = decoded.size() / channels;
        const size_t framesToTrim = std::min(
            decodedFrames, mp3Data.leadingTrimFramesRemaining);
        const size_t samplesToTrim = framesToTrim * channels;
        if (samplesToTrim > 0) {
            decoded.erase(
                decoded.begin(),
                decoded.begin() +
                    static_cast<std::ptrdiff_t>(samplesToTrim));
            mp3Data.leadingTrimFramesRemaining -= framesToTrim;
        }

        if (mp3Data.trailingTrimFrames == 0) {
            if (endOfInput &&
                mp3Data.leadingTrimFramesRemaining != 0) {
                return makeUnexpected(AudioError{
                    "Invalid MP3 gapless trim values", 0});
            }
            if (decoded.size() >
                mp3Data.overflowPcm.max_size() -
                    mp3Data.overflowPcm.size()) {
                return makeUnexpected(AudioError{
                    "Decoded MP3 output exceeds supported limits", 0});
            }
            mp3Data.overflowPcm.insert(
                mp3Data.overflowPcm.end(), decoded.begin(), decoded.end());
            return true;
        }

        if (mp3Data.trailingTrimFrames >
            std::numeric_limits<size_t>::max() / channels) {
            return makeUnexpected(AudioError{
                "MP3 gapless trim exceeds supported limits", 0});
        }
        if (decoded.size() >
            mp3Data.gaplessTailPcm.max_size() -
                mp3Data.gaplessTailPcm.size()) {
            return makeUnexpected(AudioError{
                "MP3 gapless buffer exceeds supported limits", 0});
        }
        mp3Data.gaplessTailPcm.insert(
            mp3Data.gaplessTailPcm.end(), decoded.begin(), decoded.end());
        const size_t heldSamples = mp3Data.trailingTrimFrames * channels;
        const size_t releasableSamples =
            mp3Data.gaplessTailPcm.size() > heldSamples
                ? mp3Data.gaplessTailPcm.size() - heldSamples
                : 0;
        if (releasableSamples > 0) {
            if (releasableSamples >
                mp3Data.overflowPcm.max_size() -
                    mp3Data.overflowPcm.size()) {
                return makeUnexpected(AudioError{
                    "Decoded MP3 output exceeds supported limits", 0});
            }
            mp3Data.overflowPcm.insert(
                mp3Data.overflowPcm.end(),
                mp3Data.gaplessTailPcm.begin(),
                mp3Data.gaplessTailPcm.begin() +
                    static_cast<std::ptrdiff_t>(releasableSamples));
            mp3Data.gaplessTailPcm.erase(
                mp3Data.gaplessTailPcm.begin(),
                mp3Data.gaplessTailPcm.begin() +
                    static_cast<std::ptrdiff_t>(releasableSamples));
        }
        if (endOfInput) {
            if (mp3Data.leadingTrimFramesRemaining != 0 ||
                mp3Data.gaplessTailPcm.size() != heldSamples) {
                return makeUnexpected(AudioError{
                    "Invalid MP3 gapless trim values", 0});
            }
            mp3Data.gaplessTailPcm.clear();
        }
        return true;
    };

    while (outPcm.size() < targetSamples) {
        if (!mp3Data.overflowPcm.empty()) {
            const size_t toCopy = std::min(
                mp3Data.overflowPcm.size(), targetSamples - outPcm.size());
            outPcm.insert(outPcm.end(), mp3Data.overflowPcm.begin(),
                          mp3Data.overflowPcm.begin() + toCopy);
            mp3Data.overflowPcm.erase(
                mp3Data.overflowPcm.begin(),
                mp3Data.overflowPcm.begin() + toCopy);
            continue;
        }

        if (mp3Data.decoderFinished) {
            break;
        }

        DWORD bytesRead = 0;
        if (!ReadFile(mp3Data.fileHandle, mp3Data.readBuffer.data(),
                      static_cast<DWORD>(mp3Data.readBuffer.size()),
                      &bytesRead, nullptr)) {
            return makeUnexpected(AudioError{
                "Failed to read MP3 data", static_cast<int>(GetLastError())});
        }

        if (bytesRead == 0) {
            auto tail = mp3Data.decoder.finish();
            if (!tail) {
                return makeUnexpected(tail.error());
            }
            auto queued = queueDecodedPcm(std::move(*tail), true);
            if (!queued) return makeUnexpected(queued.error());
            mp3Data.decoderFinished = true;
            continue;
        }

        auto decoded = mp3Data.decoder.decode(
            mp3Data.readBuffer.data(), static_cast<size_t>(bytesRead));
        if (!decoded) {
            return makeUnexpected(decoded.error());
        }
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
            std::numeric_limits<int64_t>::max() -
            mp3Data.currentPosition)) {
        return makeUnexpected(AudioError{
            "MP3 stream position exceeds supported limits", 0});
    }
    mp3Data.currentPosition += static_cast<int64_t>(outputFrames);
    return outPcm;
}

Expected<bool, AudioError> AudioStream::StreamImpl::seekMp3(int64_t sampleFrame) {
    if (mp3Data.fileHandle == INVALID_HANDLE_VALUE) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }

    if (sampleFrame <= mp3Data.currentPosition) {
        // Seek backwards requires reopening/resetting
        LARGE_INTEGER offset;
        offset.QuadPart = 0;
        SetFilePointerEx(mp3Data.fileHandle, offset, nullptr, FILE_BEGIN);
        mp3Data.decoder.reset();
        mp3Data.currentPosition = 0;
        mp3Data.overflowPcm.clear();
        mp3Data.gaplessTailPcm.clear();
        mp3Data.leadingTrimFramesRemaining = 0;
        mp3Data.trailingTrimFrames = 0;
        mp3Data.trimInfoInitialized = false;
        mp3Data.decoderFinished = false;
    }

    // Seek forward by decoding and discarding
    int64_t framesToSkip = sampleFrame - mp3Data.currentPosition;
    while (framesToSkip > 0) {
        size_t chunk = static_cast<size_t>(framesToSkip < 4096 ? framesToSkip : 4096);
        auto result = readChunkMp3(chunk);
        if (!result) return makeUnexpected(result.error());
        if (result->empty()) break; // EOF
        framesToSkip -= (result->size() / mp3Data.format.channelCount);
    }

    return true;
}

void AudioStream::StreamImpl::closeMp3() {
    if (mp3Data.fileHandle != INVALID_HANDLE_VALUE) {
        CloseHandle(mp3Data.fileHandle);
        mp3Data.fileHandle = INVALID_HANDLE_VALUE;
    }
}

Expected<bool, AudioError> AudioStream::StreamImpl::startFlacWorker(
    int64_t startFrame)
{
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
    if (flacData.finished) {
        return true;
    }

    try {
        flacData.worker = std::thread([this, startFrame]() {
            flac::FlacCodec codec;
            uint64_t framesToSkip = static_cast<uint64_t>(startFrame);
            auto result = codec.decodePcmFrames(
                flacData.filePath,
                [this, &framesToSkip](const flac::FlacPcmAudio& frame)
                    -> Expected<bool, flac::FlacError> {
                    const size_t channels = static_cast<size_t>(
                        frame.format.channelCount);
                    if (channels == 0 || frame.samples.size() % channels != 0) {
                        return makeUnexpected(flac::FlacError{
                            "Invalid FLAC frame channel layout", 0});
                    }
                    if (frame.format.channelCount !=
                            flacData.format.channelCount ||
                        frame.format.sampleRateHz !=
                            flacData.format.sampleRateHz ||
                        frame.format.bitDepth != flacData.format.bitDepth) {
                        return makeUnexpected(flac::FlacError{
                            "Decoded FLAC format differs from the stream header",
                            0});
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
                            flacData.chunkSizeFrames,
                            frameCount - offsetFrames);
                        std::vector<float> pcm;
                        pcm.reserve(chunkFrames * channels);
                        const size_t firstSample = offsetFrames * channels;
                        const size_t endSample =
                            (offsetFrames + chunkFrames) * channels;
                        for (size_t sample = firstSample;
                             sample < endSample; ++sample) {
                            pcm.push_back(static_cast<float>(
                                static_cast<double>(frame.samples[sample])
                                / scale));
                        }

                        std::unique_lock<std::mutex> lock(flacData.mutex);
                        flacData.queueNotFull.wait(lock, [this]() {
                            return flacData.cancelled ||
                                flacData.chunks.size() < flacData.bufferChunks;
                        });
                        if (flacData.cancelled) {
                            return false;
                        }
                        flacData.chunks.push_back(std::move(pcm));
                        lock.unlock();
                        flacData.queueNotEmpty.notify_one();
                        offsetFrames += chunkFrames;
                    }
                    return true;
                });

            std::lock_guard<std::mutex> lock(flacData.mutex);
            if (!flacData.cancelled) {
                if (!result) {
                    flacData.error = AudioError{
                        result.error().message,
                        result.error().systemErrorCode};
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
            "Failed to start FLAC decode worker: " +
                std::string(error.what()),
            error.code().value()};
        return makeUnexpected(*flacData.error);
    }
    return true;
}

Expected<std::vector<float>, AudioError>
AudioStream::StreamImpl::readChunkFlac(size_t chunkSizeFrames)
{
    const size_t channels =
        static_cast<size_t>(flacData.format.channelCount);
    if (channels == 0 ||
        chunkSizeFrames > std::numeric_limits<size_t>::max() / channels) {
        return makeUnexpected(AudioError{"Invalid FLAC stream chunk size", 0});
    }

    const size_t targetSamples = chunkSizeFrames * channels;
    std::vector<float> output;
    output.reserve(targetSamples);
    while (output.size() < targetSamples) {
        if (flacData.overflowOffset < flacData.overflowPcm.size()) {
            const size_t available =
                flacData.overflowPcm.size() - flacData.overflowOffset;
            const size_t count = std::min(
                available, targetSamples - output.size());
            output.insert(
                output.end(),
                flacData.overflowPcm.begin() +
                    static_cast<std::ptrdiff_t>(flacData.overflowOffset),
                flacData.overflowPcm.begin() +
                    static_cast<std::ptrdiff_t>(flacData.overflowOffset + count));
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
            if (output.empty()) {
                return makeUnexpected(*flacData.error);
            }
            break;
        }
        if (flacData.finished || flacData.cancelled) {
            break;
        }
    }

    flacData.currentPosition +=
        static_cast<int64_t>(output.size() / channels);
    return output;
}

Expected<bool, AudioError> AudioStream::StreamImpl::seekFlac(
    int64_t sampleFrame)
{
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

#else
// ============================================================================
// LINUX/MACOS STUB IMPLEMENTATION
// ============================================================================

struct WavStreamData {
    AudioFormat format;
    int64_t currentPosition = 0;
    std::vector<float> samples;
    size_t offset = 0;
};

struct Mp3StreamData {
    AudioFormat format;
    int64_t currentPosition = 0;
    std::vector<float> samples;
    size_t offset = 0;
};

struct FlacStreamData {
    AudioFormat format;
    int64_t currentPosition = 0;
    std::vector<float> samples;
    size_t offset = 0;
};

struct AudioStream::StreamImpl {
    FileFormat fileFormat;
    WavStreamData wavData;
    Mp3StreamData mp3Data;
    FlacStreamData flacData;
    std::unique_ptr<resampler::StreamingSincResampler> resampler;
    std::vector<float> resampledPcm;
    size_t resampledOffset = 0;
    bool sourceEof = false;
    std::optional<AudioError> portableError;
    
    StreamImpl() : fileFormat(FileFormat::Unknown) {}
    
    Expected<std::vector<float>, AudioError> readChunkWav(size_t chunkSizeFrames) {
        const size_t channels = static_cast<size_t>(wavData.format.channelCount);
        if (channels == 0 || chunkSizeFrames >
            std::numeric_limits<size_t>::max() / channels) {
            return makeUnexpected(AudioError{
                "Invalid portable WAV stream chunk size", 0});
        }
        const size_t availableSamples = wavData.samples.size() - wavData.offset;
        const size_t count = std::min(
            chunkSizeFrames * channels, availableSamples);
        std::vector<float> output(
            wavData.samples.begin() +
                static_cast<std::ptrdiff_t>(wavData.offset),
            wavData.samples.begin() +
                static_cast<std::ptrdiff_t>(wavData.offset + count));
        wavData.offset += count;
        wavData.currentPosition += static_cast<int64_t>(count / channels);
        return output;
    }
    
    Expected<bool, AudioError> seekWav(int64_t sampleFrame) {
        const size_t channels = static_cast<size_t>(wavData.format.channelCount);
        if (channels == 0 || sampleFrame < 0) return false;
        if (wavData.format.totalSampleFrames >= 0 &&
            sampleFrame > wavData.format.totalSampleFrames) return false;
        if (static_cast<uint64_t>(sampleFrame) >
            std::numeric_limits<size_t>::max() / channels) return false;
        wavData.offset =
            static_cast<size_t>(sampleFrame) * channels;
        wavData.currentPosition = sampleFrame;
        return wavData.offset <= wavData.samples.size();
    }
    
    void closeWav() {
        wavData.samples.clear();
        wavData.offset = 0;
        wavData.currentPosition = 0;
    }
    
    Expected<std::vector<float>, AudioError> readChunkMp3(size_t chunkSizeFrames) {
        const size_t channels = static_cast<size_t>(mp3Data.format.channelCount);
        if (channels == 0 || chunkSizeFrames >
            std::numeric_limits<size_t>::max() / channels) {
            return makeUnexpected(AudioError{
                "Invalid portable MP3 stream chunk size", 0});
        }
        const size_t availableSamples = mp3Data.samples.size() - mp3Data.offset;
        const size_t count = std::min(
            chunkSizeFrames * channels, availableSamples);
        std::vector<float> output(
            mp3Data.samples.begin() +
                static_cast<std::ptrdiff_t>(mp3Data.offset),
            mp3Data.samples.begin() +
                static_cast<std::ptrdiff_t>(mp3Data.offset + count));
        mp3Data.offset += count;
        mp3Data.currentPosition += static_cast<int64_t>(count / channels);
        return output;
    }
    
    Expected<bool, AudioError> seekMp3(int64_t sampleFrame) {
        const size_t channels = static_cast<size_t>(mp3Data.format.channelCount);
        if (channels == 0 || sampleFrame < 0) return false;
        if (mp3Data.format.totalSampleFrames >= 0 &&
            sampleFrame > mp3Data.format.totalSampleFrames) return false;
        if (static_cast<uint64_t>(sampleFrame) >
            std::numeric_limits<size_t>::max() / channels) return false;
        mp3Data.offset =
            static_cast<size_t>(sampleFrame) * channels;
        mp3Data.currentPosition = sampleFrame;
        return mp3Data.offset <= mp3Data.samples.size();
    }
    
    void closeMp3() {
        mp3Data.samples.clear();
        mp3Data.offset = 0;
        mp3Data.currentPosition = 0;
    }

    Expected<bool, AudioError> startFlacWorker(int64_t startFrame) {
        if (flacData.format.channelCount <= 0 ||
            flacData.format.sampleRateHz <= 0 ||
            startFrame < 0) {
            return makeUnexpected(AudioError{
                "Invalid portable FLAC stream state", 0});
        }
        const size_t channels =
            static_cast<size_t>(flacData.format.channelCount);
        if (static_cast<uint64_t>(startFrame) >
            std::numeric_limits<size_t>::max() / channels) {
            return makeUnexpected(AudioError{
                "Portable FLAC seek position exceeds supported limits", 0});
        }
        flacData.offset =
            static_cast<size_t>(startFrame) * channels;
        flacData.currentPosition = startFrame;
        return flacData.offset <= flacData.samples.size();
    }

    Expected<std::vector<float>, AudioError> readChunkFlac(
        size_t chunkSizeFrames) {
        const size_t channels =
            static_cast<size_t>(flacData.format.channelCount);
        if (channels == 0 || chunkSizeFrames >
            std::numeric_limits<size_t>::max() / channels) {
            return makeUnexpected(AudioError{
                "Invalid portable FLAC stream chunk size", 0});
        }
        const size_t availableSamples =
            flacData.samples.size() - flacData.offset;
        const size_t count = std::min(
            chunkSizeFrames * channels, availableSamples);
        std::vector<float> output(
            flacData.samples.begin() +
                static_cast<std::ptrdiff_t>(flacData.offset),
            flacData.samples.begin() +
                static_cast<std::ptrdiff_t>(flacData.offset + count));
        flacData.offset += count;
        flacData.currentPosition +=
            static_cast<int64_t>(count / channels);
        return output;
    }

    Expected<bool, AudioError> seekFlac(int64_t sampleFrame) {
        if (flacData.format.channelCount <= 0 || sampleFrame < 0) return false;
        if (flacData.format.totalSampleFrames >= 0 &&
            sampleFrame > flacData.format.totalSampleFrames) return false;
        const size_t channels =
            static_cast<size_t>(flacData.format.channelCount);
        if (static_cast<uint64_t>(sampleFrame) >
            std::numeric_limits<size_t>::max() / channels) return false;
        flacData.offset =
            static_cast<size_t>(sampleFrame) * channels;
        flacData.currentPosition = sampleFrame;
        return flacData.offset <= flacData.samples.size();
    }

    void stopFlacWorker() {}
    void closeFlac() {
        flacData.samples.clear();
        flacData.offset = 0;
        flacData.currentPosition = 0;
    }
};

#endif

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

Expected<bool, AudioError> AudioStream::open(const std::filesystem::path& filePath, const AudioStreamConfig& config) {
    // Close any existing stream
    close();
    
    config_ = config;
    if (config_.chunkSizeFrames == 0) {
        return makeUnexpected(
            AudioError{"Stream chunk size must be positive", 0});
    }
    if (config_.targetSampleRateHz < 0) {
        return makeUnexpected(
            AudioError{"Target sample rate must not be negative", 0});
    }

    // Detect file format from extension
    std::string ext = filePath.extension().string();
    if (!ext.empty() && ext[0] == '.') {
        ext = ext.substr(1);
    }
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    
#ifdef _WIN32
    // Windows implementation with HANDLE-based streaming
    auto configureResampling = [this]() -> Expected<bool, AudioError> {
        const int sourceRate = format_.sampleRateHz;
        const int targetRate = config_.targetSampleRateHz;
        if (targetRate == 0 || targetRate == sourceRate) return true;
        if (sourceRate <= 0 || targetRate <= 0 || format_.channelCount <= 0) {
            return makeUnexpected(AudioError{
                "Invalid audio format for streaming resampling", 0});
        }

        try {
            auto streamResampler =
                std::make_unique<resampler::StreamingSincResampler>(
                    sourceRate, targetRate,
                    static_cast<size_t>(format_.channelCount));
            if (!streamResampler->isValid()) {
                return makeUnexpected(AudioError{
                    "Unsupported streaming resampling rate ratio", 0});
            }

            if (format_.totalSampleFrames >= 0) {
                const uint64_t inputFrames =
                    static_cast<uint64_t>(format_.totalSampleFrames);
                const uint64_t source =
                    static_cast<uint64_t>(sourceRate);
                const uint64_t target =
                    static_cast<uint64_t>(targetRate);
                const uint64_t quotient = inputFrames / source;
                const uint64_t remainder = inputFrames % source;
                const uint64_t maximum = static_cast<uint64_t>(
                    std::numeric_limits<int64_t>::max());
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
                format_.totalSampleFrames =
                    static_cast<int64_t>(whole + extra);
            }

            impl_->resampler = std::move(streamResampler);
            format_.sampleRateHz = targetRate;
        } catch (const std::bad_alloc&) {
            return makeUnexpected(AudioError{
                "Failed to allocate streaming resampler", 0});
        }
        return true;
    };

    std::wstring wpath = filePath.wstring();
    const wchar_t* filePathUtf16 = wpath.c_str();
    
    if (ext == "wav" || ext == "wave") {
        // Read WAV format first
        wave::WaveDecoder decoder;
        auto formatResult = decoder.readFormat(filePath);
        
        if (!formatResult) {
            return makeUnexpected(formatResult.error());
        }
        
        format_ = *formatResult;
        
        // Create impl
        impl_ = std::make_unique<StreamImpl>();
        impl_->fileFormat = FileFormat::Wave;
        impl_->wavData.format = format_;
        auto resamplingResult = configureResampling();
        if (!resamplingResult) {
            impl_.reset();
            return makeUnexpected(resamplingResult.error());
        }
        
        // Open file handle
        HANDLE handle = CreateFileW(
            filePathUtf16,
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr
        );
        
        if (handle == INVALID_HANDLE_VALUE) {
            return makeUnexpected(AudioError{
                "Failed to open file for streaming",
                static_cast<int>(GetLastError())
            });
        }
        impl_->wavData.fileHandle = handle;

        LARGE_INTEGER fileSize;
        if (!GetFileSizeEx(handle, &fileSize)) {
            const int errorCode = static_cast<int>(GetLastError());
            impl_->closeWav();
            impl_.reset();
            return makeUnexpected(AudioError{
                "Failed to get WAV file size", errorCode});
        }
        auto dataChunk = findWavDataChunk(
            handle,
            fileSize.QuadPart,
            &impl_->wavData.dataOffset,
            &impl_->wavData.dataSize);
        if (!dataChunk) {
            impl_->closeWav();
            impl_.reset();
            return makeUnexpected(dataChunk.error());
        }
        impl_->wavData.currentPosition = 0;
        
        LARGE_INTEGER offset;
        offset.QuadPart = impl_->wavData.dataOffset;
        if (!SetFilePointerEx(
                impl_->wavData.fileHandle, offset, nullptr, FILE_BEGIN)) {
            const int errorCode = static_cast<int>(GetLastError());
            impl_->closeWav();
            impl_.reset();
            return makeUnexpected(AudioError{"Failed to seek to WAV data", errorCode});
        }
        
        isOpen_ = true;
        isEof_ = false;
        currentPosition_ = 0;
        
        return true;
    } else if (ext == "mp3") {
        mp3::Mp3Codec mp3Decoder;
        auto formatResult = mp3Decoder.readFormat(filePath);
        if (!formatResult) {
            return makeUnexpected(formatResult.error());
        }
        
        format_ = *formatResult;
        
        impl_ = std::make_unique<StreamImpl>();
        impl_->fileFormat = FileFormat::Mp3;
        impl_->mp3Data.format = format_;
        auto resamplingResult = configureResampling();
        if (!resamplingResult) {
            impl_.reset();
            return makeUnexpected(resamplingResult.error());
        }
        
        HANDLE handle = CreateFileW(
            filePathUtf16,
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
            nullptr
        );
        
        if (handle == INVALID_HANDLE_VALUE) {
            return makeUnexpected(AudioError{
                "Failed to open file for streaming",
                static_cast<int>(GetLastError())
            });
        }
        impl_->mp3Data.fileHandle = handle;
        
        isOpen_ = true;
        isEof_ = false;
        currentPosition_ = 0;
        
        return true;
    } else if (ext == "flac" || ext == "oga" || ext == "ogg") {
        if (config_.bufferChunks == 0) {
            return makeUnexpected(AudioError{
                "FLAC streaming buffer count must be positive", 0});
        }

        flac::FlacCodec flacDecoder;
        auto formatResult = flacDecoder.readFormat(filePath);
        if (!formatResult) {
            return makeUnexpected(AudioError{
                formatResult.error().message,
                formatResult.error().systemErrorCode});
        }
        if (formatResult->totalSampleFrames >
            static_cast<uint64_t>(std::numeric_limits<int64_t>::max())) {
            return makeUnexpected(AudioError{
                "FLAC sample count exceeds AudioStream limits", 0});
        }

        format_ = AudioFormat{};
        format_.sampleRateHz = formatResult->sampleRateHz;
        format_.channelCount = formatResult->channelCount;
        format_.sampleFormat = formatResult->bitDepth <= 8
            ? SampleFormat::Int8
            : formatResult->bitDepth <= 16
                ? SampleFormat::Int16
                : formatResult->bitDepth <= 24
                    ? SampleFormat::Int24
                    : SampleFormat::Int32;
        format_.fileFormat = FileFormat::Flac;
        format_.bitDepth = formatResult->bitDepth;
        format_.bitrateKbps = 0;
        format_.isVbr = false;
        format_.totalSampleFrames =
            static_cast<int64_t>(formatResult->totalSampleFrames);

        if (static_cast<size_t>(format_.channelCount) == 0 ||
            config_.chunkSizeFrames >
                std::numeric_limits<size_t>::max() /
                    static_cast<size_t>(format_.channelCount)) {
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
#else
    // Portable fallback: decode with the shared AudioReader implementation,
    // then expose chunked and seekable views. This loads the complete decoded
    // PCM on Linux/macOS and is intentionally separate from the incremental
    // Windows stream implementation.
    if ((ext == "flac" || ext == "oga" || ext == "ogg") &&
        config_.bufferChunks == 0) {
        return makeUnexpected(AudioError{
            "FLAC streaming buffer count must be positive", 0});
    }
    if (ext == "wav" || ext == "wave" ||
        ext == "mp3" ||
        ext == "flac" || ext == "oga" || ext == "ogg") {
        AudioReader reader;
        ReadOptions readOptions;
        readOptions.targetSampleRateHz = config_.targetSampleRateHz;
        readOptions.targetChannelCount = 0;
        auto decoded = reader.readFile(filePath, readOptions);
        if (!decoded) {
            auto formatResult = reader.readFormat(filePath);
            if (!formatResult) {
                return makeUnexpected(decoded.error());
            }
            impl_ = std::make_unique<StreamImpl>();
            impl_->portableError = decoded.error();
            impl_->fileFormat =
                ext == "flac" || ext == "oga" || ext == "ogg"
                    ? FileFormat::Flac
                    : ext == "mp3"
                        ? FileFormat::Mp3
                        : FileFormat::Wave;
            format_ = *formatResult;
            if (impl_->fileFormat == FileFormat::Wave) {
                impl_->wavData.format = format_;
            } else if (impl_->fileFormat == FileFormat::Mp3) {
                impl_->mp3Data.format = format_;
            } else {
                impl_->flacData.format = format_;
            }
            isOpen_ = true;
            isEof_ = false;
            currentPosition_ = 0;
            return true;
        }
        if (decoded->format.channelCount <= 0) {
            return makeUnexpected(AudioError{
                "Decoded portable stream has an invalid channel count", 0});
        }
        if (decoded->samples.size() % decoded->format.channelCount != 0) {
            return makeUnexpected(AudioError{
                "Decoded portable stream contains incomplete sample frames", 0});
        }

        impl_ = std::make_unique<StreamImpl>();
        if (ext == "wav" || ext == "wave") {
            impl_->fileFormat = FileFormat::Wave;
            impl_->wavData.format = decoded->format;
            impl_->wavData.samples = std::move(decoded->samples);
        } else if (ext == "mp3") {
            impl_->fileFormat = FileFormat::Mp3;
            impl_->mp3Data.format = decoded->format;
            impl_->mp3Data.samples = std::move(decoded->samples);
        } else {
            impl_->fileFormat = FileFormat::Flac;
            impl_->flacData.format = decoded->format;
            impl_->flacData.samples = std::move(decoded->samples);
        }
        format_ = decoded->format;
        isOpen_ = true;
        isEof_ = false;
        currentPosition_ = 0;
        return true;
    }
#endif
    
    return makeUnexpected(AudioError{"Unsupported file format for streaming", 0});
}



Expected<std::vector<float>, AudioError> AudioStream::readChunk() {
    if (!isOpen_ || !impl_) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }
    
    if (isEof_) {
        return std::vector<float>{};
    }
    if (impl_->portableError) {
        return makeUnexpected(*impl_->portableError);
    }

    auto readSourceChunk = [this](size_t frames) {
        return impl_->fileFormat == FileFormat::Wave
            ? impl_->readChunkWav(frames)
            : impl_->fileFormat == FileFormat::Mp3
                ? impl_->readChunkMp3(frames)
                : impl_->readChunkFlac(frames);
    };

    if (impl_->resampler) {
        const size_t channels = static_cast<size_t>(format_.channelCount);
        if (channels == 0 ||
            config_.chunkSizeFrames >
                std::numeric_limits<size_t>::max() / channels) {
            return makeUnexpected(AudioError{
                "Invalid resampled stream chunk size", 0});
        }
        const size_t targetSamples = config_.chunkSizeFrames * channels;
        while (impl_->resampledPcm.size() - impl_->resampledOffset <
                   targetSamples &&
               !impl_->sourceEof) {
            const size_t sourceFrames =
                impl_->resampler->recommendedInputFrames(
                    config_.chunkSizeFrames);
            if (sourceFrames == 0) {
                return makeUnexpected(AudioError{
                    "Unable to determine streaming resampler input size", 0});
            }
            auto source = readSourceChunk(sourceFrames);
            if (!source) return makeUnexpected(source.error());
            if (source->size() % channels != 0) {
                return makeUnexpected(AudioError{
                    "Decoded audio chunk contains an incomplete sample frame",
                    0});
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
                                static_cast<std::ptrdiff_t>(
                                    impl_->resampledOffset));
                        impl_->resampledOffset = 0;
                    }
                    if (converted.size() >
                        impl_->resampledPcm.max_size() -
                            impl_->resampledPcm.size()) {
                        return makeUnexpected(AudioError{
                            "Resampled audio chunk exceeds supported limits",
                            0});
                    }
                    impl_->resampledPcm.insert(
                        impl_->resampledPcm.end(),
                        converted.begin(), converted.end());
                }
            } catch (const std::exception& error) {
                return makeUnexpected(AudioError{
                    std::string("Streaming resampling failed: ") +
                        error.what(),
                    0});
            }
        }

        const size_t availableSamples =
            impl_->resampledPcm.size() - impl_->resampledOffset;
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
        std::vector<float> output(
            first, first + static_cast<std::ptrdiff_t>(outputSamples));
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
    }
    return result;
}

Expected<bool, AudioError> AudioStream::seek(int64_t sampleFrame) {
    if (!isOpen_ || !impl_) {
        return makeUnexpected(AudioError{"Stream not open", 0});
    }

    if (sampleFrame < 0 ||
        (format_.totalSampleFrames >= 0 &&
         sampleFrame > format_.totalSampleFrames)) {
        return makeUnexpected(AudioError{"Invalid stream seek position", 0});
    }

    if (impl_->resampler) {
        auto sourceSeek = impl_->fileFormat == FileFormat::Wave
            ? impl_->seekWav(0)
            : impl_->fileFormat == FileFormat::Mp3
                ? impl_->seekMp3(0)
                : impl_->seekFlac(0);
        if (!sourceSeek) return makeUnexpected(sourceSeek.error());
        if (!*sourceSeek) return false;

        impl_->resampler->reset();
        impl_->resampledPcm.clear();
        impl_->resampledOffset = 0;
        impl_->sourceEof = false;
        currentPosition_ = 0;
        isEof_ = false;

        const size_t channels = static_cast<size_t>(format_.channelCount);
        if (channels == 0) {
            return makeUnexpected(AudioError{
                "Invalid channel count for resampled seek", 0});
        }
        while (currentPosition_ < sampleFrame) {
            const int64_t chunkStart = currentPosition_;
            auto chunk = readChunk();
            if (!chunk) return makeUnexpected(chunk.error());
            if (chunk->empty()) {
                return makeUnexpected(AudioError{
                    "Seek position exceeds decoded audio length", 0});
            }
            if (currentPosition_ > sampleFrame) {
                const int64_t framesToKeepSigned =
                    sampleFrame - chunkStart;
                if (framesToKeepSigned < 0 ||
                    static_cast<uint64_t>(framesToKeepSigned) >
                        std::numeric_limits<size_t>::max() / channels) {
                    return makeUnexpected(AudioError{
                        "Invalid resampled seek position", 0});
                }
                const size_t samplesToKeep =
                    static_cast<size_t>(framesToKeepSigned) * channels;
                const size_t tailStart = std::min(
                    samplesToKeep, chunk->size());
                const size_t pendingSamples =
                    impl_->resampledPcm.size() - impl_->resampledOffset;
                std::vector<float> remainder;
                try {
                    remainder.reserve(
                        chunk->size() - tailStart + pendingSamples);
                    remainder.insert(
                        remainder.end(),
                        chunk->begin() +
                            static_cast<std::ptrdiff_t>(tailStart),
                        chunk->end());
                    remainder.insert(
                        remainder.end(),
                        impl_->resampledPcm.begin() +
                            static_cast<std::ptrdiff_t>(
                                impl_->resampledOffset),
                        impl_->resampledPcm.end());
                } catch (const std::exception& error) {
                    return makeUnexpected(AudioError{
                        std::string("Failed to buffer resampled seek data: ") +
                            error.what(),
                        0});
                }
                impl_->resampledPcm = std::move(remainder);
                impl_->resampledOffset = 0;
                currentPosition_ = sampleFrame;
                isEof_ = false;
                break;
            }
        }
        return true;
    }

    auto result = impl_->fileFormat == FileFormat::Wave
        ? impl_->seekWav(sampleFrame)
        : impl_->fileFormat == FileFormat::Mp3
            ? impl_->seekMp3(sampleFrame)
            : impl_->seekFlac(sampleFrame);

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
        }
        impl_.reset();
    }
    isOpen_ = false;
    isEof_ = false;
    currentPosition_ = 0;
}

} // namespace audio_io
