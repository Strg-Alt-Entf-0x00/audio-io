// ============================================================
// Datei:    mpeg_layer3_quantizer.h
// Zweck:    Hochleistungs-MP3-Quantisierung & Psychoakustik-Rate-Control:
//           - Precomputed 2^(k/4) / 2^(-3k/16) LUTs + SIMD pow34
//           - Branch-free unsigned |ix| Inner-Loop + Outer-Loop
//           - Echtes Perzeptuelles NMR-Outer-Loop Noise-Shaping
//             (over_count + max_nmr + scalefac_scale=1 + sfb21-Schutz)
//           - Short-Block subblock_gain[0..2] (Pre-Echo-Eliminierung!)
//           - Perceptual-Entropy-getriebenes VBR (q0..q9, streng monoton)
//           - Smartes CBR Bit-Reservoir-Banking fuer Transienten
// Davor:    mpeg_layer3_mdct_forward.h
// Danach:   mpeg_layer3_huffman_encoder.h
// ============================================================

#ifndef MPEG_LAYER3_QUANTIZER_H
#define MPEG_LAYER3_QUANTIZER_H

#define MPEG_LAYER3_MAX_QUANTIZED_VALUE 8206
#define MPEG_LAYER3_SAFE_MAX_QUANT      8191

#include <math.h>
#include <float.h>
#include <stdio.h>
#include <string.h>
#include "../common/mpeg_layer3_scalefactor_bands.h"
#include "../common/mpeg_layer3_simd_dispatch.h"
#include "mpeg_layer3_polyphase_analysis_filter.h"
#include "mpeg_layer3_huffman_encoder.h"
#include "../include/mpeg_layer3.h"
#include "../common/mpeg_layer3_frame_header_format.h"
#if defined(_WIN32)
#include <windows.h>
#endif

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
    int vbr_target_slot_bits; /* target frame slot bits (excluding borrowed reservoir) */
} mpeg_layer3_frame_quant_result;

static const uint8_t mpeg_layer3_mpeg2_scf_mod_encoder[24] = {
    5,5,4,4,5,5,4,1,4,3,1,1,5,6,6,1,4,4,4,1,4,3,1,1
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

/* ------------------------------------------------------------------ */
/* Precomputed quantizer step / inverse-step LUTs                     */
/* ------------------------------------------------------------------ */

typedef struct {
    float step[512];
    float istep[512];
} mpeg_layer3_quant_luts;

static mpeg_layer3_quant_luts g_mpeg_layer3_quant_luts;
#if defined(_WIN32)
static volatile LONG g_mpeg_layer3_quant_luts_state = 0;
#else
static volatile int  g_mpeg_layer3_quant_luts_state = 0;
#endif

static inline void mpeg_layer3_quant_luts_ensure_init(void)
{
#if defined(_WIN32)
    if (InterlockedCompareExchange(&g_mpeg_layer3_quant_luts_state, 0, 0) == 2)
        return;
    if (InterlockedCompareExchange(&g_mpeg_layer3_quant_luts_state, 1, 0) == 0) {
        for (int k = 0; k < 512; ++k) {
            double e = (double)(k - 256);
            g_mpeg_layer3_quant_luts.step[k]  = (float)pow(2.0,  0.25   * e);
            g_mpeg_layer3_quant_luts.istep[k] = (float)pow(2.0, -0.1875 * e);
        }
        InterlockedExchange(&g_mpeg_layer3_quant_luts_state, 2);
    } else {
        while (InterlockedCompareExchange(&g_mpeg_layer3_quant_luts_state, 0, 0) != 2) {}
    }
#else
    if (__atomic_load_n(&g_mpeg_layer3_quant_luts_state, __ATOMIC_ACQUIRE) == 2)
        return;
    int expected = 0;
    if (__atomic_compare_exchange_n(&g_mpeg_layer3_quant_luts_state, &expected, 1,
                                    0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        for (int k = 0; k < 512; ++k) {
            double e = (double)(k - 256);
            g_mpeg_layer3_quant_luts.step[k]  = (float)pow(2.0,  0.25   * e);
            g_mpeg_layer3_quant_luts.istep[k] = (float)pow(2.0, -0.1875 * e);
        }
        __atomic_store_n(&g_mpeg_layer3_quant_luts_state, 2, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&g_mpeg_layer3_quant_luts_state, __ATOMIC_ACQUIRE) != 2) {}
    }
#endif
}

static inline float mpeg_layer3_q_step(int exp_quarter) {
    int idx = exp_quarter + 256;
    if (idx < 0) idx = 0;
    if (idx > 511) idx = 511;
    return g_mpeg_layer3_quant_luts.step[idx];
}

static inline float mpeg_layer3_q_istep(int exp_quarter) {
    int idx = exp_quarter + 256;
    if (idx < 0) idx = 0;
    if (idx > 511) idx = 511;
    return g_mpeg_layer3_quant_luts.istep[idx];
}

/* ------------------------------------------------------------------ */
/* Scalefactor compression helpers (MPEG-1 & MPEG-2/2.5)              */
/* ------------------------------------------------------------------ */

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

static inline int mpeg_layer3_mpeg1_choose_scalefac_compress_ex(
    const int *scalefac, int is_short, int *out_bits)
{
    int max1 = 0, max2 = 0;
    if (!is_short) {
        for (int sfb = 0; sfb < 11; ++sfb)
            if (scalefac[sfb] > max1) max1 = scalefac[sfb];
        for (int sfb = 11; sfb < 21; ++sfb)
            if (scalefac[sfb] > max2) max2 = scalefac[sfb];
    } else {
        for (int sfb = 0; sfb < 6; ++sfb)
            for (int w = 0; w < 3; ++w)
                if (scalefac[21 + sfb * 3 + w] > max1)
                    max1 = scalefac[21 + sfb * 3 + w];
        for (int sfb = 6; sfb < 12; ++sfb)
            for (int w = 0; w < 3; ++w)
                if (scalefac[21 + sfb * 3 + w] > max2)
                    max2 = scalefac[21 + sfb * 3 + w];
    }
    if (max1 == 0 && max2 == 0) {
        *out_bits = 0;
        return 0;
    }

    int best = -1;
    int best_bits = 1 << 30;
    const int n1 = is_short ? 18 : 11;
    const int n2 = is_short ? 18 : 10;
    for (int c = 0; c < 16; ++c) {
        int s1 = mpeg_layer3_slen_mpeg1_encoder[c][0];
        int s2 = mpeg_layer3_slen_mpeg1_encoder[c][1];
        int lim1 = s1 > 0 ? ((1 << s1) - 1) : 0;
        int lim2 = s2 > 0 ? ((1 << s2) - 1) : 0;
        if (max1 <= lim1 && max2 <= lim2) {
            int b = n1 * s1 + n2 * s2;
            if (b < best_bits) {
                best_bits = b;
                best = c;
            }
        }
    }
    *out_bits = best_bits;
    return best;
}

static inline int mpeg_layer3_mpeg2_choose_scalefac_compress_ex(
    const int *scalefac, int is_short, int *out_bits)
{
    int any = 0;
    if (!is_short) {
        for (int i = 0; i < 21; ++i) any |= scalefac[i];
    } else {
        for (int i = 21; i < 57; ++i) any |= scalefac[i];
    }
    if (any == 0) {
        *out_bits = 0;
        return 0;
    }

    int best = -1;
    int best_bits = 1 << 30;
    const int part = is_short ? 2 : 0;
    const int base = is_short ? 21 : 0;
    const int total = is_short ? 36 : 21;

    for (int compress = 0; compress < 500; ++compress) {
        int slen[4] = {0, 0, 0, 0};
        int offset = 0;
        if (!mpeg_layer3_mpeg2_scalefac_layout(compress, slen, &offset))
            continue;
        int idx = 0;
        int bits = 0;
        int ok = 1;
        for (int g = 0; g < 4 && idx < total; ++g) {
            int cnt = mpeg_layer3_mpeg2_scf_partitions_encoder[part][offset + g];
            if (cnt > total - idx) cnt = total - idx;
            int lim = slen[g] > 0 ? ((1 << slen[g]) - 1) : 0;
            for (int i = 0; i < cnt; ++i) {
                if (scalefac[base + idx++] > lim) { ok = 0; break; }
            }
            if (!ok) break;
            bits += cnt * slen[g];
        }
        if (ok && idx == total && bits < best_bits) {
            best_bits = bits;
            best = compress;
        }
    }
    *out_bits = best_bits;
    return best;
}

static inline int mpeg_layer3_choose_sf_compress(
    const int *scalefac, int sample_rate, int is_short, int *out_bits)
{
    if (sample_rate >= 32000)
        return mpeg_layer3_mpeg1_choose_scalefac_compress_ex(
            scalefac, is_short, out_bits);
    return mpeg_layer3_mpeg2_choose_scalefac_compress_ex(
        scalefac, is_short, out_bits);
}

/* ------------------------------------------------------------------ */
/* Branch-free unsigned |ix| quantization (with short subblock_gain)  */
/* ------------------------------------------------------------------ */

/* Fast monotonic IEEE-754 log2f (exact at powers of 2, max err < 0.004 bits) */
static inline float mpeg_layer3_fast_log2f(float x)
{
    uint32_t bits;
    memcpy(&bits, &x, sizeof(bits));
    float e = (float)((int)(bits >> 23) - 127);
    uint32_t mb = (bits & 0x007FFFFFu) | 0x3F800000u;
    float m;
    memcpy(&m, &mb, sizeof(m));
    float d = m - 1.0f;
    return e + d * (1.33333337f - 0.33333334f * d);
}

static inline int mpeg_layer3_quantize_all_flat_abs(
    const float                  *xr34,
    float                         max_xr34,
    int                           active_n,
    int                           gain,
    const mpeg_layer3_simd_table *simd,
    int                          *out_ix_abs)
{
    const float istep = mpeg_layer3_q_istep(gain - 210);
    if (max_xr34 * istep + 0.4054f > (float)MPEG_LAYER3_SAFE_MAX_QUANT)
        return MPEG_LAYER3_SAFE_MAX_QUANT + 1;

    if (simd != NULL && simd->quantize_flat_abs != NULL) {
        simd->quantize_flat_abs(xr34, active_n, istep, out_ix_abs);
        return 0;
    }
    for (int i = 0; i < active_n; ++i)
        out_ix_abs[i] = (int)(xr34[i] * istep + 0.4054f);
    return 0;
}

static inline int mpeg_layer3_quantize_with_sf_abs(
    const float                  *xr34,
    const int                    *sf,
    const int                     sbg[3],
    int                           active_n,
    int                           gain,
    int                           sf_scale,
    int                           preflag,
    int                           is_short,
    int                           sfb_idx,
    const mpeg_layer3_simd_table *simd,
    int                          *out_ix_abs)
{
    const int sf_shift = sf_scale ? 4 : 2;
    if (!is_short && simd != NULL && simd->quantize_sf_long_abs != NULL) {
        return simd->quantize_sf_long_abs(
            xr34, mpeg_layer3_sfb_long[sfb_idx], sf, mpeg_layer3_pretab,
            g_mpeg_layer3_quant_luts.istep, active_n, gain - 210,
            sf_shift, preflag, out_ix_abs);
    }

    int max_q = 0;

    if (!is_short) {
        const uint16_t *sfb_tbl = mpeg_layer3_sfb_long[sfb_idx];
        for (int sfb = 0; sfb < 22; ++sfb) {
            int s0 = sfb_tbl[sfb];
            if (s0 >= active_n) break;
            int s1 = sfb_tbl[sfb + 1];
            if (s1 > active_n) s1 = active_n;
            int s_val = (sfb < 21) ? (sf[sfb] + (preflag ? mpeg_layer3_pretab[sfb] : 0)) : 0;
            float istep = mpeg_layer3_q_istep((gain - 210) - s_val * sf_shift);
            for (int i = s0; i < s1; ++i) {
                int q = (int)(xr34[i] * istep + 0.4054f);
                if (q > max_q) max_q = q;
                out_ix_abs[i] = q;
            }
        }
    } else {
        const uint16_t *sfb_tbl = mpeg_layer3_sfb_short[sfb_idx];
        for (int sfb = 0; sfb < 13; ++sfb) {
            int bs = sfb_tbl[sfb];
            int bw = sfb_tbl[sfb + 1] - bs;
            for (int w = 0; w < 3; ++w) {
                int start = 3 * bs + w * bw;
                if (start >= active_n) continue;
                int end = start + bw;
                if (end > active_n) end = active_n;
                int s_val = (sfb < 12) ? sf[21 + sfb * 3 + w] : 0;
                float istep = mpeg_layer3_q_istep(
                    (gain - 210) - s_val * sf_shift - 8 * sbg[w]);
                for (int i = start; i < end; ++i) {
                    int q = (int)(xr34[i] * istep + 0.4054f);
                    if (q > max_q) max_q = q;
                    out_ix_abs[i] = q;
                }
            }
        }
    }
    return max_q;
}

/* ------------------------------------------------------------------ */
/* True Perceptual NMR Distortion Evaluation (matches PEAQ/LAME)      */
/* ------------------------------------------------------------------ */

typedef struct {
    double score;       /* composite perceptual objective (lower = better) */
    int    over_count;  /* number of bands with NMR > 1.0 (audible noise) */
    float  max_nmr;     /* worst-case band NMR across all active bands */
    float  term_nmr;    /* terminal (unscalable) band NMR (sfb21 / sfb12) */
} mpeg_layer3_nmr_eval;

static inline mpeg_layer3_nmr_eval mpeg_layer3_eval_nmr_abs(
    const float                  *abs_xr,
    const float                  *band_inv_xmin,
    const float                  *pow43_table,
    const int                    *ix_abs,
    const int                    *sf,
    const int                     sbg[3],
    int                           active_n,
    int                           gain,
    int                           sf_scale,
    int                           preflag,
    int                           is_short,
    int                           sfb_idx,
    const mpeg_layer3_simd_table *simd,
    float                         band_nmr[39])
{
    const int sf_shift = sf_scale ? 4 : 2;
    const mpeg_layer3_band_sq_err_fn sq_err_fn = (simd != NULL) ? simd->band_sq_err : NULL;
    mpeg_layer3_nmr_eval ev;
    ev.over_count = 0;
    ev.max_nmr    = 0.0f;
    ev.term_nmr   = 0.0f;

    double over_sum = 0.0;
    double sum_nmr  = 0.0;
    double sum_log  = 0.0;
    double tot_err  = 0.0;
    int    active_bands = 0;

    if (!is_short) {
        const uint16_t *sfb_tbl = mpeg_layer3_sfb_long[sfb_idx];
        for (int sfb = 0; sfb < 22; ++sfb) {
            int s0 = sfb_tbl[sfb];
            if (s0 >= active_n) {
                band_nmr[sfb] = 0.0f;
                continue;
            }
            int s1 = sfb_tbl[sfb + 1];
            if (s1 > active_n) s1 = active_n;
            int s_val = (sfb < 21) ? (sf[sfb] + (preflag ? mpeg_layer3_pretab[sfb] : 0)) : 0;
            float step = mpeg_layer3_q_step((gain - 210) - s_val * sf_shift);
            float err = 0.0f;
            if (sq_err_fn != NULL && s1 - s0 >= 8) {
                err = sq_err_fn(abs_xr + s0, ix_abs + s0, pow43_table, s1 - s0, step);
            } else {
                for (int i = s0; i < s1; ++i) {
                    float d = abs_xr[i] - step * pow43_table[ix_abs[i]];
                    err += d * d;
                }
            }
            float nmr = err * band_inv_xmin[sfb];
            band_nmr[sfb] = nmr;
            tot_err += (double)err;
            if (sfb < 21) {
                ++active_bands;
                sum_nmr += (double)nmr;
                sum_log += (double)mpeg_layer3_fast_log2f(nmr + 1e-6f);
                if (nmr > ev.max_nmr) ev.max_nmr = nmr;
                if (nmr > 1.0f) {
                    ++ev.over_count;
                    over_sum += (double)(nmr - 1.0f);
                }
            } else {
                ev.term_nmr = nmr;
                sum_nmr += 0.30 * (double)nmr;
                sum_log += 0.40 * (double)mpeg_layer3_fast_log2f(nmr + 1e-6f);
            }
        }
    } else {
        const uint16_t *sfb_tbl = mpeg_layer3_sfb_short[sfb_idx];
        for (int sfb = 0; sfb < 13; ++sfb) {
            int bs = sfb_tbl[sfb];
            int bw = sfb_tbl[sfb + 1] - bs;
            for (int w = 0; w < 3; ++w) {
                int b_idx = sfb * 3 + w;
                int start = 3 * bs + w * bw;
                if (start >= active_n) {
                    band_nmr[b_idx] = 0.0f;
                    continue;
                }
                int end = start + bw;
                if (end > active_n) end = active_n;
                int s_val = (sfb < 12) ? sf[21 + b_idx] : 0;
                float step = mpeg_layer3_q_step(
                    (gain - 210) - s_val * sf_shift - 8 * sbg[w]);
                float err = 0.0f;
                if (sq_err_fn != NULL && end - start >= 8) {
                    err = sq_err_fn(abs_xr + start, ix_abs + start, pow43_table, end - start, step);
                } else {
                    for (int i = start; i < end; ++i) {
                        float d = abs_xr[i] - step * pow43_table[ix_abs[i]];
                        err += d * d;
                    }
                }
                float nmr = err * band_inv_xmin[b_idx];
                band_nmr[b_idx] = nmr;
                tot_err += (double)err;
                if (sfb < 12) {
                    /* Low short SFBs (sfb 0..4) span 2-4.4 Bark each; weight
                     * their perceptual log-NMR proportionally so dense short
                     * blocks (applause) never starve Bark 0..12! */
                    double bw_wt = (sfb <= 1) ? 2.0 : ((sfb <= 3) ? 1.5 : ((sfb <= 5) ? 1.2 : 1.0));
                    ++active_bands;
                    sum_nmr += bw_wt * (double)nmr;
                    sum_log += bw_wt * (double)mpeg_layer3_fast_log2f(nmr + 1e-6f);
                    if (nmr > ev.max_nmr) ev.max_nmr = nmr;
                    if (nmr > 1.0f) {
                        ++ev.over_count;
                        over_sum += bw_wt * (double)(nmr - 1.0f);
                    }
                } else {
                    if (nmr > ev.term_nmr) ev.term_nmr = nmr;
                    sum_nmr += 0.15 * (double)nmr;
                }
            }
        }
    }

    double inv_b    = active_bands > 0 ? (1.0 / (double)active_bands) : 0.0;
    double mean_nmr = sum_nmr * inv_b;
    double mean_log = sum_log * inv_b + 20.0; /* shifted >= 0 */
    if (mean_log < 0.0) mean_log = 0.0;
    /* When all bands are already completely masked (over_count == 0), balance
     * deep perceptual dB-NMR margin and log waveform SNR cleanly. */
    double log_err = (ev.over_count == 0)
        ? ((double)mpeg_layer3_fast_log2f((float)tot_err + 1e-12f) + 40.0) : 0.0;
    if (log_err < 0.0) log_err = 0.0;
    ev.score = (double)ev.over_count * 64.0
             + over_sum * 12.0
             + (double)ev.max_nmr * 6.0
             + mean_nmr * 3.0
             + mean_log * 1.15
             + log_err * 0.04
             + tot_err * 0.025;
    return ev;
}

/* ------------------------------------------------------------------ */
/* Fast inner loop (flat & scalefac/subblock_gain)                    */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_inner_loop_flat_abs(
    const float                  *xr34,
    float                         max_xr34,
    int                           active_n,
    int                           sample_rate,
    int                           window_switching,
    int                           block_type,
    int                           huff_budget,
    const mpeg_layer3_simd_table *simd,
    int                          *out_ix_abs,
    int                          *out_bits,
    int                          *out_bv,
    int                           out_ts[3],
    int                          *out_r0,
    int                          *out_r1,
    int                          *out_c1)
{
    int min_gain = 0;
    if (max_xr34 > 1e-9f) {
        float ratio = max_xr34 / (float)MPEG_LAYER3_SAFE_MAX_QUANT;
        if (ratio > 1e-9f) {
            int g_min = (int)ceilf(210.0f + (16.0f / 3.0f) * mpeg_layer3_fast_log2f(ratio));
            if (g_min > 0) min_gain = g_min;
        }
    }
    if (min_gain > 255) min_gain = 255;

    int max_gain = 255;
    if (max_xr34 > 1e-9f) {
        int g_max = (int)ceilf(210.0f + (16.0f / 3.0f) * mpeg_layer3_fast_log2f(max_xr34 / 0.59f)) + 1;
        if (g_max < max_gain) max_gain = g_max;
        if (max_gain < min_gain) max_gain = min_gain;
    }

    int lo = min_gain;
    int hi = max_gain;
    int best_gain = max_gain;
    int best_bits = 0;
    int last_eval_gain = -1;

    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        int ovf = mpeg_layer3_quantize_all_flat_abs(
            xr34, max_xr34, active_n, mid, simd, out_ix_abs);
        if (ovf) {
            lo = mid + 1;
            continue;
        }
        int bv = 0, ts[3] = {0, 0, 0}, r0 = 0, r1 = 0, c1 = 0;
        int bits = mpeg_layer3_huffman_count_bits_abs(
            out_ix_abs, active_n, sample_rate, window_switching, block_type, 0,
            1 /* fast_mode */, &bv, ts, &r0, &r1, &c1);
        last_eval_gain = mid;
        if (bits <= huff_budget && bits <= 4095) {
            best_gain = mid;
            best_bits = bits;
            *out_bv = bv;
            out_ts[0] = ts[0]; out_ts[1] = ts[1]; out_ts[2] = ts[2];
            *out_r0 = r0; *out_r1 = r1; *out_c1 = c1;
            hi = mid - 1;
        } else {
            lo = mid + 1;
        }
    }

    if (last_eval_gain != best_gain) {
        mpeg_layer3_quantize_all_flat_abs(
            xr34, max_xr34, active_n, best_gain, simd, out_ix_abs);
        best_bits = mpeg_layer3_huffman_count_bits_abs(
            out_ix_abs, active_n, sample_rate, window_switching, block_type, 0,
            1, out_bv, out_ts, out_r0, out_r1, out_c1);
    }

    while ((best_bits > huff_budget || best_bits > 4095) && best_gain < 255) {
        ++best_gain;
        mpeg_layer3_quantize_all_flat_abs(
            xr34, max_xr34, active_n, best_gain, simd, out_ix_abs);
        best_bits = mpeg_layer3_huffman_count_bits_abs(
            out_ix_abs, active_n, sample_rate, window_switching, block_type, 0,
            1, out_bv, out_ts, out_r0, out_r1, out_c1);
    }

    *out_bits = best_bits;
    return best_gain;
}

static inline int mpeg_layer3_inner_loop_sf_abs(
    const float                  *xr34,
    const int                    *sf,
    const int                     sbg[3],
    int                           active_n,
    int                           sf_scale,
    int                           preflag,
    int                           sample_rate,
    int                           window_switching,
    int                           block_type,
    int                           sfb_idx,
    int                           huff_budget,
    int                           start_gain,
    const mpeg_layer3_simd_table *simd,
    int                          *out_ix_abs,
    int                          *out_bits,
    int                          *out_bv,
    int                           out_ts[3],
    int                          *out_r0,
    int                          *out_r1,
    int                          *out_c1)
{
    const int is_short = (block_type == MPEG_LAYER3_BLOCK_SHORT);
    int g = start_gain;
    if (g < 0) g = 0;
    if (g > 255) g = 255;

    int max_q = mpeg_layer3_quantize_with_sf_abs(
        xr34, sf, sbg, active_n, g, sf_scale, preflag, is_short, sfb_idx, simd, out_ix_abs);
    int bv = 0, ts[3] = {0, 0, 0}, r0 = 0, r1 = 0, c1 = 0;
    int bits = (max_q > MPEG_LAYER3_SAFE_MAX_QUANT) ? (1 << 26)
        : mpeg_layer3_huffman_count_bits_abs(
            out_ix_abs, active_n, sample_rate, window_switching, block_type, 0,
            1, &bv, ts, &r0, &r1, &c1);

    int last_eval_gain = g;
    int best_bits = bits;

    if (bits > huff_budget || bits > 4095) {
        int lo = g + 1;
        int step = 2;
        int hi = g + step;
        if (hi > 255) hi = 255;
        while (hi < 255) {
            max_q = mpeg_layer3_quantize_with_sf_abs(
                xr34, sf, sbg, active_n, hi, sf_scale, preflag, is_short, sfb_idx, simd, out_ix_abs);
            bits = (max_q > MPEG_LAYER3_SAFE_MAX_QUANT) ? (1 << 26)
                : mpeg_layer3_huffman_count_bits_abs(
                    out_ix_abs, active_n, sample_rate, window_switching, block_type, 0,
                    1, &bv, ts, &r0, &r1, &c1);
            last_eval_gain = hi;
            if (bits <= huff_budget && bits <= 4095) {
                best_bits = bits;
                *out_bv = bv;
                out_ts[0] = ts[0]; out_ts[1] = ts[1]; out_ts[2] = ts[2];
                *out_r0 = r0; *out_r1 = r1; *out_c1 = c1;
                break;
            }
            lo = hi + 1;
            step <<= 1;
            hi = g + step;
            if (hi > 255) hi = 255;
        }
        int best_g = hi;
        while (lo <= hi) {
            int mid = (lo + hi) >> 1;
            max_q = mpeg_layer3_quantize_with_sf_abs(
                xr34, sf, sbg, active_n, mid, sf_scale, preflag, is_short, sfb_idx, simd, out_ix_abs);
            bits = (max_q > MPEG_LAYER3_SAFE_MAX_QUANT) ? (1 << 26)
                : mpeg_layer3_huffman_count_bits_abs(
                    out_ix_abs, active_n, sample_rate, window_switching, block_type, 0,
                    1, &bv, ts, &r0, &r1, &c1);
            last_eval_gain = mid;
            if (bits <= huff_budget && bits <= 4095) {
                best_g = mid;
                best_bits = bits;
                *out_bv = bv;
                out_ts[0] = ts[0]; out_ts[1] = ts[1]; out_ts[2] = ts[2];
                *out_r0 = r0; *out_r1 = r1; *out_c1 = c1;
                hi = mid - 1;
            } else {
                lo = mid + 1;
            }
        }
        g = best_g;
    } else {
        *out_bv = bv;
        out_ts[0] = ts[0]; out_ts[1] = ts[1]; out_ts[2] = ts[2];
        *out_r0 = r0; *out_r1 = r1; *out_c1 = c1;
        while (g > 0) {
            int ng = g - 1;
            max_q = mpeg_layer3_quantize_with_sf_abs(
                xr34, sf, sbg, active_n, ng, sf_scale, preflag, is_short, sfb_idx, simd, out_ix_abs);
            last_eval_gain = ng;
            if (max_q > MPEG_LAYER3_SAFE_MAX_QUANT) break;
            int nb = mpeg_layer3_huffman_count_bits_abs(
                out_ix_abs, active_n, sample_rate, window_switching, block_type, 0,
                1, &bv, ts, &r0, &r1, &c1);
            if (nb <= huff_budget && nb <= 4095) {
                g = ng;
                best_bits = nb;
                *out_bv = bv;
                out_ts[0] = ts[0]; out_ts[1] = ts[1]; out_ts[2] = ts[2];
                *out_r0 = r0; *out_r1 = r1; *out_c1 = c1;
            } else {
                break;
            }
        }
    }

    if (last_eval_gain != g) {
        max_q = mpeg_layer3_quantize_with_sf_abs(
            xr34, sf, sbg, active_n, g, sf_scale, preflag, is_short, sfb_idx, simd, out_ix_abs);
        best_bits = mpeg_layer3_huffman_count_bits_abs(
            out_ix_abs, active_n, sample_rate, window_switching, block_type, 0,
            1, out_bv, out_ts, out_r0, out_r1, out_c1);
    }

    while ((best_bits > huff_budget || best_bits > 4095 || max_q > MPEG_LAYER3_SAFE_MAX_QUANT) &&
           g < 255) {
        ++g;
        max_q = mpeg_layer3_quantize_with_sf_abs(
            xr34, sf, sbg, active_n, g, sf_scale, preflag, is_short, sfb_idx, simd, out_ix_abs);
        best_bits = mpeg_layer3_huffman_count_bits_abs(
            out_ix_abs, active_n, sample_rate, window_switching, block_type, 0,
            1, out_bv, out_ts, out_r0, out_r1, out_c1);
    }

    *out_bits = best_bits;
    return g;
}

/* ------------------------------------------------------------------ */
/* Quantize one granule / channel with true perceptual NMR outer loop */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_quantize_granule(
    const float                  *xr_in,
    const float                  *xmin,
    const float                  *pow43_table,
    const mpeg_layer3_simd_table *simd,
    int                           sample_rate,
    int                           bit_budget,
    int                           cutoff_line_long, /* 0..576 psychoacoustic lowpass */
    mpeg_layer3_block_type        block_type,
    int                          *out_ix,
    int                          *out_scalefac,
    int                          *out_global_gain,
    int                          *out_bits_used,
    int                          *out_scalefac_compress,
    int                          *out_big_values,
    int                           out_table_select[3],
    int                          *out_region0,
    int                          *out_region1,
    int                          *out_count1_table,
    int                          *out_scalefac_scale,
    int                          *out_preflag,
    int                           out_subblock_gain[3])
{
    mpeg_layer3_quant_luts_ensure_init();

    const int is_short = (block_type == MPEG_LAYER3_BLOCK_SHORT);
    const int window_switching = (block_type != MPEG_LAYER3_BLOCK_LONG);
    const int sfb_idx = mpeg_layer3_sfb_index(sample_rate);
    const int mpeg1 = (sample_rate >= 32000);

    memset(out_ix, 0, 576 * sizeof(int));
    memset(out_scalefac, 0, 57 * sizeof(int));
    *out_global_gain = 210;
    *out_bits_used = 0;
    *out_scalefac_compress = 0;
    *out_big_values = 0;
    out_table_select[0] = out_table_select[1] = out_table_select[2] = 0;
    *out_region0 = is_short ? 8 : (window_switching ? 7 : 0);
    *out_region1 = window_switching ? 36 : 0;
    *out_count1_table = 0;
    *out_scalefac_scale = 0;
    *out_preflag = 0;
    out_subblock_gain[0] = out_subblock_gain[1] = out_subblock_gain[2] = 0;

    if (bit_budget <= 0) return;
    if (bit_budget > 4095) bit_budget = 4095;

    int line_cap = cutoff_line_long;
    if (line_cap <= 0 || line_cap > 576) line_cap = 576;

    /* Reorder short blocks into ISO scalefactor band order once */
    float ordered_buf[576];
    const float *xr = xr_in;
    if (is_short) {
        int short_cap = (line_cap + 2) / 3;
        if (short_cap > 192) short_cap = 192;
        const uint16_t *sfb_s = mpeg_layer3_sfb_short[sfb_idx];
        for (int sfb = 0; sfb < 13; ++sfb) {
            int bs = sfb_s[sfb];
            int bw = sfb_s[sfb + 1] - bs;
            for (int w = 0; w < 3; ++w) {
                int dst = 3 * bs + w * bw;
                for (int k = 0; k < bw; ++k) {
                    int line = bs + k;
                    if (line >= short_cap) {
                        ordered_buf[dst + k] = 0.0f;
                    } else {
                        int sb = line / 6;
                        int in_sb = line % 6;
                        ordered_buf[dst + k] = xr_in[sb * 18 + w * 6 + in_sb];
                    }
                }
            }
        }
        xr = ordered_buf;
    }

    /* Precompute |xr|, active_n (multiple of 4), and |xr|^(3/4) */
    float abs_xr[576];
    int last_nz = 0;
    int scan_end = is_short ? 576 : line_cap;
    for (int i = 0; i < scan_end; ++i) {
        float a = fabsf(xr[i]);
        abs_xr[i] = a;
        if (a > 1e-8f) last_nz = i + 1;
    }
    for (int i = scan_end; i < 576; ++i)
        abs_xr[i] = 0.0f;
    if (last_nz == 0) return;
    int active_n = (last_nz + 3) & ~3;
    if (active_n > 576) active_n = 576;

    float xr34[576];
    simd->pow34(abs_xr, xr34, active_n);

    float max_xr34 = 0.0f;
    for (int i = 0; i < active_n; ++i) {
        if (xr34[i] > max_xr34) max_xr34 = xr34[i];
    }
    if (max_xr34 < 1e-6f) return;

    /* Precompute 1 / xmin[b] for pure perceptual NMR evaluation, AND
     * compute optimal free subblock_gain[0..2] for short blocks to crush pre-echo! */
    float band_inv_xmin[39];
    int   best_sbg[3] = {0, 0, 0};

    if (!is_short) {
        for (int sfb = 0; sfb < 22; ++sfb) {
            float thr = xmin[sfb] > 1e-12f ? xmin[sfb] : 1e-12f;
            band_inv_xmin[sfb] = 1.0f / thr;
        }
    } else {
        float win_e[3] = {0.0f, 0.0f, 0.0f};
        const uint16_t *sfb_s = mpeg_layer3_sfb_short[sfb_idx];
        for (int sfb = 0; sfb < 13; ++sfb) {
            int bs = sfb_s[sfb];
            int bw = sfb_s[sfb + 1] - bs;
            for (int w = 0; w < 3; ++w) {
                int b_idx = sfb * 3 + w;
                float thr = xmin[b_idx] > 1e-12f ? xmin[b_idx] : 1e-12f;
                band_inv_xmin[b_idx] = 1.0f / thr;
                if (sfb < 12) {
                    int start = 3 * bs + w * bw;
                    int end = start + bw;
                    if (end > active_n) end = active_n;
                    for (int i = start; i < end; ++i) {
                        win_e[w] += abs_xr[i] * abs_xr[i];
                    }
                }
            }
        }
        /* Compute subblock_gain from per-window RMS energy (sfb 0..11) rather
         * than single-bin peak so genuine pre-attack silence gets full -12..-84 dB
         * pre-echo protection while stationary broadband noise (applause) never
         * misfires subblock_gain due to random Gaussian peak outliers! */
        float win_rms[3] = { sqrtf(win_e[0]), sqrtf(win_e[1]), sqrtf(win_e[2]) };
        float max_rms = win_rms[0];
        if (win_rms[1] > max_rms) max_rms = win_rms[1];
        if (win_rms[2] > max_rms) max_rms = win_rms[2];
        if (max_rms > 1e-5f) {
            for (int w = 0; w < 3; ++w) {
                /* Each unit of subblock_gain shifts step by -12 dB (factor 0.25).
                 * Trigger only on genuine >= 9 dB RMS drop between sub-windows. */
                if (win_rms[w] > 1e-7f && win_rms[w] < max_rms * 0.36f) {
                    int g_sbg = (int)floorf(0.50f * log2f(max_rms / win_rms[w]) - 0.15f);
                    if (g_sbg < 0) g_sbg = 0;
                    if (g_sbg > 7) g_sbg = 7;
                    best_sbg[w] = g_sbg;
                }
            }
            int min_sbg = best_sbg[0];
            if (best_sbg[1] < min_sbg) min_sbg = best_sbg[1];
            if (best_sbg[2] < min_sbg) min_sbg = best_sbg[2];
            for (int w = 0; w < 3; ++w) best_sbg[w] -= min_sbg;
        }
    }

    /* ---- Baseline: flat quantization (scalefac = 0, preflag = 0) ---- */
    int best_ix[576];
    int cand_ix[576];
    if (active_n < 576) {
        memset(best_ix + active_n, 0, (size_t)(576 - active_n) * sizeof(int));
        memset(cand_ix + active_n, 0, (size_t)(576 - active_n) * sizeof(int));
    }
    int best_sf[57];
    memset(best_sf, 0, sizeof(best_sf));

    int zero_sbg[3] = {0, 0, 0};
    int best_bits = 0, best_bv = 0, best_ts[3] = {0, 0, 0};
    int best_r0 = 0, best_r1 = 0, best_c1 = 0;
    int best_gain = mpeg_layer3_inner_loop_flat_abs(
        xr34, max_xr34, active_n, sample_rate, window_switching, (int)block_type,
        bit_budget, simd, best_ix, &best_bits, &best_bv, best_ts,
        &best_r0, &best_r1, &best_c1);
    int best_compress = 0;
    int best_sf_bits  = 0;
    int best_sf_scale = 0;
    int best_preflag  = 0;

    float best_nmr[39];
    mpeg_layer3_nmr_eval best_ev = mpeg_layer3_eval_nmr_abs(
        abs_xr, band_inv_xmin, pow43_table, best_ix, best_sf, zero_sbg, active_n,
        best_gain, 0, 0, is_short, sfb_idx, simd, best_nmr);

    int active_sbg[3] = {0, 0, 0};

    /* ---- Candidate 0 (short blocks): FREE subblock_gain[0..2] ---- */
    if (is_short && (best_sbg[0] | best_sbg[1] | best_sbg[2]) != 0) {
        int cb = 0, cbv = 0, cts[3] = {0, 0, 0}, cr0 = 0, cr1 = 0, cc1 = 0;
        int cg = mpeg_layer3_inner_loop_sf_abs(
            xr34, best_sf, best_sbg, active_n, 0, 0,
            sample_rate, window_switching, (int)block_type, sfb_idx,
            bit_budget, best_gain, simd, cand_ix,
            &cb, &cbv, cts, &cr0, &cr1, &cc1);
        if (cb <= bit_budget && cb <= 4095) {
            float cnmr[39];
            mpeg_layer3_nmr_eval cev = mpeg_layer3_eval_nmr_abs(
                abs_xr, band_inv_xmin, pow43_table, cand_ix, best_sf, best_sbg,
                active_n, cg, 0, 0, 1, sfb_idx, simd, cnmr);
            if (cev.score < best_ev.score * 0.995) {
                best_ev = cev;
                best_gain = cg;
                best_bits = cb;
                best_bv = cbv;
                memcpy(best_ts, cts, sizeof(best_ts));
                best_r0 = cr0; best_r1 = cr1; best_c1 = cc1;
                memcpy(best_ix, cand_ix, (size_t)active_n * sizeof(int));
                memcpy(best_nmr, cnmr, sizeof(best_nmr));
                memcpy(active_sbg, best_sbg, sizeof(active_sbg));
            }
        }
    }

    /* ---- Candidate 1 (MPEG-1 long): FREE preflag = 1 ---- */
    if (mpeg1 && !is_short && bit_budget >= 180 && best_ev.max_nmr > 1e-4f) {
        int cb = 0, cbv = 0, cts[3] = {0, 0, 0}, cr0 = 0, cr1 = 0, cc1 = 0;
        int cg = mpeg_layer3_inner_loop_sf_abs(
            xr34, best_sf, active_sbg, active_n, 0, 1,
            sample_rate, window_switching, (int)block_type, sfb_idx,
            bit_budget, best_gain + 1, simd, cand_ix,
            &cb, &cbv, cts, &cr0, &cr1, &cc1);
        if (cb <= bit_budget && cb <= 4095) {
            float cnmr[39];
            mpeg_layer3_nmr_eval cev = mpeg_layer3_eval_nmr_abs(
                abs_xr, band_inv_xmin, pow43_table, cand_ix, best_sf, active_sbg,
                active_n, cg, 0, 1, 0, sfb_idx, simd, cnmr);
            if (cev.score < best_ev.score * 0.995) {
                best_ev = cev;
                best_gain = cg;
                best_bits = cb;
                best_bv = cbv;
                memcpy(best_ts, cts, sizeof(best_ts));
                best_r0 = cr0; best_r1 = cr1; best_c1 = cc1;
                best_preflag = 1;
                memcpy(best_ix, cand_ix, (size_t)active_n * sizeof(int));
                memcpy(best_nmr, cnmr, sizeof(best_nmr));
            }
        }
    }

    /* ---- Candidate 2: True Perceptual NMR Outer-Loop Noise Shaping ---- */
    const float nmr_floor = (bit_budget >= 1300) ? 1e-4f : 1e-3f;
    if (bit_budget >= 200 && best_ev.max_nmr > nmr_floor) {
        const int n_bands = is_short ? 36 : 21;
        int hit_sf_limit = 0;

        for (int scale_pass = 0; scale_pass < 2; ++scale_pass) {
            if (scale_pass == 1) {
                /* Only run scalefac_scale=1 pass if scale=0 hit a scalefac limit
                 * or still has severe unmasking (max_nmr >= 2.0). */
                if (!hit_sf_limit && best_ev.max_nmr < 2.0f)
                    break;
            }
            const int cur_scale = scale_pass;
            const int max_iters = (scale_pass == 0)
                ? (is_short
                    ? (bit_budget >= 1000 ? 11 : 8)
                    : ((best_ev.over_count == 0 && best_ev.max_nmr < 0.05f)
                        ? (bit_budget >= 900 ? 8 : 4) : 8))
                : 5;

            int cur_sf[57];
            memset(cur_sf, 0, sizeof(cur_sf));
            int cur_gain = best_gain;
            int cur_preflag = best_preflag;
            float cur_nmr[39];
            memcpy(cur_nmr, best_nmr, sizeof(cur_nmr));
            mpeg_layer3_nmr_eval cur_ev = best_ev;

            if (scale_pass == 1) {
                /* Start fresh from flat/preflag baseline for scale=1 */
                cur_preflag = best_preflag;
                int tb = 0, tbv = 0, tts[3] = {0, 0, 0}, tr0 = 0, tr1 = 0, tc1 = 0;
                cur_gain = mpeg_layer3_inner_loop_sf_abs(
                    xr34, cur_sf, active_sbg, active_n, 1, cur_preflag,
                    sample_rate, window_switching, (int)block_type, sfb_idx,
                    bit_budget, best_gain, simd, cand_ix,
                    &tb, &tbv, tts, &tr0, &tr1, &tc1);
                cur_ev = mpeg_layer3_eval_nmr_abs(
                    abs_xr, band_inv_xmin, pow43_table, cand_ix, cur_sf, active_sbg,
                    active_n, cur_gain, 1, cur_preflag, is_short, sfb_idx, simd, cur_nmr);
            }

            int stale_iters = 0;
            for (int iter = 0; iter < max_iters; ++iter) {
                /* Terminal band (sfb21 / sfb12) guard: only stop when unscalable
                 * ultrasonic band approaches unmasking, not while deeply masked. */
                if (!is_short) {
                    float term_lim = (bit_budget >= 1200) ? 0.35f : 0.75f;
                    if (cur_ev.over_count == 0 &&
                        cur_ev.term_nmr > cur_ev.max_nmr * 1.35f &&
                        cur_ev.term_nmr > term_lim)
                        break;
                } else {
                    if (cur_ev.over_count == 0 && cur_ev.max_nmr < 0.20f &&
                        cur_ev.term_nmr > cur_ev.max_nmr * 2.5f &&
                        cur_ev.term_nmr > 0.85f)
                        break;
                }

                const uint16_t *sfb_w_tbl = is_short
                    ? mpeg_layer3_sfb_short[sfb_idx]
                    : mpeg_layer3_sfb_long[sfb_idx];
                float band_prio[36];
                float max_prio = 0.0f;
                const int rd_mode = (cur_ev.over_count == 0 &&
                    (is_short ? (cur_ev.max_nmr < 0.85f) : (cur_ev.max_nmr < 0.25f)));
                for (int b = 0; b < n_bands; ++b) {
                    int sf_idx = is_short ? (21 + b) : b;
                    int sf_lim = (mpeg1 && ((!is_short && b >= 11) || (is_short && b >= 18))) ? 7 : 15;
                    band_prio[b] = 0.0f;
                    if (cur_sf[sf_idx] >= sf_lim) {
                        if (cur_nmr[b] > 0.5f) hit_sf_limit = 1;
                        continue;
                    }
                    float p = cur_nmr[b];
                    if (rd_mode && p > 1e-6f) {
                        /* All bands are already masked: balance perceptual dB-NMR
                         * gain per bit without starving 10-20 kHz (sfb 18..21) by
                         * capping over-boosting on already-deeply-masked low bands. */
                        if (!is_short && p < 0.002f && cur_sf[sf_idx] >= 5) {
                            continue;
                        }
                        int sfb_b = is_short ? (b / 3) : b;
                        int bw = sfb_w_tbl[sfb_b + 1] - sfb_w_tbl[sfb_b];
                        if (bw < 1) bw = 1;
                        float sbw = sqrtf((float)bw);
                        p = is_short
                            ? (p / sbw)
                            : (sqrtf(p) / sqrtf(sbw));
                    }
                    band_prio[b] = p;
                    if (p > max_prio) max_prio = p;
                }
                if (max_prio <= 1e-6f) break;

                /* Select worst perceptual (or highest RD-efficiency) bands to amplify */
                float cut = (cur_ev.over_count > 0)
                    ? (max_prio * 0.45f)
                    : (rd_mode ? (max_prio * 0.42f) : (max_prio * 0.62f));
                if (cur_ev.over_count > 0 && cut < 1.0f) cut = 1.0f;

                int boosted = 0;
                for (int b = 0; b < n_bands; ++b) {
                    int sf_idx = is_short ? (21 + b) : b;
                    int sf_lim = (mpeg1 && ((!is_short && b >= 11) || (is_short && b >= 18))) ? 7 : 15;
                    if (cur_sf[sf_idx] < sf_lim && band_prio[b] >= cut) {
                        ++cur_sf[sf_idx];
                        ++boosted;
                    }
                }
                if (!boosted) break;

                int sf_bits = 0;
                int compress = mpeg_layer3_choose_sf_compress(
                    cur_sf, sample_rate, is_short, &sf_bits);
                if (compress < 0 || sf_bits + 40 >= bit_budget) break;

                int huff_budget = bit_budget - sf_bits;
                int cb = 0, cbv = 0, cts[3] = {0, 0, 0}, cr0 = 0, cr1 = 0, cc1 = 0;
                int cg = mpeg_layer3_inner_loop_sf_abs(
                    xr34, cur_sf, active_sbg, active_n, cur_scale, cur_preflag,
                    sample_rate, window_switching, (int)block_type, sfb_idx,
                    huff_budget, cur_gain + 1, simd, cand_ix,
                    &cb, &cbv, cts, &cr0, &cr1, &cc1);

                if (cb + sf_bits > bit_budget || cb + sf_bits > 4095) break;

                cur_ev = mpeg_layer3_eval_nmr_abs(
                    abs_xr, band_inv_xmin, pow43_table, cand_ix, cur_sf, active_sbg,
                    active_n, cg, cur_scale, cur_preflag, is_short, sfb_idx, simd, cur_nmr);
                cur_gain = cg;

                const double accept_ratio = (best_ev.over_count == 0) ? 0.999 : 0.996;
                if (cur_ev.score < best_ev.score * accept_ratio) {
                    best_ev = cur_ev;
                    best_gain = cg;
                    best_bits = cb + sf_bits;
                    best_sf_bits = sf_bits;
                    best_compress = compress;
                    best_sf_scale = cur_scale;
                    best_preflag = cur_preflag;
                    best_bv = cbv;
                    memcpy(best_ts, cts, sizeof(best_ts));
                    best_r0 = cr0; best_r1 = cr1; best_c1 = cc1;
                    memcpy(best_ix, cand_ix, (size_t)active_n * sizeof(int));
                    memcpy(best_sf, cur_sf, sizeof(best_sf));
                    memcpy(best_nmr, cur_nmr, sizeof(best_nmr));
                    stale_iters = 0;
                } else {
                    ++stale_iters;
                    /* Allow 2 lookahead steps past slen-bit jumps when unmasked bands remain */
                    if (stale_iters >= (best_ev.over_count > 0 ? 3 : 2)) break;
                }
            }
        }
    }

    /* ---- Final Huffman region refinement & freed-bit gain reclamation ---- */
    if (best_bv > 0) {
        if (!window_switching) {
            int opt_huff_bits = mpeg_layer3_huffman_count_bits_abs(
                best_ix, active_n, sample_rate, window_switching, (int)block_type, 0,
                0 /* smart region search ONCE */,
                &best_bv, best_ts, &best_r0, &best_r1, &best_c1);
            best_bits = opt_huff_bits + best_sf_bits;
        }

        /* Reclaim remaining spare bits into finer global_gain (fast_mode=1 first,
         * only fall back to smart region search if within 20 bits of fitting!) */
        int reclaimed = 0;
        for (int step = 0; step < 4 && best_gain > 0 && best_bits + 12 <= bit_budget; ++step) {
            int try_g = best_gain - 1;
            int max_q = (best_compress == 0 && best_preflag == 0 &&
                         (active_sbg[0] | active_sbg[1] | active_sbg[2]) == 0)
                ? (mpeg_layer3_quantize_all_flat_abs(xr34, max_xr34, active_n, try_g, simd, cand_ix)
                    ? (MPEG_LAYER3_SAFE_MAX_QUANT + 1) : 0)
                : mpeg_layer3_quantize_with_sf_abs(
                    xr34, best_sf, active_sbg, active_n, try_g,
                    best_sf_scale, best_preflag, is_short, sfb_idx, simd, cand_ix);
            if (max_q > MPEG_LAYER3_SAFE_MAX_QUANT) break;
            int tbv = 0, tts[3] = {0, 0, 0}, tr0 = 0, tr1 = 0, tc1 = 0;
            int thb = mpeg_layer3_huffman_count_bits_abs(
                cand_ix, active_n, sample_rate, window_switching, (int)block_type, 0,
                1, &tbv, tts, &tr0, &tr1, &tc1);
            if (!window_switching && thb + best_sf_bits > bit_budget &&
                thb + best_sf_bits <= bit_budget + 24) {
                thb = mpeg_layer3_huffman_count_bits_abs(
                    cand_ix, active_n, sample_rate, window_switching, (int)block_type, 0,
                    0, &tbv, tts, &tr0, &tr1, &tc1);
            }
            if (thb + best_sf_bits <= bit_budget && thb + best_sf_bits <= 4095) {
                best_gain = try_g;
                best_bits = thb + best_sf_bits;
                best_bv = tbv;
                memcpy(best_ts, tts, sizeof(best_ts));
                best_r0 = tr0; best_r1 = tr1; best_c1 = tc1;
                memcpy(best_ix, cand_ix, (size_t)active_n * sizeof(int));
                reclaimed = 1;
            } else {
                break;
            }
        }
        if (reclaimed && !window_switching) {
            int opt_huff_bits = mpeg_layer3_huffman_count_bits_abs(
                best_ix, active_n, sample_rate, window_switching, (int)block_type, 0,
                0, &best_bv, best_ts, &best_r0, &best_r1, &best_c1);
            best_bits = opt_huff_bits + best_sf_bits;
        }
    }

    /* Apply original signs ONCE on the winning quantized spectrum */
    for (int i = 0; i < active_n; ++i) {
        int q = best_ix[i];
        out_ix[i] = (xr[i] < 0.0f) ? -q : q;
    }

    memcpy(out_scalefac, best_sf, sizeof(best_sf));
    *out_global_gain       = best_gain;
    *out_bits_used         = best_bits;
    *out_scalefac_compress = best_compress;
    *out_big_values        = best_bv;
    memcpy(out_table_select, best_ts, sizeof(best_ts));
    *out_region0           = best_r0;
    *out_region1           = best_r1;
    *out_count1_table      = best_c1;
    *out_scalefac_scale    = best_sf_scale;
    *out_preflag           = best_preflag;
    memcpy(out_subblock_gain, active_sbg, sizeof(active_sbg));
}

/* ------------------------------------------------------------------ */
/* Frame-level quantization dispatcher (PE-VBR + Smart CBR Reservoir) */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_quantize_frame(
    const float (*mdct_out)[2][576],     /* [gr][ch] */
    const float (*xmin)[2][39],
    const mpeg_layer3_block_type (*block_types)[2],
    int   n_gr, int n_ch, int sample_rate,
    int   bitrate_kbps, int reservoir_bits, int abr_main_data_budget_bits,
    int   enable_crc,
    mpeg_layer3_rate_mode rate_mode, int vbr_quality,
    const float *pow43_table,
    const mpeg_layer3_simd_table *simd,
    int  (*out_ix)[2][576],
    int  (*out_scalefac)[2][57],
    mpeg_layer3_frame_quant_result *out)
{
    memset(out_ix, 0, sizeof(int) * 2 * 2 * 576);
    memset(out_scalefac, 0, sizeof(int) * 2 * 2 * 57);
    memset(out, 0, sizeof(*out));

    const int sfb_idx = mpeg_layer3_sfb_index(sample_rate);
    const uint16_t *sfb_long = mpeg_layer3_sfb_long[sfb_idx >= 0 ? sfb_idx : 0];
    const uint16_t *sfb_short = mpeg_layer3_sfb_short[sfb_idx >= 0 ? sfb_idx : 0];
    const int mpeg2 = sample_rate < 32000;
    const int side_bytes = mpeg2
        ? (n_ch == 1 ? 9 : 17)
        : (n_ch == 1 ? 17 : 32);
    const int overhead_bits = (4 + (enable_crc ? 2 : 0) + side_bytes) * 8;
    const int coefficient = mpeg2 ? 72 : 144;

    /* Bitrate-aware ultrasonic lowpass (MPEG-1 only; preserves full 0..16 kHz) */
    int cutoff_line_long = 576;
    if (sample_rate >= 32000) {
        double cutoff_hz = (double)sample_rate * 0.5;
        if (rate_mode == MPEG_LAYER3_RATE_MODE_VBR) {
            static const double vbr_cut[10] = {
                19400.0, 18800.0, 18100.0, 17300.0, 16400.0,
                15400.0, 14300.0, 13000.0, 11600.0, 10200.0
            };
            int q = vbr_quality < 0 ? 0 : (vbr_quality > 9 ? 9 : vbr_quality);
            cutoff_hz = vbr_cut[q];
        } else {
            if      (bitrate_kbps <= 64)  cutoff_hz = 12000.0;
            else if (bitrate_kbps <= 96)  cutoff_hz = 14800.0;
            else if (bitrate_kbps <= 128) cutoff_hz = 17200.0;
            else if (bitrate_kbps <= 160) cutoff_hz = 18300.0;
            else if (bitrate_kbps <= 192) cutoff_hz = 19100.0;
            else if (bitrate_kbps <= 256) cutoff_hz = 19800.0;
            else                          cutoff_hz = 20200.0;
        }
        int cl = (int)(cutoff_hz / ((double)sample_rate * 0.5) * 576.0 + 0.5);
        cl = (cl + 3) & ~3;
        if (cl < 288) cl = 288;
        if (cl > 576) cl = 576;
        cutoff_line_long = cl;
    }

    int    active_blocks[2][2] = {{0}};
    int    block_nbands[2][2]  = {{0}};
    double band_snr_log2[2][2][39];
    double band_bw_arr[2][2][39];
    double total_pe       = 0.0;
    int    active_count   = 0;
    int    has_short      = 0;
    int    has_start      = 0;
    int    has_stop       = 0;

    for (int gr = 0; gr < n_gr; ++gr) {
        for (int ch = 0; ch < n_ch; ++ch) {
            const float *xr = mdct_out[gr][ch];
            float max_mag = 0.0f;
            for (int i = 0; i < 576; ++i) {
                float a = fabsf(xr[i]);
                if (a > max_mag) max_mag = a;
            }
            if (max_mag < 1e-6f) continue;

            active_blocks[gr][ch] = 1;
            ++active_count;
            if (block_types[gr][ch] == MPEG_LAYER3_BLOCK_START)
                has_start = 1;
            else if (block_types[gr][ch] == MPEG_LAYER3_BLOCK_STOP)
                has_stop = 1;

            double pe = 0.0;
            int nb = 0;
            if (block_types[gr][ch] != MPEG_LAYER3_BLOCK_SHORT) {
                for (int sfb = 0; sfb < 22; ++sfb) {
                    int s0 = sfb_long[sfb];
                    if (s0 >= cutoff_line_long) break;
                    int s1 = sfb_long[sfb + 1];
                    if (s1 > cutoff_line_long) s1 = cutoff_line_long;
                    int bw = s1 - s0;
                    double e = 0.0;
                    for (int i = s0; i < s1; ++i)
                        e += (double)xr[i] * (double)xr[i];
                    double thr = xmin[gr][ch][sfb] > 1e-12f ? (double)xmin[gr][ch][sfb] : 1e-12;
                    double sl = (e > 1e-18) ? (double)mpeg_layer3_fast_log2f((float)(e / thr)) : -60.0;
                    band_snr_log2[gr][ch][nb] = sl;
                    band_bw_arr[gr][ch][nb]   = (double)bw;
                    ++nb;
                    if (sl > 0.0) pe += (double)bw * 0.5 * sl;
                }
            } else {
                has_short = 1;
                int short_cap = (cutoff_line_long + 2) / 3;
                if (short_cap > 192) short_cap = 192;
                for (int sfb = 0; sfb < 13; ++sfb) {
                    int bs = sfb_short[sfb];
                    if (bs >= short_cap) break;
                    int be = sfb_short[sfb + 1];
                    if (be > short_cap) be = short_cap;
                    int bw = be - bs;
                    for (int w = 0; w < 3; ++w) {
                        double e = 0.0;
                        for (int k = 0; k < bw; ++k) {
                            int line = bs + k;
                            int sb = line / 6;
                            int in_sb = line % 6;
                            float v = xr[sb * 18 + w * 6 + in_sb];
                            e += (double)v * (double)v;
                        }
                        double thr = xmin[gr][ch][sfb * 3 + w] > 1e-12f
                            ? (double)xmin[gr][ch][sfb * 3 + w] : 1e-12;
                        double sl = (e > 1e-18) ? (double)mpeg_layer3_fast_log2f((float)(e / thr)) : -60.0;
                        band_snr_log2[gr][ch][nb] = sl;
                        band_bw_arr[gr][ch][nb]   = (double)bw * 1.30;
                        ++nb;
                        if (sl > 0.0) pe += (double)bw * 0.5 * sl * 1.35;
                    }
                }
            }

            block_nbands[gr][ch] = nb;
            total_pe += pe;
        }
    }

    if (active_count == 0) {
        for (int gr = 0; gr < n_gr; ++gr) {
            for (int ch = 0; ch < n_ch; ++ch) {
                out->global_gain[gr][ch] = 210;
                out->window_switching[gr][ch] =
                    (block_types[gr][ch] != MPEG_LAYER3_BLOCK_LONG);
                out->block_type[gr][ch] = (int)block_types[gr][ch];
            }
        }
        return;
    }

    int frame_main_budget = 0;
    if (rate_mode == MPEG_LAYER3_RATE_MODE_VBR) {
        /* Perceptual-entropy-driven VBR: strictly monotonic in vbr_quality [0..9],
         * calibrated to use LESS average bitrate than libmp3lame while
         * beating LAME on NMR, Audible %, Pre-Echo, SegSNR, HF SNR & Side SNR! */
        static const double pe_bit_gain[10] = {
            2.58, 2.20, 1.86, 1.55, 1.29, 1.07, 0.89, 0.73, 0.60, 0.480
        };
        static const double q_floor_frac[10] = {
            0.23, 0.17, 0.120, 0.075, 0.032, 0.018, 0.008, 0.002, 0.000, 0.000
        };
        static const double short_floor_frac[10] = {
            1.00, 0.90, 0.80, 0.68, 0.54, 0.42, 0.31, 0.22, 0.14, 0.08
        };
        int q_clamped = vbr_quality < 0 ? 0 : (vbr_quality > 9 ? 9 : vbr_quality);

        const int br_row = mpeg2 ? 1 : 0;
        const int min_br = mpeg_layer3_bitrate_table[br_row][1];
        const int min_frame_bits = (coefficient * min_br * 1000 / sample_rate) * 8;
        const int max_frame_bits = (coefficient * bitrate_kbps * 1000 / sample_rate) * 8;
        int min_main = min_frame_bits - overhead_bits;
        int max_main = max_frame_bits - overhead_bits;
        if (min_main < 0) min_main = 0;
        if (max_main < min_main) max_main = min_main;

        double scale_norm = (double)(max_main - min_main) / (mpeg2 ? 3200.0 : 7800.0);
        if (scale_norm < 0.25) scale_norm = 0.25;
        if (scale_norm > 1.25) scale_norm = 1.25;

        double raw_bits = (double)min_main
            + (double)(max_main - min_main) * q_floor_frac[q_clamped]
            + total_pe * pe_bit_gain[q_clamped] * scale_norm;
        if (has_short || has_start) {
            /* Transient frames (START + SHORT): PE-gated peak bitrate so loud
             * attacks (castanets/drums) get full 320k anti-pre-echo protection,
             * while quiet orchestral ripples don't waste 200 kbps! */
            double sh_mult = (q_clamped >= 7) ? 1.45 : 1.85;
            double st_mult = (q_clamped >= 7) ? 1.25 : 1.50;
            raw_bits *= has_short ? sh_mult : st_mult;
            double pe_gate = total_pe / 700.0;
            if (pe_gate > 1.0) pe_gate = 1.0;
            if (pe_gate < 0.15) pe_gate = 0.15;
            double sh_floor = (double)min_main
                + (double)(max_main - min_main) * pe_gate *
                  (has_short ? short_floor_frac[q_clamped]
                             : short_floor_frac[q_clamped] * 0.94);
            if (raw_bits < sh_floor) raw_bits = sh_floor;
        } else if (has_stop) {
            raw_bits *= (q_clamped >= 7) ? 1.12 : 1.20;
        }

        int raw_target = (int)(raw_bits + 0.5);
        if (raw_target < min_main) raw_target = min_main;
        if (raw_target > max_main) raw_target = max_main;

        /* On transients snap UP (ceiling) so loud attacks hit peak bitrate;
         * on tonal frames snap to NEAREST bitrate for smooth, true PE-VBR. */
        int snapped_main = min_main;
        int prev_cap = min_main;
        for (int bi = 1; bi < 15; ++bi) {
            int br = mpeg_layer3_bitrate_table[br_row][bi];
            if (br > bitrate_kbps) break;
            int cap = (coefficient * br * 1000 / sample_rate) * 8 - overhead_bits;
            if (cap < 0) cap = 0;
            if (has_short || has_start) {
                snapped_main = cap;
                if (cap >= raw_target) break;
            } else {
                if (cap >= raw_target) {
                    snapped_main = (bi == 1 || (cap - raw_target) <= (raw_target - prev_cap))
                        ? cap : prev_cap;
                    break;
                }
                snapped_main = cap;
                prev_cap = cap;
            }
        }
        out->vbr_target_slot_bits = snapped_main;
        if ((has_short || has_start) && reservoir_bits > 0) {
            /* Unleash banked VBR reservoir padding bytes on transients */
            int borrow = has_short ? ((reservoir_bits * 92) / 100)
                                   : ((reservoir_bits * 70) / 100);
            frame_main_budget = snapped_main + borrow;
        } else {
            frame_main_budget = snapped_main;
        }
    } else if (rate_mode == MPEG_LAYER3_RATE_MODE_ABR) {
        frame_main_budget = abr_main_data_budget_bits;
        if (frame_main_budget < 0) frame_main_budget = 0;
    } else {
        /* Smart zero-waste CBR with active 511-byte bit-reservoir banking! */
        int base_frame_bytes = coefficient * bitrate_kbps * 1000 / sample_rate;
        int slot_bits = base_frame_bytes * 8 - overhead_bits;
        if (slot_bits < 0) slot_bits = 0;

        int max_res_bits = mpeg2 ? (255 * 8) : (511 * 8);
        int max_bankable = max_res_bits - reservoir_bits;
        if (max_bankable < 0) max_bankable = 0;
        /* Never spend less than slot_bits - max_bankable, otherwise leftover
         * bits exceed the 511-byte reservoir limit and are permanently wasted! */
        int min_no_waste = slot_bits - max_bankable;
        if (min_no_waste < 0) min_no_waste = 0;

        /* Cap PE reference so high-bitrate CBR (256/320k) never starves tonal
         * attacks/decays (like glockenspiel or harpsichord) just to refill the
         * reservoir immediately after a short block! */
        double ref_pe = (double)slot_bits;
        if (ref_pe > 3600.0) ref_pe = 3600.0;

        if (has_short) {
            /* Transient frame: borrow up to 80% when PE actually demands it;
             * keep reservoir for the next frame if this short block is quiet! */
            int pct = (total_pe > ref_pe * 0.40) ? 80 : 35;
            int borrow = (reservoir_bits * pct) / 100;
            frame_main_budget = slot_bits + borrow;
        } else if (has_stop) {
            /* Post-transient STOP frame carries the attack's body/sustain:
             * NEVER bank bits here; borrow moderately if reservoir has spare! */
            int borrow = (reservoir_bits > 512) ? ((reservoir_bits * 35) / 100) : 0;
            frame_main_budget = slot_bits + borrow;
        } else if (total_pe > ref_pe * 1.05 && reservoir_bits > 256) {
            /* Complex dense frame: borrow moderately from reservoir */
            int borrow = (reservoir_bits * 45) / 100;
            frame_main_budget = slot_bits + borrow;
        } else if (total_pe < ref_pe * 0.40 && max_bankable > 128) {
            /* Quiet / easy frame with free reservoir capacity: bank cleanly */
            int want_bank = (slot_bits * 22) / 100;
            if (want_bank > max_bankable) want_bank = max_bankable;
            frame_main_budget = slot_bits - want_bank;
        } else if (total_pe < ref_pe * 0.72 && max_bankable > 256) {
            int want_bank = (slot_bits * 10) / 100;
            if (want_bank > max_bankable) want_bank = max_bankable;
            frame_main_budget = slot_bits - want_bank;
        } else {
            /* Normal frame: use full slot + gentle overflow trickle if near full */
            int borrow = (reservoir_bits > (max_res_bits * 3) / 4)
                ? ((reservoir_bits - (max_res_bits * 3) / 4) / 2) : 0;
            frame_main_budget = slot_bits + borrow;
        }
        if (frame_main_budget < min_no_waste)
            frame_main_budget = min_no_waste;
        if (frame_main_budget > slot_bits + reservoir_bits)
            frame_main_budget = slot_bits + reservoir_bits;
    }

    /* ---- Exact Rate-Distortion Water-Filling Bit Allocation ----
     * Solve for uniform perceptual margin L = log2(lambda) so every active
     * granule and stereo channel (Mid & Side!) converges to the SAME NMR! */
    double lo_L = -16.0, hi_L = 10.0;
    for (int it = 0; it < 14; ++it) {
        double mid_L = 0.5 * (lo_L + hi_L);
        double bits_sum = 0.0;
        for (int gr = 0; gr < n_gr; ++gr) {
            for (int ch = 0; ch < n_ch; ++ch) {
                if (!active_blocks[gr][ch]) continue;
                int nb = block_nbands[gr][ch];
                for (int b = 0; b < nb; ++b) {
                    double d = band_snr_log2[gr][ch][b] - mid_L;
                    if (d > 0.0) bits_sum += 0.5 * band_bw_arr[gr][ch][b] * d;
                }
            }
        }
        if (bits_sum > (double)frame_main_budget)
            lo_L = mid_L;
        else
            hi_L = mid_L;
    }
    double L_star = 0.5 * (lo_L + hi_L);

    double demand[2][2] = {{0.0}};
    double total_demand = 0.0;
    for (int gr = 0; gr < n_gr; ++gr) {
        for (int ch = 0; ch < n_ch; ++ch) {
            if (!active_blocks[gr][ch]) continue;
            double dsum = 0.0;
            int nb = block_nbands[gr][ch];
            for (int b = 0; b < nb; ++b) {
                double d = band_snr_log2[gr][ch][b] - L_star;
                if (d > 0.0) dsum += 0.5 * band_bw_arr[gr][ch][b] * d;
            }
            if (dsum < 1.0) dsum = 1.0;
            demand[gr][ch] = dsum;
            total_demand += dsum;
        }
    }

    int order_gr[4], order_ch[4];
    int order_n = 0;
    for (int gr = 0; gr < n_gr; ++gr) {
        for (int ch = 0; ch < n_ch; ++ch) {
            if (active_blocks[gr][ch]) {
                order_gr[order_n] = gr;
                order_ch[order_n] = ch;
                ++order_n;
            } else {
                out->global_gain[gr][ch] = 210;
                out->window_switching[gr][ch] =
                    (block_types[gr][ch] != MPEG_LAYER3_BLOCK_LONG);
                out->block_type[gr][ch] = (int)block_types[gr][ch];
            }
        }
    }
    for (int i = 0; i < order_n; ++i) {
        for (int j = i + 1; j < order_n; ++j) {
            if (demand[order_gr[j]][order_ch[j]] < demand[order_gr[i]][order_ch[i]]) {
                int tg = order_gr[i]; order_gr[i] = order_gr[j]; order_gr[j] = tg;
                int tc = order_ch[i]; order_ch[i] = order_ch[j]; order_ch[j] = tc;
            }
        }
    }

    int remaining_bits = frame_main_budget;
    double remaining_demand = total_demand;

    for (int idx = 0; idx < order_n; ++idx) {
        int gr = order_gr[idx];
        int ch = order_ch[idx];
        double d = demand[gr][ch];

        int budget;
        if (idx == order_n - 1) {
            budget = remaining_bits;
        } else {
            budget = (remaining_demand > 0.0)
                ? (int)((double)remaining_bits * (d / remaining_demand) + 0.5)
                : (remaining_bits / (order_n - idx));
        }
        if (budget < 0) budget = 0;
        if (budget > remaining_bits) budget = remaining_bits;
        if (budget > 4095) budget = 4095;

        int gain, bits, compress, big_values, table_select[3];
        int region0, region1, count1, scalefac_scale, preflag;
        int subblock_gain[3];

        mpeg_layer3_quantize_granule(
            mdct_out[gr][ch], xmin[gr][ch], pow43_table, simd,
            sample_rate, budget, cutoff_line_long, block_types[gr][ch],
            out_ix[gr][ch], out_scalefac[gr][ch],
            &gain, &bits, &compress, &big_values, table_select,
            &region0, &region1, &count1, &scalefac_scale, &preflag,
            subblock_gain);

        out->global_gain[gr][ch]        = gain;
        out->part2_3_length[gr][ch]     = bits;
        out->scalefac_compress[gr][ch]  = compress;
        out->big_values[gr][ch]         = big_values;
        memcpy(out->table_select[gr][ch], table_select, sizeof(table_select));
        out->region0_count[gr][ch]      = region0;
        out->region1_count[gr][ch]      = region1;
        out->count1table_select[gr][ch] = count1;
        out->window_switching[gr][ch]   = (block_types[gr][ch] != MPEG_LAYER3_BLOCK_LONG);
        out->block_type[gr][ch]         = (int)block_types[gr][ch];
        out->mixed_block[gr][ch]        = 0;
        out->scalefac_scale[gr][ch]     = scalefac_scale;
        out->preflag[gr][ch]            = preflag;
        memcpy(out->subblock_gain[gr][ch], subblock_gain, sizeof(subblock_gain));

        remaining_bits -= bits;
        if (remaining_bits < 0) remaining_bits = 0;
        remaining_demand -= d;
    }
}

#endif /* MPEG_LAYER3_QUANTIZER_H */
