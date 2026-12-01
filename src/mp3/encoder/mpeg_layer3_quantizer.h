// ============================================================
// Datei:    mpeg_layer3_quantizer.h
// Zweck:    MP3-Quantisierung und Rate-Control.
//
//   Der Hauptpfad quantisiert Long-Bloecke mit bandweiser xmin-Toleranz;
//   Short-Bloecke waehlen Scalefaktoren nach quadratischem Fehler ohne xmin.
//   Die separate Noise-Shaping-Hilfsfunktion unten hat derzeit keinen
//   Aufrufer und deckt Short-/Mixed-Bloecke nicht ab.
// Davor:    mpeg_layer3_mdct_forward.h
// Danach:   mpeg_layer3_huffman_encoder.h
// ============================================================

#ifndef MPEG_LAYER3_QUANTIZER_H
#define MPEG_LAYER3_QUANTIZER_H

#define MPEG_LAYER3_MAX_QUANTIZED_VALUE 8206

#include <math.h>
#include <float.h>
#include <stdio.h>
#include <string.h>
#include "../common/mpeg_layer3_scalefactor_bands.h"
#include "mpeg_layer3_polyphase_analysis_filter.h"
#include "mpeg_layer3_huffman_encoder.h"
#include "../include/mpeg_layer3.h"
#include "../common/mpeg_layer3_frame_header_format.h"

/* ------------------------------------------------------------------ */
/* Quantization result for one frame                                 */
/* ------------------------------------------------------------------ */

typedef struct {
    int global_gain[2][2];      /* [gr][ch]        */
    int scalefac_compress[2][2];
    int part2_3_length[2][2];   /* bits used        */
    int big_values[2][2];
    int table_select[2][2][3];
    int region0_count[2][2];
    int region1_count[2][2];
    int scalefac_scale[2][2];
    int preflag[2][2];
    int count1table_select[2][2];
    int window_switching[2][2];
    int block_type[2][2];
    int mixed_block[2][2];
    int subblock_gain[2][2][3];
} mpeg_layer3_frame_quant_result;

static const uint8_t mpeg_layer3_mpeg2_scf_mod_encoder[24] = {
    5,5,4,4,5,5,4,1,4,3,1,1,5,6,6,1,4,4,4,1,4,3,1,1
};

static const uint8_t mpeg_layer3_mpeg2_scf_partition_long[28] = {
    6,5,5,5,6,5,5,5,6,5,7,3,11,10,0,0,7,7,7,0,6,6,6,3,8,8,5,0
};

static const uint8_t mpeg_layer3_mpeg2_scf_partitions_encoder[3][28] = {
    { 6,5,5,5,6,5,5,5,6,5,7,3,11,10,0,0,7,7,7,0,6,6,6,3,8,8,5,0 },
    { 9,9,9,9,9,9,12,6,18,18,0,0,12,12,12,0,12,9,9,6,15,12,9,0,0,0,0,0 },
    { 6,9,9,9,6,9,12,6,15,18,0,0,6,15,12,0,6,12,9,6,6,18,9,0,0,0,0,0 }
};

static const int mpeg_layer3_slen_mpeg1_encoder[16][2] = {
    {0,0},{0,1},{0,2},{0,3},{3,0},{1,1},{1,2},{1,3},
    {2,1},{2,2},{2,3},{3,1},{3,2},{3,3},{4,2},{4,3}
};

static inline int mpeg_layer3_mpeg2_scalefac_layout(
    int compress, int slen[4], int *offset)
{
    int scalar = compress;
    *offset = 0;
    while (scalar >= 0 && *offset <= 20) {
        int product = 1;
        for (int i = 3; i >= 0; --i) {
            int modulus = mpeg_layer3_mpeg2_scf_mod_encoder[*offset + i];
            slen[i] = (scalar / product) % modulus;
            product *= modulus;
        }
        scalar -= product;
        *offset += 4;
    }
    return scalar < 0;
}

static inline int mpeg_layer3_mpeg2_choose_scalefac_compress(
    const int *scalefac)
{
    int best = 0;
    int best_bits = 1 << 30;
    for (int compress = 0; compress < 512; ++compress) {
        int slen[4] = {0, 0, 0, 0};
        int offset = 0;
        if (!mpeg_layer3_mpeg2_scalefac_layout(compress, slen, &offset))
            continue;
        int band = 0;
        int bits = 0;
        for (int group = 0; group < 4 && band < 21; ++group) {
            int count = mpeg_layer3_mpeg2_scf_partitions_encoder[0][offset + group];
            if (count > 21 - band) count = 21 - band;
            int limit = slen[group] == 0 ? 0 : (1 << slen[group]) - 1;
            for (int i = 0; i < count; ++i) {
                if (scalefac[band++] > limit) {
                    bits = 1 << 30;
                    break;
                }
                bits += slen[group];
            }
            if (bits == (1 << 30)) break;
        }
        if (band == 21 && bits < best_bits) {
            best = compress;
            best_bits = bits;
        }
    }
    return best;
}

static inline int mpeg_layer3_mpeg2_scalefac_compress_fits(
    const int *scalefac,
    int         compress)
{
    int slen[4] = {0, 0, 0, 0};
    int offset = 0;
    if (!mpeg_layer3_mpeg2_scalefac_layout(compress, slen, &offset))
        return 0;

    int band = 0;
    for (int group = 0; group < 4 && band < 21; ++group) {
        int count = mpeg_layer3_mpeg2_scf_partitions_encoder[0][offset + group];
        if (count > 21 - band) count = 21 - band;
        int limit = slen[group] == 0 ? 0 : (1 << slen[group]) - 1;
        for (int i = 0; i < count; ++i) {
            if (scalefac[band++] > limit)
                return 0;
        }
    }
    return band == 21;
}

static inline int mpeg_layer3_mpeg2_choose_short_scalefac_compress(
    const int *scalefac)
{
    int best = 0;
    int best_bits = 1 << 30;
    for (int compress = 0; compress < 512; ++compress) {
        int slen[4] = {0, 0, 0, 0};
        int offset = 0;
        if (!mpeg_layer3_mpeg2_scalefac_layout(compress, slen, &offset))
            continue;
        int index = 21;
        int bits = 0;
        int valid = 1;
        for (int group = 0; group < 4; ++group) {
            int count = mpeg_layer3_mpeg2_scf_partitions_encoder[2][offset + group];
            int limit = slen[group] == 0 ? 0 : (1 << slen[group]) - 1;
            for (int i = 0; i < count; ++i) {
                if (scalefac[index++] > limit) {
                    valid = 0;
                    break;
                }
                bits += slen[group];
            }
            if (!valid) break;
        }
        if (valid && bits < best_bits) {
            best = compress;
            best_bits = bits;
        }
    }
    return best;
}

static inline int mpeg_layer3_mpeg2_short_scalefac_compress_fits(
    const int *scalefac,
    int         compress)
{
    int slen[4] = {0, 0, 0, 0};
    int offset = 0;
    if (!mpeg_layer3_mpeg2_scalefac_layout(compress, slen, &offset))
        return 0;

    int index = 21;
    for (int group = 0; group < 4; ++group) {
        int count = mpeg_layer3_mpeg2_scf_partitions_encoder[2][offset + group];
        int limit = slen[group] == 0 ? 0 : (1 << slen[group]) - 1;
        for (int i = 0; i < count; ++i) {
            if (scalefac[index++] > limit)
                return 0;
        }
    }
    return index == 54;
}

static inline int mpeg_layer3_mpeg2_scalefac_bits(
    int compress)
{
    int slen[4] = {0, 0, 0, 0};
    int offset = 0;
    if (!mpeg_layer3_mpeg2_scalefac_layout(compress, slen, &offset))
        return 0;
    int band = 0;
    int bits = 0;
    for (int group = 0; group < 4 && band < 21; ++group) {
        int count = mpeg_layer3_mpeg2_scf_partitions_encoder[0][offset + group];
        if (count > 21 - band) count = 21 - band;
        bits += count * slen[group];
        band += count;
    }
    return bits;
}

static inline int mpeg_layer3_mpeg2_short_scalefac_bits(
    int compress)
{
    int slen[4] = {0, 0, 0, 0};
    int offset = 0;
    if (!mpeg_layer3_mpeg2_scalefac_layout(compress, slen, &offset))
        return 0;
    int bits = 0;
    for (int group = 0; group < 4; ++group)
        bits += mpeg_layer3_mpeg2_scf_partitions_encoder[2][offset + group] *
                slen[group];
    return bits;
}

static inline int mpeg_layer3_mpeg1_choose_scalefac_compress(
    const int *scalefac)
{
    int best = 0;
    int best_bits = 1 << 30;
    for (int compress = 0; compress < 16; ++compress) {
        int slen1 = mpeg_layer3_slen_mpeg1_encoder[compress][0];
        int slen2 = mpeg_layer3_slen_mpeg1_encoder[compress][1];
        int ok = 1;
        int bits = 0;
        for (int sfb = 0; sfb < 21; ++sfb) {
            int bits_here = (sfb < 11) ? slen1 : slen2;
            int limit = bits_here > 0 ? ((1 << bits_here) - 1) : 0;
            if (scalefac[sfb] > limit) {
                ok = 0;
                break;
            }
            bits += bits_here;
        }
        if (ok && bits < best_bits) {
            best = compress;
            best_bits = bits;
        }
    }
    return best;
}

static inline int mpeg_layer3_mpeg1_scalefac_compress_fits(
    const int *scalefac,
    int compress)
{
    int slen1 = mpeg_layer3_slen_mpeg1_encoder[compress][0];
    int slen2 = mpeg_layer3_slen_mpeg1_encoder[compress][1];
    for (int sfb = 0; sfb < 21; ++sfb) {
        int slen = (sfb < 11) ? slen1 : slen2;
        int limit = slen > 0 ? (1 << slen) - 1 : 0;
        if (scalefac[sfb] < 0 || scalefac[sfb] > limit)
            return 0;
    }
    return 1;
}

static inline int mpeg_layer3_mpeg1_scalefac_payload_bits(int compress)
{
    return 11 * mpeg_layer3_slen_mpeg1_encoder[compress][0] +
           10 * mpeg_layer3_slen_mpeg1_encoder[compress][1];
}

static inline int mpeg_layer3_mpeg1_choose_short_scalefac_compress(
    const int *scalefac,
    int mixed_block)
{
    int best = 0;
    int best_bits = 1 << 30;
    int long_bands = mixed_block ? 8 : 0;
    for (int compress = 0; compress < 16; ++compress) {
        int slen1 = mpeg_layer3_slen_mpeg1_encoder[compress][0];
        int slen2 = mpeg_layer3_slen_mpeg1_encoder[compress][1];
        int valid = 1;
        int bits = 0;
        for (int sfb = 0; sfb < long_bands; ++sfb) {
            int width = sfb < 11 ? slen1 : slen2;
            int limit = width > 0 ? (1 << width) - 1 : 0;
            if (scalefac[sfb] < 0 || scalefac[sfb] > limit) {
                valid = 0;
                break;
            }
            bits += width;
        }
        for (int sfb = long_bands; valid && sfb < 12; ++sfb) {
            int width = sfb < 6 ? slen1 : slen2;
            int limit = width > 0 ? (1 << width) - 1 : 0;
            for (int win = 0; win < 3; ++win) {
                int value = scalefac[21 + sfb * 3 + win];
                if (value < 0 || value > limit) {
                    valid = 0;
                    break;
                }
                bits += width;
            }
        }
        if (valid && bits < best_bits) {
            best = compress;
            best_bits = bits;
        }
    }
    return best;
}

static inline int mpeg_layer3_mpeg1_short_scalefac_compress_fits(
    const int *scalefac,
    int compress,
    int mixed_block)
{
    int slen1 = mpeg_layer3_slen_mpeg1_encoder[compress][0];
    int slen2 = mpeg_layer3_slen_mpeg1_encoder[compress][1];
    int long_bands = mixed_block ? 8 : 0;
    for (int sfb = 0; sfb < long_bands; ++sfb) {
        int width = sfb < 11 ? slen1 : slen2;
        int limit = width > 0 ? (1 << width) - 1 : 0;
        if (scalefac[sfb] < 0 || scalefac[sfb] > limit)
            return 0;
    }
    for (int sfb = long_bands; sfb < 12; ++sfb) {
        int width = sfb < 6 ? slen1 : slen2;
        int limit = width > 0 ? (1 << width) - 1 : 0;
        for (int win = 0; win < 3; ++win) {
            int value = scalefac[21 + sfb * 3 + win];
            if (value < 0 || value > limit)
                return 0;
        }
    }
    return 1;
}

static inline int mpeg_layer3_mpeg1_short_scalefac_payload_bits(
    int compress,
    int mixed_block)
{
    int slen1 = mpeg_layer3_slen_mpeg1_encoder[compress][0];
    int slen2 = mpeg_layer3_slen_mpeg1_encoder[compress][1];
    int long_bands = mixed_block ? 8 : 0;
    int bits = long_bands * slen1;
    for (int sfb = long_bands; sfb < 12; ++sfb)
        bits += 3 * (sfb < 6 ? slen1 : slen2);
    return bits;
}

static inline int mpeg_layer3_mpeg1_gain_without_uniform_scalefac(
    int global_gain,
    int scalefac)
{
    int adjusted_gain = global_gain - 2 * scalefac;
    return adjusted_gain < 0 ? 0 : adjusted_gain;
}

static inline int mpeg_layer3_mpeg1_scalefac_payload_bits_for_frame(
    const int *scalefac)
{
    int compress = mpeg_layer3_mpeg1_choose_scalefac_compress(scalefac);
    if (mpeg_layer3_mpeg1_scalefac_compress_fits(scalefac, compress))
        return mpeg_layer3_mpeg1_scalefac_payload_bits(compress);

    int uniform = 1;
    for (int sfb = 1; sfb < 21; ++sfb) {
        if (scalefac[sfb] != scalefac[0]) {
            uniform = 0;
            break;
        }
    }
    if (uniform)
        return 0;

    int adjusted[57];
    memcpy(adjusted, scalefac, sizeof(adjusted));
    for (int sfb = 0; sfb < 21; ++sfb) {
        adjusted[sfb] = (adjusted[sfb] + 1) / 2;
        if (adjusted[sfb] > 7) adjusted[sfb] = 7;
    }
    compress = mpeg_layer3_mpeg1_choose_scalefac_compress(adjusted);
    return mpeg_layer3_mpeg1_scalefac_compress_fits(adjusted, compress)
        ? mpeg_layer3_mpeg1_scalefac_payload_bits(compress)
        : 74;
}

/* ------------------------------------------------------------------ */
/* Forward-declare Huffman bit-count estimator (from huffman_encoder) */
/* ------------------------------------------------------------------ */

/* Declared here as a forward reference; defined in huffman_encoder.h */
static inline int mpeg_layer3_huffman_count_bits(
    const int *ix, int n, int *out_big_values,
    int table_select[3], int *region0, int *region1,
    int *count1_table);

/* ------------------------------------------------------------------ */
/* Quantize one coefficient using the ISO formula                    */
/*   ix = nint(|xr|^(3/4) / 2^((global_gain - 210 - 8*sfac_scale
 *         * scalefac) / 4))                                         */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_quantize_one_with_steps(
    float xr,
    float step,
    float sf_step)
{
    float ax = xr < 0.0f ? -xr : xr;
    float norm = ax / (step * sf_step);
    if (norm <= 0.0f) return 0;
    int ix = (int)(powf(norm, 0.75f) + 0.36f);
    if (ix > MPEG_LAYER3_MAX_QUANTIZED_VALUE)
        ix = MPEG_LAYER3_MAX_QUANTIZED_VALUE;
    return (xr < 0.0f) ? -ix : ix;
}

static inline int mpeg_layer3_quantize_with_pow_3_4(
    float xr,
    float xr_pow_3_4,
    float quantizer_scale)
{
    int ix = (int)(xr_pow_3_4 * quantizer_scale + 0.36f);
    if (ix > MPEG_LAYER3_MAX_QUANTIZED_VALUE)
        ix = MPEG_LAYER3_MAX_QUANTIZED_VALUE;
    return xr < 0.0f ? -ix : ix;
}

static inline int mpeg_layer3_quantize_one(
    float xr,
    int   gain_factor,
    int   scale_factor,
    int   scalefac_scale)
{
    float step = powf(2.0f, 0.25f * (float)(gain_factor));
    float sf_step = powf(2.0f,
        -0.5f * (float)(scale_factor * (scalefac_scale ? 2 : 1)));
    return mpeg_layer3_quantize_one_with_steps(xr, step, sf_step);
}

static inline void mpeg_layer3_quantize_long_bands_for_gain(
    const float *xr,
    const float *xmin,
    int sample_rate,
    int gain,
    int *out_ix,
    int *out_scalefac)
{
    int sfb_idx = mpeg_layer3_sfb_index(sample_rate);
    memset(out_ix, 0, 576 * sizeof(int));
    memset(out_scalefac, 0, 57 * sizeof(int));

    int n_bands = 22;
    for (int sfb = 0; sfb < n_bands; ++sfb) {
        int s0 = mpeg_layer3_sfb_long[sfb_idx][sfb];
        int s1 = mpeg_layer3_sfb_long[sfb_idx][sfb + 1];
        int best_sf = 0;
        float band_best_error = FLT_MAX;
        float band_threshold = xmin[sfb] > 0.0f ? xmin[sfb] : 1.0e-4f;
            float band_floor = band_threshold * (float)(s1 - s0);
            int sf_limit = sfb == 21 ? 0 : 15;
            for (int sf = 0; sf <= sf_limit; ++sf) {
            float factor = powf(2.0f, 0.25f * (float)(gain - 210)
                - 0.5f * (float)sf);
            float error = 0.0f;
            for (int i = s0; i < s1; ++i) {
                float value = xr[i];
                int q = mpeg_layer3_quantize_one(value, gain - 210, sf, 0);
                int magnitude = q < 0 ? -q : q;
                float reconstructed = magnitude == 0 ? 0.0f :
                    (float)(q < 0 ? -1 : 1) *
                    powf((float)magnitude, 4.0f / 3.0f) * factor;
                float difference = value - reconstructed;
                error += difference * difference;
            }
            if (error <= band_floor || error < band_best_error) {
                if (error < band_best_error) {
                    band_best_error = error;
                    best_sf = sf;
                }
            } else if (error < band_best_error + band_floor) {
                band_best_error = error;
                best_sf = sf;
            }
        }
        out_scalefac[sfb] = best_sf;
        for (int i = s0; i < s1; ++i) {
            float value = xr[i];
            out_ix[i] = fabsf(value) < 1.0e-6f ? 0 :
                mpeg_layer3_quantize_one(value, gain - 210, best_sf, 0);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Outer rate-control loop: bisection on global_gain                 */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_quantize_outer_loop(
    const float              *xr,
    const float              *xmin,
    const float              *pow43_table,
    mpeg_layer3_quantization_error_fn quantization_error,
    int                       sample_rate,
    int                       bit_budget,
    mpeg_layer3_block_type    block_type,
    int                      *out_ix,
    int                      *out_scalefac,
    int                      *out_global_gain,
    int                      *out_bits_used,
    int                      *out_big_values,
    int                       out_table_select[3],
    int                      *out_region0,
    int                      *out_region1,
    int                      *out_count1_table,
    int                      *out_scalefac_scale)
{
    if (!xr || !xmin || !pow43_table || !quantization_error ||
        !out_ix || !out_scalefac || !out_global_gain ||
        !out_bits_used || !out_big_values || !out_table_select ||
        !out_region0 || !out_region1 || !out_count1_table ||
        !out_scalefac_scale)
        return;

    /* Use a magnitude-aware gain so larger spectra do not collapse to a
     * zero- or saturation-prone state. However, the real MP3 encoder does
     * not quantize every coefficient with one global scalar: each scalefactor
     * band gets its own gain term. We therefore derive the global gain from
     * the spectrum peak and then refine the coefficient quantization with the
     * band-level scalefactors that were already computed in the noise-shaping
     * loop.
     *
     * The hidden 0.08 analysis scale below was an artificial attenuation that
     * systematically depressed gain estimates; the ISO quantizer operates on
     * the raw MDCT coefficient magnitudes, not on a shrunk proxy signal.
     */
    int gain = 210;
    float max_mag = 0.0f;
    for (int i = 0; i < 576; ++i) {
        float mag = fabsf(xr[i]);
        if (mag > max_mag) max_mag = mag;
    }

    if (max_mag > 1.0e-6f) {
        /* Keep the initial gain near the range of the direct Huffman table. */
        float target = 15.0f;
        float gain_ratio = powf(max_mag, 0.75f) / target;
        if (gain_ratio > 1.0e-6f) {
            /* q = |xr|^(3/4) * 2^(-3/16 * (gain - 210));
             * solve that equation for the target magnitude. Smaller MDCT
             * values therefore require a larger, coarser global_gain. */
            float gain_shift = (16.0f / 3.0f) * log2f(gain_ratio);
            gain = (int)lrintf(210.0f + gain_shift);
        }
    }
    if (gain < 0) gain = 0;
    if (gain > 255) gain = 255;

    /* Choose the nearest gain with the lowest reconstruction error instead
     * of trusting only the spectrum peak. Peak-only selection can make a
     * whole frame jump between coarse quantization steps, heard as bubbling.
     */
    int search_start = gain - 32;
    int search_end = gain + 32;
    if (search_start < 0) search_start = 0;
    if (search_end > 255) search_end = 255;
    float best_error = FLT_MAX;
    int best_gain = gain;
    float spectrum_pow_3_4[576];
    for (int i = 0; i < 576; ++i)
        spectrum_pow_3_4[i] = powf(fabsf(xr[i]), 0.75f);

    for (int candidate = search_start; candidate <= search_end; ++candidate) {
        float quantizer_step = powf(
            2.0f, 0.25f * (float)(candidate - 210));
        float quantizer_scale =
            powf(1.0f / quantizer_step, 0.75f);
        float error = quantization_error(
            xr, spectrum_pow_3_4, pow43_table, 576,
            MPEG_LAYER3_MAX_QUANTIZED_VALUE, quantizer_scale,
            quantizer_step);
        if (error < best_error) {
            best_error = error;
            best_gain = candidate;
        }
    }
    gain = best_gain;
    int gain_adjustments = 0;
    const int rate_control_gain_step = 64;
    int minimum_over_budget_gain = -1;
    int maximum_fit_gain = 256;
    int minimum_unclipped_gain = 0;
    int effective_gain = gain;

retry_quantization:
    effective_gain = gain;
    memset(out_ix, 0, 576 * sizeof(int));
    memset(out_scalefac, 0, 57 * sizeof(int));

    int sfb_idx = mpeg_layer3_sfb_index(sample_rate);

    float gain_step = powf(2.0f, 0.25f * (float)(gain - 210));
    float sf_steps[16];
    float sf_factors[16];
    float sf_quantizer_scales[16];
    for (int sf = 0; sf < 16; ++sf) {
        sf_steps[sf] = powf(2.0f, -0.5f * (float)sf);
        sf_factors[sf] = powf(
            2.0f, 0.25f * (float)(gain - 210) - 0.5f * (float)sf);
        sf_quantizer_scales[sf] =
            powf(1.0f / (gain_step * sf_steps[sf]), 0.75f);
    }
    float ordered[576] = {0};
    float ordered_pow_3_4[576] = {0};
    if (block_type == MPEG_LAYER3_BLOCK_SHORT) {
        for (int sfb = 0; sfb < 13; ++sfb) {
            int band_start = mpeg_layer3_sfb_short[sfb_idx][sfb];
            int band_end = mpeg_layer3_sfb_short[sfb_idx][sfb + 1];
            int band_width = band_end - band_start;
            for (int w = 0; w < 3; ++w) {
                int destination = 3 * band_start + w * band_width;
                for (int k = 0; k < band_width; ++k) {
                    int line = band_start + k;
                    int subband = line / 6;
                    int in_subband = line % 6;
                    int source = subband * 18 + w * 6 + in_subband;
                    ordered[destination + k] = xr[source];
                    ordered_pow_3_4[destination + k] =
                        spectrum_pow_3_4[source];
                }
            }
        }
        for (int sfb = 0; sfb < 13; ++sfb) {
            int band_start = mpeg_layer3_sfb_short[sfb_idx][sfb];
            int band_end = mpeg_layer3_sfb_short[sfb_idx][sfb + 1];
            int band_width = band_end - band_start;
            for (int w = 0; w < 3; ++w) {
                int start = 3 * band_start + w * band_width;
                int end = start + band_width;
                int best_sf = 0;
                float short_best_error = FLT_MAX;
                for (int sf = 0; sf <= (sfb < 12 ? 15 : 0); ++sf) {
                    float error = quantization_error(
                        ordered + start, ordered_pow_3_4 + start,
                        pow43_table, (size_t)(end - start),
                        MPEG_LAYER3_MAX_QUANTIZED_VALUE,
                        sf_quantizer_scales[sf], sf_factors[sf]);
                    if (error < short_best_error) {
                        short_best_error = error;
                        best_sf = sf;
                    }
                }
                if (sfb < 12)
                    out_scalefac[21 + sfb * 3 + w] = best_sf;
                for (int i = start; i < end; ++i) {
                    float value = ordered[i];
                    out_ix[i] = fabsf(value) < 1.0e-6f ? 0 :
                        mpeg_layer3_quantize_with_pow_3_4(
                            value, ordered_pow_3_4[i],
                            sf_quantizer_scales[best_sf]);
                }
            }
        }
    } else {
        int n_bands = 22;
        for (int sfb = 0; sfb < n_bands; ++sfb) {
            int s0 = mpeg_layer3_sfb_long[sfb_idx][sfb];
            int s1 = mpeg_layer3_sfb_long[sfb_idx][sfb + 1];
            int best_sf = 0;
            float band_best_error = FLT_MAX;
            float band_threshold = (xmin[sfb] > 0.0f) ? xmin[sfb] : 1.0e-4f;
            float band_floor = band_threshold * (float)(s1 - s0);
            float band_peak = 0.0f;
            for (int i = s0; i < s1; ++i) {
                float value = fabsf(xr[i]);
                if (value > band_peak) band_peak = value;
            }

            int min_sf = 0;
            int sf_limit = sfb == 21 ? 0 : 15;
            for (int sf = 0; sf <= sf_limit; ++sf) {
                float error = quantization_error(
                    xr + s0, spectrum_pow_3_4 + s0, pow43_table,
                    (size_t)(s1 - s0), MPEG_LAYER3_MAX_QUANTIZED_VALUE,
                    sf_quantizer_scales[sf], sf_factors[sf]);
                if (error < band_best_error) {
                    band_best_error = error;
                    best_sf = sf;
                }
                if (error > band_floor &&
                    error < band_best_error + band_floor) {
                    band_best_error = error;
                    best_sf = sf;
                }
            }
            if (best_sf < min_sf) best_sf = min_sf;
            out_scalefac[sfb] = best_sf;
            for (int i = s0; i < s1; ++i) {
                float v = xr[i];
                if (fabsf(v) < 1.0e-6f) {
                    out_ix[i] = 0;
                    continue;
                }
                out_ix[i] = mpeg_layer3_quantize_with_pow_3_4(
                    v, spectrum_pow_3_4[i],
                    sf_quantizer_scales[best_sf]);
            }
        }
    }

    *out_scalefac_scale = 0;
    if (sample_rate < 32000 && block_type != MPEG_LAYER3_BLOCK_SHORT) {
        int compress = mpeg_layer3_mpeg2_choose_scalefac_compress(
            out_scalefac);
        if (!mpeg_layer3_mpeg2_scalefac_compress_fits(
                out_scalefac, compress)) {
            for (int sfb = 0; sfb < 21; ++sfb) {
                out_scalefac[sfb] /= 2;
                float sf_step = powf(2.0f,
                    -0.5f * (float)(out_scalefac[sfb] * 2));
                int s0 = mpeg_layer3_sfb_long[sfb_idx][sfb];
                int s1 = mpeg_layer3_sfb_long[sfb_idx][sfb + 1];
                for (int i = s0; i < s1; ++i)
                    out_ix[i] = mpeg_layer3_quantize_one_with_steps(
                        xr[i], gain_step, sf_step);
            }
            *out_scalefac_scale = 1;
        }
    }
    if (sample_rate < 32000 && block_type == MPEG_LAYER3_BLOCK_SHORT) {
        int compress = mpeg_layer3_mpeg2_choose_short_scalefac_compress(
            out_scalefac);
        if (!mpeg_layer3_mpeg2_short_scalefac_compress_fits(
                out_scalefac, compress)) {
            for (int sfb = 0; sfb < 12; ++sfb) {
                int band_start = mpeg_layer3_sfb_short[sfb_idx][sfb];
                int band_end = mpeg_layer3_sfb_short[sfb_idx][sfb + 1];
                int band_width = band_end - band_start;
                for (int w = 0; w < 3; ++w) {
                    int start = 3 * band_start + w * band_width;
                    int sf_index = 21 + sfb * 3 + w;
                    int sf = out_scalefac[sf_index] / 2;
                    float sf_step =
                        powf(2.0f, -0.5f * (float)(sf * 2));
                    for (int k = 0; k < band_width; ++k) {
                        int line = band_start + k;
                        int subband = line / 6;
                        int in_subband = line % 6;
                        float value = xr[subband * 18 + w * 6 + in_subband];
                        out_ix[start + k] =
                            mpeg_layer3_quantize_one_with_steps(
                                value, gain_step, sf_step);
                    }
                    out_scalefac[sf_index] = sf;
                }
            }
            *out_scalefac_scale = 1;
        }
    }
    if (sample_rate >= 32000 && block_type == MPEG_LAYER3_BLOCK_SHORT) {
        int compress = mpeg_layer3_mpeg1_choose_short_scalefac_compress(
            out_scalefac, 0);
        if (!mpeg_layer3_mpeg1_short_scalefac_compress_fits(
                out_scalefac, compress, 0)) {
            float effective_gain_step = powf(
                2.0f, 0.25f * (float)(effective_gain - 210));
            for (int short_sfb = 0; short_sfb < 12; ++short_sfb) {
                int short_band_start =
                    mpeg_layer3_sfb_short[sfb_idx][short_sfb];
                int short_band_end =
                    mpeg_layer3_sfb_short[sfb_idx][short_sfb + 1];
                int short_band_width = short_band_end - short_band_start;
                for (int win = 0; win < 3; ++win) {
                    int sf_index = 21 + short_sfb * 3 + win;
                    int sf = (out_scalefac[sf_index] + 1) / 2;
                    if (sf > 7) sf = 7;
                    out_scalefac[sf_index] = sf;
                    float sf_step =
                        powf(2.0f, -0.5f * (float)(sf * 2));
                    int start = 3 * short_band_start + win * short_band_width;
                    for (int k = 0; k < short_band_width; ++k)
                        out_ix[start + k] =
                            mpeg_layer3_quantize_one_with_steps(
                                ordered[start + k],
                                effective_gain_step, sf_step);
                }
            }
            *out_scalefac_scale = 1;
        }
    }
    if (sample_rate >= 32000 && block_type != MPEG_LAYER3_BLOCK_SHORT) {
        int compress = mpeg_layer3_mpeg1_choose_scalefac_compress(
            out_scalefac);
        if (!mpeg_layer3_mpeg1_scalefac_compress_fits(
                out_scalefac, compress)) {
            int common_scalefac = out_scalefac[0];
            int uniform_scalefactors = 1;
            for (int sfb = 1; sfb < 21; ++sfb) {
                if (out_scalefac[sfb] != common_scalefac) {
                    uniform_scalefactors = 0;
                    break;
                }
            }
            if (uniform_scalefactors) {
                effective_gain =
                    mpeg_layer3_mpeg1_gain_without_uniform_scalefac(
                        effective_gain, common_scalefac);
                memset(out_scalefac, 0, 57 * sizeof(out_scalefac[0]));
                float effective_gain_step = powf(
                    2.0f, 0.25f * (float)(effective_gain - 210));
                for (int i = 0; i < 576; ++i)
                    out_ix[i] = mpeg_layer3_quantize_one_with_steps(
                        xr[i], effective_gain_step, 1.0f);
                *out_scalefac_scale = 0;
            } else {
                float effective_gain_step = powf(
                    2.0f, 0.25f * (float)(effective_gain - 210));
                for (int sfb = 0; sfb < 21; ++sfb) {
                    int sf = (out_scalefac[sfb] + 1) / 2;
                    if (sf > 7) sf = 7;
                    out_scalefac[sfb] = sf;
                    float sf_step = powf(2.0f, -0.5f * (float)(sf * 2));
                    int start = mpeg_layer3_sfb_long[sfb_idx][sfb];
                    int end = mpeg_layer3_sfb_long[sfb_idx][sfb + 1];
                    for (int i = start; i < end; ++i)
                        out_ix[i] = mpeg_layer3_quantize_one_with_steps(
                            xr[i], effective_gain_step, sf_step);
                }
                *out_scalefac_scale = 1;
            }
        }
    }

    /* Keep the payload inside the available frame budget. The previous code
     * selected gain by distortion only, so valid scalefactors could still
     * produce a frame that the packer had to reject. */
    {
        int probe_big_values = 0;
        int probe_tables[3] = { 13, 13, 13 };
        int probe_region0 = 10;
        int probe_region1 = 13;
        int probe_count1 = 0;
        uint8_t probe_data[1024] = {0};
        mpeg_layer3_bit_writer probe_writer;
        mpeg_layer3_bit_writer_init(
            &probe_writer, probe_data, sizeof(probe_data));
        mpeg_layer3_huffman_count_bits(
            out_ix, 576, &probe_big_values, probe_tables,
            &probe_region0, &probe_region1, &probe_count1);
        int probe_bits = mpeg_layer3_huffman_encode_granule(
            &probe_writer, out_ix, probe_big_values, probe_tables,
            probe_region0, probe_region1, probe_count1);
        if (probe_writer.overflow)
            probe_bits = 1 << 30;
        int coefficient_clipped = 0;
        for (int i = 0; i < 576; ++i) {
            if (abs(out_ix[i]) == 8206) {
                coefficient_clipped = 1;
                break;
            }
        }
        int probe_total_bits = probe_bits;
        if (sample_rate < 32000) {
            int compress = mpeg_layer3_mpeg2_choose_scalefac_compress(
                out_scalefac);
            if (block_type == MPEG_LAYER3_BLOCK_SHORT)
                compress = mpeg_layer3_mpeg2_choose_short_scalefac_compress(
                    out_scalefac);
            probe_total_bits += block_type == MPEG_LAYER3_BLOCK_SHORT
                ? mpeg_layer3_mpeg2_short_scalefac_bits(compress)
                : mpeg_layer3_mpeg2_scalefac_bits(compress);
        } else if (block_type != MPEG_LAYER3_BLOCK_SHORT) {
            probe_total_bits +=
                mpeg_layer3_mpeg1_scalefac_payload_bits_for_frame(
                    out_scalefac);
        } else if (block_type == MPEG_LAYER3_BLOCK_SHORT) {
            int compress = mpeg_layer3_mpeg1_choose_short_scalefac_compress(
                out_scalefac, 0);
            probe_total_bits +=
                mpeg_layer3_mpeg1_short_scalefac_payload_bits(compress, 0);
        }
        if (coefficient_clipped && gain < 255 &&
            gain_adjustments < 128) {
            gain += 2;
            if (gain > minimum_unclipped_gain)
                minimum_unclipped_gain = gain;
            ++gain_adjustments;
            goto retry_quantization;
        } else if (probe_total_bits > bit_budget || probe_total_bits > 4095) {
            if (gain < 255 && gain_adjustments < 128) {
                if (bit_budget < 4095 &&
                    probe_total_bits > bit_budget) {
                    minimum_over_budget_gain = gain;
                    if (maximum_fit_gain <= 255 &&
                        maximum_fit_gain - minimum_over_budget_gain <= 1) {
                        gain = maximum_fit_gain;
                    } else if (maximum_fit_gain <= 255) {
                        gain = (maximum_fit_gain +
                                minimum_over_budget_gain) / 2;
                    } else {
                        gain += rate_control_gain_step;
                        if (gain > 255) gain = 255;
                    }
                } else {
                    gain += 2;
                }
                ++gain_adjustments;
                goto retry_quantization;
            }
        } else if (bit_budget < 4095 && gain > 0 &&
                   gain_adjustments < 128) {
            maximum_fit_gain = gain;
            if (minimum_over_budget_gain >= 0) {
                int lower_gain_bound = minimum_over_budget_gain;
                if (lower_gain_bound < minimum_unclipped_gain)
                    lower_gain_bound = minimum_unclipped_gain;
                if (maximum_fit_gain - lower_gain_bound <= 1)
                    goto rate_control_complete;
                gain = (maximum_fit_gain + lower_gain_bound) / 2;
            } else {
                int lower_gain = gain > rate_control_gain_step
                    ? gain - rate_control_gain_step : 0;
                if (lower_gain < minimum_unclipped_gain)
                    goto rate_control_complete;
                gain = lower_gain;
            }
            ++gain_adjustments;
            goto retry_quantization;
        }
    }
rate_control_complete:

    /* Use the actual coefficient distribution to size the Huffman payload.
     * The current implementation is still scalar/reference, but it must not
     * send an empty packet or a degenerate zero-valued big_values region. */
    int bv = 0, ts[3] = { 13, 13, 13 }, r0 = 10, r1 = 13, c1 = 0;
    for (int i = 575; i >= 0; --i) {
        if (out_ix[i] != 0) {
            bv = (i + 1 + 1) / 2;
            break;
        }
    }
    /* MPEG Layer III permits up to 288 big-value pairs for 576 lines.
     * Values beyond pair 128 must remain in the pair-coded region; sending
     * them through count1 corrupts any magnitude greater than one. */
    if (bv > 288) bv = 288;
    int bits = mpeg_layer3_huffman_count_bits(out_ix, 576, &bv, ts, &r0, &r1, &c1);
    if (bits < 0) bits = 0;
    if (sample_rate < 32000) {
        int compress = mpeg_layer3_mpeg2_choose_scalefac_compress(out_scalefac);
        if (block_type == MPEG_LAYER3_BLOCK_SHORT)
            compress = mpeg_layer3_mpeg2_choose_short_scalefac_compress(
                out_scalefac);
        bits += block_type == MPEG_LAYER3_BLOCK_SHORT
            ? mpeg_layer3_mpeg2_short_scalefac_bits(compress)
            : mpeg_layer3_mpeg2_scalefac_bits(compress);
    }

    *out_global_gain = effective_gain;
    *out_bits_used = bits;
    *out_big_values = bv;
    memcpy(out_table_select, ts, sizeof(ts));
    *out_region0 = r0;
    *out_region1 = r1;
    *out_count1_table = c1;
}

/* ------------------------------------------------------------------ */
/* Frame-level quantization dispatcher                               */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_quantize_frame(
    const float (*mdct_out)[2][576],     /* [gr][ch] */
    const float (*xmin)[2][39],
    const mpeg_layer3_block_type (*block_types)[2],
    int   n_gr, int n_ch, int sample_rate,
    int   bitrate_kbps, int reservoir_bits, int abr_main_data_budget_bits,
    int enable_crc,
    mpeg_layer3_rate_mode rate_mode, int vbr_quality,
    const float *pow43_table,
    mpeg_layer3_quantization_error_fn quantization_error,
    int  (*out_ix)[2][576],
    int  (*out_scalefac)[2][57],
    mpeg_layer3_frame_quant_result *out)
{
    memset(out_ix, 0, sizeof(int) * 2 * 2 * 576);
    memset(out_scalefac, 0, sizeof(int) * 2 * 2 * 57);
    memset(out, 0, sizeof(*out));

    /* Coarse spectral flatness gives broadband frames more VBR budget. */
    double band_energy[32] = {0.0};
    for (int gr = 0; gr < n_gr; ++gr) {
        for (int ch = 0; ch < n_ch; ++ch) {
            for (int i = 0; i < 576; ++i) {
                const int band = i / 18;
                const double value = mdct_out[gr][ch][i];
                band_energy[band] += value * value;
            }
        }
    }
    double arithmetic_energy = 0.0;
    double logarithmic_energy = 0.0;
    for (int band = 0; band < 32; ++band) {
        arithmetic_energy += band_energy[band];
        logarithmic_energy += log(band_energy[band] + 1e-20);
    }
    arithmetic_energy /= 32.0;
    const double geometric_energy = exp(logarithmic_energy / 32.0);
    double spectral_flatness = geometric_energy /
        (arithmetic_energy + 1e-20);
    if (spectral_flatness < 0.0) spectral_flatness = 0.0;
    if (spectral_flatness > 1.0) spectral_flatness = 1.0;

    int active_blocks[2][2] = {{0}};
    int active_block_count = 0;
    for (int gr = 0; gr < n_gr; ++gr) {
        for (int ch = 0; ch < n_ch; ++ch) {
            float max_magnitude = 0.0f;
            for (int i = 0; i < 576; ++i) {
                const float magnitude = fabsf(mdct_out[gr][ch][i]);
                if (magnitude > max_magnitude)
                    max_magnitude = magnitude;
            }
            if (max_magnitude >= 1e-6f) {
                active_blocks[gr][ch] = 1;
                ++active_block_count;
            }
        }
    }

    for (int gr = 0; gr < n_gr; ++gr) {
        for (int ch = 0; ch < n_ch; ++ch) {
            int bit_budget;
            if (rate_mode == MPEG_LAYER3_RATE_MODE_VBR) {
                int coefficient = sample_rate < 32000 ? 72 : 144;
                int bitrate_row = sample_rate >= 32000 ? 0 : 1;
                int minimum_bitrate = mpeg_layer3_bitrate_table[bitrate_row][1];
                int side_bytes = sample_rate < 32000
                    ? (n_ch == 1 ? 9 : 17)
                    : (n_ch == 1 ? 17 : 32);
                int overhead_bits =
                    (4 + (enable_crc ? 2 : 0) + side_bytes) * 8 + 1;
                int minimum_frame_bits =
                    coefficient * minimum_bitrate * 1000 / sample_rate * 8;
                int maximum_frame_bits =
                    coefficient * bitrate_kbps * 1000 / sample_rate * 8;
                int minimum_main_bits = minimum_frame_bits - overhead_bits;
                int maximum_main_bits = maximum_frame_bits - overhead_bits;
                if (minimum_main_bits < 0) minimum_main_bits = 0;
                if (maximum_main_bits < minimum_main_bits)
                    maximum_main_bits = minimum_main_bits;
                double quality_fraction =
                    (9.0 - (double)vbr_quality) / 9.0;
                if (vbr_quality == 9) {
                    /* Avoid collapsing q9 to the minimum frame bitrate. */
                    quality_fraction = 0.1;
                }
                double complexity_fraction =
                    0.55 + 0.45 * spectral_flatness;
                int main_bits = minimum_main_bits +
                    (int)((maximum_main_bits - minimum_main_bits) *
                          quality_fraction * complexity_fraction);
                bit_budget = active_blocks[gr][ch] &&
                        active_block_count > 0
                    ? main_bits / active_block_count
                    : 0;
            } else if (rate_mode == MPEG_LAYER3_RATE_MODE_ABR) {
                bit_budget = active_blocks[gr][ch] &&
                        active_block_count > 0
                    ? abr_main_data_budget_bits / active_block_count
                    : 0;
            } else {
                int coefficient = sample_rate < 32000 ? 72 : 144;
                int frame_bits = coefficient * bitrate_kbps * 1000 / sample_rate * 8;
                int side_bytes;
                if (sample_rate < 32000)
                    side_bytes = n_ch == 1 ? 9 : 17;
                else
                    side_bytes = n_ch == 1 ? 17 : 32;
                /* frame_bits includes the 4-byte MPEG header; only the
                 * remaining bytes are available to side info and main data. */
                int main_bits = frame_bits -
                    (4 + (enable_crc ? 2 : 0) + side_bytes) * 8 - 1;
                if (main_bits < 0) main_bits = 0;
                bit_budget = active_blocks[gr][ch] &&
                        active_block_count > 0
                    ? (main_bits + reservoir_bits) / active_block_count
                    : 0;
            }
            int gain, bits, big_values, table_select[3], region0, region1, count1;
            int scalefac_scale;
            mpeg_layer3_quantize_outer_loop(
                mdct_out[gr][ch], xmin[gr][ch], pow43_table,
                quantization_error,
                sample_rate,
                bit_budget,
                block_types[gr][ch],
                out_ix[gr][ch],
                out_scalefac[gr][ch],
                &gain, &bits, &big_values, table_select,
                &region0, &region1, &count1, &scalefac_scale);

            out->global_gain[gr][ch]     = gain;
            out->part2_3_length[gr][ch]  = bits;
            if (sample_rate < 32000) {
                out->scalefac_compress[gr][ch] =
                    (block_types[gr][ch] == MPEG_LAYER3_BLOCK_SHORT)
                    ? mpeg_layer3_mpeg2_choose_short_scalefac_compress(
                        out_scalefac[gr][ch])
                    : mpeg_layer3_mpeg2_choose_scalefac_compress(
                        out_scalefac[gr][ch]);
            } else if (block_types[gr][ch] != MPEG_LAYER3_BLOCK_SHORT) {
                out->scalefac_compress[gr][ch] =
                    mpeg_layer3_mpeg1_choose_scalefac_compress(
                        out_scalefac[gr][ch]);
            } else {
                out->scalefac_compress[gr][ch] =
                    mpeg_layer3_mpeg1_choose_short_scalefac_compress(
                        out_scalefac[gr][ch], 0);
            }
            out->big_values[gr][ch]      = big_values;
            memcpy(out->table_select[gr][ch], table_select, sizeof(table_select));
            out->region0_count[gr][ch]   = region0;
            out->region1_count[gr][ch]   = region1;
            out->count1table_select[gr][ch] = count1;
            out->window_switching[gr][ch]= (block_types[gr][ch] != MPEG_LAYER3_BLOCK_LONG);
            out->block_type[gr][ch]      = (int)block_types[gr][ch];
            out->scalefac_scale[gr][ch]  = scalefac_scale;

            int actual_tables[3] = {13, 13, 13};
            int actual_big_values = 0;
            int actual_region0 = 0;
            int actual_region1 = 0;
            int actual_count1 = 0;
            int actual_bits = mpeg_layer3_huffman_count_bits(
                out_ix[gr][ch], 576, &actual_big_values, actual_tables,
                &actual_region0, &actual_region1, &actual_count1);
            out->big_values[gr][ch] = actual_big_values;
            memcpy(out->table_select[gr][ch], actual_tables,
                   sizeof(actual_tables));
            out->region0_count[gr][ch] = actual_region0;
            out->region1_count[gr][ch] = actual_region1;
            out->count1table_select[gr][ch] = actual_count1;

            if (sample_rate < 32000) {
                actual_bits += block_types[gr][ch] == MPEG_LAYER3_BLOCK_SHORT
                    ? mpeg_layer3_mpeg2_short_scalefac_bits(
                        out->scalefac_compress[gr][ch])
                    : mpeg_layer3_mpeg2_scalefac_bits(
                        out->scalefac_compress[gr][ch]);
            } else if (block_types[gr][ch] != MPEG_LAYER3_BLOCK_SHORT) {
                actual_bits += mpeg_layer3_mpeg1_scalefac_payload_bits(
                    out->scalefac_compress[gr][ch]);
            } else if (block_types[gr][ch] == MPEG_LAYER3_BLOCK_SHORT) {
                actual_bits +=
                    mpeg_layer3_mpeg1_short_scalefac_payload_bits(
                        out->scalefac_compress[gr][ch], 0);
            }
            out->part2_3_length[gr][ch] = actual_bits;
        }
    }
}

#endif /* MPEG_LAYER3_QUANTIZER_H */
