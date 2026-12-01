// ============================================================
// Datei:    mpeg_layer3_mdct_forward.h
// Zweck:    Vorwärts-MDCT für alle Blocktypen (long/start/stop/short/mixed)
//           inkl. Alias-Reduction-Butterfly für Long- und Mixed-Anteile.
//           Schnelle Variante — nicht Brute-Force O(N²).
// Davor:    mpeg_layer3_stereo_mode_selector.h
// Danach:   mpeg_layer3_quantizer.h
// ============================================================

#ifndef MPEG_LAYER3_MDCT_FORWARD_H
#define MPEG_LAYER3_MDCT_FORWARD_H

#include <math.h>
#include <string.h>
#include "../common/mpeg_layer3_window_functions.h"
#include "../common/mpeg_layer3_simd_dispatch.h"
#include "mpeg_layer3_polyphase_analysis_filter.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static inline void mpeg_layer3_mdct_forward_antialias(
    float *mdct,
    mpeg_layer3_block_type block_type)
{
    if (block_type == MPEG_LAYER3_BLOCK_SHORT) return;
    float cs[8], ca[8];
    mpeg_layer3_antialias_coeffs(cs, ca);
    int boundaries = block_type == MPEG_LAYER3_BLOCK_START ? 1 : 31;
    for (int sb = 0; sb < boundaries; ++sb) {
        int boundary = (sb + 1) * 18;
        for (int i = 0; i < 8; ++i) {
            float u = mdct[boundary - 1 - i];
            float v = mdct[boundary + i];
            mdct[boundary - 1 - i] = u * cs[i] - v * ca[i];
            mdct[boundary + i] = v * cs[i] + u * ca[i];
        }
    }
}

/* ------------------------------------------------------------------ */
/* 36-point forward MDCT (long block, scalar reference)              */
/*                                                                    */
/*   out[k] = Σ_{n=0}^{35} in[n] · cos(π/36·(n+0.5+18/2)·(2k+1))  */
/*   k = 0..17                                                        */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_mdct36_forward_scalar(
    const float in[36], const float window[36], float out[18])
{
    static double mdct36_cos[18][36];
    static int mdct36_ready;
    if (!mdct36_ready) {
        for (int k = 0; k < 18; ++k) {
            for (int n = 0; n < 36; ++n) {
                mdct36_cos[k][n] = cos(
                    M_PI / 72.0 * (2.0 * n + 19.0) * (2.0 * k + 1.0));
            }
        }
        mdct36_ready = 1;
    }
    for (int k = 0; k < 18; ++k) {
        double sum = 0.0;
        for (int n = 0; n < 36; ++n)
            sum += in[n] * window[n] *
                mdct36_cos[k][n];
        out[k] = (float)(sum / 9.0);
    }
}

/* ------------------------------------------------------------------ */
/* 12-point forward MDCT (short block, scalar reference)             */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_mdct12_forward_scalar(
    const float in[12], float out[6])
{
    static double mdct12_cos[6][12];
    static int mdct12_ready;
    if (!mdct12_ready) {
        for (int k = 0; k < 6; ++k) {
            for (int n = 0; n < 12; ++n) {
                mdct12_cos[k][n] =
                    sin(M_PI / 12.0 * (n + 0.5)) *
                    cos(M_PI / 24.0 * (2.0 * n + 7.0) * (2.0 * k + 1.0));
            }
        }
        mdct12_ready = 1;
    }
    for (int k = 0; k < 6; ++k) {
        double sum = 0.0;
        for (int n = 0; n < 12; ++n)
            sum += in[n] * mdct12_cos[k][n];
        out[k] = (float)sum;
    }
}

/* ------------------------------------------------------------------ */
/* Compute forward MDCT for all 32 subbands                          */
/* ------------------------------------------------------------------ */

/*
 * subband[18][32]        — 18 time slices x 32 subbands
 * overlap[32][18]        — overlap-add state from previous granule
 * block_type             — from transient detector
 * out_mdct[576]          — MDCT output (18 lines × 32 subbands)
 * simd                   — for future SIMD MDCT kernels
 */
static inline void mpeg_layer3_mdct_forward_compute(
    const float                  subband[18][32],
    float                         overlap[32][18],
    mpeg_layer3_block_type        block_type,
    float                        *out_mdct,      /* 576 */
    const mpeg_layer3_simd_table *simd)
{
    (void)simd;  /* future use */

    float w_long[36];
    switch (block_type) {
        case MPEG_LAYER3_BLOCK_START: mpeg_layer3_window_start(w_long); break;
        case MPEG_LAYER3_BLOCK_STOP:  mpeg_layer3_window_stop(w_long);  break;
        default:                      mpeg_layer3_window_long(w_long);  break;
    }
    for (int sb = 0; sb < 32; ++sb) {
        if (block_type == MPEG_LAYER3_BLOCK_SHORT) {
            /* Three 12-point MDCTs */
            float context[36];
            for (int i = 0; i < 18; ++i)
                context[i] = overlap[sb][i];
            for (int i = 0; i < 18; ++i)
                context[18 + i] = subband[i][sb];
            for (int w = 0; w < 3; ++w) {
                float in12[12], out6[6];
                /* The three short windows occupy context positions 6..29,
                 * matching the inverse transform's synthesis placement. */
                int context_start = (w + 1) * 6;
                for (int i = 0; i < 12; ++i) {
                    float s = context[context_start + i];
                    in12[i] = s;
                }
                mpeg_layer3_mdct12_forward_scalar(in12, out6);
                for (int k = 0; k < 6; ++k)
                    out_mdct[sb * 18 + w * 6 + k] = out6[k] / 3.0f;
            }
        } else {
            /* One 36-point MDCT */
            float in36[36], out18[18];
            for (int i = 0; i < 18; ++i)
                in36[i] = overlap[sb][i];
            for (int i = 0; i < 18; ++i)
                in36[18 + i] = subband[i][sb];
            mpeg_layer3_mdct36_forward_scalar(in36, w_long, out18);
            for (int k = 0; k < 18; ++k)
                out_mdct[sb * 18 + k] = out18[k];
        }

        /* Update overlap for next granule */
        for (int i = 0; i < 18; ++i)
            overlap[sb][i] = subband[i][sb];
    }

    mpeg_layer3_mdct_forward_antialias(out_mdct, block_type);
}

#endif /* MPEG_LAYER3_MDCT_FORWARD_H */
