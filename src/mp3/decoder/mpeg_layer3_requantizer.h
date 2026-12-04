// ============================================================
// Datei:    mpeg_layer3_requantizer.h
// Zweck:    Wandelt quantisierte Integer-Koeffizienten ix[576] in
//           Gleitkomma-Frequenzlinien xr[576] um (LUT-basiert, ohne powf).
// Davor:    mpeg_layer3_huffman_decoder.h
// Danach:   mpeg_layer3_short_block_reorder.h
// ============================================================

#ifndef MPEG_LAYER3_REQUANTIZER_H
#define MPEG_LAYER3_REQUANTIZER_H

#include <math.h>
#include <string.h>
#include "../common/mpeg_layer3_scalefactor_bands.h"
#include "mpeg_layer3_side_info_parser.h"
#include "mpeg_layer3_frame_header_parser.h"

#if defined(_MSC_VER)
#  include <intrin.h>
#endif
#if defined(_WIN32)
#  include <windows.h>
#endif

/* Max quantized magnitude in MP3: 15 + (2^13 - 1) = 8206 */
#define MPEG_LAYER3_REQ_POW43_MAX 8207
/* Exponent index for 2^(0.25 * (exp - 320)): covers exp in [-320, +191] */
#define MPEG_LAYER3_REQ_GAIN_OFFSET 320
#define MPEG_LAYER3_REQ_GAIN_SIZE   512

static float g_mpeg_layer3_req_pow43[MPEG_LAYER3_REQ_POW43_MAX];
static float g_mpeg_layer3_req_gain[MPEG_LAYER3_REQ_GAIN_SIZE];
#if defined(_MSC_VER)
static volatile long g_mpeg_layer3_req_state = 0;
#else
static int g_mpeg_layer3_req_state = 0;
#endif

static inline void mpeg_layer3_requant_tables_ensure_init(void) {
#if defined(_MSC_VER)
    if (InterlockedCompareExchange(&g_mpeg_layer3_req_state, 0, 0) == 2)
        return;
    if (InterlockedCompareExchange(&g_mpeg_layer3_req_state, 1, 0) != 0) {
        while (InterlockedCompareExchange(&g_mpeg_layer3_req_state, 0, 0) != 2) {}
        return;
    }
#else
    if (__atomic_load_n(&g_mpeg_layer3_req_state, __ATOMIC_ACQUIRE) == 2)
        return;
    int expected = 0;
    if (!__atomic_compare_exchange_n(
            &g_mpeg_layer3_req_state, &expected, 1, 0,
            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&g_mpeg_layer3_req_state, __ATOMIC_ACQUIRE) != 2) {}
        return;
    }
#endif

    for (int i = 0; i < MPEG_LAYER3_REQ_POW43_MAX; ++i)
        g_mpeg_layer3_req_pow43[i] = (float)pow((double)i, 4.0 / 3.0);
    for (int i = 0; i < MPEG_LAYER3_REQ_GAIN_SIZE; ++i)
        g_mpeg_layer3_req_gain[i] =
            (float)pow(2.0, 0.25 * (double)(i - MPEG_LAYER3_REQ_GAIN_OFFSET));

#if defined(_MSC_VER)
    InterlockedExchange(&g_mpeg_layer3_req_state, 2);
#else
    __atomic_store_n(&g_mpeg_layer3_req_state, 2, __ATOMIC_RELEASE);
#endif
}

static inline float mpeg_layer3_req_gain_lookup(int quarter_exp) {
    int idx = quarter_exp + MPEG_LAYER3_REQ_GAIN_OFFSET;
    if ((unsigned)idx < (unsigned)MPEG_LAYER3_REQ_GAIN_SIZE)
        return g_mpeg_layer3_req_gain[idx];
    return powf(2.0f, 0.25f * (float)quarter_exp);
}

static inline void mpeg_layer3_requantize_band_fast(
    const int *restrict ix,
    float     *restrict xr,
    int                 sfb_start,
    int                 sfb_end,
    float               factor)
{
    const float *restrict lut = g_mpeg_layer3_req_pow43;
    const float neg_factor = -factor;
    for (int i = sfb_start; i < sfb_end; ++i) {
        int v = ix[i];
        if (v == 0) {
            xr[i] = 0.0f;
            continue;
        }
        if (v > 0) {
            float p = ((unsigned)v < MPEG_LAYER3_REQ_POW43_MAX)
                ? lut[v]
                : powf((float)v, 4.0f / 3.0f);
            xr[i] = p * factor;
        } else {
            int av = -v;
            float p = ((unsigned)av < MPEG_LAYER3_REQ_POW43_MAX)
                ? lut[av]
                : powf((float)av, 4.0f / 3.0f);
            xr[i] = p * neg_factor;
        }
    }
}

static inline void mpeg_layer3_requantize_long_band(
    const int    *ix,
    float        *xr,
    int           sfb_start,
    int           sfb_end,
    float         global_factor,
    int           scalefac,
    int           preflag_add,
    int           scalefac_step)
{
    mpeg_layer3_requant_tables_ensure_init();
    float sf_factor = mpeg_layer3_req_gain_lookup(
        -2 * scalefac_step * (scalefac + preflag_add));
    mpeg_layer3_requantize_band_fast(ix, xr, sfb_start, sfb_end,
                                     global_factor * sf_factor);
}

static inline void mpeg_layer3_requantize_short_band(
    const int    *ix,
    float        *xr,
    int           sfb_start,
    int           sfb_end,
    float         global_factor,
    int           scalefac,
    int           subblock_gain,
    int           scalefac_step)
{
    mpeg_layer3_requant_tables_ensure_init();
    float sf_factor = mpeg_layer3_req_gain_lookup(
        -2 * scalefac_step * scalefac - 8 * subblock_gain);
    mpeg_layer3_requantize_band_fast(ix, xr, sfb_start, sfb_end,
                                     global_factor * sf_factor);
}

static inline void mpeg_layer3_requantize_limit(
    const mpeg_layer3_parsed_side_info *si,
    int                                 gr,
    int                                 ch,
    const int                          *ix,
    const int                          *scalefac,
    const mpeg_layer3_parsed_header    *hdr,
    float                              *xr,
    int                                 nonzero_end)
{
    mpeg_layer3_requant_tables_ensure_init();
    const mpeg_layer3_granule_side_info *g = &si->gr[gr][ch];
    int sfb_idx = mpeg_layer3_sfb_index(hdr->sample_rate);
    int base_exp = g->global_gain - 210;
    int sfac_step = g->scalefac_scale ? 2 : 1;

    if (nonzero_end < 0) nonzero_end = 0;
    if (nonzero_end > 576) nonzero_end = 576;
    if (nonzero_end < 576)
        memset(xr + nonzero_end, 0, (size_t)(576 - nonzero_end) * sizeof(float));

    if (!g->window_switching || g->block_type != 2) {
        const uint16_t *sfb_tbl = mpeg_layer3_sfb_long[sfb_idx];
        for (int sfb = 0; sfb < 22; ++sfb) {
            int s0 = sfb_tbl[sfb];
            if (s0 >= nonzero_end) break;
            int s1 = sfb_tbl[sfb + 1];
            if (s1 > nonzero_end) s1 = nonzero_end;
            int scale_factor = sfb < 21 ? scalefac[sfb] : 0;
            int pretab = (sfb < 21 && g->preflag) ? mpeg_layer3_pretab[sfb] : 0;
            float factor = mpeg_layer3_req_gain_lookup(
                base_exp - 2 * sfac_step * (scale_factor + pretab));
            mpeg_layer3_requantize_band_fast(ix, xr, s0, s1, factor);
        }
    } else {
        int mixed_long_sfbs = g->mixed_block
            ? (si->n_granules == 2 ? 8 : 6) : 0;
        int short_sfb_start = g->mixed_block ? 3 : 0;

        for (int sfb = 0; sfb < mixed_long_sfbs; ++sfb) {
            int s0 = mpeg_layer3_sfb_long[sfb_idx][sfb];
            if (s0 >= nonzero_end) break;
            int s1 = mpeg_layer3_sfb_long[sfb_idx][sfb + 1];
            if (s1 > nonzero_end) s1 = nonzero_end;
            int pretab = g->preflag ? mpeg_layer3_pretab[sfb] : 0;
            float factor = mpeg_layer3_req_gain_lookup(
                base_exp - 2 * sfac_step * (scalefac[sfb] + pretab));
            mpeg_layer3_requantize_band_fast(ix, xr, s0, s1, factor);
        }

        for (int sfb = short_sfb_start; sfb < 13; ++sfb) {
            int band_start = mpeg_layer3_sfb_short[sfb_idx][sfb];
            int band_end = mpeg_layer3_sfb_short[sfb_idx][sfb + 1];
            int band_width = band_end - band_start;
            if (3 * band_start >= nonzero_end) break;
            for (int w = 0; w < 3; ++w) {
                int s0 = 3 * band_start + w * band_width;
                if (s0 >= nonzero_end) break;
                int s1 = s0 + band_width;
                if (s1 > nonzero_end) s1 = nonzero_end;
                int scale_factor = sfb < 12 ? scalefac[21 + sfb * 3 + w] : 0;
                float factor = mpeg_layer3_req_gain_lookup(
                    base_exp - 2 * sfac_step * scale_factor - 8 * g->subblock_gain[w]);
                mpeg_layer3_requantize_band_fast(ix, xr, s0, s1, factor);
            }
        }
    }
}

static inline void mpeg_layer3_requantize(
    const mpeg_layer3_parsed_side_info *si,
    int                                 gr,
    int                                 ch,
    const int                          *ix,
    const int                          *scalefac,
    const mpeg_layer3_parsed_header    *hdr,
    float                              *xr)
{
    mpeg_layer3_requantize_limit(si, gr, ch, ix, scalefac, hdr, xr, 576);
}

#endif /* MPEG_LAYER3_REQUANTIZER_H */
