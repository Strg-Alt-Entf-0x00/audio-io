#include <math.h>
#include <stdio.h>
#include <string.h>
#include "../../src/mp3/encoder/mpeg_layer3_encoder.h"

static int test_psychoacoustic_threshold_floor(void) {
    float pcm[1024];
    float prev_phase[1024] = {0};
    float prev_amp[1024] = {0};
    float xmin[39];
    double rms = 0.0;

    for (int i = 0; i < 1024; ++i) {
        pcm[i] = (float)sin(2.0 * M_PI * 440.0 * i / 16000.0) * 0.3f;
        rms += (double)pcm[i] * (double)pcm[i];
    }
    rms = sqrt(rms / 1024.0);

    mpeg_layer3_psychoacoustic_compute(
        pcm, 0, 16000, prev_phase, prev_amp, xmin);

    double min_xmin = 1e30;
    for (int i = 0; i < 39; ++i)
        if (xmin[i] < min_xmin) min_xmin = xmin[i];

    if (!(rms > 1e-6) || !(min_xmin > 1e-4)) {
        fprintf(stderr,
                "psychoacoustic model collapsed to an unusable threshold floor: rms=%g min_xmin=%g\n",
                rms, min_xmin);
        return 1;
    }
    return 0;
}

static int test_analysis_filter_matches_reference_contract(void) {
    float pcm[32];
    float expected_history[512] = {0};
    float actual_history[512] = {0};
    float expected[18 * 32] = {0};
    float actual[18 * 32] = {0};
    float window[512];
    const float *filter = mpeg_layer3_tables_get_analysis_filter();
    int ring = 0;

    for (int i = 0; i < 32; ++i)
        pcm[i] = (float)(0.35 * sin(2.0 * M_PI * (i + 1) / 32.0) + 0.15 * (i % 7));

    for (int step = 0; step < 18; ++step) {
        ring = (ring - 32) & 511;
        for (int i = 0; i < 32; ++i)
            expected_history[(ring + i) & 511] = pcm[31 - i];

        for (int i = 0; i < 64; ++i) {
            float sum = 0.0f;
            for (int j = 0; j < 8; ++j) {
                int idx = (ring + i + 64 * j) & 511;
                sum += expected_history[idx] * filter[i + 64 * j];
            }
            window[i] = sum;
        }
        for (int band = 0; band < 32; ++band) {
            float sum = 0.0f;
            for (int i = 0; i < 64; ++i) {
                float angle = (float)M_PI * (float)(2 * band + 1) * (float)(16 - i) / 64.0f;
                sum += window[i] * cosf(angle);
            }
            expected[step * 32 + band] = sum;
        }
    }

    mpeg_layer3_simd_table simd;
    int analysis_offset = 0;
    mpeg_layer3_simd_table_init(&simd, 0);
    mpeg_layer3_analysis_filter_step(pcm, 0, actual_history, &analysis_offset, actual, &simd, 32);

    double max_diff = 0.0;
    for (int i = 0; i < 18 * 32; ++i) {
        double diff = fabs((double)actual[i] - (double)expected[i]);
        if (diff > max_diff) max_diff = diff;
    }
    if (max_diff > 1e-4) {
        fprintf(stderr,
                "analysis filterbank mismatch against reference contract: max_diff=%0.8f\n",
                max_diff);
        return 1;
    }
    return 0;
}

static int test_analysis_filter_full_buffer_contract(void) {
    float pcm[4096];
    float expected_history[512] = {0};
    float actual_history[512] = {0};
    float expected[18 * 32] = {0};
    float actual[18 * 32] = {0};
    float window[64];
    const float *filter = mpeg_layer3_tables_get_analysis_filter();
    int ring = 0;

    for (int i = 0; i < 4096; ++i)
        pcm[i] = (float)(0.2 * sin(2.0 * M_PI * i / 97.0) +
                         0.1 * cos(2.0 * M_PI * i / 31.0));
    for (int step = 0; step < 18; ++step) {
        ring = (ring - 32) & 511;
        for (int i = 0; i < 32; ++i)
            expected_history[(ring + i) & 511] = pcm[31 + step * 32 - i];
        for (int phase = 0; phase < 64; ++phase) {
            float sum = 0.0f;
            for (int section = 0; section < 8; ++section)
                sum += expected_history[(ring + phase + section * 64) & 511] *
                    filter[phase + section * 64];
            window[phase] = sum;
        }
        for (int band = 0; band < 32; ++band) {
            double sum = 0.0;
            for (int phase = 0; phase < 64; ++phase)
                sum += window[phase] * cos(M_PI * (2.0 * band + 1.0) *
                    (16.0 - phase) / 64.0);
            expected[step * 32 + band] = (float)sum;
        }
    }

    mpeg_layer3_simd_table simd;
    int analysis_offset = 0;
    mpeg_layer3_simd_table_init(&simd, 0);
    mpeg_layer3_analysis_filter_step(
        pcm, 0, actual_history, &analysis_offset, actual, &simd, 4096);
    for (int i = 0; i < 18 * 32; ++i) {
        if (fabs((double)actual[i] - expected[i]) > 1.0e-4) {
            fprintf(stderr, "full-buffer analysis mismatch at %d: actual=%g expected=%g\n",
                    i, (double)actual[i], (double)expected[i]);
            return 1;
        }
    }
    return 0;
}

static int test_mdct_inverse_normalization_contract(void) {
    float input[36];
    float window[36];
    float spectrum[18];
    float output[36] = {0};
    double input_energy = 0.0;
    double output_energy = 0.0;

    for (int i = 0; i < 36; ++i)
        input[i] = (float)(0.2 * sin(2.0 * M_PI * (i + 1) / 36.0));
    mpeg_layer3_window_long(window);
    mpeg_layer3_mdct36_forward_scalar(input, window, spectrum);
    mpeg_layer3_scalar_imdct36(spectrum, output);
    for (int i = 0; i < 36; ++i) {
        input_energy += (double)input[i] * (double)input[i];
        output_energy += (double)output[i] * (double)output[i];
    }
    if (!(input_energy > 0.0) || output_energy > input_energy * 2.0) {
        fprintf(stderr,
            "MDCT/IMDCT normalization mismatch: input_energy=%g output_energy=%g\n",
            input_energy, output_energy);
        return 1;
    }
    return 0;
}

static int test_short_mdct_inverse_normalization_contract(void) {
    float input[12];
    float spectrum[6];
    float output[12];
    double input_energy = 0.0;
    double output_energy = 0.0;

    for (int i = 0; i < 12; ++i)
        input[i] = (float)(0.2 * sin(2.0 * M_PI * (i + 1) / 12.0));
    mpeg_layer3_mdct12_forward_scalar(input, spectrum);
    mpeg_layer3_scalar_imdct12(spectrum, output);
    for (int i = 0; i < 12; ++i) {
        input_energy += (double)input[i] * (double)input[i];
        output_energy += (double)output[i] * (double)output[i];
    }
    if (!(input_energy > 0.0) || output_energy > input_energy * 2.0) {
        fprintf(stderr,
            "short MDCT/IMDCT normalization mismatch: input_energy=%g output_energy=%g\n",
            input_energy, output_energy);
        return 1;
    }
    return 0;
}

int main(void) {
    mpeg_layer3_encoder encoder;
    float pcm[4096] = {0};
    float subband[18][32];
    float mdct[576];
    float overlap[32][18] = {{0}};
    float subband_energy = 0.0f;
    float mdct_energy = 0.0f;
    float band_energy[32] = {0};
    int peak_band = 0;
    int analysis_offset = 0;

    memset(&encoder, 0, sizeof(encoder));
    encoder.cfg.sample_rate = 16000;
    encoder.cfg.channels = 1;
    encoder.cfg.simd_override = 0;
    mpeg_layer3_simd_table_init(&encoder.simd, 0);
    for (int i = 0; i < 4096; ++i)
        pcm[i] = (float)sin(2.0 * M_PI * 440.0 * i / 16000.0);

    mpeg_layer3_analysis_filter_step(
        pcm, 0, encoder.analysis_buf[0], &analysis_offset,
        &subband[0][0], &encoder.simd, 4096);
    mpeg_layer3_mdct_forward_compute(
        subband, overlap, MPEG_LAYER3_BLOCK_LONG, mdct, &encoder.simd);

    for (int i = 0; i < 18 * 32; ++i)
        subband_energy += (&subband[0][0])[i] * (&subband[0][0])[i];
    for (int band = 0; band < 32; ++band) {
        for (int time = 0; time < 18; ++time)
            band_energy[band] += subband[time][band] * subband[time][band];
        if (band_energy[band] > band_energy[peak_band]) peak_band = band;
    }
    for (int i = 0; i < 576; ++i)
        mdct_energy += mdct[i] * mdct[i];

    printf("subband_energy=%g mdct_energy=%g peak_band=%d peak_hz=%g peak_ratio=%g\n",
        (double)subband_energy, (double)mdct_energy, peak_band,
        (double)((peak_band + 0.5) * 16000.0 / 64.0),
        (double)(band_energy[peak_band] / subband_energy));

    if (test_psychoacoustic_threshold_floor() != 0)
        return 1;
    if (test_analysis_filter_matches_reference_contract() != 0)
        return 1;
    if (test_analysis_filter_full_buffer_contract() != 0)
        return 1;
    if (test_mdct_inverse_normalization_contract() != 0)
        return 1;
    if (test_short_mdct_inverse_normalization_contract() != 0)
        return 1;
    return subband_energy > 1.0e-12f && mdct_energy > 1.0e-12f ? 0 : 1;
}
