#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <cmath>
#include "../.reference_codes/mp3/mp3enc.h"

static uint32_t u32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (p[3] << 24); }
static uint16_t u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    FILE *f = std::fopen(argv[1], "rb");
    if (!f) return 1;
    std::fseek(f, 0, SEEK_END);
    long size = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> bytes((size_t)size);
    if (std::fread(bytes.data(), 1, bytes.size(), f) != bytes.size()) return 1;
    std::fclose(f);
    if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
        std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) return 1;

    int channels = 0, rate = 0, bits = 0;
    const uint8_t *data = nullptr;
    size_t data_size = 0;
    for (size_t pos = 12; pos + 8 <= bytes.size();) {
        uint32_t n = u32(bytes.data() + pos + 4);
        if (pos + 8 + n > bytes.size()) break;
        if (std::memcmp(bytes.data() + pos, "fmt ", 4) == 0 && n >= 16) {
            channels = u16(bytes.data() + pos + 10);
            rate = (int)u32(bytes.data() + pos + 12);
            bits = u16(bytes.data() + pos + 22);
        } else if (std::memcmp(bytes.data() + pos, "data", 4) == 0) {
            data = bytes.data() + pos + 8;
            data_size = n;
        }
        pos += 8 + n + (n & 1u);
    }
    if (!data || channels != 1 || bits != 16 || rate != 32000) return 1;

    size_t samples = data_size / 2;
    std::vector<float> pcm(samples);
    for (size_t i = 0; i < samples; ++i)
        pcm[i] = (float)(int16_t)(data[i * 2] | (data[i * 2 + 1] << 8)) / 32768.0f;

    mp3enc_t *enc = mp3enc_init(32000, 1, 128);
    if (!enc) return 1;
    FILE *out = std::fopen(argv[2], "wb");
    if (!out) return 1;
    for (size_t pos = 0; pos < samples; pos += 1152) {
        size_t count = samples - pos;
        if (count > 1152) count = 1152;
        int out_size = 0;
        const uint8_t *encoded = mp3enc_encode(enc, pcm.data() + pos,
            (int)count, &out_size);
        if (encoded && out_size > 0) std::fwrite(encoded, 1, (size_t)out_size, out);
    }
    int tail_size = 0;
    const uint8_t *tail = mp3enc_flush(enc, &tail_size);
    if (tail && tail_size > 0) std::fwrite(tail, 1, (size_t)tail_size, out);
    std::fclose(out);
    mp3enc_free(enc);
    return 0;
}
