#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "../../include/mpeg_layer3.h"

typedef struct {
    int sample_rate;
    int channels;
    const uint8_t *samples;
    size_t sample_bytes;
} wav_audio;

static uint32_t read_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t read_u16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static int load_wav(const char *path, uint8_t **storage, wav_audio *audio) {
    FILE *file = fopen(path, "rb");
    long file_size;
    uint8_t *data;
    size_t pos;
    int have_fmt = 0;
    int have_data = 0;

    if (!file) return 0;
    if (fseek(file, 0, SEEK_END) != 0) { fclose(file); return 0; }
    file_size = ftell(file);
    if (file_size < 12 || fseek(file, 0, SEEK_SET) != 0) { fclose(file); return 0; }
    data = (uint8_t *)malloc((size_t)file_size);
    if (!data || fread(data, 1, (size_t)file_size, file) != (size_t)file_size) {
        free(data);
        fclose(file);
        return 0;
    }
    fclose(file);

    if (memcmp(data, "RIFF", 4) != 0 || memcmp(data + 8, "WAVE", 4) != 0) {
        free(data);
        return 0;
    }
    pos = 12;
    memset(audio, 0, sizeof(*audio));
    while (pos + 8 <= (size_t)file_size) {
        uint32_t chunk_size = read_u32(data + pos + 4);
        size_t payload = pos + 8;
        size_t next = payload + chunk_size + (chunk_size & 1u);
        if (next > (size_t)file_size) break;
        if (memcmp(data + pos, "fmt ", 4) == 0 && chunk_size >= 16) {
            uint16_t format = read_u16(data + payload);
            audio->channels = (int)read_u16(data + payload + 2);
            audio->sample_rate = (int)read_u32(data + payload + 4);
            uint16_t bits = read_u16(data + payload + 14);
            have_fmt = format == 1 && bits == 16 &&
                       audio->channels >= 1 && audio->channels <= 2;
        } else if (memcmp(data + pos, "data", 4) == 0) {
            audio->samples = data + payload;
            audio->sample_bytes = chunk_size;
            have_data = 1;
        }
        pos = next;
    }
    if (!have_fmt || !have_data || audio->sample_bytes == 0) {
        free(data);
        return 0;
    }
    *storage = data;
    return 1;
}

int main(int argc, char **argv) {
    uint8_t *wav_storage = NULL;
    wav_audio audio;
    mpeg_layer3_encoder_config config;
    mpeg_layer3_encoder *encoder;
    mpeg_layer3_decoder *decoder;
    uint8_t *mp3;
    float *pcm;
    size_t sample_count;
    size_t mp3_capacity;
    size_t mp3_size = 0;
    size_t input_pos = 0;
    int frames = 0;
    double energy = 0.0;
    double peak = 0.0;
    double clipping_fraction = 0.0;
    size_t decoded_values = 0;

    if (argc < 2) {
        fprintf(stderr, "usage: test_wav_corpus input.wav [output.mp3]\n");
        return 2;
    }
    if (!load_wav(argv[1], &wav_storage, &audio)) {
        fprintf(stderr, "FAIL: unsupported or unreadable WAV: %s\n", argv[1]);
        return 1;
    }
    sample_count = audio.sample_bytes / ((size_t)audio.channels * 2u);
    mp3_capacity = audio.sample_bytes * 3u + 1024u * 1024u;
    mp3 = (uint8_t *)malloc(mp3_capacity);
    pcm = (float *)malloc(2304u * sizeof(float));
    if (!mp3 || !pcm) { fprintf(stderr, "FAIL: allocation\n"); return 1; }

    memset(&config, 0, sizeof(config));
    config.sample_rate = audio.sample_rate;
    config.channels = audio.channels;
    config.rate_mode = MPEG_LAYER3_RATE_MODE_CBR;
    config.bitrate_kbps = 128;
    config.channel_mode_hint = MPEG_LAYER3_CHANNEL_JOINT_STEREO;
    config.pcm_format = MPEG_LAYER3_PCM_FORMAT_INT16;
    config.simd_override = 0;
    encoder = mpeg_layer3_encoder_create(&config);
    if (!encoder) {
        fprintf(stderr, "FAIL: encoder_create rate=%d channels=%d bitrate=%d\n",
                audio.sample_rate, audio.channels, config.bitrate_kbps);
        return 1;
    }
    while (input_pos < sample_count) {
        size_t chunk = sample_count - input_pos;
        size_t bytes;
        if (chunk > 512) chunk = 512;
        bytes = mpeg_layer3_encoder_encode_int16(
            encoder, (const int16_t *)(audio.samples + input_pos * audio.channels * 2u),
            chunk, mp3 + mp3_size, mp3_capacity - mp3_size);
        if (bytes == (size_t)-1) {
                fprintf(stderr, "FAIL: encoder_encode at sample %zu capacity=%zu\n",
                    input_pos, mp3_capacity - mp3_size);
            return 1;
        }
        mp3_size += bytes;
        input_pos += chunk;
    }
    {
        size_t bytes = mpeg_layer3_encoder_flush(
            encoder, mp3 + mp3_size, mp3_capacity - mp3_size);
        if (bytes == (size_t)-1) { fprintf(stderr, "FAIL: encoder_flush\n"); return 1; }
        mp3_size += bytes;
    }
    mpeg_layer3_encoder_destroy(encoder);

    if (argc > 2) {
        FILE *output = fopen(argv[2], "wb");
        if (!output) { fprintf(stderr, "FAIL: open output %s\n", argv[2]); return 1; }
        if (fwrite(mp3, 1, mp3_size, output) != mp3_size) {
            fclose(output);
            fprintf(stderr, "FAIL: write output\n");
            return 1;
        }
        fclose(output);
    }

    decoder = mpeg_layer3_decoder_create();
    if (!decoder) { fprintf(stderr, "FAIL: decoder_create\n"); return 1; }
    for (size_t pos = 0; pos < mp3_size;) {
        size_t consumed = 0;
        int channels = 0;
        int rate = 0;
        int samples = mpeg_layer3_decoder_decode(
            decoder, mp3 + pos, mp3_size - pos, &consumed,
            pcm, &channels, &rate);
        if (samples < 0) {
            pos += consumed ? consumed : 1;
            continue;
        }
        if (samples == 0 && consumed == 0) break;
        if (samples > 0) {
            ++frames;
            for (int i = 0; i < samples * channels; ++i) {
                double value = pcm[i];
                if (!isfinite(value)) {
                    fprintf(stderr, "FAIL: non-finite PCM frame=%d sample=%d value=%g\n",
                            frames, i, value);
                    return 1;
                }
                energy += value * value;
                if (fabs(value) > peak) peak = fabs(value);
                if (fabs(value) >= 0.999) clipping_fraction += 1.0;
                ++decoded_values;
            }
        }
        pos += consumed ? consumed : 1;
    }
    mpeg_layer3_decoder_destroy(decoder);
        clipping_fraction /= (double)(decoded_values > 0 ? decoded_values : 1);
        printf("wav=%s rate=%d channels=%d samples=%zu mp3_bytes=%zu frames=%d energy=%.6f peak=%.6f clipping_fraction=%.6f\n",
           argv[1], audio.sample_rate, audio.channels, sample_count,
            mp3_size, frames, energy, peak, clipping_fraction);
    free(pcm);
    free(mp3);
    free(wav_storage);
    return frames > 0 && energy > 1.0e-12 &&
           peak < 1.5 && clipping_fraction < 0.01 ? 0 : 1;
}
