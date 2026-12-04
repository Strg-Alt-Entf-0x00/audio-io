// ============================================================
// Datei:    mpeg_layer3_mdct_forward.h
// Zweck:    Vorwärts-MDCT für alle Blocktypen (long/start/stop/short/mixed)
//           inkl. Alias-Reduction-Butterfly für Long- und Mixed-Anteile.
//           Schnelle faktorisierte Variante (DCT-IV -> DCT-II Zerlegung).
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
    /* ISO/IEC 11172-3: LONG, START, and STOP blocks all use 31 antialias
     * butterflies across all 32 subbands. */
    const float *cs = mpeg_layer3_aa_cs_tbl;
    const float *ca = mpeg_layer3_aa_ca_tbl;
    for (int sb = 0; sb < 31; ++sb) {
        int boundary = (sb + 1) * 18;
        for (int i = 0; i < 8; ++i) {
            float u = mdct[boundary - 1 - i];
            float v = mdct[boundary + i];
            mdct[boundary - 1 - i] = u * cs[i] - v * ca[i];
            mdct[boundary + i]     = v * cs[i] + u * ca[i];
        }
    }
}

/* ------------------------------------------------------------------ */
/* Fast 9-point DCT-II helper:                                        */
/*   Y[k] = sum_{r=0}^{8} x[r] * cos(pi/18 * (2r + 1) * k), k=0..8    */
/* Uses even/odd symmetry around r=4 -> 16+16 mults, exact to 1e-14.  */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_dct9_ii_f64(const double x[9], double y[9])
{
    /* cos(m * pi / 18) for m = 1..8 */
    static const double c1 = 0.98480775301220805937; /* cos(10 deg) */
    static const double c2 = 0.93969262078590838405; /* cos(20 deg) */
    static const double c3 = 0.86602540378443864676; /* cos(30 deg) */
    static const double c4 = 0.76604444311897803520; /* cos(40 deg) */
    static const double c5 = 0.64278760968653932632; /* cos(50 deg) */
    static const double c6 = 0.50000000000000000000; /* cos(60 deg) */
    static const double c7 = 0.34202014332566873304; /* cos(70 deg) */
    static const double c8 = 0.17364817766693034885; /* cos(80 deg) */

    const double s0 = x[0] + x[8];
    const double s1 = x[1] + x[7];
    const double s2 = x[2] + x[6];
    const double s3 = x[3] + x[5];
    const double s4 = x[4];

    const double d0 = x[0] - x[8];
    const double d1 = x[1] - x[7];
    const double d2 = x[2] - x[6];
    const double d3 = x[3] - x[5];

    /* Even outputs k = 0, 2, 4, 6, 8 */
    y[0] = s0 + s1 + s2 + s3 + s4;
    y[6] = (s0 + s2 + s3) * c6 - s1 - s4; /* cos(60,300,420)=+0.5, cos(180,540)=-1 */
    y[2] = s0 * c2 + s1 * c6 - s2 * c8 - s3 * c4 - s4;
    y[4] = s0 * c4 - s1 * c6 - s2 * c2 + s3 * c8 + s4;
    y[8] = s0 * c8 - s1 * c6 + s2 * c4 - s3 * c2 + s4;

    /* Odd outputs k = 1, 3, 5, 7 */
    y[3] = (d0 - d2 - d3) * c3;
    y[1] = d0 * c1 + d1 * c3 + d2 * c5 + d3 * c7;
    y[5] = d0 * c5 - d1 * c3 - d2 * c7 + d3 * c1;
    y[7] = d0 * c7 - d1 * c3 + d2 * c1 - d3 * c5;
}

/* ------------------------------------------------------------------ */
/* Fast 36-point forward MDCT (factored 36 -> 18 DCT-IV -> 2x9 DCT-II)*/
/*   out[k] = (1/9) * sum_{n=0}^{35} in[n]*w[n]*cos(pi/72*(2n+19)*(2k+1)) */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_mdct36_forward_scalar(
    const float in[36], const float window[36], float out[18])
{
    /* 2 * cos(pi/72 * (2r + 1)) for r = 0..17 */
    static const double p18[18] = {
        1.9980964431886870204,  1.9828897227476207877,  1.9525915046910256147,
        1.9074339095479100994,  1.8477590650225735123,  1.7740216663564433262,
        1.6867828901566039511,  1.5867066805824705658,  1.4745546950351605882,
        1.3511804152313212755,  1.2175228580174413917,  1.0745992166936478492,
        0.9234972264700208046,  0.7653668647301795435,  0.6014115722959712529,
        0.4328792278762067855,  0.2610523844401031831,  0.0872387747306720092
    };
    /* 2 * cos(pi/36 * (2r + 1)) for r = 0..8 */
    static const double p9[9] = {
        1.9923893961834911126,  1.9318516525781365735,  1.8126155740732998838,
        1.6383040885779835664,  1.4142135623730950488,  1.1471528727020922526,
        0.8452365234813989525,  0.5176380902050415247,  0.1743114854953163374
    };

    double y[36];
    for (int n = 0; n < 36; ++n)
        y[n] = (double)in[n] * (double)window[n];

    /* Fold 36 -> 18 DCT-IV input z[0..17] and pre-multiply for DCT-II */
    double w[18];
    for (int j = 0; j < 9; ++j) {
        double z_lo = -(y[26 - j] + y[27 + j]);
        double z_hi =   y[j]      - y[17 - j];
        w[j]     = z_lo * p18[j];
        w[9 + j] = z_hi * p18[9 + j];
    }

    /* Split 18-pt DCT-II into even 9-pt DCT-II + odd 9-pt DCT-IV -> DCT-II */
    double ev[9], od[9];
    for (int r = 0; r < 9; ++r) {
        ev[r] =  w[r] + w[17 - r];
        od[r] = (w[r] - w[17 - r]) * p9[r];
    }

    double de[9], do2[9];
    mpeg_layer3_dct9_ii_f64(ev, de);
    mpeg_layer3_dct9_ii_f64(od, do2);

    /* Reconstruct 18-pt DCT-II D[0..17] */
    double d[18];
    d[0] = de[0];
    d[1] = 0.5 * do2[0];
    for (int m = 1; m < 9; ++m) {
        d[2 * m]     = de[m];
        d[2 * m + 1] = do2[m] - d[2 * m - 1];
    }

    /* Reconstruct 18-pt DCT-IV C[0..17] and scale by 1/9 */
    const double inv9 = 1.0 / 9.0;
    double c = 0.5 * d[0];
    out[0] = (float)(c * inv9);
    for (int k = 1; k < 18; ++k) {
        c = d[k] - c;
        out[k] = (float)(c * inv9);
    }
}

/* ------------------------------------------------------------------ */
/* Fast 12-point forward MDCT (short block, factored 12 -> 6 -> 2x3)  */
/*   out[k] = (1/3) * sum_{n=0}^{11} in[n]*sin(pi/12*(n+0.5))         */
/*                    * cos(pi/24*(2n+7)*(2k+1))                      */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_mdct12_forward_scalar(
    const float in[12], float out[6])
{
    /* 2 * cos(pi/24 * (2r + 1)) for r = 0..5 */
    static const double p6[6] = {
        1.9828897227476207877,  1.8477590650225735123,  1.5867066805824705658,
        1.2175228580174413917,  0.7653668647301795435,  0.2610523844401031831
    };
    /* 2 * cos(pi/12 * (2r + 1)) for r = 0..2 */
    static const double p3[3] = {
        1.9318516525781365735,  1.4142135623730950488,  0.5176380902050415247
    };
    static const double c30 = 0.86602540378443864676; /* cos(pi/6) */

    const float *win = mpeg_layer3_win_short_tbl;
    double y[12];
    for (int n = 0; n < 12; ++n)
        y[n] = (double)in[n] * (double)win[n];

    /* Fold 12 -> 6 DCT-IV */
    double w[6];
    for (int j = 0; j < 3; ++j) {
        double z_lo = -(y[8 - j] + y[9 + j]);
        double z_hi =   y[j]     - y[5 - j];
        w[j]     = z_lo * p6[j];
        w[3 + j] = z_hi * p6[3 + j];
    }

    /* Split 6-pt DCT-II into even 3-pt DCT-II and odd 3-pt DCT-IV -> DCT-II */
    double e0 = w[0] + w[5], e1 = w[1] + w[4], e2 = w[2] + w[3];
    double o0 = (w[0] - w[5]) * p3[0];
    double o1 = (w[1] - w[4]) * p3[1];
    double o2 = (w[2] - w[3]) * p3[2];

    /* 3-pt DCT-II: Y[0]=a+b+c, Y[1]=(a-c)*cos(30), Y[2]=0.5*(a+c)-b */
    double de0 = e0 + e1 + e2;
    double de1 = (e0 - e2) * c30;
    double de2 = 0.5 * (e0 + e2) - e1;

    double do0 = o0 + o1 + o2;
    double do1 = (o0 - o2) * c30;
    double do2 = 0.5 * (o0 + o2) - o1;

    double d[6];
    d[0] = de0;
    d[1] = 0.5 * do0;
    d[2] = de1;
    d[3] = do1 - d[1];
    d[4] = de2;
    d[5] = do2 - d[3];

    double c = 0.5 * d[0];
    out[0] = (float)c;
    for (int k = 1; k < 6; ++k) {
        c = d[k] - c;
        out[k] = (float)c;
    }
}

/* ------------------------------------------------------------------ */
/* Compute forward MDCT for all 32 subbands                           */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_mdct_forward_compute(
    const float                  subband[18][32],
    float                        overlap[32][18],
    mpeg_layer3_block_type       block_type,
    float                       *out_mdct,      /* 576 */
    const mpeg_layer3_simd_table *simd)
{
    const float *w_long = mpeg_layer3_window_get((int)block_type);
    const float inv3 = 1.0f / 3.0f;

    if (block_type != MPEG_LAYER3_BLOCK_SHORT &&
        simd != NULL && simd->mdct36_forward_32 != NULL) {
        simd->mdct36_forward_32(subband, overlap, w_long, out_mdct);
    } else {
        for (int sb = 0; sb < 32; ++sb) {
            float in36[36];
            for (int i = 0; i < 18; ++i)
                in36[i] = overlap[sb][i];
            for (int i = 0; i < 18; ++i) {
                float s = subband[i][sb];
                in36[18 + i] = s;
                overlap[sb][i] = s;
            }

            if (block_type == MPEG_LAYER3_BLOCK_SHORT) {
                for (int w = 0; w < 3; ++w) {
                    float out6[6];
                    mpeg_layer3_mdct12_forward_scalar(in36 + (w + 1) * 6, out6);
                    for (int k = 0; k < 6; ++k)
                        out_mdct[sb * 18 + w * 6 + k] = out6[k] * inv3;
                }
            } else {
                mpeg_layer3_mdct36_forward_scalar(in36, w_long, out_mdct + sb * 18);
            }
        }
    }

    mpeg_layer3_mdct_forward_antialias(out_mdct, block_type);
}

#endif /* MPEG_LAYER3_MDCT_FORWARD_H */
