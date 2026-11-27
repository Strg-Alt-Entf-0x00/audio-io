#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include "../../include/mpeg_layer3.h"

int main(int argc, char **argv) {
    FILE *file;
    long size;
    uint8_t *data;
    float pcm[2304];
    size_t pos = 0;
    int frames = 0;
    int errors = 0;
    double energy = 0.0;
    double peak = 0.0;
    FILE *pcm_file = NULL;

    if (argc < 2 || argc > 3) return 2;
    if (argc > 2) fopen_s(&pcm_file, argv[2], "wb");
    if (fopen_s(&file, argv[1], "rb") != 0) file = NULL;
    if (!file || fseek(file, 0, SEEK_END) != 0) return 1;
    size = ftell(file);
    if (size <= 0 || fseek(file, 0, SEEK_SET) != 0) return 1;
    data = (uint8_t *)malloc((size_t)size);
    if (!data || fread(data, 1, (size_t)size, file) != (size_t)size) return 1;
    fclose(file);

    mpeg_layer3_decoder *decoder = mpeg_layer3_decoder_create();
    if (!decoder) return 1;
    while (pos < (size_t)size) {
        size_t consumed = 0;
        int channels = 0;
        int rate = 0;
        int samples = mpeg_layer3_decoder_decode(
            decoder, data + pos, (size_t)size - pos, &consumed,
            pcm, &channels, &rate);
        if (samples < 0) {
            ++errors;
            pos += consumed ? consumed : 1;
            continue;
        }
        if (samples == 0 && consumed == 0) break;
        if (samples > 0) {
            ++frames;
            for (int i = 0; i < samples * channels; ++i) {
                if (!isfinite(pcm[i])) {
                    printf("nonfinite frame=%d sample=%d rate=%d channels=%d\n",
                           frames, i, rate, channels);
                    return 1;
                }
                energy += pcm[i] * pcm[i];
                if (fabs(pcm[i]) > peak) peak = fabs(pcm[i]);
            }
            if (pcm_file)
                fwrite(pcm, sizeof(float), (size_t)samples * (size_t)channels, pcm_file);
        }
        pos += consumed ? consumed : 1;
    }
    mpeg_layer3_decoder_destroy(decoder);
    free(data);
    if (pcm_file) fclose(pcm_file);
        printf("frames=%d errors=%d consumed=%zu/%ld energy=%.6f peak=%.6f\n",
            frames, errors, pos, size, energy, peak);
    return frames > 0 && energy > 1.0e-12 ? 0 : 1;
}
