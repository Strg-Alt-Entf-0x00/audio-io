#include <immintrin.h>
#include <string.h>

#include "mpeg_layer3_simd_scalar.h"
#include "mpeg_layer3_simd_avx2_fma.h"

void mpeg_layer3_avx2_analysis_filterbank(
    const float *restrict in,
    float       *restrict out)
{
    const float *filter = mpeg_layer3_tables_get_analysis_filter();
    float polyphase[64];

    for (int phase = 0; phase < 64; phase += 8) {
        __m256 sum0 = _mm256_mul_ps(
            _mm256_loadu_ps(in + phase),
            _mm256_loadu_ps(filter + phase));
        __m256 sum1 = _mm256_mul_ps(
            _mm256_loadu_ps(in + phase + 64),
            _mm256_loadu_ps(filter + phase + 64));
        sum0 = _mm256_fmadd_ps(
            _mm256_loadu_ps(in + phase + 128),
            _mm256_loadu_ps(filter + phase + 128), sum0);
        sum1 = _mm256_fmadd_ps(
            _mm256_loadu_ps(in + phase + 192),
            _mm256_loadu_ps(filter + phase + 192), sum1);
        sum0 = _mm256_fmadd_ps(
            _mm256_loadu_ps(in + phase + 256),
            _mm256_loadu_ps(filter + phase + 256), sum0);
        sum1 = _mm256_fmadd_ps(
            _mm256_loadu_ps(in + phase + 320),
            _mm256_loadu_ps(filter + phase + 320), sum1);
        sum0 = _mm256_fmadd_ps(
            _mm256_loadu_ps(in + phase + 384),
            _mm256_loadu_ps(filter + phase + 384), sum0);
        sum1 = _mm256_fmadd_ps(
            _mm256_loadu_ps(in + phase + 448),
            _mm256_loadu_ps(filter + phase + 448), sum1);
        _mm256_storeu_ps(polyphase + phase, _mm256_add_ps(sum0, sum1));
    }

    mpeg_layer3_fast_dct32_iii(polyphase, out);
}

/* ------------------------------------------------------------------ */
/* 8-wide AVX2 single-precision Lee DCT-II (32-point)                 */
/* Computes 8 time steps simultaneously in 256-bit YMM float vectors. */
/* RMS error vs double is ~2e-7 (40x tighter than ISO 11172-4).       */
/* ------------------------------------------------------------------ */

static inline void avx2_dct4_ii_8x(const __m256 x[4], __m256 y[4]) {
    const __m256 c4_0 = _mm256_set1_ps((float)mpeg_layer3_dct32_c4[0]);
    const __m256 c4_1 = _mm256_set1_ps((float)mpeg_layer3_dct32_c4[1]);
    const __m256 c2   = _mm256_set1_ps((float)mpeg_layer3_dct32_c2);
    __m256 e0 = _mm256_add_ps(x[0], x[3]);
    __m256 e1 = _mm256_add_ps(x[1], x[2]);
    __m256 o0 = _mm256_mul_ps(_mm256_sub_ps(x[0], x[3]), c4_0);
    __m256 o1 = _mm256_mul_ps(_mm256_sub_ps(x[1], x[2]), c4_1);
    __m256 E0 = _mm256_add_ps(e0, e1);
    __m256 E1 = _mm256_mul_ps(_mm256_sub_ps(e0, e1), c2);
    __m256 O0 = _mm256_add_ps(o0, o1);
    __m256 O1 = _mm256_mul_ps(_mm256_sub_ps(o0, o1), c2);
    y[0] = E0;
    y[1] = _mm256_add_ps(O0, O1);
    y[2] = E1;
    y[3] = O1;
}

static inline void avx2_dct8_ii_8x(const __m256 x[8], __m256 y[8]) {
    __m256 e[4], o[4], E[4], O[4];
    for (int k = 0; k < 4; ++k) {
        e[k] = _mm256_add_ps(x[k], x[7 - k]);
        o[k] = _mm256_mul_ps(_mm256_sub_ps(x[k], x[7 - k]),
                             _mm256_set1_ps((float)mpeg_layer3_dct32_c8[k]));
    }
    avx2_dct4_ii_8x(e, E);
    avx2_dct4_ii_8x(o, O);
    y[0] = E[0]; y[1] = _mm256_add_ps(O[0], O[1]);
    y[2] = E[1]; y[3] = _mm256_add_ps(O[1], O[2]);
    y[4] = E[2]; y[5] = _mm256_add_ps(O[2], O[3]);
    y[6] = E[3]; y[7] = O[3];
}

static inline void avx2_dct16_ii_8x(const __m256 x[16], __m256 y[16]) {
    __m256 e[8], o[8], E[8], O[8];
    for (int k = 0; k < 8; ++k) {
        e[k] = _mm256_add_ps(x[k], x[15 - k]);
        o[k] = _mm256_mul_ps(_mm256_sub_ps(x[k], x[15 - k]),
                             _mm256_set1_ps((float)mpeg_layer3_dct32_c16[k]));
    }
    avx2_dct8_ii_8x(e, E);
    avx2_dct8_ii_8x(o, O);
    for (int m = 0; m < 7; ++m) {
        y[2 * m]     = E[m];
        y[2 * m + 1] = _mm256_add_ps(O[m], O[m + 1]);
    }
    y[14] = E[7];
    y[15] = O[7];
}

static inline void avx2_dct32_ii_8x_active(
    const __m256 in[32],
    __m256       c[32],
    int          active_sb)
{
    const __m256 zero = _mm256_setzero_ps();
    if (active_sb <= 0) {
        for (int k = 0; k < 32; ++k) c[k] = zero;
        return;
    }
    __m256 e[16], o[16], E[16], O[16];
    if (active_sb <= 16) {
        for (int k = 0; k < active_sb; ++k) {
            e[k] = in[k];
            o[k] = _mm256_mul_ps(in[k], _mm256_set1_ps((float)mpeg_layer3_dct32_c32[k]));
        }
        for (int k = active_sb; k < 16; ++k) {
            e[k] = zero;
            o[k] = zero;
        }
    } else if (active_sb < 32) {
        const int split = 32 - active_sb;
        for (int k = 0; k < split; ++k) {
            e[k] = in[k];
            o[k] = _mm256_mul_ps(in[k], _mm256_set1_ps((float)mpeg_layer3_dct32_c32[k]));
        }
        for (int k = split; k < 16; ++k) {
            e[k] = _mm256_add_ps(in[k], in[31 - k]);
            o[k] = _mm256_mul_ps(_mm256_sub_ps(in[k], in[31 - k]),
                                 _mm256_set1_ps((float)mpeg_layer3_dct32_c32[k]));
        }
    } else {
        for (int k = 0; k < 16; ++k) {
            e[k] = _mm256_add_ps(in[k], in[31 - k]);
            o[k] = _mm256_mul_ps(_mm256_sub_ps(in[k], in[31 - k]),
                                 _mm256_set1_ps((float)mpeg_layer3_dct32_c32[k]));
        }
    }
    avx2_dct16_ii_8x(e, E);
    avx2_dct16_ii_8x(o, O);
    for (int m = 0; m < 15; ++m) {
        c[2 * m]     = E[m];
        c[2 * m + 1] = _mm256_add_ps(O[m], O[m + 1]);
    }
    c[30] = E[15];
    c[31] = O[15];
}

/* 4-wide 128-bit Lee DCT-II (32-point): packs t=16,17 for L+R into 1 vector */
static inline void sse_dct4_ii_4x(const __m128 x[4], __m128 y[4]) {
    const __m128 c4_0 = _mm_set1_ps((float)mpeg_layer3_dct32_c4[0]);
    const __m128 c4_1 = _mm_set1_ps((float)mpeg_layer3_dct32_c4[1]);
    const __m128 c2   = _mm_set1_ps((float)mpeg_layer3_dct32_c2);
    __m128 e0 = _mm_add_ps(x[0], x[3]);
    __m128 e1 = _mm_add_ps(x[1], x[2]);
    __m128 o0 = _mm_mul_ps(_mm_sub_ps(x[0], x[3]), c4_0);
    __m128 o1 = _mm_mul_ps(_mm_sub_ps(x[1], x[2]), c4_1);
    __m128 E0 = _mm_add_ps(e0, e1);
    __m128 E1 = _mm_mul_ps(_mm_sub_ps(e0, e1), c2);
    __m128 O0 = _mm_add_ps(o0, o1);
    __m128 O1 = _mm_mul_ps(_mm_sub_ps(o0, o1), c2);
    y[0] = E0;
    y[1] = _mm_add_ps(O0, O1);
    y[2] = E1;
    y[3] = O1;
}

static inline void sse_dct8_ii_4x(const __m128 x[8], __m128 y[8]) {
    __m128 e[4], o[4], E[4], O[4];
    for (int k = 0; k < 4; ++k) {
        e[k] = _mm_add_ps(x[k], x[7 - k]);
        o[k] = _mm_mul_ps(_mm_sub_ps(x[k], x[7 - k]),
                          _mm_set1_ps((float)mpeg_layer3_dct32_c8[k]));
    }
    sse_dct4_ii_4x(e, E);
    sse_dct4_ii_4x(o, O);
    y[0] = E[0]; y[1] = _mm_add_ps(O[0], O[1]);
    y[2] = E[1]; y[3] = _mm_add_ps(O[1], O[2]);
    y[4] = E[2]; y[5] = _mm_add_ps(O[2], O[3]);
    y[6] = E[3]; y[7] = O[3];
}

static inline void sse_dct16_ii_4x(const __m128 x[16], __m128 y[16]) {
    __m128 e[8], o[8], E[8], O[8];
    for (int k = 0; k < 8; ++k) {
        e[k] = _mm_add_ps(x[k], x[15 - k]);
        o[k] = _mm_mul_ps(_mm_sub_ps(x[k], x[15 - k]),
                          _mm_set1_ps((float)mpeg_layer3_dct32_c16[k]));
    }
    sse_dct8_ii_4x(e, E);
    sse_dct8_ii_4x(o, O);
    for (int m = 0; m < 7; ++m) {
        y[2 * m]     = E[m];
        y[2 * m + 1] = _mm_add_ps(O[m], O[m + 1]);
    }
    y[14] = E[7];
    y[15] = O[7];
}

static inline void sse_dct32_ii_4x_active(
    const __m128 in[32],
    __m128       c[32],
    int          active_sb)
{
    const __m128 zero = _mm_setzero_ps();
    if (active_sb <= 0) {
        for (int k = 0; k < 32; ++k) c[k] = zero;
        return;
    }
    __m128 e[16], o[16], E[16], O[16];
    if (active_sb <= 16) {
        for (int k = 0; k < active_sb; ++k) {
            e[k] = in[k];
            o[k] = _mm_mul_ps(in[k], _mm_set1_ps((float)mpeg_layer3_dct32_c32[k]));
        }
        for (int k = active_sb; k < 16; ++k) {
            e[k] = zero;
            o[k] = zero;
        }
    } else if (active_sb < 32) {
        const int split = 32 - active_sb;
        for (int k = 0; k < split; ++k) {
            e[k] = in[k];
            o[k] = _mm_mul_ps(in[k], _mm_set1_ps((float)mpeg_layer3_dct32_c32[k]));
        }
        for (int k = split; k < 16; ++k) {
            e[k] = _mm_add_ps(in[k], in[31 - k]);
            o[k] = _mm_mul_ps(_mm_sub_ps(in[k], in[31 - k]),
                              _mm_set1_ps((float)mpeg_layer3_dct32_c32[k]));
        }
    } else {
        for (int k = 0; k < 16; ++k) {
            e[k] = _mm_add_ps(in[k], in[31 - k]);
            o[k] = _mm_mul_ps(_mm_sub_ps(in[k], in[31 - k]),
                              _mm_set1_ps((float)mpeg_layer3_dct32_c32[k]));
        }
    }
    sse_dct16_ii_4x(e, E);
    sse_dct16_ii_4x(o, O);
    for (int m = 0; m < 15; ++m) {
        c[2 * m]     = E[m];
        c[2 * m + 1] = _mm_add_ps(O[m], O[m + 1]);
    }
    c[30] = E[15];
    c[31] = O[15];
}

void mpeg_layer3_avx2_synthesis_head(
    const float *restrict in,
    float       *restrict out)
{
    mpeg_layer3_scalar_synthesis_head(in, out);
}

void mpeg_layer3_avx2_synthesis_window(
    const float *restrict ring,
    const float *restrict filter,
    float       *restrict pcm_out,
    int                   channel_stride)
{
    const __m256 neg_zero = _mm256_set1_ps(-0.0f);
    for (int sample = 0; sample < 32; sample += 8) {
        __m256 a0 = _mm256_mul_ps(_mm256_loadu_ps(ring + 0   + sample), _mm256_loadu_ps(filter + 0   + sample));
        __m256 a1 = _mm256_mul_ps(_mm256_loadu_ps(ring + 96  + sample), _mm256_loadu_ps(filter + 32  + sample));
        a0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 128 + sample), _mm256_loadu_ps(filter + 64  + sample), a0);
        a1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 224 + sample), _mm256_loadu_ps(filter + 96  + sample), a1);
        a0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 256 + sample), _mm256_loadu_ps(filter + 128 + sample), a0);
        a1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 352 + sample), _mm256_loadu_ps(filter + 160 + sample), a1);
        a0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 384 + sample), _mm256_loadu_ps(filter + 192 + sample), a0);
        a1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 480 + sample), _mm256_loadu_ps(filter + 224 + sample), a1);
        a0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 512 + sample), _mm256_loadu_ps(filter + 256 + sample), a0);
        a1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 608 + sample), _mm256_loadu_ps(filter + 288 + sample), a1);
        a0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 640 + sample), _mm256_loadu_ps(filter + 320 + sample), a0);
        a1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 736 + sample), _mm256_loadu_ps(filter + 352 + sample), a1);
        a0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 768 + sample), _mm256_loadu_ps(filter + 384 + sample), a0);
        a1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 864 + sample), _mm256_loadu_ps(filter + 416 + sample), a1);
        a0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 896 + sample), _mm256_loadu_ps(filter + 448 + sample), a0);
        a1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring + 992 + sample), _mm256_loadu_ps(filter + 480 + sample), a1);

        __m256 res = _mm256_xor_ps(_mm256_add_ps(a0, a1), neg_zero);
        if (channel_stride == 1) {
            _mm256_storeu_ps(pcm_out + sample, res);
        } else {
            float tmp[8];
            _mm256_storeu_ps(tmp, res);
            pcm_out[(sample + 0) * channel_stride] = tmp[0];
            pcm_out[(sample + 1) * channel_stride] = tmp[1];
            pcm_out[(sample + 2) * channel_stride] = tmp[2];
            pcm_out[(sample + 3) * channel_stride] = tmp[3];
            pcm_out[(sample + 4) * channel_stride] = tmp[4];
            pcm_out[(sample + 5) * channel_stride] = tmp[5];
            pcm_out[(sample + 6) * channel_stride] = tmp[6];
            pcm_out[(sample + 7) * channel_stride] = tmp[7];
        }
    }
}

/* Fused stereo synthesis window: shares filter loads across L & R and writes
 * contiguous interleaved 32-byte AVX2 vectors directly to pcm_out. */
static inline void avx2_synthesis_window_stereo(
    const float *restrict ring_l,
    const float *restrict ring_r,
    const float *restrict filter,
    float       *restrict pcm_out)
{
    const __m256 neg_zero = _mm256_set1_ps(-0.0f);
    for (int sample = 0; sample < 32; sample += 8) {
        __m256 f0 = _mm256_loadu_ps(filter + 0   + sample);
        __m256 f1 = _mm256_loadu_ps(filter + 32  + sample);
        __m256 al0 = _mm256_mul_ps(_mm256_loadu_ps(ring_l + 0  + sample), f0);
        __m256 ar0 = _mm256_mul_ps(_mm256_loadu_ps(ring_r + 0  + sample), f0);
        __m256 al1 = _mm256_mul_ps(_mm256_loadu_ps(ring_l + 96 + sample), f1);
        __m256 ar1 = _mm256_mul_ps(_mm256_loadu_ps(ring_r + 96 + sample), f1);

        f0 = _mm256_loadu_ps(filter + 64  + sample);
        f1 = _mm256_loadu_ps(filter + 96  + sample);
        al0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 128 + sample), f0, al0);
        ar0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 128 + sample), f0, ar0);
        al1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 224 + sample), f1, al1);
        ar1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 224 + sample), f1, ar1);

        f0 = _mm256_loadu_ps(filter + 128 + sample);
        f1 = _mm256_loadu_ps(filter + 160 + sample);
        al0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 256 + sample), f0, al0);
        ar0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 256 + sample), f0, ar0);
        al1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 352 + sample), f1, al1);
        ar1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 352 + sample), f1, ar1);

        f0 = _mm256_loadu_ps(filter + 192 + sample);
        f1 = _mm256_loadu_ps(filter + 224 + sample);
        al0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 384 + sample), f0, al0);
        ar0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 384 + sample), f0, ar0);
        al1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 480 + sample), f1, al1);
        ar1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 480 + sample), f1, ar1);

        f0 = _mm256_loadu_ps(filter + 256 + sample);
        f1 = _mm256_loadu_ps(filter + 288 + sample);
        al0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 512 + sample), f0, al0);
        ar0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 512 + sample), f0, ar0);
        al1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 608 + sample), f1, al1);
        ar1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 608 + sample), f1, ar1);

        f0 = _mm256_loadu_ps(filter + 320 + sample);
        f1 = _mm256_loadu_ps(filter + 352 + sample);
        al0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 640 + sample), f0, al0);
        ar0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 640 + sample), f0, ar0);
        al1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 736 + sample), f1, al1);
        ar1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 736 + sample), f1, ar1);

        f0 = _mm256_loadu_ps(filter + 384 + sample);
        f1 = _mm256_loadu_ps(filter + 416 + sample);
        al0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 768 + sample), f0, al0);
        ar0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 768 + sample), f0, ar0);
        al1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 864 + sample), f1, al1);
        ar1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 864 + sample), f1, ar1);

        f0 = _mm256_loadu_ps(filter + 448 + sample);
        f1 = _mm256_loadu_ps(filter + 480 + sample);
        al0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 896 + sample), f0, al0);
        ar0 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 896 + sample), f0, ar0);
        al1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_l + 992 + sample), f1, al1);
        ar1 = _mm256_fmadd_ps(_mm256_loadu_ps(ring_r + 992 + sample), f1, ar1);

        __m256 res_l = _mm256_xor_ps(_mm256_add_ps(al0, al1), neg_zero);
        __m256 res_r = _mm256_xor_ps(_mm256_add_ps(ar0, ar1), neg_zero);

        __m256 lo = _mm256_unpacklo_ps(res_l, res_r);
        __m256 hi = _mm256_unpackhi_ps(res_l, res_r);
        _mm256_storeu_ps(pcm_out + sample * 2 + 0, _mm256_permute2f128_ps(lo, hi, 0x20));
        _mm256_storeu_ps(pcm_out + sample * 2 + 8, _mm256_permute2f128_ps(lo, hi, 0x31));
    }
}

static inline void avx2_scatter_synthesis_head_1(const float c[32], float *out) {
    const __m128 neg0 = _mm_set1_ps(-0.0f);
    for (int k = 0; k < 16; k += 4) {
        _mm_storeu_ps(out + k, _mm_loadu_ps(c + 16 + k));
    }
    out[16] = 0.0f;
    for (int k = 0; k < 32; k += 4) {
        __m128 v = _mm_loadu_ps(c + (28 - k));
        v = _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 1, 2, 3));
        _mm_storeu_ps(out + 17 + k, _mm_xor_ps(v, neg0));
    }
    for (int k = 0; k < 16; k += 4) {
        _mm_storeu_ps(out + 48 + k, _mm_xor_ps(_mm_loadu_ps(c + k), neg0));
    }
}

static inline void avx2_transpose_8x32(const __m256 c8[32], float cf[8][32]) {
    for (int b = 0; b < 32; b += 4) {
        __m128 l0 = _mm256_castps256_ps128(c8[b + 0]);
        __m128 l1 = _mm256_castps256_ps128(c8[b + 1]);
        __m128 l2 = _mm256_castps256_ps128(c8[b + 2]);
        __m128 l3 = _mm256_castps256_ps128(c8[b + 3]);
        _MM_TRANSPOSE4_PS(l0, l1, l2, l3);
        _mm_storeu_ps(&cf[0][b], l0);
        _mm_storeu_ps(&cf[1][b], l1);
        _mm_storeu_ps(&cf[2][b], l2);
        _mm_storeu_ps(&cf[3][b], l3);

        __m128 h0 = _mm256_extractf128_ps(c8[b + 0], 1);
        __m128 h1 = _mm256_extractf128_ps(c8[b + 1], 1);
        __m128 h2 = _mm256_extractf128_ps(c8[b + 2], 1);
        __m128 h3 = _mm256_extractf128_ps(c8[b + 3], 1);
        _MM_TRANSPOSE4_PS(h0, h1, h2, h3);
        _mm_storeu_ps(&cf[4][b], h0);
        _mm_storeu_ps(&cf[5][b], h1);
        _mm_storeu_ps(&cf[6][b], h2);
        _mm_storeu_ps(&cf[7][b], h3);
    }
}

void mpeg_layer3_avx2_synthesis_filter_18(
    const float  time_samples[32][18],
    int          active_sb,
    float       *restrict synth_buf,
    int         *restrict synth_pos,
    const float *restrict filter,
    float       *restrict pcm_out,
    int                   channel_stride)
{
    int ring_pos = *synth_pos;
    if (active_sb < 0) active_sb = 0;
    if (active_sb > 32) active_sb = 32;

    /* 2 batches of 8 time steps: t = 0..7 and t = 8..15 */
    for (int t0 = 0; t0 < 16; t0 += 8) {
        __m256 in8[32], c8[32];
        for (int b = 0; b < active_sb; ++b) {
            in8[b] = _mm256_loadu_ps(&time_samples[b][t0]);
        }
        avx2_dct32_ii_8x_active(in8, c8, active_sb);

        float cf[8][32];
        avx2_transpose_8x32(c8, cf);

        for (int lane = 0; lane < 8; ++lane) {
            if (ring_pos < 64) {
                memmove(synth_buf + 1024 + 64,
                        synth_buf + ring_pos,
                        (1024 - 64) * sizeof(float));
                ring_pos = 1024 + 64;
            }
            ring_pos -= 64;
            avx2_scatter_synthesis_head_1(cf[lane], synth_buf + ring_pos);
            mpeg_layer3_avx2_synthesis_window(
                synth_buf + ring_pos,
                filter,
                pcm_out + ((t0 + lane) * 32) * channel_stride,
                channel_stride);
        }
    }

    /* Final 2 time steps: t = 16, 17 packed in 128-bit SSE vector */
    {
        __m128 in2[32], c2[32];
        for (int b = 0; b < active_sb; ++b) {
            in2[b] = _mm_set_ps(0.0f, 0.0f,
                                time_samples[b][17], time_samples[b][16]);
        }
        sse_dct32_ii_4x_active(in2, c2, active_sb);

        float cf[2][32];
        for (int b = 0; b < 32; b += 4) {
            __m128 l0 = c2[b + 0];
            __m128 l1 = c2[b + 1];
            __m128 l2 = c2[b + 2];
            __m128 l3 = c2[b + 3];
            _MM_TRANSPOSE4_PS(l0, l1, l2, l3);
            _mm_storeu_ps(&cf[0][b], l0);
            _mm_storeu_ps(&cf[1][b], l1);
        }

        for (int lane = 0; lane < 2; ++lane) {
            if (ring_pos < 64) {
                memmove(synth_buf + 1024 + 64,
                        synth_buf + ring_pos,
                        (1024 - 64) * sizeof(float));
                ring_pos = 1024 + 64;
            }
            ring_pos -= 64;
            avx2_scatter_synthesis_head_1(cf[lane], synth_buf + ring_pos);
            mpeg_layer3_avx2_synthesis_window(
                synth_buf + ring_pos,
                filter,
                pcm_out + ((16 + lane) * 32) * channel_stride,
                channel_stride);
        }
    }

    *synth_pos = ring_pos;
}

void mpeg_layer3_avx2_synthesis_filter_18_stereo(
    const float  time_samples_l[32][18],
    int          active_sb_l,
    const float  time_samples_r[32][18],
    int          active_sb_r,
    float       *restrict synth_buf_l,
    int         *restrict synth_pos_l,
    float       *restrict synth_buf_r,
    int         *restrict synth_pos_r,
    const float *restrict filter,
    float       *restrict pcm_out)
{
    int ring_pos_l = *synth_pos_l;
    int ring_pos_r = *synth_pos_r;
    if (active_sb_l < 0) active_sb_l = 0;
    if (active_sb_l > 32) active_sb_l = 32;
    if (active_sb_r < 0) active_sb_r = 0;
    if (active_sb_r > 32) active_sb_r = 32;

    /* 2 batches of 8 time steps: t = 0..7 and t = 8..15 */
    for (int t0 = 0; t0 < 16; t0 += 8) {
        __m256 in_l[32], c_l[32], in_r[32], c_r[32];
        for (int b = 0; b < active_sb_l; ++b)
            in_l[b] = _mm256_loadu_ps(&time_samples_l[b][t0]);
        avx2_dct32_ii_8x_active(in_l, c_l, active_sb_l);

        for (int b = 0; b < active_sb_r; ++b)
            in_r[b] = _mm256_loadu_ps(&time_samples_r[b][t0]);
        avx2_dct32_ii_8x_active(in_r, c_r, active_sb_r);

        float cf_l[8][32], cf_r[8][32];
        avx2_transpose_8x32(c_l, cf_l);
        avx2_transpose_8x32(c_r, cf_r);

        for (int lane = 0; lane < 8; ++lane) {
            if (ring_pos_l < 64) {
                memmove(synth_buf_l + 1024 + 64,
                        synth_buf_l + ring_pos_l,
                        (1024 - 64) * sizeof(float));
                ring_pos_l = 1024 + 64;
            }
            if (ring_pos_r < 64) {
                memmove(synth_buf_r + 1024 + 64,
                        synth_buf_r + ring_pos_r,
                        (1024 - 64) * sizeof(float));
                ring_pos_r = 1024 + 64;
            }
            ring_pos_l -= 64;
            ring_pos_r -= 64;
            avx2_scatter_synthesis_head_1(cf_l[lane], synth_buf_l + ring_pos_l);
            avx2_scatter_synthesis_head_1(cf_r[lane], synth_buf_r + ring_pos_r);
            avx2_synthesis_window_stereo(
                synth_buf_l + ring_pos_l,
                synth_buf_r + ring_pos_r,
                filter,
                pcm_out + ((t0 + lane) * 64));
        }
    }

    /* Final 2 time steps: pack L(16,17) and R(16,17) into ONE 4-lane SSE DCT-32 */
    {
        const int max_sb = active_sb_l > active_sb_r ? active_sb_l : active_sb_r;
        __m128 in4[32], c4[32];
        for (int b = 0; b < max_sb; ++b) {
            float l16 = (b < active_sb_l) ? time_samples_l[b][16] : 0.0f;
            float l17 = (b < active_sb_l) ? time_samples_l[b][17] : 0.0f;
            float r16 = (b < active_sb_r) ? time_samples_r[b][16] : 0.0f;
            float r17 = (b < active_sb_r) ? time_samples_r[b][17] : 0.0f;
            in4[b] = _mm_set_ps(r17, r16, l17, l16);
        }
        sse_dct32_ii_4x_active(in4, c4, max_sb);

        float cf_l[2][32], cf_r[2][32];
        for (int b = 0; b < 32; b += 4) {
            __m128 l0 = c4[b + 0];
            __m128 l1 = c4[b + 1];
            __m128 l2 = c4[b + 2];
            __m128 l3 = c4[b + 3];
            _MM_TRANSPOSE4_PS(l0, l1, l2, l3);
            _mm_storeu_ps(&cf_l[0][b], l0);
            _mm_storeu_ps(&cf_l[1][b], l1);
            _mm_storeu_ps(&cf_r[0][b], l2);
            _mm_storeu_ps(&cf_r[1][b], l3);
        }

        for (int lane = 0; lane < 2; ++lane) {
            if (ring_pos_l < 64) {
                memmove(synth_buf_l + 1024 + 64,
                        synth_buf_l + ring_pos_l,
                        (1024 - 64) * sizeof(float));
                ring_pos_l = 1024 + 64;
            }
            if (ring_pos_r < 64) {
                memmove(synth_buf_r + 1024 + 64,
                        synth_buf_r + ring_pos_r,
                        (1024 - 64) * sizeof(float));
                ring_pos_r = 1024 + 64;
            }
            ring_pos_l -= 64;
            ring_pos_r -= 64;
            avx2_scatter_synthesis_head_1(cf_l[lane], synth_buf_l + ring_pos_l);
            avx2_scatter_synthesis_head_1(cf_r[lane], synth_buf_r + ring_pos_r);
            avx2_synthesis_window_stereo(
                synth_buf_l + ring_pos_l,
                synth_buf_r + ring_pos_r,
                filter,
                pcm_out + ((16 + lane) * 64));
        }
    }

    *synth_pos_l = ring_pos_l;
    *synth_pos_r = ring_pos_r;
}

/* ------------------------------------------------------------------ */
/* AVX2+FMA 36-point IMDCT (dual-lane single-precision FMA)           */
/* Computes E[0..3,8..5] and O[0..3,8..5] simultaneously in 8-wide    */
/* __m256 vectors (low 4 = E, high 4 = O).                            */
/* ------------------------------------------------------------------ */

void mpeg_layer3_avx2_imdct36(
    const float *restrict in,
    float       *restrict out)
{
    float tmp[18];
    tmp[0] = in[0];
    for (int k = 1; k < 18; ++k)
        tmp[k] = in[k] + in[k - 1];

    float e0 = tmp[0],  e1 = tmp[2],  e2 = tmp[4],  e3 = tmp[6],  e4 = tmp[8],
          e5 = tmp[10], e6 = tmp[12], e7 = tmp[14], e8 = tmp[16];
    float o0 = tmp[1],
          o1 = tmp[3] + tmp[1],   o2 = tmp[5] + tmp[3],   o3 = tmp[7] + tmp[5],
          o4 = tmp[9] + tmp[7],   o5 = tmp[11] + tmp[9],  o6 = tmp[13] + tmp[11],
          o7 = tmp[15] + tmp[13], o8 = tmp[17] + tmp[15];

    static const float cos_ev1[8] = {
        0.93969262f,  0.50000000f, -0.17364818f, -0.76604444f,
        0.93969262f,  0.50000000f, -0.17364818f, -0.76604444f
    };
    static const float cos_ev3[8] = {
        0.76604444f, -0.50000000f, -0.93969262f,  0.17364818f,
        0.76604444f, -0.50000000f, -0.93969262f,  0.17364818f
    };
    static const float cos_ev5[8] = {
        0.50000000f, -1.00000000f,  0.50000000f,  0.50000000f,
        0.50000000f, -1.00000000f,  0.50000000f,  0.50000000f
    };
    static const float cos_ev7[8] = {
        0.17364818f, -0.50000000f,  0.76604444f, -0.93969262f,
        0.17364818f, -0.50000000f,  0.76604444f, -0.93969262f
    };
    static const float cos_od0[8] = {
        0.98480775f,  0.86602540f,  0.64278761f,  0.34202014f,
        0.98480775f,  0.86602540f,  0.64278761f,  0.34202014f
    };
    static const float cos_od2[8] = {
        0.86602540f,  0.00000000f, -0.86602540f, -0.86602540f,
        0.86602540f,  0.00000000f, -0.86602540f, -0.86602540f
    };
    static const float cos_od4[8] = {
        0.64278761f, -0.86602540f, -0.34202014f,  0.98480775f,
        0.64278761f, -0.86602540f, -0.34202014f,  0.98480775f
    };
    static const float cos_od6[8] = {
        0.34202014f, -0.86602540f,  0.98480775f, -0.64278761f,
        0.34202014f, -0.86602540f,  0.98480775f, -0.64278761f
    };

    __m256 ev = _mm256_set_ps(o0, o0, o0, o0, e0, e0, e0, e0);
    ev = _mm256_fmadd_ps(_mm256_set_ps(o2, o2, o2, o2, e2, e2, e2, e2), _mm256_loadu_ps(cos_ev1), ev);
    ev = _mm256_fmadd_ps(_mm256_set_ps(o4, o4, o4, o4, e4, e4, e4, e4), _mm256_loadu_ps(cos_ev3), ev);
    ev = _mm256_fmadd_ps(_mm256_set_ps(o6, o6, o6, o6, e6, e6, e6, e6), _mm256_loadu_ps(cos_ev5), ev);
    ev = _mm256_fmadd_ps(_mm256_set_ps(o8, o8, o8, o8, e8, e8, e8, e8), _mm256_loadu_ps(cos_ev7), ev);

    __m256 od = _mm256_mul_ps(_mm256_set_ps(o1, o1, o1, o1, e1, e1, e1, e1), _mm256_loadu_ps(cos_od0));
    od = _mm256_fmadd_ps(_mm256_set_ps(o3, o3, o3, o3, e3, e3, e3, e3), _mm256_loadu_ps(cos_od2), od);
    od = _mm256_fmadd_ps(_mm256_set_ps(o5, o5, o5, o5, e5, e5, e5, e5), _mm256_loadu_ps(cos_od4), od);
    od = _mm256_fmadd_ps(_mm256_set_ps(o7, o7, o7, o7, e7, e7, e7, e7), _mm256_loadu_ps(cos_od6), od);

    __m256 lo = _mm256_add_ps(ev, od); /* low4 = E_lo, high4 = O_lo */
    __m256 hi = _mm256_sub_ps(ev, od); /* low4 = E_hi, high4 = O_hi */

    __m128 E_lo = _mm256_castps256_ps128(lo);
    __m128 O_lo = _mm256_extractf128_ps(lo, 1);
    __m128 E_hi = _mm256_castps256_ps128(hi);
    __m128 O_hi = _mm256_extractf128_ps(hi, 1);

    static const float inv36_lo[4] = {
        0.50190992f, 0.51763809f, 0.55168896f, 0.61038729f
    };
    static const float inv36_hi_rev[4] = {
        5.73685662f, 1.93185165f, 1.18310079f, 0.87172340f
    };
    static const float inv72_0_3[4] = {
        0.50047634f, 0.50431448f, 0.51213976f, 0.52426456f
    };
    static const float inv72_17_14[4] = {
        11.46279281f, 3.83064879f, 2.31011316f, 1.66275476f
    };
    static const float inv72_8_5[4] = {
        0.67817085f, 0.63023621f, 0.59284452f, 0.56369097f
    };
    static const float inv72_9_12[4] = {
        0.74009362f, 0.82133982f, 0.93057950f, 1.08284029f
    };

    __m128 ov_lo   = _mm_mul_ps(O_lo, _mm_loadu_ps(inv36_lo));
    __m128 f_0_3   = _mm_mul_ps(_mm_add_ps(E_lo, ov_lo), _mm_loadu_ps(inv72_0_3));
    __m128 f_17_14 = _mm_mul_ps(_mm_sub_ps(E_lo, ov_lo), _mm_loadu_ps(inv72_17_14));

    __m128 ov_hi   = _mm_mul_ps(O_hi, _mm_loadu_ps(inv36_hi_rev));
    __m128 f_8_5   = _mm_mul_ps(_mm_add_ps(E_hi, ov_hi), _mm_loadu_ps(inv72_8_5));
    __m128 f_9_12  = _mm_mul_ps(_mm_sub_ps(E_hi, ov_hi), _mm_loadu_ps(inv72_9_12));

    float E4  = e0 - e2 + e4 - e6 + e8;
    float O4  = o0 - o2 + o4 - o6 + o8;
    float ov4 = O4 * 0.70710678f;
    float t4  = (E4 + ov4) * 0.54119610f;
    float t13 = (E4 - ov4) * 1.30656296f;

    const __m128 neg0 = _mm_set1_ps(-0.0f);

    /* out[0..8] = +t18[9..17] */
    _mm_storeu_ps(out + 0, f_9_12);
    out[4] = t13;
    _mm_storeu_ps(out + 5, _mm_shuffle_ps(f_17_14, f_17_14, _MM_SHUFFLE(0, 1, 2, 3)));

    /* out[9..17] = -t18[17..9] */
    _mm_storeu_ps(out + 9, _mm_xor_ps(f_17_14, neg0));
    out[13] = -t13;
    _mm_storeu_ps(out + 14, _mm_xor_ps(_mm_shuffle_ps(f_9_12, f_9_12, _MM_SHUFFLE(0, 1, 2, 3)), neg0));

    /* out[18..26] = -t18[8..0] */
    _mm_storeu_ps(out + 18, _mm_xor_ps(f_8_5, neg0));
    out[22] = -t4;
    _mm_storeu_ps(out + 23, _mm_xor_ps(_mm_shuffle_ps(f_0_3, f_0_3, _MM_SHUFFLE(0, 1, 2, 3)), neg0));

    /* out[27..35] = -t18[0..8] */
    _mm_storeu_ps(out + 27, _mm_xor_ps(f_0_3, neg0));
    out[31] = -t4;
    _mm_storeu_ps(out + 32, _mm_xor_ps(_mm_shuffle_ps(f_8_5, f_8_5, _MM_SHUFFLE(0, 1, 2, 3)), neg0));
}

void mpeg_layer3_avx2_pow34(
    const float *restrict in,
    float       *restrict out,
    size_t                n)
{
    const __m256 sign_mask = _mm256_set1_ps(-0.0f);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        __m256 v = _mm256_loadu_ps(in + i);
        __m256 s = _mm256_and_ps(v, sign_mask);
        __m256 a = _mm256_andnot_ps(sign_mask, v);
        __m256 r = _mm256_sqrt_ps(_mm256_mul_ps(a, _mm256_sqrt_ps(a)));
        _mm256_storeu_ps(out + i, _mm256_or_ps(r, s));
    }
    for (; i < n; ++i) {
        float x  = in[i];
        float ax = x < 0.0f ? -x : x;
        float r  = sqrtf(ax * sqrtf(ax));
        out[i]   = x < 0.0f ? -r : r;
    }
}

float mpeg_layer3_avx2_quantization_error(
    const float *restrict values,
    const float *restrict values_pow_3_4,
    const float *restrict pow_4_3_table,
    size_t count,
    int max_quantized_value,
    float quantizer_scale,
    float reconstruction_factor)
{
    const __m256 scale = _mm256_set1_ps(quantizer_scale);
    const __m256 rounding = _mm256_set1_ps(0.36f);
    const __m256i maximum = _mm256_set1_epi32(max_quantized_value);
    const __m256 zero = _mm256_setzero_ps();
    const __m256 positive_sign = _mm256_set1_ps(1.0f);
    const __m256 negative_sign = _mm256_set1_ps(-1.0f);
    const __m256 factor = _mm256_set1_ps(reconstruction_factor);
    float error = 0.0f;
    float differences[8];
    size_t i = 0;

    for (; i + 8 <= count; i += 8) {
        const __m256 input = _mm256_loadu_ps(values + i);
        const __m256 powers = _mm256_loadu_ps(values_pow_3_4 + i);
        const __m256 scaled = _mm256_add_ps(
            _mm256_mul_ps(powers, scale), rounding);
        __m256i magnitudes = _mm256_cvttps_epi32(scaled);
        magnitudes = _mm256_min_epi32(magnitudes, maximum);
        const __m256 table_values = _mm256_i32gather_ps(
            pow_4_3_table, magnitudes, sizeof(float));
        const __m256 is_negative = _mm256_cmp_ps(
            input, zero, _CMP_LT_OQ);
        const __m256 signs = _mm256_blendv_ps(
            positive_sign, negative_sign, is_negative);
        const __m256 reconstructed = _mm256_mul_ps(
            _mm256_mul_ps(signs, table_values), factor);
        const __m256 delta = _mm256_sub_ps(input, reconstructed);
        _mm256_storeu_ps(differences, delta);
        for (size_t lane = 0; lane < 8; ++lane)
            error += differences[lane] * differences[lane];
    }

    for (; i < count; ++i) {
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

/* ------------------------------------------------------------------ */
/* AVX2+FMA 8-subband parallel 36-point forward MDCT (all 32 bands)   */
/* ------------------------------------------------------------------ */

static inline void avx2_dct9_ii_8x(const __m256 x[9], __m256 y[9]) {
    const __m256 c1 = _mm256_set1_ps(0.9848077530f);
    const __m256 c2 = _mm256_set1_ps(0.9396926208f);
    const __m256 c3 = _mm256_set1_ps(0.8660254038f);
    const __m256 c4 = _mm256_set1_ps(0.7660444431f);
    const __m256 c5 = _mm256_set1_ps(0.6427876097f);
    const __m256 c6 = _mm256_set1_ps(0.5000000000f);
    const __m256 c7 = _mm256_set1_ps(0.3420201433f);
    const __m256 c8 = _mm256_set1_ps(0.1736481777f);

    const __m256 s0 = _mm256_add_ps(x[0], x[8]);
    const __m256 s1 = _mm256_add_ps(x[1], x[7]);
    const __m256 s2 = _mm256_add_ps(x[2], x[6]);
    const __m256 s3 = _mm256_add_ps(x[3], x[5]);
    const __m256 s4 = x[4];

    const __m256 d0 = _mm256_sub_ps(x[0], x[8]);
    const __m256 d1 = _mm256_sub_ps(x[1], x[7]);
    const __m256 d2 = _mm256_sub_ps(x[2], x[6]);
    const __m256 d3 = _mm256_sub_ps(x[3], x[5]);

    const __m256 s1_c6 = _mm256_mul_ps(s1, c6);

    y[0] = _mm256_add_ps(_mm256_add_ps(_mm256_add_ps(s0, s1), _mm256_add_ps(s2, s3)), s4);
    y[6] = _mm256_sub_ps(_mm256_mul_ps(_mm256_add_ps(s0, _mm256_add_ps(s2, s3)), c6),
                         _mm256_add_ps(s1, s4));
    y[2] = _mm256_sub_ps(
               _mm256_fnmadd_ps(s3, c4,
                   _mm256_fnmadd_ps(s2, c8,
                       _mm256_fmadd_ps(s0, c2, s1_c6))),
               s4);
    y[4] = _mm256_add_ps(
               _mm256_fmadd_ps(s3, c8,
                   _mm256_fnmadd_ps(s2, c2,
                       _mm256_fmsub_ps(s0, c4, s1_c6))),
               s4);
    y[8] = _mm256_add_ps(
               _mm256_fnmadd_ps(s3, c2,
                   _mm256_fmadd_ps(s2, c4,
                       _mm256_fmsub_ps(s0, c8, s1_c6))),
               s4);

    const __m256 d1_c3 = _mm256_mul_ps(d1, c3);
    y[3] = _mm256_mul_ps(_mm256_sub_ps(d0, _mm256_add_ps(d2, d3)), c3);
    y[1] = _mm256_fmadd_ps(d3, c7,
               _mm256_fmadd_ps(d2, c5,
                   _mm256_fmadd_ps(d0, c1, d1_c3)));
    y[5] = _mm256_fmadd_ps(d3, c1,
               _mm256_fnmadd_ps(d2, c7,
                   _mm256_fmsub_ps(d0, c5, d1_c3)));
    y[7] = _mm256_fnmadd_ps(d3, c5,
               _mm256_fmadd_ps(d2, c1,
                   _mm256_fmsub_ps(d0, c7, d1_c3)));
}

void mpeg_layer3_avx2_mdct36_forward_32(
    const float  subband[18][32],
    float        overlap[32][18],
    const float *restrict window,
    float       *restrict out_mdct)
{
    static const float p18[18] = {
        1.99809644f, 1.98288972f, 1.95259150f, 1.90743391f, 1.84775907f, 1.77402167f,
        1.68678289f, 1.58670668f, 1.47455470f, 1.35118042f, 1.21752286f, 1.07459922f,
        0.92349723f, 0.76536686f, 0.60141157f, 0.43287923f, 0.26105238f, 0.08723877f
    };
    static const float p9[9] = {
        1.99238940f, 1.93185165f, 1.81261557f, 1.63830409f, 1.41421356f,
        1.14715287f, 0.84523652f, 0.51763809f, 0.17431149f
    };
    const __m256 half = _mm256_set1_ps(0.5f);
    const __m256 inv9 = _mm256_set1_ps(1.0f / 9.0f);
    const __m256 zero = _mm256_setzero_ps();

    /* Process 8 subbands in parallel per iteration (4 iterations = 32 subbands) */
    for (int sb0 = 0; sb0 < 32; sb0 += 8) {
        __m256 y[36];

        /* Load 18 overlap samples for 8 subbands and apply window[0..17] */
        for (int i = 0; i < 18; ++i) {
            __m256 ov = _mm256_set_ps(
                overlap[sb0 + 7][i], overlap[sb0 + 6][i],
                overlap[sb0 + 5][i], overlap[sb0 + 4][i],
                overlap[sb0 + 3][i], overlap[sb0 + 2][i],
                overlap[sb0 + 1][i], overlap[sb0 + 0][i]);
            y[i] = _mm256_mul_ps(ov, _mm256_set1_ps(window[i]));
        }

        /* Load 18 new subband samples (contiguous across sb0..sb0+7!),
         * save to overlap, and apply window[18..35] */
        for (int i = 0; i < 18; ++i) {
            __m256 cur = _mm256_loadu_ps(&subband[i][sb0]);
            y[18 + i] = _mm256_mul_ps(cur, _mm256_set1_ps(window[18 + i]));
            for (int k = 0; k < 8; ++k)
                overlap[sb0 + k][i] = subband[i][sb0 + k];
        }

        __m256 w[18];
        for (int j = 0; j < 9; ++j) {
            __m256 z_lo = _mm256_sub_ps(zero, _mm256_add_ps(y[26 - j], y[27 + j]));
            __m256 z_hi = _mm256_sub_ps(y[j], y[17 - j]);
            w[j]     = _mm256_mul_ps(z_lo, _mm256_set1_ps(p18[j]));
            w[9 + j] = _mm256_mul_ps(z_hi, _mm256_set1_ps(p18[9 + j]));
        }

        __m256 ev[9], od[9];
        for (int r = 0; r < 9; ++r) {
            ev[r] = _mm256_add_ps(w[r], w[17 - r]);
            od[r] = _mm256_mul_ps(_mm256_sub_ps(w[r], w[17 - r]), _mm256_set1_ps(p9[r]));
        }

        __m256 de[9], do2[9];
        avx2_dct9_ii_8x(ev, de);
        avx2_dct9_ii_8x(od, do2);

        __m256 d[18];
        d[0] = de[0];
        d[1] = _mm256_mul_ps(half, do2[0]);
        for (int m = 1; m < 9; ++m) {
            d[2 * m]     = de[m];
            d[2 * m + 1] = _mm256_sub_ps(do2[m], d[2 * m - 1]);
        }

        __m256 c_vec[18];
        __m256 acc = _mm256_mul_ps(half, d[0]);
        c_vec[0] = _mm256_mul_ps(acc, inv9);
        for (int k = 1; k < 18; ++k) {
            acc = _mm256_sub_ps(d[k], acc);
            c_vec[k] = _mm256_mul_ps(acc, inv9);
        }

        /* Transpose c_vec[18] (8 subbands in YMM lanes) -> out_mdct[(sb0+s)*18 + k] */
        float tmp[18][8];
        for (int k = 0; k < 18; ++k)
            _mm256_storeu_ps(tmp[k], c_vec[k]);
        for (int s = 0; s < 8; ++s) {
            float *dst = out_mdct + (sb0 + s) * 18;
            for (int k = 0; k < 18; ++k)
                dst[k] = tmp[k][s];
        }
    }
}

void mpeg_layer3_avx2_quantize_flat_abs(
    const float *restrict xr34,
    int                   active_n,
    float                 istep,
    int         *restrict out_ix_abs)
{
    const __m256 v_istep = _mm256_set1_ps(istep);
    const __m256 v_round = _mm256_set1_ps(0.4054f);
    int i = 0;
    for (; i + 8 <= active_n; i += 8) {
        __m256 v = _mm256_loadu_ps(xr34 + i);
        __m256i q = _mm256_cvttps_epi32(_mm256_fmadd_ps(v, v_istep, v_round));
        _mm256_storeu_si256((__m256i *)(out_ix_abs + i), q);
    }
    for (; i < active_n; ++i) {
        out_ix_abs[i] = (int)(xr34[i] * istep + 0.4054f);
    }
}

int mpeg_layer3_avx2_quantize_sf_long_abs(
    const float    *restrict xr34,
    const uint16_t *restrict sfb_tbl,
    const int      *restrict sf,
    const int      *restrict pretab,
    const float    *restrict istep_lut,
    int                      active_n,
    int                      gain_base,
    int                      sf_shift,
    int                      preflag,
    int            *restrict out_ix_abs)
{
    const __m256 v_round = _mm256_set1_ps(0.4054f);
    const __m128 v_round4 = _mm_set1_ps(0.4054f);
    __m256i v_max8 = _mm256_setzero_si256();
    int max_q = 0;

    for (int sfb = 0; sfb < 22; ++sfb) {
        int s0 = sfb_tbl[sfb];
        if (s0 >= active_n) break;
        int s1 = sfb_tbl[sfb + 1];
        if (s1 > active_n) s1 = active_n;
        int s_val = (sfb < 21) ? (sf[sfb] + (preflag ? pretab[sfb] : 0)) : 0;
        int idx = gain_base - s_val * sf_shift + 256;
        if (idx < 0) idx = 0;
        if (idx > 511) idx = 511;
        const float istep = istep_lut[idx];
        int i = s0;
        if (s1 - s0 >= 8) {
            const __m256 v_istep = _mm256_set1_ps(istep);
            for (; i + 8 <= s1; i += 8) {
                __m256i q = _mm256_cvttps_epi32(
                    _mm256_fmadd_ps(_mm256_loadu_ps(xr34 + i), v_istep, v_round));
                _mm256_storeu_si256((__m256i *)(out_ix_abs + i), q);
                v_max8 = _mm256_max_epi32(v_max8, q);
            }
        }
        if (i + 4 <= s1) {
            const __m128 v_istep4 = _mm_set1_ps(istep);
            __m128i q4 = _mm_cvttps_epi32(
                _mm_fmadd_ps(_mm_loadu_ps(xr34 + i), v_istep4, v_round4));
            _mm_storeu_si128((__m128i *)(out_ix_abs + i), q4);
            __m128i m1 = _mm_max_epi32(q4, _mm_shuffle_epi32(q4, _MM_SHUFFLE(1, 0, 3, 2)));
            __m128i m2 = _mm_max_epi32(m1, _mm_shuffle_epi32(m1, _MM_SHUFFLE(2, 3, 0, 1)));
            int mq4 = _mm_cvtsi128_si32(m2);
            if (mq4 > max_q) max_q = mq4;
            i += 4;
        }
        for (; i < s1; ++i) {
            int q = (int)(xr34[i] * istep + 0.4054f);
            if (q > max_q) max_q = q;
            out_ix_abs[i] = q;
        }
    }

    __m128i m_lo = _mm256_castsi256_si128(v_max8);
    __m128i m_hi = _mm256_extracti128_si256(v_max8, 1);
    __m128i m4 = _mm_max_epi32(m_lo, m_hi);
    m4 = _mm_max_epi32(m4, _mm_shuffle_epi32(m4, _MM_SHUFFLE(1, 0, 3, 2)));
    m4 = _mm_max_epi32(m4, _mm_shuffle_epi32(m4, _MM_SHUFFLE(2, 3, 0, 1)));
    int mq8 = _mm_cvtsi128_si32(m4);
    return mq8 > max_q ? mq8 : max_q;
}

float mpeg_layer3_avx2_band_sq_err(
    const float *restrict abs_xr,
    const int   *restrict ix_abs,
    const float *restrict pow43_table,
    int                   count,
    float                 step)
{
    __m256 v_acc = _mm256_setzero_ps();
    const __m256 v_step = _mm256_set1_ps(step);
    int i = 0;
    for (; i + 8 <= count; i += 8) {
        __m256i q = _mm256_loadu_si256((const __m256i *)(ix_abs + i));
        __m256 p43 = _mm256_i32gather_ps(pow43_table, q, 4);
        __m256 d = _mm256_fnmadd_ps(v_step, p43, _mm256_loadu_ps(abs_xr + i));
        v_acc = _mm256_fmadd_ps(d, d, v_acc);
    }
    __m128 lo = _mm256_castps256_ps128(v_acc);
    __m128 hi = _mm256_extractf128_ps(v_acc, 1);
    __m128 s4 = _mm_add_ps(lo, hi);
    s4 = _mm_add_ps(s4, _mm_movehl_ps(s4, s4));
    s4 = _mm_add_ss(s4, _mm_shuffle_ps(s4, s4, 1));
    float err = _mm_cvtss_f32(s4);
    for (; i < count; ++i) {
        float d = abs_xr[i] - step * pow43_table[ix_abs[i]];
        err += d * d;
    }
    return err;
}
