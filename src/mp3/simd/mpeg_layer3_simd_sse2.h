// ============================================================
// Datei:    mpeg_layer3_simd_sse2.h
// Zweck:    SSE2-optimierte Kernel-Implementierungen.
//           Baseline: jede x86-64-CPU unterstützt SSE2.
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
#  include "mpeg_layer3_simd_scalar.h"
#endif

static inline void mpeg_layer3_sse2_analysis_filterbank(
    const float *restrict in,
    float       *restrict out)
{
#if MPEG_LAYER3_HAS_SSE2
    const float *filter = mpeg_layer3_tables_get_analysis_filter();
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
    mpeg_layer3_fast_dct32_iii(polyphase, out);
#else
    mpeg_layer3_scalar_analysis_filterbank(in, out);
#endif
}

static inline void mpeg_layer3_sse2_synthesis_filterbank(
    const float *restrict in,
    float       *restrict out)
{
    mpeg_layer3_scalar_synthesis_filterbank(in, out);
}

static inline void mpeg_layer3_sse2_synthesis_head(
    const float *restrict in,
    float       *restrict out)
{
    mpeg_layer3_scalar_synthesis_head(in, out);
}

static inline void mpeg_layer3_sse2_synthesis_window(
    const float *restrict ring,
    const float *restrict filter,
    float       *restrict pcm_out,
    int                   channel_stride)
{
#if MPEG_LAYER3_HAS_SSE2
    static const int ring_offsets[16] = {
        0, 96, 128, 224, 256, 352, 384, 480,
        512, 608, 640, 736, 768, 864, 896, 992
    };
    const __m128 neg_zero = _mm_set1_ps(-0.0f);
    for (int sample = 0; sample < 32; sample += 4) {
        __m128 acc0 = _mm_setzero_ps();
        __m128 acc1 = _mm_setzero_ps();
        for (int i = 0; i < 16; i += 2) {
            acc0 = _mm_add_ps(acc0, _mm_mul_ps(
                _mm_loadu_ps(ring + ring_offsets[i] + sample),
                _mm_loadu_ps(filter + i * 32 + sample)));
            acc1 = _mm_add_ps(acc1, _mm_mul_ps(
                _mm_loadu_ps(ring + ring_offsets[i + 1] + sample),
                _mm_loadu_ps(filter + (i + 1) * 32 + sample)));
        }
        __m128 res = _mm_xor_ps(_mm_add_ps(acc0, acc1), neg_zero);
        if (channel_stride == 1) {
            _mm_storeu_ps(pcm_out + sample, res);
        } else {
            float tmp[4];
            _mm_storeu_ps(tmp, res);
            pcm_out[(sample + 0) * channel_stride] = tmp[0];
            pcm_out[(sample + 1) * channel_stride] = tmp[1];
            pcm_out[(sample + 2) * channel_stride] = tmp[2];
            pcm_out[(sample + 3) * channel_stride] = tmp[3];
        }
    }
#else
    mpeg_layer3_scalar_synthesis_window(ring, filter, pcm_out, channel_stride);
#endif
}

static inline void mpeg_layer3_sse2_imdct36(
    const float *restrict in,
    float       *restrict out)
{
    mpeg_layer3_scalar_imdct36(in, out);
}

static inline void mpeg_layer3_sse2_imdct12(
    const float *restrict in,
    float       *restrict out)
{
    mpeg_layer3_scalar_imdct12(in, out);
}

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
        float r  = sqrtf(ax * sqrtf(ax));
        out[i]   = x < 0.0f ? -r : r;
    }
#else
    mpeg_layer3_scalar_pow34(in, out, n);
#endif
}

#endif /* MPEG_LAYER3_SIMD_SSE2_H */
