// ============================================================
// Datei:    mpeg_layer3_mdct_inverse.h
// Zweck:    Inverse MDCT + Windowing + Overlap-Add für alle
//           Blocktypen (long 36-Punkt, short 3×12-Punkt, mixed).
//           Nutzt vorberechnete Fenster und überspringt reine Null-Bänder.
// Davor:    mpeg_layer3_antialias_reduction.h
// Danach:   mpeg_layer3_frequency_inversion.h
// ============================================================

#ifndef MPEG_LAYER3_MDCT_INVERSE_H
#define MPEG_LAYER3_MDCT_INVERSE_H

#include <string.h>
#include "../common/mpeg_layer3_window_functions.h"
#include "../common/mpeg_layer3_simd_dispatch.h"
#include "mpeg_layer3_side_info_parser.h"

static inline int mpeg_layer3_imdct_and_windowing_fast(
    const mpeg_layer3_parsed_side_info *si,
    int                                 gr,
    int                                 ch,
    const float                        *xr,          /* 576 floats in    */
    int                                 xr_active_sb,
    float                               overlap[32][18],
    uint32_t                           *overlap_mask,
    float                               time_samples[32][18],
    const mpeg_layer3_simd_table       *simd)
{
    const mpeg_layer3_granule_side_info *g = &si->gr[gr][ch];
    const float *w_short = mpeg_layer3_window_get(WINDOW_SHORT);

    mpeg_layer3_window_type default_wtype;
    if (!g->window_switching) {
        default_wtype = WINDOW_LONG;
    } else if (g->block_type == 1) {
        default_wtype = WINDOW_START;
    } else if (g->block_type == 3) {
        default_wtype = WINDOW_STOP;
    } else {
        default_wtype = WINDOW_SHORT;
    }

    const int is_mixed = g->window_switching && g->block_type == 2 && g->mixed_block;

    uint32_t ov_mask = *overlap_mask;
    if (xr_active_sb < 0) xr_active_sb = 0;
    if (xr_active_sb > 32) xr_active_sb = 32;
    const uint32_t xr_mask = (xr_active_sb >= 32) ? 0xFFFFFFFFu :
        ((xr_active_sb == 0) ? 0u : ((1u << xr_active_sb) - 1u));
    const uint32_t active_mask = ov_mask | xr_mask;

    int max_sb = 32;
    while (max_sb > 0 && ((active_mask & (1u << (max_sb - 1))) == 0u)) {
        --max_sb;
    }

    int active_out_sb = 0;

    for (int sb = 0; sb < max_sb; ++sb) {
        const uint32_t bit = 1u << sb;
        const float *in18 = xr + sb * 18;

        /* Fast zero-subband skip: if all 18 MDCT lines are zero,
         * IMDCT output is identically zero. */
        int nonzero = 0;
        if (sb < xr_active_sb) {
            for (int k = 0; k < 18; ++k) {
                if (in18[k] != 0.0f) { nonzero = 1; break; }
            }
        }
        if (!nonzero) {
            if ((ov_mask & bit) != 0u) {
                memcpy(time_samples[sb], overlap[sb], 18 * sizeof(float));
                memset(overlap[sb], 0, 18 * sizeof(float));
                ov_mask &= ~bit;
                active_out_sb = sb + 1;
            } else {
                memset(time_samples[sb], 0, 18 * sizeof(float));
            }
            continue;
        }

        mpeg_layer3_window_type wtype =
            (is_mixed && sb < 2) ? WINDOW_LONG : default_wtype;

        if (wtype == WINDOW_SHORT) {
            float out36[36];
            memset(out36, 0, sizeof(out36));

            for (int window = 0; window < 3; ++window) {
                const float *in6 = in18 + window * 6;
                if (in6[0] == 0.0f && in6[1] == 0.0f && in6[2] == 0.0f &&
                    in6[3] == 0.0f && in6[4] == 0.0f && in6[5] == 0.0f)
                    continue;
                float imdct_out[12];
                simd->imdct12(in6, imdct_out);

                float *dst = out36 + 6 + window * 6;
                for (int i = 0; i < 12; ++i)
                    dst[i] += imdct_out[i] * w_short[i];
            }

            for (int i = 0; i < 18; ++i)
                time_samples[sb][i] = out36[i] + overlap[sb][i];
            memcpy(overlap[sb], out36 + 18, 18 * sizeof(float));
        } else {
            const float *w = mpeg_layer3_window_get(wtype);
            float imdct_out[36];
            simd->imdct36(in18, imdct_out);

            for (int i = 0; i < 18; ++i)
                time_samples[sb][i] = imdct_out[i] * w[i] + overlap[sb][i];
            for (int i = 0; i < 18; ++i)
                overlap[sb][i] = imdct_out[18 + i] * w[18 + i];
        }
        ov_mask |= bit;
        active_out_sb = sb + 1;
    }

    *overlap_mask = ov_mask;
    return active_out_sb;
}

static inline void mpeg_layer3_imdct_and_windowing(
    const mpeg_layer3_parsed_side_info *si,
    int                                 gr,
    int                                 ch,
    const float                        *xr,          /* 576 floats in    */
    float                               overlap[32][18],
    float                               time_samples[32][18],
    const mpeg_layer3_simd_table       *simd)
{
    uint32_t mask = 0xFFFFFFFFu;
    int active_out_sb = mpeg_layer3_imdct_and_windowing_fast(
        si, gr, ch, xr, 32, overlap, &mask, time_samples, simd);
    for (int sb = active_out_sb; sb < 32; ++sb) {
        memset(time_samples[sb], 0, 18 * sizeof(float));
    }
}

#endif /* MPEG_LAYER3_MDCT_INVERSE_H */
