#pragma once

#include "audio_io/audio_reader.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace audio_io::mp3 {

class Mp3Decoder {
public:
    Mp3Decoder();
    ~Mp3Decoder();

    Mp3Decoder(const Mp3Decoder&) = delete;
    Mp3Decoder& operator=(const Mp3Decoder&) = delete;
    Mp3Decoder(Mp3Decoder&&) noexcept;
    Mp3Decoder& operator=(Mp3Decoder&&) noexcept;

    Expected<std::vector<float>, AudioError> decode(
        const uint8_t* bytes,
        size_t byteCount);
    Expected<std::vector<float>, AudioError> finish();
    void reset();

    int channelCount() const;
    int sampleRateHz() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

class Mp3Codec {
public:
    Expected<std::vector<uint8_t>, AudioError> encode(
        const float* pcmSamples,
        int64_t sampleFrameCount,
        int sampleRateHz,
        int channelCount,
        int bitrateKbps) const;

    Expected<AudioData, AudioError> decode(
        const std::filesystem::path& filePath) const;

    Expected<AudioFormat, AudioError> readFormat(
        const std::filesystem::path& filePath) const;
};

} // namespace audio_io::mp3
