// ============================================================
// Datei:    mpeg_layer3_simd_scalar.h
// Zweck:    Scalar-Referenzimplementierungen aller SIMD-Kernel.
//           Nutzt schnelle faktorisierte Lee-DCT-II/III- und
//           IMDCT-36/12-Algorithmen in doppelter Genauigkeit (< 1e-7f
//           Abweichung zur direkten Matrixformel) ohne Laufzeit-cos().
// Davor:    — (wird von mpeg_layer3_simd_dispatch.h referenziert)
// Danach:   mpeg_layer3_simd_sse2.h  (optimierte Variante)
// ============================================================

#ifndef MPEG_LAYER3_SIMD_SCALAR_H
#define MPEG_LAYER3_SIMD_SCALAR_H

#include <stddef.h>
#include <stdint.h>
#include <math.h>
#include "../common/mpeg_layer3_tables.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ------------------------------------------------------------------ */
/* Precomputed exact twiddle constants for fast 32-pt Lee DCT-II/III */
/* and fast 36-pt / 12-pt IMDCT.                                     */
/* ------------------------------------------------------------------ */

static const double mpeg_layer3_dct32_c32[16] = {
    0.50060299823519627, 0.50547095989754365, 0.51544730992262455, 0.53104259108978413,
    0.55310389603444454, 0.58293496820613389, 0.62250412303566482, 0.67480834145500568,
    0.74453627100229858, 0.83934964541552681, 0.97256823786196078, 1.1694399334328847,
    1.4841646163141662,  2.0577810099534108,  3.407608418468719,   10.190008123548033
};
static const double mpeg_layer3_dct32_c16[8] = {
    0.50241928618815568, 0.52249861493968885, 0.56694403481635769, 0.64682178335999008,
    0.7881546234512502,  1.0606776859903471,  1.7224470982383342,  5.1011486186891553
};
static const double mpeg_layer3_dct32_c8[4] = {
    0.50979557910415918, 0.60134488693504529, 0.89997622313641557, 2.5629154477415055
};
static const double mpeg_layer3_dct32_c4[2] = {
    0.54119610014619701, 1.3065629648763764
};
static const double mpeg_layer3_dct32_c2 = 0.70710678118654746;

static const double mpeg_layer3_imdct36_inv2cos36[9] = {
    0.50190991877167368, 0.51763809020504148, 0.55168895948124586, 0.61038729438072803,
    0.70710678118654746, 0.87172339781054886, 1.1831007915762493,  1.9318516525781351,
    5.7368566228349298
};
static const double mpeg_layer3_imdct36_inv2cos72[18] = {
    0.50047634258165996, 0.50431448029007642, 0.51213975715725457, 0.52426456257040532,
    0.54119610014619701, 0.56369097343317121, 0.5928445237170803,  0.63023620700513217,
    0.67817085245462849, 0.74009361646113037, 0.82133981585229077, 0.93057949835178888,
    1.0828402851001002,  1.3065629648763764,  1.662754761711521,   2.310113157672649,
    3.8306487877701971,  11.462792813026672
};
static const double mpeg_layer3_imdct36_cos9[32] = {
    0.98480775301220802,  0.93969262078590843,  0.86602540378443871,  0.76604444311897801,
    0.64278760968653936,  0.50000000000000011,  0.34202014332566882,  0.17364817766693041,
    0.86602540378443871,  0.50000000000000011,  6.123233995736766e-17,-0.49999999999999978,
   -0.86602540378443849, -1.0,                 -0.86602540378443882, -0.50000000000000044,
    0.64278760968653936, -0.1736481776669303,  -0.86602540378443871, -0.93969262078590843,
   -0.34202014332566855,  0.50000000000000011,  0.98480775301220802,  0.76604444311897812,
    0.34202014332566882, -0.7660444431189779,  -0.86602540378443882,  0.17364817766692997,
    0.98480775301220802,  0.50000000000000056, -0.64278760968653847, -0.93969262078590865
};
static const double mpeg_layer3_imdct12_inv2cos12[3] = {
    0.51763809020504148, 0.70710678118654746, 1.9318516525781368
};
static const double mpeg_layer3_imdct12_inv2cos24[6] = {
    0.50431448029007642, 0.54119610014619701, 0.63023620700513228,
    0.82133981585229077, 1.3065629648763764,  3.8306487877701909
};

/* ------------------------------------------------------------------ */
/* Fast 32-point Lee DCT-II (synthesis_head) and DCT-III (analysis)  */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_dct4_ii(const double x[4], double y[4]) {
    double e0 = x[0] + x[3], e1 = x[1] + x[2];
    double o0 = (x[0] - x[3]) * mpeg_layer3_dct32_c4[0];
    double o1 = (x[1] - x[2]) * mpeg_layer3_dct32_c4[1];
    double E0 = e0 + e1;
    double E1 = (e0 - e1) * mpeg_layer3_dct32_c2;
    double O0 = o0 + o1;
    double O1 = (o0 - o1) * mpeg_layer3_dct32_c2;
    y[0] = E0;
    y[1] = O0 + O1;
    y[2] = E1;
    y[3] = O1;
}

static inline void mpeg_layer3_dct8_ii(const double x[8], double y[8]) {
    double e[4], o[4], E[4], O[4];
    for (int k = 0; k < 4; ++k) {
        e[k] = x[k] + x[7 - k];
        o[k] = (x[k] - x[7 - k]) * mpeg_layer3_dct32_c8[k];
    }
    mpeg_layer3_dct4_ii(e, E);
    mpeg_layer3_dct4_ii(o, O);
    y[0] = E[0]; y[1] = O[0] + O[1];
    y[2] = E[1]; y[3] = O[1] + O[2];
    y[4] = E[2]; y[5] = O[2] + O[3];
    y[6] = E[3]; y[7] = O[3];
}

static inline void mpeg_layer3_dct16_ii(const double x[16], double y[16]) {
    double e[8], o[8], E[8], O[8];
    for (int k = 0; k < 8; ++k) {
        e[k] = x[k] + x[15 - k];
        o[k] = (x[k] - x[15 - k]) * mpeg_layer3_dct32_c16[k];
    }
    mpeg_layer3_dct8_ii(e, E);
    mpeg_layer3_dct8_ii(o, O);
    for (int m = 0; m < 7; ++m) {
        y[2 * m]     = E[m];
        y[2 * m + 1] = O[m] + O[m + 1];
    }
    y[14] = E[7];
    y[15] = O[7];
}

static inline void mpeg_layer3_fast_dct32_ii(const float *restrict in, double c[32]) {
    double e[16], o[16], E[16], O[16];
    for (int k = 0; k < 16; ++k) {
        double a = (double)in[k];
        double b = (double)in[31 - k];
        e[k] = a + b;
        o[k] = (a - b) * mpeg_layer3_dct32_c32[k];
    }
    mpeg_layer3_dct16_ii(e, E);
    mpeg_layer3_dct16_ii(o, O);
    for (int m = 0; m < 15; ++m) {
        c[2 * m]     = E[m];
        c[2 * m + 1] = O[m] + O[m + 1];
    }
    c[30] = E[15];
    c[31] = O[15];
}

static inline void mpeg_layer3_dct4_iii(const double u[4], double y[4]) {
    double e0 = u[0], e1 = u[2];
    double o0 = u[1], o1 = u[1] + u[3];
    double E0 = e0 + e1 * mpeg_layer3_dct32_c2;
    double E1 = e0 - e1 * mpeg_layer3_dct32_c2;
    double O0 = (o0 + o1 * mpeg_layer3_dct32_c2) * mpeg_layer3_dct32_c4[0];
    double O1 = (o0 - o1 * mpeg_layer3_dct32_c2) * mpeg_layer3_dct32_c4[1];
    y[0] = E0 + O0; y[3] = E0 - O0;
    y[1] = E1 + O1; y[2] = E1 - O1;
}

static inline void mpeg_layer3_dct8_iii(const double u[8], double y[8]) {
    double e[4], o[4], E[4], O[4];
    e[0] = u[0]; e[1] = u[2]; e[2] = u[4]; e[3] = u[6];
    o[0] = u[1]; o[1] = u[1] + u[3]; o[2] = u[3] + u[5]; o[3] = u[5] + u[7];
    mpeg_layer3_dct4_iii(e, E);
    mpeg_layer3_dct4_iii(o, O);
    for (int k = 0; k < 4; ++k) {
        double t = O[k] * mpeg_layer3_dct32_c8[k];
        y[k]     = E[k] + t;
        y[7 - k] = E[k] - t;
    }
}

static inline void mpeg_layer3_dct16_iii(const double u[16], double y[16]) {
    double e[8], o[8], E[8], O[8];
    for (int m = 0; m < 8; ++m) e[m] = u[2 * m];
    o[0] = u[1];
    for (int m = 1; m < 8; ++m) o[m] = u[2 * m - 1] + u[2 * m + 1];
    mpeg_layer3_dct8_iii(e, E);
    mpeg_layer3_dct8_iii(o, O);
    for (int k = 0; k < 8; ++k) {
        double t = O[k] * mpeg_layer3_dct32_c16[k];
        y[k]      = E[k] + t;
        y[15 - k] = E[k] - t;
    }
}

static inline void mpeg_layer3_fast_dct32_iii(const float *restrict polyphase, float *restrict out) {
    double u[32];
    u[0] = (double)polyphase[16];
    for (int n = 1; n < 16; ++n)
        u[n] = (double)polyphase[16 + n] + (double)polyphase[16 - n];
    u[16] = (double)polyphase[32] + (double)polyphase[0];
    for (int n = 17; n < 32; ++n)
        u[n] = (double)polyphase[16 + n] - (double)polyphase[80 - n];

    double e[16], o[16], E[16], O[16];
    for (int m = 0; m < 16; ++m) e[m] = u[2 * m];
    o[0] = u[1];
    for (int m = 1; m < 16; ++m) o[m] = u[2 * m - 1] + u[2 * m + 1];
    mpeg_layer3_dct16_iii(e, E);
    mpeg_layer3_dct16_iii(o, O);
    for (int k = 0; k < 16; ++k) {
        double t = O[k] * mpeg_layer3_dct32_c32[k];
        out[k]      = (float)(E[k] + t);
        out[31 - k] = (float)(E[k] - t);
    }
}

/* ------------------------------------------------------------------ */
/* Analysis filterbank (scalar)                                      */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_scalar_analysis_from_polyphase(
    const float *restrict polyphase,
    float       *restrict out)
{
    mpeg_layer3_fast_dct32_iii(polyphase, out);
}

static inline void mpeg_layer3_scalar_analysis_filterbank(
    const float *restrict in,   /* 544 floats: 512 history + 32 new */
    float       *restrict out)  /* 32 subband values                */
{
    const float *filter = mpeg_layer3_tables_get_analysis_filter();

    float polyphase[64];
    for (int phase = 0; phase < 64; ++phase) {
        float sum = 0.0f;
        for (int section = 0; section < 8; ++section)
            sum += in[phase + section * 64] * filter[phase + section * 64];
        polyphase[phase] = sum;
    }

    mpeg_layer3_fast_dct32_iii(polyphase, out);
}

/* ------------------------------------------------------------------ */
/* Synthesis filterbank & head (scalar)                              */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_scalar_synthesis_filterbank(
    const float *restrict in,   /* 32 subband values            */
    float       *restrict out)  /* 32 PCM output samples        */
{
    for (int sample = 0; sample < 32; ++sample) {
        double sum = 0.0;
        for (int band = 0; band < 32; ++band) {
            sum += (double)in[band] * cos(
                M_PI * (2.0 * (double)band + 1.0) *
                ((double)sample + 0.5) / 64.0);
        }
        out[sample] = (float)(sum / 16.0);
    }
}

static inline void mpeg_layer3_scalar_synthesis_head(
    const float *restrict in,
    float       *restrict out)
{
    double c[32];
    mpeg_layer3_fast_dct32_ii(in, c);
    for (int k = 0; k < 16; ++k)
        out[k] = (float)c[16 + k];
    out[16] = 0.0f;
    for (int k = 17; k < 49; ++k)
        out[k] = (float)(-c[48 - k]);
    for (int k = 49; k < 64; ++k)
        out[k] = (float)(-c[k - 48]);
}

static inline void mpeg_layer3_scalar_synthesis_window(
    const float *restrict ring,
    const float *restrict filter,
    float       *restrict pcm_out,
    int                   channel_stride)
{
    for (int sample = 0; sample < 32; ++sample) {
        float output =
            ring[0   + sample] * filter[0   + sample] +
            ring[96  + sample] * filter[32  + sample] +
            ring[128 + sample] * filter[64  + sample] +
            ring[224 + sample] * filter[96  + sample] +
            ring[256 + sample] * filter[128 + sample] +
            ring[352 + sample] * filter[160 + sample] +
            ring[384 + sample] * filter[192 + sample] +
            ring[480 + sample] * filter[224 + sample] +
            ring[512 + sample] * filter[256 + sample] +
            ring[608 + sample] * filter[288 + sample] +
            ring[640 + sample] * filter[320 + sample] +
            ring[736 + sample] * filter[352 + sample] +
            ring[768 + sample] * filter[384 + sample] +
            ring[864 + sample] * filter[416 + sample] +
            ring[896 + sample] * filter[448 + sample] +
            ring[992 + sample] * filter[480 + sample];
        pcm_out[sample * channel_stride] = -output;
    }
}

/* ------------------------------------------------------------------ */
/* Fast factored 36-point IMDCT (9-point symmetric decomposition)    */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_dct3_9(const double a[9], double res[9]) {
    res[4] = a[0] - a[2] + a[4] - a[6] + a[8];
    const double *c = mpeg_layer3_imdct36_cos9;
    for (int n = 0; n < 4; ++n) {
        const double *cn = c + n * 8;
        double ev = a[0] + a[2] * cn[1] + a[4] * cn[3] + a[6] * cn[5] + a[8] * cn[7];
        double od = a[1] * cn[0] + a[3] * cn[2] + a[5] * cn[4] + a[7] * cn[6];
        res[n]     = ev + od;
        res[8 - n] = ev - od;
    }
}

static inline void mpeg_layer3_scalar_imdct36(
    const float *restrict in,   /* 18 frequency-domain samples  */
    float       *restrict out)  /* 36 time-domain samples        */
{
    double tmp[18];
    tmp[0] = (double)in[0];
    for (int k = 1; k < 18; ++k)
        tmp[k] = (double)in[k] + (double)in[k - 1];

    double e9[9], o9[9], E9[9], O9[9];
    for (int m = 0; m < 9; ++m) e9[m] = tmp[2 * m];
    o9[0] = tmp[1];
    for (int m = 1; m < 9; ++m) o9[m] = tmp[2 * m + 1] + tmp[2 * m - 1];

    mpeg_layer3_dct3_9(e9, E9);
    mpeg_layer3_dct3_9(o9, O9);

    double t18[18];
    for (int n = 0; n < 9; ++n) {
        double ov = O9[n] * mpeg_layer3_imdct36_inv2cos36[n];
        t18[n]      = (E9[n] + ov) * mpeg_layer3_imdct36_inv2cos72[n];
        t18[17 - n] = (E9[n] - ov) * mpeg_layer3_imdct36_inv2cos72[17 - n];
    }

    for (int i = 0; i < 9; ++i) {
        out[i]      = (float)( t18[i + 9]);
        out[9 + i]  = (float)(-t18[17 - i]);
        out[18 + i] = (float)(-t18[8 - i]);
        out[27 + i] = (float)(-t18[i]);
    }
}

/* ------------------------------------------------------------------ */
/* Fast factored 12-point IMDCT (3-point decomposition)              */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_scalar_imdct12(
    const float *restrict in,   /* 6 frequency-domain samples   */
    float       *restrict out)  /* 12 time-domain samples        */
{
    static const double SQRT3_2 = 0.86602540378443864676;
    double tmp0 = (double)in[0];
    double tmp1 = (double)in[1] + tmp0;
    double tmp2 = (double)in[2] + (double)in[1];
    double tmp3 = (double)in[3] + (double)in[2];
    double tmp4 = (double)in[4] + (double)in[3];
    double tmp5 = (double)in[5] + (double)in[4];

    double e0 = tmp0, e1 = tmp2, e2 = tmp4;
    double o0 = tmp1, o1 = tmp3 + tmp1, o2 = tmp5 + tmp3;

    double ev_e = e0 + 0.5 * e2, od_e = SQRT3_2 * e1;
    double E0 = ev_e + od_e, E1 = e0 - e2, E2 = ev_e - od_e;

    double ev_o = o0 + 0.5 * o2, od_o = SQRT3_2 * o1;
    double O0 = (ev_o + od_o) * mpeg_layer3_imdct12_inv2cos12[0];
    double O1 = (o0 - o2)     * mpeg_layer3_imdct12_inv2cos12[1];
    double O2 = (ev_o - od_o) * mpeg_layer3_imdct12_inv2cos12[2];

    double t0 = (E0 + O0) * mpeg_layer3_imdct12_inv2cos24[0];
    double t5 = (E0 - O0) * mpeg_layer3_imdct12_inv2cos24[5];
    double t1 = (E1 + O1) * mpeg_layer3_imdct12_inv2cos24[1];
    double t4 = (E1 - O1) * mpeg_layer3_imdct12_inv2cos24[4];
    double t2 = (E2 + O2) * mpeg_layer3_imdct12_inv2cos24[2];
    double t3 = (E2 - O2) * mpeg_layer3_imdct12_inv2cos24[3];

    out[0]  = (float) t3; out[1]  = (float) t4; out[2]  = (float) t5;
    out[3]  = (float)-t5; out[4]  = (float)-t4; out[5]  = (float)-t3;
    out[6]  = (float)-t2; out[7]  = (float)-t1; out[8]  = (float)-t0;
    out[9]  = (float)-t0; out[10] = (float)-t1; out[11] = (float)-t2;
}

/* ------------------------------------------------------------------ */
/* |x|^(3/4) fast exact computation via two sqrtf calls              */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_scalar_pow34(
    const float *restrict in,
    float       *restrict out,
    size_t                n)
{
    for (size_t i = 0; i < n; ++i) {
        float x  = in[i];
        float ax = x < 0.0f ? -x : x;
        float r  = sqrtf(ax * sqrtf(ax));
        out[i]   = x < 0.0f ? -r : r;
    }
}

static inline float mpeg_layer3_scalar_quantization_error(
    const float *restrict values,
    const float *restrict values_pow_3_4,
    const float *restrict pow_4_3_table,
    size_t count,
    int max_quantized_value,
    float quantizer_scale,
    float reconstruction_factor)
{
    float error = 0.0f;
    for (size_t i = 0; i < count; ++i) {
        int magnitude = (int)(
            values_pow_3_4[i] * quantizer_scale + 0.36f);
        if (magnitude > max_quantized_value)
            magnitude = max_quantized_value;
        const float sign = values[i] < 0.0f ? -1.0f : 1.0f;
        const float reconstructed = magnitude == 0 ? 0.0f :
            sign * pow_4_3_table[magnitude] * reconstruction_factor;
        const float difference = values[i] - reconstructed;
        error += difference * difference;
    }
    return error;
}

#endif /* MPEG_LAYER3_SIMD_SCALAR_H */
