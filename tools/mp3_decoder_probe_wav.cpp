#include "mpeg_layer3.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

namespace {

bool writeWav(const char* path, const std::vector<float>& samples,
              int sampleRate, int channels)
{
    if (sampleRate <= 0 || channels < 1 || channels > 2 ||
        samples.size() % static_cast<size_t>(channels) != 0 ||
        samples.size() > (UINT32_MAX - 36) / sizeof(int16_t)) {
        return false;
    }

    const uint32_t dataBytes =
        static_cast<uint32_t>(samples.size() * sizeof(int16_t));
    const uint32_t fileBytes = 36 + dataBytes;
    const uint16_t channelCount = static_cast<uint16_t>(channels);
    const uint16_t blockAlign = static_cast<uint16_t>(channels * sizeof(int16_t));
    const uint32_t byteRate = static_cast<uint32_t>(sampleRate) * blockAlign;

    std::ofstream file(path, std::ios::binary);
    if (!file) {
        return false;
    }

    auto write16 = [&file](uint16_t value) {
        const char bytes[] = {
            static_cast<char>(value & 0xFF),
            static_cast<char>((value >> 8) & 0xFF)
        };
        file.write(bytes, sizeof(bytes));
    };
    auto write32 = [&file](uint32_t value) {
        const char bytes[] = {
            static_cast<char>(value & 0xFF),
            static_cast<char>((value >> 8) & 0xFF),
            static_cast<char>((value >> 16) & 0xFF),
            static_cast<char>((value >> 24) & 0xFF)
        };
        file.write(bytes, sizeof(bytes));
    };

    file.write("RIFF", 4);
    write32(fileBytes);
    file.write("WAVEfmt ", 8);
    write32(16);
    write16(1);
    write16(channelCount);
    write32(static_cast<uint32_t>(sampleRate));
    write32(byteRate);
    write16(blockAlign);
    write16(16);
    file.write("data", 4);
    write32(dataBytes);

    for (float sample : samples) {
        if (!std::isfinite(sample)) {
            return false;
        }
        const float clipped = std::clamp(sample, -1.0f, 1.0f);
        const int16_t pcm = static_cast<int16_t>(clipped * 32767.0f);
        write16(static_cast<uint16_t>(pcm));
    }
    return file.good();
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::cerr << "Usage: audio-io-mp3-decoder-wav-probe <input.mp3> <output.wav>\n";
        return 2;
    }
    const char* path = argv[1];
    const char* outputPath = argv[2];
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        std::cerr << "Cannot open MP3 file: " << path << '\n';
        return 1;
    }

    const std::istreambuf_iterator<char> first(file);
    const std::istreambuf_iterator<char> last;
    const std::vector<uint8_t> bytes(first, last);
    if (bytes.empty()) {
        std::cerr << "MP3 file is empty\n";
        return 1;
    }

    mpeg_layer3_decoder* decoder = mpeg_layer3_decoder_create();
    if (!decoder) {
        std::cerr << "Could not initialize the native MP3 decoder\n";
        return 1;
    }

    std::vector<float> samples;
    std::array<float, 2304> frame{};
    size_t offset = 0;
    int channels = 0;
    int sampleRate = 0;
    int frameCount = 0;
    int result = 0;

    while (offset < bytes.size()) {
        size_t consumed = 0;
        int frameChannels = 0;
        int frameRate = 0;
        result = mpeg_layer3_decoder_decode(
            decoder, bytes.data() + offset, bytes.size() - offset,
            &consumed, frame.data(), &frameChannels, &frameRate);

        if (result > 0) {
            if (consumed == 0 || consumed > bytes.size() - offset ||
                frameChannels < 1 || frameChannels > 2 ||
                result > static_cast<int>(frame.size() /
                                         static_cast<size_t>(frameChannels))) {
                std::cerr << "Decoder returned invalid frame dimensions\n";
                mpeg_layer3_decoder_destroy(decoder);
                return 1;
            }
            if (frameCount > 0 &&
                (channels != frameChannels || sampleRate != frameRate)) {
                std::cerr << "MP3 stream changes format between frames\n";
                mpeg_layer3_decoder_destroy(decoder);
                return 1;
            }
            channels = frameChannels;
            sampleRate = frameRate;
            samples.insert(samples.end(), frame.begin(),
                           frame.begin() + result * channels);
            offset += consumed;
            ++frameCount;
            continue;
        }

        if (result == MPEG_LAYER3_ERR_SYNC_LOST) {
            break;
        }
        if (result == 0) {
            if (consumed > 0 && consumed <= bytes.size() - offset) {
                offset += consumed;
                continue;
            }
            break;
        }

        std::cerr << "Decoder failed with error " << result << '\n';
        mpeg_layer3_decoder_destroy(decoder);
        return 1;
    }
    mpeg_layer3_decoder_destroy(decoder);

    if (frameCount == 0 || samples.empty()) {
        std::cerr << "No MP3 audio frames decoded\n";
        return 1;
    }
    if (!writeWav(outputPath, samples, sampleRate, channels)) {
        std::cerr << "Could not write " << outputPath << '\n';
        return 1;
    }

    std::cout << "Decoded " << frameCount << " frame(s), "
              << sampleRate << " Hz, " << channels << " channel(s), "
              << samples.size() << " interleaved samples\n";
    std::cout << "Saved " << outputPath << '\n';
    return 0;
}
