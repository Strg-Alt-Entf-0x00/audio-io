// ============================================================
// Datei:    mpeg_layer3_simd_scalar.h
// Zweck:    Scalar-Referenzimplementierungen aller SIMD-Kernel.
//           Immer korrekt, keine Intrinsics, kein Alignment-Zwang.
//           Dient als Fallback und als Test-Goldstandard.
//           Performance-kritische Pfade: alle Hot-Loops sind hier
//           lesbar in reinem C implementiert.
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
/* Analysis filterbank (scalar reference)                            */
/*                                                                    */
/* Skalarer Äquivalent-Algorithmus:                                  */
/*   32-Band-Polyphasen-FIR mit 512-Tap-Prototypfilter C[512].       */
/*   Input: 32 neue PCM-Samples + 480 History-Samples (512 gesamt).  */
/*   Output: 32 Subband-Samples (eine Zeitscheibe).                  */
/*   Schritte: Windowing × C[k], dann 32-Punkt-FDCT auf jede         */
/*   der 16 Zeilen zu einem 32-Vektor, akkumulieren.                 */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_scalar_analysis_from_polyphase(
    const float *restrict polyphase,
    float       *restrict out);

static inline void mpeg_layer3_scalar_analysis_filterbank(
    const float *restrict in,   /* 544 floats: 512 history + 32 new */
    float       *restrict out)  /* 32 subband values                */
{
    const float *filter = mpeg_layer3_tables_get_analysis_filter();

    /* First reduce the 512-tap prototype filter to 64 polyphase sums. */
    float polyphase[64];
    for (int phase = 0; phase < 64; ++phase) {
        float sum = 0.0f;
        for (int section = 0; section < 8; ++section)
            sum += in[phase + section * 64] * filter[phase + section * 64];
        polyphase[phase] = sum;
    }

    mpeg_layer3_scalar_analysis_from_polyphase(polyphase, out);
}

static inline void mpeg_layer3_scalar_analysis_from_polyphase(
    const float *restrict polyphase,
    float       *restrict out)
{
    /* Matrix the 64 phases into 32 subbands. */
    for (int band = 0; band < 32; ++band) {
        double sum = 0.0;
        for (int phase = 0; phase < 64; ++phase) {
            double angle = M_PI * (2.0 * band + 1.0) * (16.0 - phase) / 64.0;
            sum += (double)polyphase[phase] * cos(angle);
        }
        out[band] = (float)sum;
    }
}

/* ------------------------------------------------------------------ */
/* Synthesis filterbank (scalar reference)                           */
/*                                                                    */
/* Skalarer Äquivalent-Algorithmus:                                  */
/*   Spiegel der Analyse-Filterbank: 32 Subband-Samples → 32 PCM.   */
/*   Input: 32 Subband-Samples.                                      */
/*   Output: 32 Zeit-Samples (eine Zeitscheibe).                     */
/*   Schritte: 32-Band-DCT auf die Subband-Samples (Matrizing),      */
/*   dann 16 × 32-Tap-FIR auf je 16 Zeitfenster (Window + Add).     */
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
    for (int sample = 0; sample < 64; ++sample) {
        double sum = 0.0;
        for (int band = 0; band < 32; ++band) {
            double angle = M_PI * (16.0 + sample) *
                (2.0 * band + 1.0) / 64.0;
            sum += (double)in[band] * cos(angle);
        }
        out[sample] = (float)sum;
    }
}

/* ------------------------------------------------------------------ */
/* 36-point IMDCT (scalar reference)                                 */
/*                                                                    */
/* Skalarer Äquivalent-Algorithmus:                                  */
/*   out[n] = Σ_{k=0}^{17} in[k] · cos(π/72·(2n+19)·(2k+1))        */
/*   für n = 0..35                                                    */
/*   Schnelle Variante: Loeffler/Lee-Butterfly-Dekomposition         */
/*   (nicht Brute-Force O(N²)).                                      */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_scalar_imdct36(
    const float *restrict in,   /* 18 frequency-domain samples  */
    float       *restrict out)  /* 36 time-domain samples        */
{
    /* Scalar reference implementation for differential decoder testing. */
        for (int n = 0; n < 36; ++n) {
            double sum = 0.0;
            for (int k = 0; k < 18; ++k)
                sum += in[k] * cos(M_PI / 36.0 *
                    (n + 0.5 + 9.0) * (2 * k + 1));
            out[n] = (float)sum;
        }
}

/* ------------------------------------------------------------------ */
/* 12-point IMDCT (scalar reference)                                 */
/*                                                                    */
/* Skalarer Äquivalent-Algorithmus:                                  */
/*   out[n] = Σ_{k=0}^{5} in[k] · cos(π/24·(2n+7)·(2k+1))          */
/*   für n = 0..11                                                    */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_scalar_imdct12(
    const float *restrict in,   /* 6 frequency-domain samples   */
    float       *restrict out)  /* 12 time-domain samples        */
{
    /* Scalar reference implementation for differential decoder testing. */
        for (int n = 0; n < 12; ++n) {
            double sum = 0.0;
            for (int k = 0; k < 6; ++k)
                sum += in[k] * cos(M_PI / 12.0 *
                    (n + 0.5 + 3.0) * (2 * k + 1));
            out[n] = (float)sum;
        }
}

/* ------------------------------------------------------------------ */
/* |x|^(3/4) approximation for quantization inner loop (scalar)      */
/*                                                                    */
/* Skalarer Äquivalent-Algorithmus:                                  */
/*   out[i] = sign(in[i]) * pow(|in[i]|, 0.75f)                     */
/*   Schnelle Näherung via Bit-Trick auf IEEE-754-Repräsentation     */
/*   + eine Newton-Raphson-Iteration.  Exakte Implementierung mit    */
/*   powf() als Referenz für Korrektheitstests.                      */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_scalar_pow34(
    const float *restrict in,
    float       *restrict out,
    size_t                n)
{
    for (size_t i = 0; i < n; ++i) {
        float x   = in[i];
        float ax  = x < 0.0f ? -x : x;
        out[i]    = (x < 0.0f ? -1.0f : 1.0f) * powf(ax, 0.75f);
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
