#include "mpeg_layer3.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "Usage: audio-io-mp3-decoder-probe <input.mp3>\n";
        return 2;
    }
    const char* path = argv[1];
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

    std::array<float, 2304> pcm{};
    size_t consumed = 0;
    int channels = 0;
    int sampleRate = 0;
    const int decoded = mpeg_layer3_decoder_decode(
        decoder, bytes.data(), bytes.size(), &consumed, pcm.data(),
        &channels, &sampleRate);
    mpeg_layer3_decoder_destroy(decoder);

    if (decoded <= 0 || consumed == 0 || consumed > bytes.size()) {
        std::cerr << "Could not decode the first MP3 frame (result "
                  << decoded << ")\n";
        return 1;
    }

    float peak = 0.0f;
    for (int i = 0; i < decoded * channels; ++i) {
        if (!std::isfinite(pcm[static_cast<size_t>(i)])) {
            std::cerr << "Decoder produced a non-finite sample\n";
            return 1;
        }
        peak = std::max(peak, std::abs(pcm[static_cast<size_t>(i)]));
    }

    std::cout << "Decoded first frame: " << decoded << " frames, "
              << sampleRate << " Hz, " << channels << " channel(s), peak "
              << peak << '\n';
    return 0;
}
