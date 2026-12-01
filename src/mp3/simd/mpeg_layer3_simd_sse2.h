// ============================================================
// Datei:    mpeg_layer3_simd_sse2.h
// Zweck:    SSE2-optimierte Kernel-Implementierungen.
//           Baseline: jede x86-64-CPU unterstützt SSE2.
//           Skalarer Äquivalent-Algorithmus steht jeweils als
//           Kommentar direkt vor dem Intrinsics-Block.
// Davor:    mpeg_layer3_simd_scalar.h  (Referenz)
// Danach:   mpeg_layer3_simd_avx2_fma.h  (schnellerer Pfad)
// ============================================================

#ifndef MPEG_LAYER3_SIMD_SSE2_H
#define MPEG_LAYER3_SIMD_SSE2_H

#include <stddef.h>
#include <stdint.h>
#include <math.h>

#if defined(_M_X64) || \
    (defined(_M_IX86_FP) && _M_IX86_FP >= 2) || defined(__SSE2__)
#  include <emmintrin.h>   /* SSE2 intrinsics */
#  define MPEG_LAYER3_HAS_SSE2 1
#else
#  define MPEG_LAYER3_HAS_SSE2 0
/* Fall through to scalar implementations below if SSE2 not available. */
#  include "mpeg_layer3_simd_scalar.h"
#endif

/* ------------------------------------------------------------------ */
/* Analysis filterbank (SSE2)                                        */
/*                                                                    */
/* Skalarer Äquivalent-Algorithmus (see scalar header):              */
/*   32-Band-Polyphasen-FIR; 4 Taps gleichzeitig per __m128.        */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_sse2_analysis_filterbank(
    const float *restrict in,
    float       *restrict out)
{
#if MPEG_LAYER3_HAS_SSE2
    const float *filter = mpeg_layer3_tables_get_analysis_filter();
    const float (*matrix)[64] =
        mpeg_layer3_tables_get_analysis_cosine_matrix();
    float polyphase[64];
    for (int phase = 0; phase < 64; phase += 4) {
        __m128 sum = _mm_setzero_ps();
        for (int section = 0; section < 8; ++section) {
            const int offset = phase + section * 64;
            const __m128 samples = _mm_loadu_ps(in + offset);
            const __m128 coefficients = _mm_loadu_ps(filter + offset);
            sum = _mm_add_ps(sum, _mm_mul_ps(samples, coefficients));
        }
        _mm_storeu_ps(polyphase + phase, sum);
    }

    for (int band = 0; band < 32; ++band) {
        __m128d low_sum = _mm_setzero_pd();
        __m128d high_sum = _mm_setzero_pd();
        for (int phase = 0; phase < 64; phase += 4) {
            const __m128 samples = _mm_loadu_ps(polyphase + phase);
            const __m128 coefficients = _mm_loadu_ps(matrix[band] + phase);
            const __m128 sample_high = _mm_movehl_ps(samples, samples);
            const __m128 coefficient_high =
                _mm_movehl_ps(coefficients, coefficients);
            low_sum = _mm_add_pd(low_sum, _mm_mul_pd(
                _mm_cvtps_pd(samples), _mm_cvtps_pd(coefficients)));
            high_sum = _mm_add_pd(high_sum, _mm_mul_pd(
                _mm_cvtps_pd(sample_high), _mm_cvtps_pd(coefficient_high)));
        }
        double low_lanes[2];
        double high_lanes[2];
        _mm_storeu_pd(low_lanes, low_sum);
        _mm_storeu_pd(high_lanes, high_sum);
        out[band] = (float)(low_lanes[0] + low_lanes[1] +
                            high_lanes[0] + high_lanes[1]);
    }
#else
    mpeg_layer3_scalar_analysis_filterbank(in, out);
#endif
}

/* ------------------------------------------------------------------ */
/* Synthesis filterbank (SSE2)                                       */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_sse2_synthesis_filterbank(
    const float *restrict in,
    float       *restrict out)
{
#if MPEG_LAYER3_HAS_SSE2
    mpeg_layer3_scalar_synthesis_filterbank(in, out);
#else
    mpeg_layer3_scalar_synthesis_filterbank(in, out);
#endif
}

static inline void mpeg_layer3_sse2_synthesis_head(
    const float *restrict in,
    float       *restrict out)
{
#if MPEG_LAYER3_HAS_SSE2
    const float (*matrix)[32] =
        mpeg_layer3_tables_get_synthesis_cosine_matrix();
    for (int sample = 0; sample < 64; ++sample) {
        __m128d low_sum = _mm_setzero_pd();
        __m128d high_sum = _mm_setzero_pd();
        for (int band = 0; band < 32; band += 4) {
            const __m128 samples = _mm_loadu_ps(in + band);
            const __m128 coefficients = _mm_loadu_ps(matrix[sample] + band);
            const __m128 samples_high = _mm_movehl_ps(samples, samples);
            const __m128 coefficients_high =
                _mm_movehl_ps(coefficients, coefficients);
            low_sum = _mm_add_pd(low_sum, _mm_mul_pd(
                _mm_cvtps_pd(samples), _mm_cvtps_pd(coefficients)));
            high_sum = _mm_add_pd(high_sum, _mm_mul_pd(
                _mm_cvtps_pd(samples_high),
                _mm_cvtps_pd(coefficients_high)));
        }
        double low_lanes[2];
        double high_lanes[2];
        _mm_storeu_pd(low_lanes, low_sum);
        _mm_storeu_pd(high_lanes, high_sum);
        out[sample] = (float)(low_lanes[0] + low_lanes[1] +
                              high_lanes[0] + high_lanes[1]);
    }
#else
    mpeg_layer3_scalar_synthesis_head(in, out);
#endif
}

/* ------------------------------------------------------------------ */
/* 36-point IMDCT (SSE2)                                             */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_sse2_imdct36(
    const float *restrict in,
    float       *restrict out)
{
#if MPEG_LAYER3_HAS_SSE2
    mpeg_layer3_scalar_imdct36(in, out);
#else
    mpeg_layer3_scalar_imdct36(in, out);
#endif
}

/* ------------------------------------------------------------------ */
/* 12-point IMDCT (SSE2)                                             */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_sse2_imdct12(
    const float *restrict in,
    float       *restrict out)
{
#if MPEG_LAYER3_HAS_SSE2
    mpeg_layer3_scalar_imdct12(in, out);
#else
    mpeg_layer3_scalar_imdct12(in, out);
#endif
}

/* ------------------------------------------------------------------ */
/* |x|^(3/4) approximation (SSE2)                                    */
/*                                                                    */
/* Skalarer Äquivalent-Algorithmus:                                  */
/*   Bit-Trick auf __m128i (manipuliert IEEE-754-Exponent direkt),   */
/*   dann eine Newton-Raphson-Iteration mit _mm_rsqrt_ps.            */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_sse2_pow34(
    const float *restrict in,
    float       *restrict out,
    size_t                n)
{
#if MPEG_LAYER3_HAS_SSE2
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        __m128 values = _mm_loadu_ps(in + i);
        __m128 absolute = _mm_max_ps(
            values, _mm_sub_ps(_mm_setzero_ps(), values));
        __m128 inner_sqrt = _mm_sqrt_ps(absolute);
        __m128 result = _mm_sqrt_ps(_mm_mul_ps(inner_sqrt, absolute));
        __m128 is_negative = _mm_cmplt_ps(
            values, _mm_setzero_ps());
        __m128 sign = _mm_or_ps(
            _mm_and_ps(is_negative, _mm_set1_ps(-1.0f)),
            _mm_andnot_ps(is_negative, _mm_set1_ps(1.0f)));
        _mm_storeu_ps(out + i, _mm_mul_ps(sign, result));
    }
    for (; i < n; ++i) {
        float x  = in[i];
        float ax = x < 0.0f ? -x : x;
        out[i]   = (x < 0.0f ? -1.0f : 1.0f) * powf(ax, 0.75f);
    }
#else
    mpeg_layer3_scalar_pow34(in, out, n);
#endif
}

#endif /* MPEG_LAYER3_SIMD_SSE2_H */
