#include "mp3/mpeg_layer3_codec.h"

#include "mpeg_layer3.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <utility>

namespace audio_io::mp3 {
namespace {

constexpr size_t kPcmPerFrame = 2304;
constexpr size_t kMaxEncodedChunkBytes = 8192;
constexpr int kMpeg1Bitrates[] = {
    32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320
};

struct MpegFrameHeader {
    size_t frameBytes;
    int sampleRateHz;
    int channelCount;
    int bitrateKbps;
    int samplesPerChannel;
};

Expected<std::vector<uint8_t>, AudioError> readFileBytes(
    const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) {
        return makeUnexpected(AudioError{"Could not open MP3 file", 0});
    }

    const std::streamoff length = file.tellg();
    if (length <= 0) {
        return makeUnexpected(AudioError{"MP3 file is empty or unreadable", 0});
    }

    const auto fileLength = static_cast<uintmax_t>(length);
    std::vector<uint8_t> bytes;
    if (fileLength > bytes.max_size() ||
        fileLength > static_cast<uintmax_t>(std::numeric_limits<std::streamsize>::max())) {
        return makeUnexpected(AudioError{"MP3 file is too large to read", 0});
    }

    bytes.resize(static_cast<size_t>(fileLength));
    file.seekg(0, std::ios::beg);
    file.read(reinterpret_cast<char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    if (!file || static_cast<size_t>(file.gcount()) != bytes.size()) {
        return makeUnexpected(AudioError{"Could not read the complete MP3 file", 0});
    }
    return bytes;
}

bool skipId3v2(const std::vector<uint8_t>& bytes, size_t& offset)
{
    offset = 0;
    if (bytes.size() < 3 ||
        bytes[0] != 'I' || bytes[1] != 'D' || bytes[2] != '3') {
        return true;
    }
    if (bytes.size() < 10) {
        return false;
    }

    size_t tagBytes = 0;
    for (size_t i = 6; i < 10; ++i) {
        if ((bytes[i] & 0x80) != 0) {
            return false;
        }
        tagBytes = (tagBytes << 7) | bytes[i];
    }

    const size_t footerBytes =
        bytes[3] == 4 && (bytes[5] & 0x10) != 0 ? 10 : 0;
    if (tagBytes > bytes.size() - 10 ||
        footerBytes > bytes.size() - 10 - tagBytes) {
        return false;
    }
    offset = 10 + tagBytes + footerBytes;
    return true;
}

bool parseFrameHeader(const uint8_t* data, size_t length, MpegFrameHeader& out)
{
    if (!data || length < 4) {
        return false;
    }
    const uint32_t header =
        (static_cast<uint32_t>(data[0]) << 24) |
        (static_cast<uint32_t>(data[1]) << 16) |
        (static_cast<uint32_t>(data[2]) << 8) |
        static_cast<uint32_t>(data[3]);

    if ((header & 0xFFE00000u) != 0xFFE00000u) {
        return false;
    }

    const int version = static_cast<int>((header >> 19) & 0x3u);
    const int layer = static_cast<int>((header >> 17) & 0x3u);
    const int bitrateIndex = static_cast<int>((header >> 12) & 0xFu);
    const int sampleRateIndex = static_cast<int>((header >> 10) & 0x3u);
    if (version == 1 || layer != 1 || bitrateIndex == 0 ||
        bitrateIndex == 15 || sampleRateIndex == 3) {
        return false;
    }

    constexpr int baseSampleRates[] = {44100, 48000, 32000};
    int sampleRate = baseSampleRates[sampleRateIndex];
    if (version == 2) {
        sampleRate /= 2;
    } else if (version == 0) {
        sampleRate /= 4;
    }

    int bitrate = 0;
    int samplesPerChannel = 1152;
    int coefficient = 144000;
    if (version == 3) {
        bitrate = kMpeg1Bitrates[bitrateIndex - 1];
    } else {
        constexpr int mpeg2Bitrates[] = {
            8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160
        };
        bitrate = mpeg2Bitrates[bitrateIndex - 1];
        samplesPerChannel = 576;
        coefficient = 72000;
    }

    const int padding = static_cast<int>((header >> 9) & 1u);
    const size_t frameBytes = static_cast<size_t>(
        coefficient * bitrate / sampleRate + padding);
    if (frameBytes < 4) {
        return false;
    }

    const int channelMode = static_cast<int>((header >> 6) & 0x3u);
    out = {
        frameBytes,
        sampleRate,
        channelMode == 3 ? 1 : 2,
        bitrate,
        samplesPerChannel
    };
    return true;
}

struct StreamInfo {
    int sampleRateHz = 0;
    int channelCount = 0;
    int bitrateKbps = 0;
    int64_t totalSampleFrames = 0;
    bool isVbr = false;
};

Expected<StreamInfo, AudioError> inspectFrames(const std::vector<uint8_t>& bytes)
{
    size_t offset = 0;
    if (!skipId3v2(bytes, offset)) {
        return makeUnexpected(AudioError{"Invalid or truncated ID3v2 tag", 0});
    }

    StreamInfo info;
    int firstBitrate = 0;
    int64_t bitrateSum = 0;
    int64_t frameCount = 0;

    while (offset + 4 <= bytes.size()) {
        MpegFrameHeader header{};
        if (!parseFrameHeader(bytes.data() + offset, bytes.size() - offset, header)) {
            ++offset;
            continue;
        }
        if (header.frameBytes > bytes.size() - offset) {
            break;
        }

        if (frameCount == 0) {
            info.sampleRateHz = header.sampleRateHz;
            info.channelCount = header.channelCount;
            firstBitrate = header.bitrateKbps;
        } else if (header.sampleRateHz != info.sampleRateHz ||
                   header.channelCount != info.channelCount) {
            return makeUnexpected(AudioError{
                "MP3 stream changes sample rate or channel count between frames", 0});
        }
        if (header.bitrateKbps != firstBitrate) {
            info.isVbr = true;
        }

        if (frameCount > (std::numeric_limits<int64_t>::max() /
                          header.samplesPerChannel)) {
            return makeUnexpected(AudioError{"MP3 sample count overflow", 0});
        }
        info.totalSampleFrames += header.samplesPerChannel;
        bitrateSum += header.bitrateKbps;
        ++frameCount;
        offset += header.frameBytes;
    }

    if (frameCount == 0) {
        return makeUnexpected(AudioError{"No valid MPEG Layer III frames found", 0});
    }
    info.bitrateKbps = static_cast<int>(
        (bitrateSum + frameCount / 2) / frameCount);
    return info;
}

AudioFormat makeAudioFormat(const StreamInfo& info)
{
    AudioFormat format{};
    format.sampleRateHz = info.sampleRateHz;
    format.channelCount = info.channelCount;
    format.sampleFormat = SampleFormat::Float32;
    format.fileFormat = FileFormat::Mp3;
    format.bitDepth = 0;
    format.bitrateKbps = info.bitrateKbps;
    format.isVbr = info.isVbr;
    format.totalSampleFrames = info.totalSampleFrames;
    return format;
}

} // namespace

struct Mp3Decoder::Impl {
    mpeg_layer3_decoder* decoder = mpeg_layer3_decoder_create();
    std::vector<uint8_t> pending;
    int channels = 0;
    int sampleRate = 0;
    bool prefixHandled = false;

    ~Impl()
    {
        mpeg_layer3_decoder_destroy(decoder);
    }
};

Mp3Decoder::Mp3Decoder()
    : impl_(std::make_unique<Impl>())
{
}

Mp3Decoder::~Mp3Decoder() = default;
Mp3Decoder::Mp3Decoder(Mp3Decoder&&) noexcept = default;
Mp3Decoder& Mp3Decoder::operator=(Mp3Decoder&&) noexcept = default;

Expected<std::vector<float>, AudioError> Mp3Decoder::decode(
    const uint8_t* bytes,
    size_t byteCount)
{
    if (!impl_ || !impl_->decoder) {
        return makeUnexpected(AudioError{"Could not initialize MP3 decoder", 0});
    }
    if (byteCount > 0 && !bytes) {
        return makeUnexpected(AudioError{"MP3 input buffer is null", 0});
    }
    if (byteCount == 0) {
        return std::vector<float>{};
    }
    if (byteCount > impl_->pending.max_size() - impl_->pending.size()) {
        return makeUnexpected(AudioError{"MP3 input buffer size overflow", 0});
    }

    impl_->pending.insert(impl_->pending.end(), bytes, bytes + byteCount);
    std::vector<float> output;
    size_t offset = 0;

    if (!impl_->prefixHandled) {
        if (impl_->pending.size() >= 3 &&
            impl_->pending[0] == 'I' && impl_->pending[1] == 'D' &&
            impl_->pending[2] == '3') {
            if (impl_->pending.size() < 10) {
                return output;
            }
            size_t tagBytes = 0;
            for (size_t i = 6; i < 10; ++i) {
                if ((impl_->pending[i] & 0x80) != 0) {
                    return makeUnexpected(AudioError{"Invalid ID3v2 header", 0});
                }
                tagBytes = (tagBytes << 7) | impl_->pending[i];
            }
            const size_t footerBytes =
                impl_->pending[3] == 4 && (impl_->pending[5] & 0x10) != 0
                    ? 10 : 0;
            if (tagBytes > impl_->pending.max_size() - 10 - footerBytes) {
                return makeUnexpected(AudioError{"ID3v2 tag size overflow", 0});
            }
            const size_t tagEnd = 10 + tagBytes + footerBytes;
            if (impl_->pending.size() < tagEnd) {
                return output;
            }
            offset = tagEnd;
        } else if (impl_->pending.size() < 3 &&
                   (impl_->pending[0] == 'I' ||
                    (impl_->pending.size() == 2 &&
                     impl_->pending[0] == 'I' && impl_->pending[1] == 'D'))) {
            return output;
        }
        impl_->prefixHandled = true;
    }

    std::array<float, kPcmPerFrame> framePcm{};
    while (offset < impl_->pending.size()) {
        MpegFrameHeader frameHeader{};
        while (offset + 4 <= impl_->pending.size() &&
               !parseFrameHeader(
                   impl_->pending.data() + offset,
                   impl_->pending.size() - offset,
                   frameHeader)) {
            ++offset;
        }
        if (offset + 4 > impl_->pending.size()) {
            offset = impl_->pending.size() > 3
                ? impl_->pending.size() - 3 : offset;
            break;
        }
        if (frameHeader.frameBytes > impl_->pending.size() - offset) {
            break;
        }

        size_t consumed = 0;
        int channels = 0;
        int sampleRate = 0;
        const size_t available = impl_->pending.size() - offset;
        const int decoded = mpeg_layer3_decoder_decode(
            impl_->decoder,
            impl_->pending.data() + offset, available,
            &consumed,
            framePcm.data(),
            &channels,
            &sampleRate);

        if (decoded > 0) {
            if (consumed == 0 || consumed > available ||
                channels < 1 || channels > 2 ||
                sampleRate <= 0 ||
                decoded > static_cast<int>(kPcmPerFrame / channels)) {
                return makeUnexpected(AudioError{
                    "MP3 decoder returned invalid frame dimensions", 0});
            }
            if (impl_->channels != 0 &&
                (channels != impl_->channels || sampleRate != impl_->sampleRate)) {
                return makeUnexpected(AudioError{
                    "MP3 stream changes format while decoding", 0});
            }
            impl_->channels = channels;
            impl_->sampleRate = sampleRate;
            output.insert(output.end(), framePcm.begin(),
                          framePcm.begin() + decoded * channels);
            offset += consumed;
            continue;
        }

        if (decoded == 0) {
            if (consumed > 0) {
                if (consumed > available) {
                    return makeUnexpected(AudioError{
                        "MP3 decoder consumed beyond the available frame", 0});
                }
                offset += consumed;
                continue;
            }
            return makeUnexpected(AudioError{
                "MP3 decoder could not decode a complete frame", 0});
        }

        return makeUnexpected(AudioError{
            "MP3 decoder failed with error " + std::to_string(decoded), 0});
    }

    if (offset > 0) {
        impl_->pending.erase(
            impl_->pending.begin(), impl_->pending.begin() + offset);
    }
    return output;
}

Expected<std::vector<float>, AudioError> Mp3Decoder::finish()
{
    if (!impl_) {
        return makeUnexpected(AudioError{"MP3 decoder was moved from", 0});
    }
    if (!impl_->prefixHandled && impl_->pending.size() >= 3 &&
        impl_->pending[0] == 'I' && impl_->pending[1] == 'D' &&
        impl_->pending[2] == '3') {
        return makeUnexpected(AudioError{"Truncated ID3v2 tag at end of input", 0});
    }
    if (!impl_->pending.empty()) {
        MpegFrameHeader header{};
        if (parseFrameHeader(impl_->pending.data(), impl_->pending.size(), header) ||
            (impl_->pending.size() >= 2 &&
             impl_->pending[0] == 0xFF &&
             (impl_->pending[1] & 0xE0) == 0xE0)) {
            return makeUnexpected(AudioError{"Truncated MP3 frame at end of input", 0});
        }
        impl_->pending.clear();
    }
    return std::vector<float>{};
}

void Mp3Decoder::reset()
{
    if (!impl_) {
        return;
    }
    mpeg_layer3_decoder_reset(impl_->decoder);
    impl_->pending.clear();
    impl_->channels = 0;
    impl_->sampleRate = 0;
    impl_->prefixHandled = false;
}

int Mp3Decoder::channelCount() const
{
    return impl_ ? impl_->channels : 0;
}

int Mp3Decoder::sampleRateHz() const
{
    return impl_ ? impl_->sampleRate : 0;
}

Expected<std::vector<uint8_t>, AudioError> Mp3Codec::encode(
    const float* pcmSamples,
    int64_t sampleFrameCount,
    int sampleRateHz,
    int channelCount,
    int bitrateKbps) const
{
    if (!pcmSamples || sampleFrameCount <= 0) {
        return makeUnexpected(AudioError{"MP3 encoder requires non-empty PCM input", 0});
    }
    if (sampleRateHz != 32000 && sampleRateHz != 44100 && sampleRateHz != 48000) {
        return makeUnexpected(AudioError{
            "MP3 encoding supports 32000, 44100, or 48000 Hz", 0});
    }
    if (channelCount != 1 && channelCount != 2) {
        return makeUnexpected(AudioError{"MP3 encoding supports mono or stereo", 0});
    }
    if (std::find(std::begin(kMpeg1Bitrates), std::end(kMpeg1Bitrates),
                  bitrateKbps) == std::end(kMpeg1Bitrates)) {
        return makeUnexpected(AudioError{"Unsupported MPEG-1 CBR bitrate", 0});
    }

    const uint64_t frames = static_cast<uint64_t>(sampleFrameCount);
    if (frames > std::numeric_limits<size_t>::max() /
                     static_cast<size_t>(channelCount)) {
        return makeUnexpected(AudioError{"PCM input size overflow", 0});
    }

    mpeg_layer3_encoder_config config{};
    config.sample_rate = sampleRateHz;
    config.channels = channelCount;
    config.rate_mode = MPEG_LAYER3_RATE_MODE_CBR;
    config.bitrate_kbps = bitrateKbps;
    config.vbr_quality = 0;
    config.channel_mode_hint = channelCount == 1
        ? MPEG_LAYER3_CHANNEL_MONO : MPEG_LAYER3_CHANNEL_JOINT_STEREO;
    config.pcm_format = MPEG_LAYER3_PCM_FORMAT_FLOAT32;
    config.enable_crc = 0;
    config.enable_xing_header = 0;
    config.enable_gapless_info = 0;
    config.simd_override = -1;

    mpeg_layer3_encoder* encoder = mpeg_layer3_encoder_create(&config);
    if (!encoder) {
        return makeUnexpected(AudioError{
            "MP3 encoder rejected the requested configuration", 0});
    }

    std::vector<uint8_t> output;
    std::array<float, kPcmPerFrame> pcmChunk{};
    std::array<uint8_t, kMaxEncodedChunkBytes> encodedChunk{};
    size_t position = 0;
    const size_t totalFrames = static_cast<size_t>(frames);
    const size_t channels = static_cast<size_t>(channelCount);

    while (position < totalFrames) {
        const size_t count = std::min<size_t>(1152, totalFrames - position);
        const size_t values = count * channels;
        for (size_t i = 0; i < values; ++i) {
            const float sample = pcmSamples[position * channels + i];
            if (!std::isfinite(sample)) {
                mpeg_layer3_encoder_destroy(encoder);
                return makeUnexpected(AudioError{"PCM input contains a non-finite value", 0});
            }
            pcmChunk[i] = std::clamp(sample, -1.0f, 1.0f);
        }

        const size_t written = mpeg_layer3_encoder_encode(
            encoder, pcmChunk.data(), count,
            encodedChunk.data(), encodedChunk.size());
        if (written == static_cast<size_t>(-1)) {
            mpeg_layer3_encoder_destroy(encoder);
            return makeUnexpected(AudioError{"MP3 encoder failed to encode a frame", 0});
        }
        output.insert(output.end(), encodedChunk.begin(),
                      encodedChunk.begin() + written);
        position += count;
    }

    const size_t flushed = mpeg_layer3_encoder_flush(
        encoder, encodedChunk.data(), encodedChunk.size());
    mpeg_layer3_encoder_destroy(encoder);
    if (flushed == static_cast<size_t>(-1)) {
        return makeUnexpected(AudioError{"MP3 encoder failed to flush its final frame", 0});
    }
    output.insert(output.end(), encodedChunk.begin(),
                  encodedChunk.begin() + flushed);
    if (output.empty()) {
        return makeUnexpected(AudioError{"MP3 encoder produced no output", 0});
    }
    return output;
}

Expected<AudioData, AudioError> Mp3Codec::decode(
    const std::filesystem::path& filePath) const
{
    auto fileResult = readFileBytes(filePath);
    if (!fileResult) {
        return makeUnexpected(fileResult.error());
    }
    auto infoResult = inspectFrames(*fileResult);
    if (!infoResult) {
        return makeUnexpected(infoResult.error());
    }

    Mp3Decoder decoder;
    auto pcmResult = decoder.decode(fileResult->data(), fileResult->size());
    if (!pcmResult) {
        return makeUnexpected(pcmResult.error());
    }
    auto tailResult = decoder.finish();
    if (!tailResult) {
        return makeUnexpected(tailResult.error());
    }
    pcmResult->insert(pcmResult->end(), tailResult->begin(), tailResult->end());

    if (decoder.channelCount() == 0 || decoder.sampleRateHz() == 0 ||
        pcmResult->empty() ||
        pcmResult->size() % static_cast<size_t>(decoder.channelCount()) != 0) {
        return makeUnexpected(AudioError{"MP3 stream contains no decodable audio", 0});
    }

    AudioData result;
    result.samples = std::move(*pcmResult);
    StreamInfo info = *infoResult;
    info.sampleRateHz = decoder.sampleRateHz();
    info.channelCount = decoder.channelCount();
    info.totalSampleFrames = static_cast<int64_t>(
        result.samples.size() / static_cast<size_t>(info.channelCount));
    result.format = makeAudioFormat(info);
    return result;
}

Expected<AudioFormat, AudioError> Mp3Codec::readFormat(
    const std::filesystem::path& filePath) const
{
    auto fileResult = readFileBytes(filePath);
    if (!fileResult) {
        return makeUnexpected(fileResult.error());
    }
    auto infoResult = inspectFrames(*fileResult);
    if (!infoResult) {
        return makeUnexpected(infoResult.error());
    }
    return makeAudioFormat(*infoResult);
}

} // namespace audio_io::mp3
