/*
 * test_roundtrip.c
 * Encode a synthetic sine wave and decode it back.
 * At this skeleton stage the test just verifies that:
 *   1. encoder_create / decoder_create succeed
 *   2. encode() + flush() return without error
 *   3. decode() returns without error
 *
 * Once all pipeline stubs are filled in, this test is extended to
 * measure SNR and compare against golden reference PCM.
 */

#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "../../include/mpeg_layer3.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define SAMPLE_RATE  44100
#define N_SAMPLES    (SAMPLE_RATE / 10)   /* 0.1 s */
#define OUT_BUF_SIZE (N_SAMPLES * 4 + 4096)

static float pcm[N_SAMPLES * 2];   /* stereo interleaved */
static uint8_t mp3_buf[OUT_BUF_SIZE];
static float pcm_out[2304 * 4];    /* decoded output */

int main(int argc, char **argv) {
    printf("=== test_roundtrip ===\n");

    int sample_rate = (argc > 1) ? atoi(argv[1]) : SAMPLE_RATE;
    int bitrate = 128;
    const char *output_path = NULL;
    if (argc > 2) {
        char *end = NULL;
        long parsed = strtol(argv[2], &end, 10);
        if (end && *end == '\0') bitrate = (int)parsed;
        else output_path = argv[2];
    }
    if (argc > 3) output_path = argv[3];

    /* Generate 440 Hz sine, stereo */
    for (int i = 0; i < N_SAMPLES; ++i) {
        float s = (float)sin(2.0 * M_PI * 440.0 * i / sample_rate);
        pcm[i * 2 + 0] = s;
        pcm[i * 2 + 1] = s;
    }

    /* --- Encode --- */
    mpeg_layer3_encoder_config cfg = {
        .sample_rate       = sample_rate,
        .channels          = 2,
        .rate_mode         = MPEG_LAYER3_RATE_MODE_CBR,
        .bitrate_kbps      = bitrate,
        .channel_mode_hint = MPEG_LAYER3_CHANNEL_JOINT_STEREO,
        .pcm_format        = MPEG_LAYER3_PCM_FORMAT_FLOAT32,
        .enable_crc        = 0,
        .simd_override     = 0,   /* force scalar */
    };

    mpeg_layer3_encoder *enc = mpeg_layer3_encoder_create(&cfg);
    if (!enc) { printf("FAIL: encoder_create returned NULL\n"); return 1; }
    printf("ok:   encoder_create\n");

    size_t enc_bytes = mpeg_layer3_encoder_encode(
        enc, pcm, N_SAMPLES, mp3_buf, OUT_BUF_SIZE);

    if (enc_bytes == (size_t)-1) {
        printf("FAIL: encoder_encode returned error\n");
        mpeg_layer3_encoder_destroy(enc);
        return 1;
    }
    printf("ok:   encoder_encode: %zu bytes\n", enc_bytes);

    size_t flush_bytes = mpeg_layer3_encoder_flush(
        enc, mp3_buf + enc_bytes, OUT_BUF_SIZE - enc_bytes);

    if (flush_bytes == (size_t)-1) {
        printf("FAIL: encoder_flush returned error\n");
        mpeg_layer3_encoder_destroy(enc);
        return 1;
    }
    printf("ok:   encoder_flush: %zu bytes\n", flush_bytes);
    mpeg_layer3_encoder_destroy(enc);

    size_t total_mp3 = enc_bytes + flush_bytes;
    printf("ok:   total MP3 output: %zu bytes\n", total_mp3);

    if (output_path) {
        FILE *stream = fopen(output_path, "wb");
        if (!stream) {
            printf("FAIL: could not open MP3 output path\n");
            return 1;
        }
        if (fwrite(mp3_buf, 1, total_mp3, stream) != total_mp3) {
            fclose(stream);
            printf("FAIL: could not write MP3 output\n");
            return 1;
        }
        fclose(stream);
        printf("ok:   wrote MP3 output: %s\n", argv[2]);
    }

    /* --- Decode --- */
    mpeg_layer3_decoder *dec = mpeg_layer3_decoder_create();
    if (!dec) { printf("FAIL: decoder_create returned NULL\n"); return 1; }
    printf("ok:   decoder_create\n");

    size_t pos = 0;
    int    decoded_frames = 0;
    double decoded_energy = 0.0;
    double decoded_peak = 0.0;
    while (pos < total_mp3) {
        size_t consumed = 0;
        int channels = 0, rate = 0;
        int n = mpeg_layer3_decoder_decode(
            dec, mp3_buf + pos, total_mp3 - pos,
            &consumed, pcm_out, &channels, &rate);

        if (n < 0) {
            /* sync lost / corrupt — advance one byte and retry */
            pos += consumed > 0 ? consumed : 1;
            continue;
        }
        if (n == 0 && consumed == 0) break;  /* need more data */

        if (n > 0) {
            ++decoded_frames;
            int output_values = n * channels;
            for (int i = 0; i < output_values; ++i) {
                double value = pcm_out[i];
                decoded_energy += value * value;
                if (fabs(value) > decoded_peak) decoded_peak = fabs(value);
            }
        }
        pos += consumed > 0 ? consumed : 1;
    }
    printf("ok:   decoder: %d frames decoded\n", decoded_frames);
    mpeg_layer3_decoder_destroy(dec);

    if (decoded_frames == 0 || decoded_energy <= 1.0e-12 || decoded_peak <= 1.0e-6) {
        printf("FAIL: decoder produced no measurable audio signal\n");
        return 1;
    }
    printf("ok:   decoded signal: energy=%.6f peak=%.6f\n",
           decoded_energy, decoded_peak);

    printf("\nRoundtrip produced a non-silent decoded signal.\n");
    return 0;
}
