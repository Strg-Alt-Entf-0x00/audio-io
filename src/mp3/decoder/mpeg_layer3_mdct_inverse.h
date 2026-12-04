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

static inline void mpeg_layer3_imdct_and_windowing(
    const mpeg_layer3_parsed_side_info *si,
    int                                 gr,
    int                                 ch,
    const float                        *xr,          /* 576 floats in    */
    float                               overlap[32][18],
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

    for (int sb = 0; sb < 32; ++sb) {
        const float *in18 = xr + sb * 18;

        /* Fast zero-subband skip: if all 18 MDCT lines are zero,
         * IMDCT output is identically zero. */
        int nonzero = 0;
        for (int k = 0; k < 18; ++k) {
            if (in18[k] != 0.0f) { nonzero = 1; break; }
        }
        if (!nonzero) {
            memcpy(time_samples[sb], overlap[sb], 18 * sizeof(float));
            memset(overlap[sb], 0, 18 * sizeof(float));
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
    }
}

#endif /* MPEG_LAYER3_MDCT_INVERSE_H */
