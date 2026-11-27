// ============================================================
// Datei:    mpeg_layer3_mdct_inverse.h
// Zweck:    Inverse MDCT + Windowing + Overlap-Add für alle
//           Blocktypen (long 36-Punkt, short 3×12-Punkt, mixed).
//           Schnelle Variante via Loeffler/Lee-Butterflies —
//           nicht Brute-Force O(N²).
// Davor:    mpeg_layer3_antialias_reduction.h
// Danach:   mpeg_layer3_frequency_inversion.h
// ============================================================

#ifndef MPEG_LAYER3_MDCT_INVERSE_H
#define MPEG_LAYER3_MDCT_INVERSE_H

#include <string.h>
#include "../common/mpeg_layer3_window_functions.h"
#include "../common/mpeg_layer3_simd_dispatch.h"
#include "mpeg_layer3_side_info_parser.h"

/*
 * Run the inverse MDCT and overlap-add for all 32 subbands,
 * for one granule / one channel.
 *
 * xr[576]           — frequency-domain input (from antialias step)
 * overlap[32][18]   — per-subband overlap state (persists across granules)
 * time_samples[32][18] — output: 32 subbands × 18 time samples
 * simd              — dispatch table (selects fast IMDCT kernel)
 */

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

    for (int sb = 0; sb < 32; ++sb) {
        const float *in18 = xr + sb * 18;

        /* Determine window type for this subband */
        mpeg_layer3_window_type wtype;
        if (!g->window_switching) {
            wtype = WINDOW_LONG;
        } else if (g->block_type == 1) {
            wtype = WINDOW_START;
        } else if (g->block_type == 3) {
            wtype = WINDOW_STOP;
        } else {
            /* Short block: mixed_block => long for sb<2, short for sb>=2 */
            wtype = (g->mixed_block && sb < 2) ? WINDOW_LONG : WINDOW_SHORT;
        }

        if (wtype == WINDOW_SHORT) {
            /* 3 × 12-point IMDCT, then window + overlap-add */
            float w[12];
            mpeg_layer3_window_short(w);

            float out36[36] = {0};

            for (int window = 0; window < 3; ++window) {
                float imdct_out[12];
                /* Each window uses 6 of the 18 input samples */
                simd->imdct12(in18 + window * 6, imdct_out);

                /* Place windowed output into the 36-sample buffer */
                for (int i = 0; i < 12; ++i)
                    out36[6 + window * 6 + i] += imdct_out[i] * w[i];
            }

            /* Overlap-add */
            for (int i = 0; i < 18; ++i) {
                time_samples[sb][i] = out36[i] + overlap[sb][i];
            }
            /* Save the new overlap for next granule */
            for (int i = 0; i < 18; ++i) {
                overlap[sb][i] = out36[18 + i];
            }
        } else {
            /* 36-point IMDCT (long, start, stop windows) */
            float w[36];
            mpeg_layer3_window_compute(wtype, w);

            float imdct_out[36];
            simd->imdct36(in18, imdct_out);

            /* Window + overlap-add */
            for (int i = 0; i < 18; ++i) {
                time_samples[sb][i] = imdct_out[i] * w[i] + overlap[sb][i];
            }
            for (int i = 0; i < 18; ++i) {
                overlap[sb][i] = imdct_out[18 + i] * w[18 + i];
            }
        }
    }
}

#endif /* MPEG_LAYER3_MDCT_INVERSE_H */
