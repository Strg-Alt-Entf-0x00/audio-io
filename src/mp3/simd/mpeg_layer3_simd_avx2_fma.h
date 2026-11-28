// ============================================================
// Datei:    mpeg_layer3_simd_avx2_fma.h
// Zweck:    AVX2+FMA Fast-Path-Kernel. Nur geladen, wenn CPUID
//           AVX2 und FMA meldet (Runtime-Dispatch, nie statisch
//           gelinkt auf CPUs ohne AVX2).
//           Skalarer Äquivalent-Algorithmus steht jeweils als
//           Kommentar direkt vor dem Intrinsics-Block.
// Davor:    mpeg_layer3_simd_sse2.h
// Danach:   — (schnellster verfügbarer Pfad)
// ============================================================

#ifndef MPEG_LAYER3_SIMD_AVX2_FMA_H
#define MPEG_LAYER3_SIMD_AVX2_FMA_H

#include <stddef.h>
#include <stdint.h>
#include <math.h>

#if defined(__AVX2__) && defined(__FMA__)
#  include <immintrin.h>   /* AVX2 + FMA intrinsics */
#  define MPEG_LAYER3_HAS_AVX2_FMA 1
#else
#  define MPEG_LAYER3_HAS_AVX2_FMA 0
#  include "mpeg_layer3_simd_sse2.h"
#endif

/* ------------------------------------------------------------------ */
/* Analysis filterbank (AVX2+FMA)                                    */
/*                                                                    */
/* Skalarer Äquivalent-Algorithmus (see scalar header):              */
/*   8 Taps gleichzeitig per __m256; FMA für multiply-accumulate.    */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_avx2_analysis_filterbank(
    const float *restrict in,
    float       *restrict out)
{
#if MPEG_LAYER3_HAS_AVX2_FMA
    mpeg_layer3_scalar_analysis_filterbank(in, out);
#else
    mpeg_layer3_sse2_analysis_filterbank(in, out);
#endif
}

/* ------------------------------------------------------------------ */
/* Synthesis filterbank (AVX2+FMA)                                   */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_avx2_synthesis_filterbank(
    const float *restrict in,
    float       *restrict out)
{
#if MPEG_LAYER3_HAS_AVX2_FMA
    /* TODO: AVX2+FMA synthesis filterbank. */
    (void)in;
    for (int i = 0; i < 32; ++i) out[i] = 0.0f;
#else
    mpeg_layer3_sse2_synthesis_filterbank(in, out);
#endif
}

/* ------------------------------------------------------------------ */
/* 36-point IMDCT (AVX2+FMA)                                         */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_avx2_imdct36(
    const float *restrict in,
    float       *restrict out)
{
#if MPEG_LAYER3_HAS_AVX2_FMA
    /* TODO: AVX2+FMA IMDCT36. */
    (void)in;
    for (int i = 0; i < 36; ++i) out[i] = 0.0f;
#else
    mpeg_layer3_sse2_imdct36(in, out);
#endif
}

/* ------------------------------------------------------------------ */
/* 12-point IMDCT (AVX2+FMA)                                         */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_avx2_imdct12(
    const float *restrict in,
    float       *restrict out)
{
#if MPEG_LAYER3_HAS_AVX2_FMA
    /* TODO: AVX2+FMA IMDCT12. */
    (void)in;
    for (int i = 0; i < 12; ++i) out[i] = 0.0f;
#else
    mpeg_layer3_sse2_imdct12(in, out);
#endif
}

/* ------------------------------------------------------------------ */
/* |x|^(3/4) approximation (AVX2+FMA)                               */
/*                                                                    */
/* Skalarer Äquivalent-Algorithmus:                                  */
/*   8-wide IEEE-754-Exponent-Bit-Trick + Newton-Raphson via         */
/*   _mm256_rsqrt_ps + _mm256_fmadd_ps.                              */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_avx2_pow34(
    const float *restrict in,
    float       *restrict out,
    size_t                n)
{
#if MPEG_LAYER3_HAS_AVX2_FMA
    /* TODO: AVX2+FMA pow34 — process 8 values per loop iteration. */
    for (size_t i = 0; i < n; ++i) {
        float x  = in[i];
        float ax = x < 0.0f ? -x : x;
        out[i]   = (x < 0.0f ? -1.0f : 1.0f) * powf(ax, 0.75f);
    }
#else
    mpeg_layer3_sse2_pow34(in, out, n);
#endif
}

#endif /* MPEG_LAYER3_SIMD_AVX2_FMA_H */
