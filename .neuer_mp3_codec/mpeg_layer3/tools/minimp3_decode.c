#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MINIMP3_IMPLEMENTATION
#include "../../.reference_codes/minimp3/minimp3.h"

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}

static int write_wav_header(FILE *file, int rate, int channels, uint32_t bytes) {
    uint8_t header[44] = {0};
    memcpy(header, "RIFF", 4);
    put_u32(header + 4, 36u + bytes);
    memcpy(header + 8, "WAVEfmt ", 8);
    put_u32(header + 16, 16);
    put_u16(header + 20, 1);
    put_u16(header + 22, (uint16_t)channels);
    put_u32(header + 24, (uint32_t)rate);
    put_u32(header + 28, (uint32_t)rate * (uint32_t)channels * 2u);
    put_u16(header + 32, (uint16_t)(channels * 2));
    put_u16(header + 34, 16);
    memcpy(header + 36, "data", 4);
    put_u32(header + 40, bytes);
    return fseek(file, 0, SEEK_SET) == 0 &&
           fwrite(header, 1, sizeof(header), file) == sizeof(header);
}

int main(int argc, char **argv) {
    FILE *input;
    FILE *output;
    long size;
    uint8_t *data;
    int16_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    uint8_t *decoded;
    size_t decoded_size = 0;
    size_t pos = 0;
    int rate = 0;
    int channels = 0;
    mp3dec_t decoder;

    if (argc != 3) {
        fprintf(stderr, "usage: minimp3_decode input.mp3 output.wav\n");
        return 2;
    }
    input = fopen(argv[1], "rb");
    if (!input || fseek(input, 0, SEEK_END) != 0) return 1;
    size = ftell(input);
    if (size <= 0 || fseek(input, 0, SEEK_SET) != 0) return 1;
    data = (uint8_t *)malloc((size_t)size);
    decoded = (uint8_t *)malloc((size_t)size * 8u + 4096u);
    if (!data || !decoded || fread(data, 1, (size_t)size, input) != (size_t)size) return 1;
    fclose(input);

    mp3dec_init(&decoder);
    while (pos < (size_t)size) {
        mp3d_sample_t *samples = pcm;
        mp3dec_frame_info_t info;
        int count = mp3dec_decode_frame(&decoder, data + pos,
            (int)((size_t)size - pos), samples, &info);
        if (info.frame_bytes <= 0) { ++pos; continue; }
        pos += (size_t)info.frame_bytes;
        if (count <= 0) continue;
        if (!rate) { rate = info.hz; channels = info.channels; }
        size_t bytes = (size_t)count * (size_t)channels * sizeof(int16_t);
        if (decoded_size + bytes > (size_t)size * 8u + 4096u) return 1;
        memcpy(decoded + decoded_size, samples, bytes);
        decoded_size += bytes;
    }

    output = fopen(argv[2], "wb");
    if (!output || rate <= 0 || channels <= 0 ||
        fwrite((uint8_t[44]){0}, 1, 44, output) != 44 ||
        fwrite(decoded, 1, decoded_size, output) != decoded_size ||
        !write_wav_header(output, rate, channels, (uint32_t)decoded_size)) return 1;
    fclose(output);
    free(decoded);
    free(data);
    return 0;
}
