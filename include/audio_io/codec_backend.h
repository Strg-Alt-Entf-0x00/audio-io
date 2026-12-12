// codec_backend.h - Optional pluggable OS/external codec backend abstraction
// Part of audio-io
//
// Design rule:
//   Native audio-io codecs (PCM/WAV, MP3, FLAC, Vorbis) ALWAYS take priority.
//   Platform backends (e.g. Windows Media Foundation MFT for AAC/HE-AAC/WMA,
//   Apple AudioToolbox for AAC/ALAC, or optional BSD libopus) are strictly
//   optional, runtime-probed, and cleanly isolated from portable core code.

#pragma once

#include "audio_io/audio_format.h"
#include "audio_io/audio_reader.h"
#include "audio_io/expected.h"
#include "audio_io/export.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace audio_io {

struct AUDIO_IO_API PacketDecoderConfig {
    CodecId codec = CodecId::Unknown;
    int sampleRateHz = 0;
    int channelCount = 0;
    uint32_t channelMask = 0;
    // Codec-specific initialization config (e.g. MP4 AudioSpecificConfig / OpusHead).
    std::vector<uint8_t> extradata;
};

struct AUDIO_IO_API PacketEncoderConfig {
    CodecId codec = CodecId::Unknown;
    int sampleRateHz = 48000;
    int channelCount = 2;
    int bitrateKbps = 128;
    bool vbr = true;
    float quality = 0.5f;
};

// Packet-level audio decoder implemented by optional platform/plugin backends.
class AUDIO_IO_API IAudioPacketDecoder {
public:
    virtual ~IAudioPacketDecoder() = default;
    virtual Expected<bool, AudioError> initialize(const PacketDecoderConfig& config) = 0;
    virtual Expected<std::vector<float>, AudioError> decodePacket(std::span<const uint8_t> packet) = 0;
    virtual Expected<std::vector<float>, AudioError> flush() = 0;
    virtual void reset() = 0;
    virtual AudioFormat outputFormat() const = 0;
};

// Packet-level audio encoder implemented by optional platform/plugin backends.
class AUDIO_IO_API IAudioPacketEncoder {
public:
    virtual ~IAudioPacketEncoder() = default;
    virtual Expected<bool, AudioError> initialize(const PacketEncoderConfig& config) = 0;
    virtual Expected<std::vector<std::vector<uint8_t>>, AudioError> encodePcm(
        std::span<const float> interleavedPcm) = 0;
    virtual Expected<std::vector<std::vector<uint8_t>>, AudioError> flush() = 0;
    virtual std::vector<uint8_t> extradata() const = 0;
    virtual void reset() = 0;
};

// Backend provider interface (e.g., WindowsMediaFoundationBackend, AppleAudioToolboxBackend).
class AUDIO_IO_API ICodecBackend {
public:
    virtual ~ICodecBackend() = default;
    virtual std::string name() const = 0;
    // Lower priority numbers are preferred. Native codecs always run before backends.
    virtual int priority() const { return 100; }
    virtual bool supportsDecode(CodecId codec) const = 0;
    virtual bool supportsEncode(CodecId codec) const = 0;
    virtual std::unique_ptr<IAudioPacketDecoder> createDecoder(CodecId codec) const = 0;
    virtual std::unique_ptr<IAudioPacketEncoder> createEncoder(CodecId codec) const = 0;
};

// Thread-safe global registry of optional codec backends.
class AUDIO_IO_API CodecBackendRegistry {
public:
    static CodecBackendRegistry& instance();

    CodecBackendRegistry(const CodecBackendRegistry&) = delete;
    CodecBackendRegistry& operator=(const CodecBackendRegistry&) = delete;
    CodecBackendRegistry(CodecBackendRegistry&&) = delete;
    CodecBackendRegistry& operator=(CodecBackendRegistry&&) = delete;

    void registerBackend(std::shared_ptr<ICodecBackend> backend);
    void unregisterBackend(const std::string& backendName);
    std::vector<std::string> registeredBackendNames() const;

    bool hasDecoder(CodecId codec) const;
    bool hasEncoder(CodecId codec) const;

    std::unique_ptr<IAudioPacketDecoder> createDecoder(CodecId codec) const;
    std::unique_ptr<IAudioPacketEncoder> createEncoder(CodecId codec) const;

private:
    CodecBackendRegistry();
    ~CodecBackendRegistry();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace audio_io
