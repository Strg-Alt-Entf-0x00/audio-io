#include <stdio.h>

#include "../../../src/mp3/common/mpeg_layer3_simd_dispatch.h"
#include "../../../src/mp3/common/mpeg_layer3_scalefactor_bands.h"
#include "../../../src/mp3/encoder/mpeg_layer3_mdct_forward.h"
#include "../../../src/mp3/include/mpeg_layer3.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void mpeg_layer3_decoder_set_simd_level_for_test(
    mpeg_layer3_decoder *decoder,
    int simd_level);

static int benchmark_requested(void);
static double median_seconds(double values[5]);

static int nearly_equal(const float *actual, const float *expected, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        float difference = actual[i] - expected[i];
        if (!isfinite(actual[i]) || fabsf(difference) > 1e-5f) {
            fprintf(stderr, "Mismatch at %zu: got %.9g, expected %.9g\n",
                    i, actual[i], expected[i]);
            return 0;
        }
    }
    return 1;
}

static int check_quantization_error_kernel(
    const mpeg_layer3_simd_table *table)
{
    const int max_quantized_value = 8206;
    const size_t counts[] = {1, 7, 8, 9, 16, 31, 576};
    const float scales[] = {0.25f, 0.625f, 1.25f, 2.0f};
    const float factors[] = {0.5f, 1.0f, 0.125f, 3.25f};
    float values[576];
    float values_pow_3_4[576];
    float pow_4_3_table[8207];

    for (int magnitude = 0; magnitude <= max_quantized_value; ++magnitude)
        pow_4_3_table[magnitude] = magnitude == 0 ? 0.0f :
            powf((float)magnitude, 4.0f / 3.0f);

    for (size_t i = 0; i < 576; ++i) {
        const int centered = (int)(i % 29) - 14;
        values[i] = (float)centered * 0.125f;
        if (i % 37 == 0)
            values[i] = 100000.0f;
        else if (i % 41 == 0)
            values[i] = -100000.0f;
        values_pow_3_4[i] = powf(fabsf(values[i]), 0.75f);
    }

    for (size_t test = 0; test < sizeof(counts) / sizeof(counts[0]); ++test) {
        const float expected = mpeg_layer3_scalar_quantization_error(
            values, values_pow_3_4, pow_4_3_table, counts[test],
            max_quantized_value, scales[test % 4], factors[test % 4]);
        const float actual = table->quantization_error(
            values, values_pow_3_4, pow_4_3_table, counts[test],
            max_quantized_value, scales[test % 4], factors[test % 4]);
        if (fabsf(actual - expected) > 1e-5f * (1.0f + fabsf(expected))) {
            fprintf(stderr,
                    "Quantization error kernel mismatch for count %zu: "
                    "got %.9g, expected %.9g\n",
                    counts[test], actual, expected);
            return 0;
        }
    }
    return 1;
}

static int check_extended_kernels(const mpeg_layer3_simd_table *table) {
    uint32_t rng = 0x13572468u;

    if (table->analysis_filter_18 != NULL) {
        float pcm[4096];
        for (size_t i = 0; i < 4096; ++i) {
            rng = rng * 1664525u + 1013904223u;
            pcm[i] = ((float)((rng >> 8) & 0xffffu) / 32768.0f - 1.0f) * 0.8f;
        }
        float hist_ref[512], hist_act[512];
        for (size_t i = 0; i < 512; ++i) {
            rng = rng * 1664525u + 1013904223u;
            float v = ((float)((rng >> 8) & 0xffffu) / 32768.0f - 1.0f) * 0.5f;
            hist_ref[i] = v;
            hist_act[i] = v;
        }
        int off_ref = 128, off_act = 128;
        float out_ref[18 * 32], out_act[18 * 32];
        mpeg_layer3_simd_table scalar_tbl;
        mpeg_layer3_simd_table_init(&scalar_tbl, MPEG_LAYER3_SIMD_SCALAR);
        mpeg_layer3_analysis_filter_step(
            pcm, 1152, hist_ref, &off_ref, out_ref, &scalar_tbl, 4096);
        table->analysis_filter_18(pcm, 1152, 4096, hist_act, &off_act, out_act);
        if (off_ref != off_act ||
            !nearly_equal(out_act, out_ref, 18 * 32) ||
            !nearly_equal(hist_act, hist_ref, 512)) {
            fprintf(stderr, "analysis_filter_18 mismatch\n");
            return 0;
        }
    }

    if (table->mdct36_forward_32 != NULL) {
        float subband[18][32];
        float ov_ref[32][18], ov_act[32][18];
        float out_ref[576], out_act[576];
        for (int t = 0; t < 18; ++t) {
            for (int b = 0; b < 32; ++b) {
                rng = rng * 1664525u + 1013904223u;
                subband[t][b] = ((float)((rng >> 8) & 0xffffu) / 32768.0f - 1.0f) * 0.9f;
                rng = rng * 1664525u + 1013904223u;
                float ov = ((float)((rng >> 8) & 0xffffu) / 32768.0f - 1.0f) * 0.9f;
                ov_ref[b][t] = ov;
                ov_act[b][t] = ov;
            }
        }
        const float *win = mpeg_layer3_window_get(WINDOW_LONG);
        for (int sb = 0; sb < 32; ++sb) {
            float in36[36];
            for (int i = 0; i < 18; ++i) in36[i] = ov_ref[sb][i];
            for (int i = 0; i < 18; ++i) {
                in36[18 + i] = subband[i][sb];
                ov_ref[sb][i] = subband[i][sb];
            }
            mpeg_layer3_mdct36_forward_scalar(in36, win, out_ref + sb * 18);
        }
        table->mdct36_forward_32((const float (*)[32])subband, ov_act, win, out_act);
        if (!nearly_equal(out_act, out_ref, 576) ||
            !nearly_equal(&ov_act[0][0], &ov_ref[0][0], 32 * 18)) {
            fprintf(stderr, "mdct36_forward_32 mismatch\n");
            return 0;
        }
    }

    if (table->quantize_flat_abs != NULL &&
        table->quantize_sf_long_abs != NULL &&
        table->band_sq_err != NULL) {
        float xr[576], xr34[576], pow43[8207], istep_lut[512];
        for (int m = 0; m <= 8206; ++m)
            pow43[m] = m == 0 ? 0.0f : powf((float)m, 4.0f / 3.0f);
        for (int k = 0; k < 512; ++k)
            istep_lut[k] = powf(2.0f, -0.1875f * (float)(k - 256));
        for (int i = 0; i < 576; ++i) {
            rng = rng * 1664525u + 1013904223u;
            xr[i] = (float)(rng & 0x3ffu) * 0.01f;
            xr34[i] = powf(xr[i], 0.75f);
        }
        int ix_ref[576], ix_act[576];
        const float istep = istep_lut[256 - 10];
        for (int i = 0; i < 544; ++i)
            ix_ref[i] = (int)(xr34[i] * istep + 0.4054f);
        table->quantize_flat_abs(xr34, 544, istep, ix_act);
        for (int i = 0; i < 544; ++i) {
            if (ix_ref[i] != ix_act[i]) {
                fprintf(stderr, "quantize_flat_abs mismatch at %d\n", i);
                return 0;
            }
        }

        int sf[22];
        for (int b = 0; b < 22; ++b) sf[b] = b % 5;
        int max_ref = 0;
        for (int sfb = 0; sfb < 22; ++sfb) {
            int s0 = mpeg_layer3_sfb_long[0][sfb];
            if (s0 >= 544) break;
            int s1 = mpeg_layer3_sfb_long[0][sfb + 1];
            if (s1 > 544) s1 = 544;
            int sv = (sfb < 21) ? (sf[sfb] + mpeg_layer3_pretab[sfb]) : 0;
            int idx = -10 - sv * 2 + 256;
            float is = istep_lut[idx < 0 ? 0 : (idx > 511 ? 511 : idx)];
            for (int i = s0; i < s1; ++i) {
                int q = (int)(xr34[i] * is + 0.4054f);
                if (q > max_ref) max_ref = q;
                ix_ref[i] = q;
            }
        }
        int max_act = table->quantize_sf_long_abs(
            xr34, mpeg_layer3_sfb_long[0], sf, mpeg_layer3_pretab,
            istep_lut, 544, -10, 2, 1, ix_act);
        if (max_act != max_ref) {
            fprintf(stderr, "quantize_sf_long_abs max mismatch: %d vs %d\n", max_act, max_ref);
            return 0;
        }
        for (int i = 0; i < 544; ++i) {
            if (ix_ref[i] != ix_act[i]) {
                fprintf(stderr, "quantize_sf_long_abs mismatch at %d\n", i);
                return 0;
            }
        }

        float err_ref = 0.0f;
        const float step = powf(2.0f, 0.25f * -10.0f);
        for (int i = 0; i < 57; ++i) {
            float d = xr[i] - step * pow43[ix_ref[i]];
            err_ref += d * d;
        }
        float err_act = table->band_sq_err(xr, ix_ref, pow43, 57, step);
        if (fabsf(err_act - err_ref) > 1e-4f * (1.0f + err_ref)) {
            fprintf(stderr, "band_sq_err mismatch: %g vs %g\n", err_act, err_ref);
            return 0;
        }
    }

    return 1;
}

static int check_kernel_table(mpeg_layer3_simd_level level) {
    mpeg_layer3_simd_table table;
    float filter_input[544];
    float filter_expected[32];
    float filter_actual[32];
    float synthesis_input[32];
    float synthesis_expected[32];
    float synthesis_actual[32];
    float synthesis_head_expected[64];
    float synthesis_head_actual[64];
    float long_input[18];
    float long_expected[36];
    float long_actual[36];
    float short_input[6];
    float short_expected[12];
    float short_actual[12];
    float power_input[11] = {
        -4.0f, -1.0f, -0.25f, -0.0f, 0.0f, 0.0625f,
        0.25f, 0.5f, 1.0f, 2.0f, 4.0f
    };
    float power_expected[11];
    float power_actual[11];

    for (size_t i = 0; i < 544; ++i)
        filter_input[i] = (float)((int)(i % 19) - 9) / 10.0f;
    for (size_t i = 0; i < 32; ++i)
        synthesis_input[i] = (float)((int)(i % 11) - 5) / 7.0f;
    for (size_t i = 0; i < 18; ++i)
        long_input[i] = (float)((int)(i % 7) - 3) / 5.0f;
    for (size_t i = 0; i < 6; ++i)
        short_input[i] = (float)((int)i - 2) / 3.0f;

    mpeg_layer3_scalar_analysis_filterbank(filter_input, filter_expected);
    mpeg_layer3_scalar_synthesis_filterbank(synthesis_input, synthesis_expected);
    mpeg_layer3_scalar_synthesis_head(
        synthesis_input, synthesis_head_expected);
    mpeg_layer3_scalar_imdct36(long_input, long_expected);
    mpeg_layer3_scalar_imdct12(short_input, short_expected);
    mpeg_layer3_scalar_pow34(power_input, power_expected, 11);
    mpeg_layer3_simd_table_init(&table, (int)level);
    if (!check_quantization_error_kernel(&table))
        return 0;
    if (!check_extended_kernels(&table))
        return 0;

    table.analysis_filterbank(filter_input, filter_actual);
    table.synthesis_filterbank(synthesis_input, synthesis_actual);
    table.synthesis_head(synthesis_input, synthesis_head_actual);
    if (!nearly_equal(filter_actual, filter_expected, 32) ||
        !nearly_equal(synthesis_actual, synthesis_expected, 32) ||
        !nearly_equal(synthesis_head_actual, synthesis_head_expected, 64)) {
        return 0;
    }

    uint32_t random_state = 0x6d703321u;
    for (int trial = 0; trial < 16; ++trial) {
        const float scale = (float)(trial + 1) * 0.25f;
        for (size_t i = 0; i < 544; ++i) {
            random_state = random_state * 1664525u + 1013904223u;
            filter_input[i] =
                ((float)((random_state >> 8) & 0xffffu) / 32768.0f - 1.0f) *
                scale;
        }
        for (size_t i = 0; i < 32; ++i) {
            random_state = random_state * 1664525u + 1013904223u;
            synthesis_input[i] =
                ((float)((random_state >> 8) & 0xffffu) / 32768.0f - 1.0f) *
                scale;
        }
        mpeg_layer3_scalar_analysis_filterbank(filter_input, filter_expected);
        table.analysis_filterbank(filter_input, filter_actual);
        mpeg_layer3_scalar_synthesis_head(
            synthesis_input, synthesis_head_expected);
        table.synthesis_head(synthesis_input, synthesis_head_actual);
        if (!nearly_equal(filter_actual, filter_expected, 32) ||
            !nearly_equal(synthesis_head_actual, synthesis_head_expected, 64))
            return 0;
    }

    table.imdct36(long_input, long_actual);
    table.imdct12(short_input, short_actual);
    table.pow34(power_input, power_actual, 11);
    return nearly_equal(long_actual, long_expected, 36) &&
           nearly_equal(short_actual, short_expected, 12) &&
           nearly_equal(power_actual, power_expected, 11);
}

static int decode_with_simd_level(
    const uint8_t *encoded,
    size_t encoded_size,
    int simd_level,
    float *decoded,
    size_t decoded_capacity,
    size_t *decoded_samples)
{
    mpeg_layer3_decoder *decoder = mpeg_layer3_decoder_create();
    if (!decoder)
        return 0;
    mpeg_layer3_decoder_set_simd_level_for_test(decoder, simd_level);

    size_t offset = 0;
    size_t sample_count = 0;
    while (offset < encoded_size) {
        float frame[2304];
        size_t consumed = 0;
        int channels = 0;
        int sample_rate = 0;
        const int frame_count = mpeg_layer3_decoder_decode(
            decoder, encoded + offset, encoded_size - offset,
            &consumed, frame, &channels, &sample_rate);
        if (frame_count <= 0 || consumed == 0 ||
            consumed > encoded_size - offset || channels <= 0 || channels > 2) {
            mpeg_layer3_decoder_destroy(decoder);
            return 0;
        }

        const size_t frame_samples = (size_t)frame_count * (size_t)channels;
        if (sample_count > decoded_capacity ||
            frame_samples > decoded_capacity - sample_count) {
            mpeg_layer3_decoder_destroy(decoder);
            return 0;
        }
        memcpy(decoded + sample_count, frame, frame_samples * sizeof(float));
        sample_count += frame_samples;
        offset += consumed;
    }

    mpeg_layer3_decoder_destroy(decoder);
    *decoded_samples = sample_count;
    return 1;
}

static int check_decoder_simd_output(void) {
    const size_t input_frames = 44100;
    const size_t encoded_capacity = 1024 * 1024;
    const size_t decoded_capacity = 44100 * 2 + 2304;
    float *input = (float *)malloc(input_frames * sizeof(float));
    uint8_t *encoded = (uint8_t *)malloc(encoded_capacity);
    float *scalar_output =
        (float *)malloc(decoded_capacity * sizeof(float));
    float *simd_output =
        (float *)malloc(decoded_capacity * sizeof(float));
    if (!input || !encoded || !scalar_output || !simd_output) {
        free(input);
        free(encoded);
        free(scalar_output);
        free(simd_output);
        return 0;
    }

    for (size_t i = 0; i < input_frames; ++i) {
        const double time = (double)i / 44100.0;
        input[i] = (float)(
            0.35 * sin(2.0 * 3.141592653589793 * 440.0 * time) +
            0.12 * sin(2.0 * 3.141592653589793 * 997.0 * time));
    }

    mpeg_layer3_encoder_config config = {0};
    config.sample_rate = 44100;
    config.channels = 1;
    config.rate_mode = MPEG_LAYER3_RATE_MODE_CBR;
    config.bitrate_kbps = 128;
    config.vbr_quality = 5;
    config.channel_mode_hint = MPEG_LAYER3_CHANNEL_MONO;
    config.pcm_format = MPEG_LAYER3_PCM_FORMAT_FLOAT32;
    config.simd_override = MPEG_LAYER3_SIMD_SCALAR;

    mpeg_layer3_encoder *encoder = mpeg_layer3_encoder_create(&config);
    size_t encoded_size = encoder
        ? mpeg_layer3_encoder_encode(
              encoder, input, input_frames, encoded, encoded_capacity)
        : (size_t)-1;
    if (encoded_size != (size_t)-1 &&
        encoded_size < encoded_capacity) {
        const size_t flushed = mpeg_layer3_encoder_flush(
            encoder, encoded + encoded_size, encoded_capacity - encoded_size);
        if (flushed == (size_t)-1)
            encoded_size = (size_t)-1;
        else
            encoded_size += flushed;
    } else {
        encoded_size = (size_t)-1;
    }
    if (encoder)
        mpeg_layer3_encoder_destroy(encoder);

    size_t scalar_samples = 0;
    size_t simd_samples = 0;
    int valid = encoded_size != (size_t)-1 &&
        decode_with_simd_level(
            encoded, encoded_size, MPEG_LAYER3_SIMD_SCALAR,
            scalar_output, decoded_capacity, &scalar_samples) &&
        decode_with_simd_level(
            encoded, encoded_size, -1,
            simd_output, decoded_capacity, &simd_samples) &&
        scalar_samples > 0 && scalar_samples == simd_samples &&
        nearly_equal(simd_output, scalar_output, scalar_samples);
    if (valid && benchmark_requested()) {
        double scalar_times[5];
        double simd_times[5];
        volatile float checksum = 0.0f;
        for (int sample = 0; sample < 5; ++sample) {
            const int scalar_first = (sample & 1) == 0;
            for (int pass = 0; pass < 2; ++pass) {
                const int use_scalar = pass == 0
                    ? scalar_first : !scalar_first;
                float *output = use_scalar ? scalar_output : simd_output;
                size_t output_samples = 0;
                const clock_t start = clock();
                const int decoded_ok = decode_with_simd_level(
                    encoded, encoded_size, use_scalar
                        ? MPEG_LAYER3_SIMD_SCALAR : -1,
                    output, decoded_capacity, &output_samples);
                const double seconds =
                    (double)(clock() - start) / CLOCKS_PER_SEC;
                if (!decoded_ok || output_samples != scalar_samples ||
                    !nearly_equal(output, scalar_output, scalar_samples)) {
                    valid = 0;
                    break;
                }
                checksum += output[output_samples / 2];
                if (use_scalar)
                    scalar_times[sample] = seconds;
                else
                    simd_times[sample] = seconds;
            }
            if (!valid)
                break;
        }
        if (valid) {
            const double scalar_seconds = median_seconds(scalar_times);
            const double simd_seconds = median_seconds(simd_times);
            mpeg_layer3_simd_table selected;
            mpeg_layer3_simd_table_init(&selected, -1);
            printf("MP3 decoder benchmark (1s mono 44.1 kHz): "
                   "scalar=%.6fs auto(level=%d)=%.6fs speedup=%.3fx "
                   "samples=%zu checksum=%.6g\n",
                   scalar_seconds, (int)selected.level, simd_seconds,
                   simd_seconds > 0.0
                       ? scalar_seconds / simd_seconds : 0.0,
                   scalar_samples, (double)checksum);
        }
    }
    if (!valid)
        fputs("Scalar and automatic MP3 decoder outputs differ.\n", stderr);

    free(input);
    free(encoded);
    free(scalar_output);
    free(simd_output);
    return valid;
}

static double benchmark_analysis_kernel(
    mpeg_layer3_filterbank_fn kernel,
    float input[544],
    float output[32],
    int iterations,
    volatile float *sink)
{
    const clock_t start = clock();
    for (int i = 0; i < iterations; ++i) {
        input[i % 544] += 0.000001f;
        kernel(input, output);
        *sink += output[i % 32];
    }
    return (double)(clock() - start) / CLOCKS_PER_SEC;
}

static double benchmark_synthesis_head_kernel(
    mpeg_layer3_synthesis_head_fn kernel,
    const float input[32],
    float output[64],
    int iterations,
    volatile float *sink)
{
    const clock_t start = clock();
    for (int i = 0; i < iterations; ++i) {
        kernel(input, output);
        *sink += output[i % 64];
    }
    return (double)(clock() - start) / CLOCKS_PER_SEC;
}

static double benchmark_encoder_pass(
    int simd_override,
    size_t *bytes_written)
{
    const size_t sample_count = 44100 * 2;
    const size_t output_capacity = 1024 * 1024;
    float *pcm = (float *)malloc(sample_count * 2 * sizeof(float));
    uint8_t *output = (uint8_t *)malloc(output_capacity);
    if (!pcm || !output) {
        free(pcm);
        free(output);
        return -1.0;
    }

    for (size_t sample = 0; sample < sample_count; ++sample) {
        const double phase = (double)sample / 44100.0;
        const float left = (float)(
            0.28 * sin(2.0 * 3.141592653589793 * 440.0 * phase) +
            0.12 * sin(2.0 * 3.141592653589793 * 173.0 * phase));
        const float right = (float)(
            0.24 * sin(2.0 * 3.141592653589793 * 523.25 * phase) +
            0.10 * sin(2.0 * 3.141592653589793 * 197.0 * phase));
        pcm[sample * 2] = left;
        pcm[sample * 2 + 1] = right;
    }

    mpeg_layer3_encoder_config config = {0};
    config.sample_rate = 44100;
    config.channels = 2;
    config.rate_mode = MPEG_LAYER3_RATE_MODE_CBR;
    config.bitrate_kbps = 128;
    config.vbr_quality = 5;
    config.channel_mode_hint = MPEG_LAYER3_CHANNEL_STEREO;
    config.pcm_format = MPEG_LAYER3_PCM_FORMAT_FLOAT32;
    config.simd_override = simd_override;
    mpeg_layer3_encoder *encoder = mpeg_layer3_encoder_create(&config);
    if (!encoder) {
        free(pcm);
        free(output);
        return -1.0;
    }

    const clock_t start = clock();
    size_t written = mpeg_layer3_encoder_encode(
        encoder, pcm, sample_count, output, output_capacity);
    if (written != (size_t)-1 &&
        written < output_capacity) {
        size_t flushed = mpeg_layer3_encoder_flush(
            encoder, output + written, output_capacity - written);
        if (flushed == (size_t)-1)
            written = (size_t)-1;
        else
            written += flushed;
    } else {
        written = (size_t)-1;
    }
    const double seconds = (double)(clock() - start) / CLOCKS_PER_SEC;

    mpeg_layer3_encoder_destroy(encoder);
    free(pcm);
    free(output);
    if (written == (size_t)-1)
        return -1.0;
    *bytes_written = written;
    return seconds;
}

static int benchmark_requested(void) {
    int enabled = 0;
#if defined(_MSC_VER)
    char *value = NULL;
    size_t value_length = 0;
    if (_dupenv_s(&value, &value_length, "AUDIO_IO_BENCHMARK_MP3_SIMD") == 0) {
        enabled = value && value[0] != '\0';
        free(value);
    }
#else
    const char *value = getenv("AUDIO_IO_BENCHMARK_MP3_SIMD");
    enabled = value && value[0] != '\0';
#endif
    return enabled;
}

static double median_seconds3(double values[3]) {
    for (int i = 1; i < 3; ++i) {
        double value = values[i];
        int position = i;
        while (position > 0 && values[position - 1] > value) {
            values[position] = values[position - 1];
            --position;
        }
        values[position] = value;
    }
    return values[1];
}

static mpeg_layer3_simd_level selected_build_simd_level(void) {
    mpeg_layer3_simd_table table;
    mpeg_layer3_simd_table_init(&table, -1);
    return table.level;
}

static void benchmark_analysis_pair(
    const char *name,
    const mpeg_layer3_simd_table *table)
{
    float input[544];
    float output[32];
    for (int i = 0; i < 544; ++i)
        input[i] = (float)((i % 23) - 11) / 13.0f;
    volatile float sink = 0.0f;
    double scalar_times[5];
    double simd_times[5];
    for (int sample = 0; sample < 5; ++sample) {
        if ((sample & 1) == 0) {
            scalar_times[sample] = benchmark_analysis_kernel(
                mpeg_layer3_scalar_analysis_filterbank,
                input, output, 100000, &sink);
            simd_times[sample] = benchmark_analysis_kernel(
                table->analysis_filterbank,
                input, output, 100000, &sink);
        } else {
            simd_times[sample] = benchmark_analysis_kernel(
                table->analysis_filterbank,
                input, output, 100000, &sink);
            scalar_times[sample] = benchmark_analysis_kernel(
                mpeg_layer3_scalar_analysis_filterbank,
                input, output, 100000, &sink);
        }
    }

    const double scalar_seconds = median_seconds(scalar_times);
    const double simd_seconds = median_seconds(simd_times);
    const double speedup = simd_seconds > 0.0
        ? scalar_seconds / simd_seconds : 0.0;
    printf("MP3 analysis %s benchmark (100k iterations): "
           "scalar=%.6fs SIMD=%.6fs speedup=%.3fx checksum=%.6g\n",
           name, scalar_seconds, simd_seconds, speedup, (double)sink);
}

static int benchmark_encoder_if_requested(void) {
    if (!benchmark_requested())
        return 1;

    const mpeg_layer3_simd_level detected = mpeg_layer3_detect_simd();
    const int has_sse2 = (detected == MPEG_LAYER3_SIMD_SSE2 ||
                          detected == MPEG_LAYER3_SIMD_AVX2_FMA) &&
                         MPEG_LAYER3_HAS_SSE2;
    const int has_neon = (detected == MPEG_LAYER3_SIMD_NEON) &&
                         MPEG_LAYER3_HAS_NEON;
    const int mode_count = has_sse2 ? 3 : 2;
    const int modes[3] = {0, 1, -1};
    size_t output_bytes[3] = {0, 0, 0};
    double times[3][3] = {{0}};
    for (int sample = 0; sample < 3; ++sample) {
        int order[3];
        if (mode_count == 3) {
            static const int orders[3][3] = {
                {0, 1, 2}, {2, 1, 0}, {1, 0, 2}
            };
            for (int position = 0; position < mode_count; ++position)
                order[position] = orders[sample][position];
        } else {
            order[0] = (sample & 1) == 0 ? 0 : 1;
            order[1] = (sample & 1) == 0 ? 1 : 0;
        }
        for (int position = 0; position < mode_count; ++position) {
            const int mode_index = order[position];
            const int simd_override = mode_count == 2 && mode_index == 1
                ? -1 : modes[mode_index];
            times[mode_index][sample] = benchmark_encoder_pass(
                simd_override, &output_bytes[mode_index]);
            if (times[mode_index][sample] < 0.0) {
                fputs("MP3 end-to-end benchmark failed to encode.\n", stderr);
                return 0;
            }
        }
    }

    double medians[3] = {0.0, 0.0, 0.0};
    for (int mode = 0; mode < mode_count; ++mode)
        medians[mode] = median_seconds3(times[mode]);
    printf("MP3 encoder benchmark (2s stereo 44.1 kHz CBR 128): "
           "scalar=%.3fs",
           medians[0]);
    if (has_sse2) {
        printf(" SSE2=%.3fs (%.3fx)", medians[1],
               medians[0] / medians[1]);
        printf(" auto(level=%d)=%.3fs (%.3fx)",
               (int)selected_build_simd_level(), medians[2],
               medians[0] / medians[2]);
    } else if (has_neon) {
        printf(" NEON=%.3fs (%.3fx)", medians[1],
               medians[0] / medians[1]);
    } else {
        printf(" auto(level=%d)=%.3fs (%.3fx)",
               (int)selected_build_simd_level(), medians[1],
               medians[0] / medians[1]);
    }
    if (has_sse2) {
        printf(" bytes=%zu/%zu/%zu\n",
               output_bytes[0], output_bytes[1], output_bytes[2]);
    } else {
        printf(" bytes=%zu/%zu\n", output_bytes[0], output_bytes[1]);
    }
    return 1;
}

static void benchmark_synthesis_head_pair(
    const char *name,
    const mpeg_layer3_simd_table *table)
{
    float input[32];
    float output[64];
    for (int i = 0; i < 32; ++i)
        input[i] = (float)((i % 17) - 8) / 11.0f;
    volatile float sink = 0.0f;
    double scalar_times[5];
    double simd_times[5];
    for (int sample = 0; sample < 5; ++sample) {
        if ((sample & 1) == 0) {
            scalar_times[sample] = benchmark_synthesis_head_kernel(
                mpeg_layer3_scalar_synthesis_head,
                input, output, 50000, &sink);
            simd_times[sample] = benchmark_synthesis_head_kernel(
                table->synthesis_head,
                input, output, 50000, &sink);
        } else {
            simd_times[sample] = benchmark_synthesis_head_kernel(
                table->synthesis_head,
                input, output, 50000, &sink);
            scalar_times[sample] = benchmark_synthesis_head_kernel(
                mpeg_layer3_scalar_synthesis_head,
                input, output, 50000, &sink);
        }
    }

    const double scalar_seconds = median_seconds(scalar_times);
    const double simd_seconds = median_seconds(simd_times);
    const double speedup = simd_seconds > 0.0
        ? scalar_seconds / simd_seconds : 0.0;
    printf("MP3 synthesis head %s benchmark (50k iterations): "
           "scalar=%.6fs SIMD=%.6fs speedup=%.3fx checksum=%.6g\n",
           name, scalar_seconds, simd_seconds, speedup, (double)sink);
}

static int benchmark_analysis_if_requested(
    const mpeg_layer3_simd_table *table)
{
    if (!benchmark_requested())
        return 1;

    const mpeg_layer3_simd_level detected = mpeg_layer3_detect_simd();
    if ((detected == MPEG_LAYER3_SIMD_SSE2 ||
         detected == MPEG_LAYER3_SIMD_AVX2_FMA) &&
        MPEG_LAYER3_HAS_SSE2) {
        mpeg_layer3_simd_table sse2_table;
        mpeg_layer3_simd_table_init(&sse2_table, MPEG_LAYER3_SIMD_SSE2);
        benchmark_analysis_pair("SSE2", &sse2_table);
    }
    if (table->level == MPEG_LAYER3_SIMD_AVX2_FMA)
        benchmark_analysis_pair("AVX2+FMA", table);
    if (table->level == MPEG_LAYER3_SIMD_NEON)
        benchmark_analysis_pair("NEON", table);
    if ((detected == MPEG_LAYER3_SIMD_SSE2 ||
         detected == MPEG_LAYER3_SIMD_AVX2_FMA) &&
        MPEG_LAYER3_HAS_SSE2) {
        mpeg_layer3_simd_table sse2_table;
        mpeg_layer3_simd_table_init(&sse2_table, MPEG_LAYER3_SIMD_SSE2);
        benchmark_synthesis_head_pair("SSE2", &sse2_table);
    }
    if (table->level == MPEG_LAYER3_SIMD_AVX2_FMA)
        benchmark_synthesis_head_pair("AVX2+FMA", table);
    if (table->level == MPEG_LAYER3_SIMD_NEON)
        benchmark_synthesis_head_pair("NEON", table);
    return 1;
}

static double median_seconds(double values[5]) {
    for (int i = 1; i < 5; ++i) {
        double value = values[i];
        int position = i;
        while (position > 0 && values[position - 1] > value) {
            values[position] = values[position - 1];
            --position;
        }
        values[position] = value;
    }
    return values[2];
}

int main(void) {
    mpeg_layer3_simd_level detected = mpeg_layer3_detect_simd();
    mpeg_layer3_simd_table selected_table;
    mpeg_layer3_simd_table_init(&selected_table, -1);

    if (!check_kernel_table(MPEG_LAYER3_SIMD_SCALAR)) {
        fputs("Scalar SIMD table regression.\n", stderr);
        return 1;
    }
    if ((detected == MPEG_LAYER3_SIMD_SSE2 ||
         detected == MPEG_LAYER3_SIMD_AVX2_FMA) &&
        !check_kernel_table(MPEG_LAYER3_SIMD_SSE2)) {
        fputs("SSE2 SIMD table differs from scalar reference.\n", stderr);
        return 1;
    }
    mpeg_layer3_simd_table avx2_table;
    mpeg_layer3_simd_table_init(&avx2_table, MPEG_LAYER3_SIMD_AVX2_FMA);
    if (detected == MPEG_LAYER3_SIMD_AVX2_FMA &&
        avx2_table.level == MPEG_LAYER3_SIMD_AVX2_FMA &&
        !check_kernel_table(MPEG_LAYER3_SIMD_AVX2_FMA)) {
        fputs("AVX2+FMA SIMD table differs from scalar reference.\n", stderr);
        return 1;
    }
    mpeg_layer3_simd_table neon_table;
    mpeg_layer3_simd_table_init(&neon_table, MPEG_LAYER3_SIMD_NEON);
    if (detected == MPEG_LAYER3_SIMD_NEON &&
        neon_table.level == MPEG_LAYER3_SIMD_NEON &&
        !check_kernel_table(MPEG_LAYER3_SIMD_NEON)) {
        fputs("NEON SIMD table differs from scalar reference.\n", stderr);
        return 1;
    }
    if (!check_decoder_simd_output())
        return 1;

    printf("Scalar and hardware SIMD level %d passed; selected build level %d.\n",
           (int)detected, (int)selected_table.level);
    if (!benchmark_analysis_if_requested(&selected_table) ||
        !benchmark_encoder_if_requested())
        return 1;
    return 0;
}
