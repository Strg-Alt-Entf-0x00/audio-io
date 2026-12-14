#include <string.h>
#include <math.h>

#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif

#include "mpeg_layer3_simd_scalar.h"
#include "mpeg_layer3_simd_neon.h"

static inline float32x4_t neon_rev4_f32(float32x4_t v) {
    float32x4_t r = vrev64q_f32(v);
    return vextq_f32(r, r, 2);
}

static inline void neon_transpose_4x4(
    float32x4_t r0, float32x4_t r1, float32x4_t r2, float32x4_t r3,
    float32x4_t *o0, float32x4_t *o1, float32x4_t *o2, float32x4_t *o3)
{
    float32x4_t t0 = vtrn1q_f32(r0, r1);
    float32x4_t t1 = vtrn2q_f32(r0, r1);
    float32x4_t t2 = vtrn1q_f32(r2, r3);
    float32x4_t t3 = vtrn2q_f32(r2, r3);
    *o0 = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(t0), vreinterpretq_f64_f32(t2)));
    *o1 = vreinterpretq_f32_f64(vzip1q_f64(vreinterpretq_f64_f32(t1), vreinterpretq_f64_f32(t3)));
    *o2 = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(t0), vreinterpretq_f64_f32(t2)));
    *o3 = vreinterpretq_f32_f64(vzip2q_f64(vreinterpretq_f64_f32(t1), vreinterpretq_f64_f32(t3)));
}

/* ------------------------------------------------------------------ */
/* Polyphase analysis filterbank (single-step + 18-step batched)      */
/* ------------------------------------------------------------------ */

void mpeg_layer3_neon_analysis_filterbank(
    const float *MPEG_LAYER3_RESTRICT in,
    float       *MPEG_LAYER3_RESTRICT out)
{
    const float *filter = mpeg_layer3_tables_get_analysis_filter();
    float polyphase[64];

    for (int phase = 0; phase < 64; phase += 4) {
        float32x4_t sum0 = vmulq_f32(vld1q_f32(in + phase + 0),   vld1q_f32(filter + phase + 0));
        float32x4_t sum1 = vmulq_f32(vld1q_f32(in + phase + 64),  vld1q_f32(filter + phase + 64));
        sum0 = vfmaq_f32(sum0, vld1q_f32(in + phase + 128), vld1q_f32(filter + phase + 128));
        sum1 = vfmaq_f32(sum1, vld1q_f32(in + phase + 192), vld1q_f32(filter + phase + 192));
        sum0 = vfmaq_f32(sum0, vld1q_f32(in + phase + 256), vld1q_f32(filter + phase + 256));
        sum1 = vfmaq_f32(sum1, vld1q_f32(in + phase + 320), vld1q_f32(filter + phase + 320));
        sum0 = vfmaq_f32(sum0, vld1q_f32(in + phase + 384), vld1q_f32(filter + phase + 384));
        sum1 = vfmaq_f32(sum1, vld1q_f32(in + phase + 448), vld1q_f32(filter + phase + 448));
        vst1q_f32(polyphase + phase, vaddq_f32(sum0, sum1));
    }

    mpeg_layer3_fast_dct32_iii(polyphase, out);
}

/* 4-wide NEON Lee DCT-III (32-point): computes 4 time steps simultaneously */
static inline void neon_dct4_iii_4x(const float32x4_t u[4], float32x4_t y[4]) {
    const float c2   = (float)mpeg_layer3_dct32_c2;
    const float c4_0 = (float)mpeg_layer3_dct32_c4[0];
    const float c4_1 = (float)mpeg_layer3_dct32_c4[1];
    float32x4_t e0 = u[0], e1 = u[2];
    float32x4_t o0 = u[1], o1 = vaddq_f32(u[1], u[3]);
    float32x4_t e1c = vmulq_n_f32(e1, c2);
    float32x4_t E0 = vaddq_f32(e0, e1c);
    float32x4_t E1 = vsubq_f32(e0, e1c);
    float32x4_t o1c = vmulq_n_f32(o1, c2);
    float32x4_t O0 = vmulq_n_f32(vaddq_f32(o0, o1c), c4_0);
    float32x4_t O1 = vmulq_n_f32(vsubq_f32(o0, o1c), c4_1);
    y[0] = vaddq_f32(E0, O0);
    y[3] = vsubq_f32(E0, O0);
    y[1] = vaddq_f32(E1, O1);
    y[2] = vsubq_f32(E1, O1);
}

static inline void neon_dct8_iii_4x(const float32x4_t u[8], float32x4_t y[8]) {
    float32x4_t e[4], o[4], E[4], O[4];
    e[0] = u[0]; e[1] = u[2]; e[2] = u[4]; e[3] = u[6];
    o[0] = u[1];
    o[1] = vaddq_f32(u[1], u[3]);
    o[2] = vaddq_f32(u[3], u[5]);
    o[3] = vaddq_f32(u[5], u[7]);
    neon_dct4_iii_4x(e, E);
    neon_dct4_iii_4x(o, O);
    for (int k = 0; k < 4; ++k) {
        float32x4_t t = vmulq_n_f32(O[k], (float)mpeg_layer3_dct32_c8[k]);
        y[k]     = vaddq_f32(E[k], t);
        y[7 - k] = vsubq_f32(E[k], t);
    }
}

static inline void neon_dct16_iii_4x(const float32x4_t u[16], float32x4_t y[16]) {
    float32x4_t e[8], o[8], E[8], O[8];
    for (int m = 0; m < 8; ++m) e[m] = u[2 * m];
    o[0] = u[1];
    for (int m = 1; m < 8; ++m) o[m] = vaddq_f32(u[2 * m - 1], u[2 * m + 1]);
    neon_dct8_iii_4x(e, E);
    neon_dct8_iii_4x(o, O);
    for (int k = 0; k < 8; ++k) {
        float32x4_t t = vmulq_n_f32(O[k], (float)mpeg_layer3_dct32_c16[k]);
        y[k]      = vaddq_f32(E[k], t);
        y[15 - k] = vsubq_f32(E[k], t);
    }
}

static inline void neon_dct32_iii_4x(const float32x4_t poly[64], float32x4_t out[32]) {
    float32x4_t u[32];
    u[0] = poly[16];
    for (int n = 1; n < 16; ++n)
        u[n] = vaddq_f32(poly[16 + n], poly[16 - n]);
    u[16] = vaddq_f32(poly[32], poly[0]);
    for (int n = 17; n < 32; ++n)
        u[n] = vsubq_f32(poly[16 + n], poly[80 - n]);

    float32x4_t e[16], o[16], E[16], O[16];
    for (int m = 0; m < 16; ++m) e[m] = u[2 * m];
    o[0] = u[1];
    for (int m = 1; m < 16; ++m) o[m] = vaddq_f32(u[2 * m - 1], u[2 * m + 1]);
    neon_dct16_iii_4x(e, E);
    neon_dct16_iii_4x(o, O);
    for (int k = 0; k < 16; ++k) {
        float32x4_t t = vmulq_n_f32(O[k], (float)mpeg_layer3_dct32_c32[k]);
        out[k]      = vaddq_f32(E[k], t);
        out[31 - k] = vsubq_f32(E[k], t);
    }
}

void mpeg_layer3_neon_analysis_filter_18(
    const float *MPEG_LAYER3_RESTRICT pcm_buf,
    int                                pcm_read_pos,
    int                                pcm_count,
    float       *MPEG_LAYER3_RESTRICT history,
    int         *MPEG_LAYER3_RESTRICT history_offset,
    float       *MPEG_LAYER3_RESTRICT out_subband)
{
    if (pcm_count <= 0) {
        memset(out_subband, 0, 18 * 32 * sizeof(float));
        return;
    }

    const float *filter = mpeg_layer3_tables_get_analysis_filter();
    int off = history_offset ? *history_offset : 0;
    float polyphase[18][64];

    for (int step = 0; step < 18; ++step) {
        off = (off - 32) & 511;
        if (history_offset) *history_offset = off;

        int src_offset = (pcm_count >= 576) ? (step * 32) : 0;
        for (int i = 0; i < 32; ++i) {
            int position = (pcm_read_pos + src_offset + (31 - i)) % pcm_count;
            history[(off + i) & 511] = pcm_buf[position];
        }

        /* Compute polyphase[step][0..63] directly from circular history[off..511, 0..off-1]
         * without copying 512 floats per step! Note: off is always a multiple of 32 in normal flow,
         * and for arbitrary off we split into two contiguous segments along the 8 sections. */
        if ((off & 63) == 0) {
            for (int phase = 0; phase < 64; phase += 4) {
                float32x4_t sum0 = vdupq_n_f32(0.0f);
                float32x4_t sum1 = vdupq_n_f32(0.0f);
                for (int section = 0; section < 8; section += 2) {
                    const int h0 = (off + section * 64 + phase) & 511;
                    const int h1 = (off + (section + 1) * 64 + phase) & 511;
                    sum0 = vfmaq_f32(sum0, vld1q_f32(history + h0),
                                           vld1q_f32(filter + section * 64 + phase));
                    sum1 = vfmaq_f32(sum1, vld1q_f32(history + h1),
                                           vld1q_f32(filter + (section + 1) * 64 + phase));
                }
                vst1q_f32(&polyphase[step][phase], vaddq_f32(sum0, sum1));
            }
        } else {
            float window[512];
            const int tail = 512 - off;
            memcpy(window, history + off, (size_t)tail * sizeof(float));
            if (off > 0) memcpy(window + tail, history, (size_t)off * sizeof(float));
            for (int phase = 0; phase < 64; phase += 4) {
                float32x4_t sum0 = vmulq_f32(vld1q_f32(window + phase + 0),   vld1q_f32(filter + phase + 0));
                float32x4_t sum1 = vmulq_f32(vld1q_f32(window + phase + 64),  vld1q_f32(filter + phase + 64));
                sum0 = vfmaq_f32(sum0, vld1q_f32(window + phase + 128), vld1q_f32(filter + phase + 128));
                sum1 = vfmaq_f32(sum1, vld1q_f32(window + phase + 192), vld1q_f32(filter + phase + 192));
                sum0 = vfmaq_f32(sum0, vld1q_f32(window + phase + 256), vld1q_f32(filter + phase + 256));
                sum1 = vfmaq_f32(sum1, vld1q_f32(window + phase + 320), vld1q_f32(filter + phase + 320));
                sum0 = vfmaq_f32(sum0, vld1q_f32(window + phase + 384), vld1q_f32(filter + phase + 384));
                sum1 = vfmaq_f32(sum1, vld1q_f32(window + phase + 448), vld1q_f32(filter + phase + 448));
                vst1q_f32(&polyphase[step][phase], vaddq_f32(sum0, sum1));
            }
        }
    }

    static const uint32_t odd_neg_arr[4] = {0u, 0x80000000u, 0u, 0x80000000u};
    const uint32x4_t odd_neg_mask = vld1q_u32(odd_neg_arr);

    /* Run 4-wide parallel Lee DCT-III for steps 0..3, 4..7, 8..11, 12..15 */
    for (int t0 = 0; t0 < 16; t0 += 4) {
        float32x4_t p4[64], c4[32];
        for (int k = 0; k < 64; k += 4) {
            float32x4_t r0 = vld1q_f32(&polyphase[t0 + 0][k]);
            float32x4_t r1 = vld1q_f32(&polyphase[t0 + 1][k]);
            float32x4_t r2 = vld1q_f32(&polyphase[t0 + 2][k]);
            float32x4_t r3 = vld1q_f32(&polyphase[t0 + 3][k]);
            neon_transpose_4x4(r0, r1, r2, r3, &p4[k + 0], &p4[k + 1], &p4[k + 2], &p4[k + 3]);
        }
        neon_dct32_iii_4x(p4, c4);

        const int s0 = ((pcm_read_pos / 32 + t0 + 0) & 1);
        const int s1 = ((pcm_read_pos / 32 + t0 + 1) & 1);
        const int s2 = ((pcm_read_pos / 32 + t0 + 2) & 1);
        const int s3 = ((pcm_read_pos / 32 + t0 + 3) & 1);

        for (int b = 0; b < 32; b += 4) {
            float32x4_t o0, o1, o2, o3;
            neon_transpose_4x4(c4[b + 0], c4[b + 1], c4[b + 2], c4[b + 3], &o0, &o1, &o2, &o3);
            if (s0) o0 = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(o0), odd_neg_mask));
            if (s1) o1 = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(o1), odd_neg_mask));
            if (s2) o2 = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(o2), odd_neg_mask));
            if (s3) o3 = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(o3), odd_neg_mask));
            vst1q_f32(out_subband + (t0 + 0) * 32 + b, o0);
            vst1q_f32(out_subband + (t0 + 1) * 32 + b, o1);
            vst1q_f32(out_subband + (t0 + 2) * 32 + b, o2);
            vst1q_f32(out_subband + (t0 + 3) * 32 + b, o3);
        }
    }

    /* Final 2 steps: t = 16, 17 packed in 4-wide NEON */
    {
        float32x4_t p2[64], c2[32];
        const float32x4_t z = vdupq_n_f32(0.0f);
        for (int k = 0; k < 64; k += 4) {
            float32x4_t r0 = vld1q_f32(&polyphase[16][k]);
            float32x4_t r1 = vld1q_f32(&polyphase[17][k]);
            neon_transpose_4x4(r0, r1, z, z, &p2[k + 0], &p2[k + 1], &p2[k + 2], &p2[k + 3]);
        }
        neon_dct32_iii_4x(p2, c2);

        const int s0 = ((pcm_read_pos / 32 + 16) & 1);
        const int s1 = ((pcm_read_pos / 32 + 17) & 1);
        for (int b = 0; b < 32; b += 4) {
            float32x4_t o0, o1, o2, o3;
            neon_transpose_4x4(c2[b + 0], c2[b + 1], c2[b + 2], c2[b + 3], &o0, &o1, &o2, &o3);
            if (s0) o0 = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(o0), odd_neg_mask));
            if (s1) o1 = vreinterpretq_f32_u32(veorq_u32(vreinterpretq_u32_f32(o1), odd_neg_mask));
            vst1q_f32(out_subband + 16 * 32 + b, o0);
            vst1q_f32(out_subband + 17 * 32 + b, o1);
        }
    }
}

/* ------------------------------------------------------------------ */
/* 4-wide NEON Lee DCT-II (32-point) for polyphase synthesis          */
/* ------------------------------------------------------------------ */

static inline void neon_dct4_ii_4x(const float32x4_t x[4], float32x4_t y[4]) {
    const float c4_0 = (float)mpeg_layer3_dct32_c4[0];
    const float c4_1 = (float)mpeg_layer3_dct32_c4[1];
    const float c2   = (float)mpeg_layer3_dct32_c2;
    float32x4_t e0 = vaddq_f32(x[0], x[3]);
    float32x4_t e1 = vaddq_f32(x[1], x[2]);
    float32x4_t o0 = vmulq_n_f32(vsubq_f32(x[0], x[3]), c4_0);
    float32x4_t o1 = vmulq_n_f32(vsubq_f32(x[1], x[2]), c4_1);
    float32x4_t E0 = vaddq_f32(e0, e1);
    float32x4_t E1 = vmulq_n_f32(vsubq_f32(e0, e1), c2);
    float32x4_t O0 = vaddq_f32(o0, o1);
    float32x4_t O1 = vmulq_n_f32(vsubq_f32(o0, o1), c2);
    y[0] = E0;
    y[1] = vaddq_f32(O0, O1);
    y[2] = E1;
    y[3] = O1;
}

static inline void neon_dct8_ii_4x(const float32x4_t x[8], float32x4_t y[8]) {
    float32x4_t e[4], o[4], E[4], O[4];
    for (int k = 0; k < 4; ++k) {
        e[k] = vaddq_f32(x[k], x[7 - k]);
        o[k] = vmulq_n_f32(vsubq_f32(x[k], x[7 - k]), (float)mpeg_layer3_dct32_c8[k]);
    }
    neon_dct4_ii_4x(e, E);
    neon_dct4_ii_4x(o, O);
    y[0] = E[0]; y[1] = vaddq_f32(O[0], O[1]);
    y[2] = E[1]; y[3] = vaddq_f32(O[1], O[2]);
    y[4] = E[2]; y[5] = vaddq_f32(O[2], O[3]);
    y[6] = E[3]; y[7] = O[3];
}

static inline void neon_dct16_ii_4x(const float32x4_t x[16], float32x4_t y[16]) {
    float32x4_t e[8], o[8], E[8], O[8];
    for (int k = 0; k < 8; ++k) {
        e[k] = vaddq_f32(x[k], x[15 - k]);
        o[k] = vmulq_n_f32(vsubq_f32(x[k], x[15 - k]), (float)mpeg_layer3_dct32_c16[k]);
    }
    neon_dct8_ii_4x(e, E);
    neon_dct8_ii_4x(o, O);
    for (int m = 0; m < 7; ++m) {
        y[2 * m]     = E[m];
        y[2 * m + 1] = vaddq_f32(O[m], O[m + 1]);
    }
    y[14] = E[7];
    y[15] = O[7];
}

static inline void neon_dct32_ii_4x_active(
    const float32x4_t in[32],
    float32x4_t       c[32],
    int               active_sb)
{
    const float32x4_t zero = vdupq_n_f32(0.0f);
    if (active_sb <= 0) {
        for (int k = 0; k < 32; ++k) c[k] = zero;
        return;
    }
    float32x4_t e[16], o[16], E[16], O[16];
    if (active_sb <= 16) {
        for (int k = 0; k < active_sb; ++k) {
            e[k] = in[k];
            o[k] = vmulq_n_f32(in[k], (float)mpeg_layer3_dct32_c32[k]);
        }
        for (int k = active_sb; k < 16; ++k) {
            e[k] = zero;
            o[k] = zero;
        }
    } else if (active_sb < 32) {
        const int split = 32 - active_sb;
        for (int k = 0; k < split; ++k) {
            e[k] = in[k];
            o[k] = vmulq_n_f32(in[k], (float)mpeg_layer3_dct32_c32[k]);
        }
        for (int k = split; k < 16; ++k) {
            e[k] = vaddq_f32(in[k], in[31 - k]);
            o[k] = vmulq_n_f32(vsubq_f32(in[k], in[31 - k]), (float)mpeg_layer3_dct32_c32[k]);
        }
    } else {
        for (int k = 0; k < 16; ++k) {
            e[k] = vaddq_f32(in[k], in[31 - k]);
            o[k] = vmulq_n_f32(vsubq_f32(in[k], in[31 - k]), (float)mpeg_layer3_dct32_c32[k]);
        }
    }
    neon_dct16_ii_4x(e, E);
    neon_dct16_ii_4x(o, O);
    for (int m = 0; m < 15; ++m) {
        c[2 * m]     = E[m];
        c[2 * m + 1] = vaddq_f32(O[m], O[m + 1]);
    }
    c[30] = E[15];
    c[31] = O[15];
}

void mpeg_layer3_neon_synthesis_head(
    const float *MPEG_LAYER3_RESTRICT in,
    float       *MPEG_LAYER3_RESTRICT out)
{
    mpeg_layer3_scalar_synthesis_head(in, out);
}

void mpeg_layer3_neon_synthesis_window(
    const float *MPEG_LAYER3_RESTRICT ring,
    const float *MPEG_LAYER3_RESTRICT filter,
    float       *MPEG_LAYER3_RESTRICT pcm_out,
    int                                channel_stride)
{
    for (int sample = 0; sample < 32; sample += 4) {
        float32x4_t a0 = vmulq_f32(vld1q_f32(ring + 0   + sample), vld1q_f32(filter + 0   + sample));
        float32x4_t a1 = vmulq_f32(vld1q_f32(ring + 96  + sample), vld1q_f32(filter + 32  + sample));
        a0 = vfmaq_f32(a0, vld1q_f32(ring + 128 + sample), vld1q_f32(filter + 64  + sample));
        a1 = vfmaq_f32(a1, vld1q_f32(ring + 224 + sample), vld1q_f32(filter + 96  + sample));
        a0 = vfmaq_f32(a0, vld1q_f32(ring + 256 + sample), vld1q_f32(filter + 128 + sample));
        a1 = vfmaq_f32(a1, vld1q_f32(ring + 352 + sample), vld1q_f32(filter + 160 + sample));
        a0 = vfmaq_f32(a0, vld1q_f32(ring + 384 + sample), vld1q_f32(filter + 192 + sample));
        a1 = vfmaq_f32(a1, vld1q_f32(ring + 480 + sample), vld1q_f32(filter + 224 + sample));
        a0 = vfmaq_f32(a0, vld1q_f32(ring + 512 + sample), vld1q_f32(filter + 256 + sample));
        a1 = vfmaq_f32(a1, vld1q_f32(ring + 608 + sample), vld1q_f32(filter + 288 + sample));
        a0 = vfmaq_f32(a0, vld1q_f32(ring + 640 + sample), vld1q_f32(filter + 320 + sample));
        a1 = vfmaq_f32(a1, vld1q_f32(ring + 736 + sample), vld1q_f32(filter + 352 + sample));
        a0 = vfmaq_f32(a0, vld1q_f32(ring + 768 + sample), vld1q_f32(filter + 384 + sample));
        a1 = vfmaq_f32(a1, vld1q_f32(ring + 864 + sample), vld1q_f32(filter + 416 + sample));
        a0 = vfmaq_f32(a0, vld1q_f32(ring + 896 + sample), vld1q_f32(filter + 448 + sample));
        a1 = vfmaq_f32(a1, vld1q_f32(ring + 992 + sample), vld1q_f32(filter + 480 + sample));

        float32x4_t res = vnegq_f32(vaddq_f32(a0, a1));
        if (channel_stride == 1) {
            vst1q_f32(pcm_out + sample, res);
        } else {
            pcm_out[(sample + 0) * channel_stride] = vgetq_lane_f32(res, 0);
            pcm_out[(sample + 1) * channel_stride] = vgetq_lane_f32(res, 1);
            pcm_out[(sample + 2) * channel_stride] = vgetq_lane_f32(res, 2);
            pcm_out[(sample + 3) * channel_stride] = vgetq_lane_f32(res, 3);
        }
    }
}

static inline void neon_synthesis_window_stereo(
    const float *MPEG_LAYER3_RESTRICT ring_l,
    const float *MPEG_LAYER3_RESTRICT ring_r,
    const float *MPEG_LAYER3_RESTRICT filter,
    float       *MPEG_LAYER3_RESTRICT pcm_out)
{
    for (int sample = 0; sample < 32; sample += 4) {
        float32x4_t f0 = vld1q_f32(filter + 0   + sample);
        float32x4_t f1 = vld1q_f32(filter + 32  + sample);
        float32x4_t al0 = vmulq_f32(vld1q_f32(ring_l + 0  + sample), f0);
        float32x4_t ar0 = vmulq_f32(vld1q_f32(ring_r + 0  + sample), f0);
        float32x4_t al1 = vmulq_f32(vld1q_f32(ring_l + 96 + sample), f1);
        float32x4_t ar1 = vmulq_f32(vld1q_f32(ring_r + 96 + sample), f1);

        f0 = vld1q_f32(filter + 64  + sample);
        f1 = vld1q_f32(filter + 96  + sample);
        al0 = vfmaq_f32(al0, vld1q_f32(ring_l + 128 + sample), f0);
        ar0 = vfmaq_f32(ar0, vld1q_f32(ring_r + 128 + sample), f0);
        al1 = vfmaq_f32(al1, vld1q_f32(ring_l + 224 + sample), f1);
        ar1 = vfmaq_f32(ar1, vld1q_f32(ring_r + 224 + sample), f1);

        f0 = vld1q_f32(filter + 128 + sample);
        f1 = vld1q_f32(filter + 160 + sample);
        al0 = vfmaq_f32(al0, vld1q_f32(ring_l + 256 + sample), f0);
        ar0 = vfmaq_f32(ar0, vld1q_f32(ring_r + 256 + sample), f0);
        al1 = vfmaq_f32(al1, vld1q_f32(ring_l + 352 + sample), f1);
        ar1 = vfmaq_f32(ar1, vld1q_f32(ring_r + 352 + sample), f1);

        f0 = vld1q_f32(filter + 192 + sample);
        f1 = vld1q_f32(filter + 224 + sample);
        al0 = vfmaq_f32(al0, vld1q_f32(ring_l + 384 + sample), f0);
        ar0 = vfmaq_f32(ar0, vld1q_f32(ring_r + 384 + sample), f0);
        al1 = vfmaq_f32(al1, vld1q_f32(ring_l + 480 + sample), f1);
        ar1 = vfmaq_f32(ar1, vld1q_f32(ring_r + 480 + sample), f1);

        f0 = vld1q_f32(filter + 256 + sample);
        f1 = vld1q_f32(filter + 288 + sample);
        al0 = vfmaq_f32(al0, vld1q_f32(ring_l + 512 + sample), f0);
        ar0 = vfmaq_f32(ar0, vld1q_f32(ring_r + 512 + sample), f0);
        al1 = vfmaq_f32(al1, vld1q_f32(ring_l + 608 + sample), f1);
        ar1 = vfmaq_f32(ar1, vld1q_f32(ring_r + 608 + sample), f1);

        f0 = vld1q_f32(filter + 320 + sample);
        f1 = vld1q_f32(filter + 352 + sample);
        al0 = vfmaq_f32(al0, vld1q_f32(ring_l + 640 + sample), f0);
        ar0 = vfmaq_f32(ar0, vld1q_f32(ring_r + 640 + sample), f0);
        al1 = vfmaq_f32(al1, vld1q_f32(ring_l + 736 + sample), f1);
        ar1 = vfmaq_f32(ar1, vld1q_f32(ring_r + 736 + sample), f1);

        f0 = vld1q_f32(filter + 384 + sample);
        f1 = vld1q_f32(filter + 416 + sample);
        al0 = vfmaq_f32(al0, vld1q_f32(ring_l + 768 + sample), f0);
        ar0 = vfmaq_f32(ar0, vld1q_f32(ring_r + 768 + sample), f0);
        al1 = vfmaq_f32(al1, vld1q_f32(ring_l + 864 + sample), f1);
        ar1 = vfmaq_f32(ar1, vld1q_f32(ring_r + 864 + sample), f1);

        f0 = vld1q_f32(filter + 448 + sample);
        f1 = vld1q_f32(filter + 480 + sample);
        al0 = vfmaq_f32(al0, vld1q_f32(ring_l + 896 + sample), f0);
        ar0 = vfmaq_f32(ar0, vld1q_f32(ring_r + 896 + sample), f0);
        al1 = vfmaq_f32(al1, vld1q_f32(ring_l + 992 + sample), f1);
        ar1 = vfmaq_f32(ar1, vld1q_f32(ring_r + 992 + sample), f1);

        float32x4x2_t out_lr;
        out_lr.val[0] = vnegq_f32(vaddq_f32(al0, al1));
        out_lr.val[1] = vnegq_f32(vaddq_f32(ar0, ar1));
        vst2q_f32(pcm_out + sample * 2, out_lr);
    }
}

static inline void neon_scatter_synthesis_head_1(const float c[32], float *out) {
    for (int k = 0; k < 16; k += 4) {
        vst1q_f32(out + k, vld1q_f32(c + 16 + k));
    }
    out[16] = 0.0f;
    for (int k = 0; k < 32; k += 4) {
        vst1q_f32(out + 17 + k, vnegq_f32(neon_rev4_f32(vld1q_f32(c + (28 - k)))));
    }
    for (int k = 0; k < 16; k += 4) {
        vst1q_f32(out + 48 + k, vnegq_f32(vld1q_f32(c + k)));
    }
}

static inline void neon_transpose_4x32(const float32x4_t c4[32], float cf[4][32]) {
    for (int b = 0; b < 32; b += 4) {
        float32x4_t o0, o1, o2, o3;
        neon_transpose_4x4(c4[b + 0], c4[b + 1], c4[b + 2], c4[b + 3], &o0, &o1, &o2, &o3);
        vst1q_f32(&cf[0][b], o0);
        vst1q_f32(&cf[1][b], o1);
        vst1q_f32(&cf[2][b], o2);
        vst1q_f32(&cf[3][b], o3);
    }
}

void mpeg_layer3_neon_synthesis_filter_18(
    const float  time_samples[32][18],
    int          active_sb,
    float       *MPEG_LAYER3_RESTRICT synth_buf,
    int         *MPEG_LAYER3_RESTRICT synth_pos,
    const float *MPEG_LAYER3_RESTRICT filter,
    float       *MPEG_LAYER3_RESTRICT pcm_out,
    int                                channel_stride)
{
    int ring_pos = *synth_pos;
    if (active_sb < 0) active_sb = 0;
    if (active_sb > 32) active_sb = 32;

    /* 4 batches of 4 time steps: t = 0..3, 4..7, 8..11, 12..15 */
    for (int t0 = 0; t0 < 16; t0 += 4) {
        float32x4_t in4[32], c4[32];
        for (int b = 0; b < active_sb; ++b) {
            in4[b] = vld1q_f32(&time_samples[b][t0]);
        }
        neon_dct32_ii_4x_active(in4, c4, active_sb);

        float cf[4][32];
        neon_transpose_4x32(c4, cf);

        for (int lane = 0; lane < 4; ++lane) {
            if (ring_pos < 64) {
                memmove(synth_buf + 1024 + 64,
                        synth_buf + ring_pos,
                        (1024 - 64) * sizeof(float));
                ring_pos = 1024 + 64;
            }
            ring_pos -= 64;
            neon_scatter_synthesis_head_1(cf[lane], synth_buf + ring_pos);
            mpeg_layer3_neon_synthesis_window(
                synth_buf + ring_pos,
                filter,
                pcm_out + ((t0 + lane) * 32) * channel_stride,
                channel_stride);
        }
    }

    /* Final 2 time steps: t = 16, 17 */
    {
        float32x4_t in2[32], c2[32];
        const float32x4_t zero = vdupq_n_f32(0.0f);
        for (int b = 0; b < active_sb; ++b) {
            float32x2_t pair = vld1_f32(&time_samples[b][16]);
            in2[b] = vcombine_f32(pair, vget_low_f32(zero));
        }
        neon_dct32_ii_4x_active(in2, c2, active_sb);

        float cf[2][32];
        for (int b = 0; b < 32; b += 4) {
            float32x4_t o0, o1, o2, o3;
            neon_transpose_4x4(c2[b + 0], c2[b + 1], c2[b + 2], c2[b + 3], &o0, &o1, &o2, &o3);
            vst1q_f32(&cf[0][b], o0);
            vst1q_f32(&cf[1][b], o1);
        }

        for (int lane = 0; lane < 2; ++lane) {
            if (ring_pos < 64) {
                memmove(synth_buf + 1024 + 64,
                        synth_buf + ring_pos,
                        (1024 - 64) * sizeof(float));
                ring_pos = 1024 + 64;
            }
            ring_pos -= 64;
            neon_scatter_synthesis_head_1(cf[lane], synth_buf + ring_pos);
            mpeg_layer3_neon_synthesis_window(
                synth_buf + ring_pos,
                filter,
                pcm_out + ((16 + lane) * 32) * channel_stride,
                channel_stride);
        }
    }

    *synth_pos = ring_pos;
}

void mpeg_layer3_neon_synthesis_filter_18_stereo(
    const float  time_samples_l[32][18],
    int          active_sb_l,
    const float  time_samples_r[32][18],
    int          active_sb_r,
    float       *MPEG_LAYER3_RESTRICT synth_buf_l,
    int         *MPEG_LAYER3_RESTRICT synth_pos_l,
    float       *MPEG_LAYER3_RESTRICT synth_buf_r,
    int         *MPEG_LAYER3_RESTRICT synth_pos_r,
    const float *MPEG_LAYER3_RESTRICT filter,
    float       *MPEG_LAYER3_RESTRICT pcm_out)
{
    int ring_pos_l = *synth_pos_l;
    int ring_pos_r = *synth_pos_r;
    if (active_sb_l < 0) active_sb_l = 0;
    if (active_sb_l > 32) active_sb_l = 32;
    if (active_sb_r < 0) active_sb_r = 0;
    if (active_sb_r > 32) active_sb_r = 32;

    for (int t0 = 0; t0 < 16; t0 += 4) {
        float32x4_t in_l[32], c_l[32], in_r[32], c_r[32];
        for (int b = 0; b < active_sb_l; ++b)
            in_l[b] = vld1q_f32(&time_samples_l[b][t0]);
        neon_dct32_ii_4x_active(in_l, c_l, active_sb_l);

        for (int b = 0; b < active_sb_r; ++b)
            in_r[b] = vld1q_f32(&time_samples_r[b][t0]);
        neon_dct32_ii_4x_active(in_r, c_r, active_sb_r);

        float cf_l[4][32], cf_r[4][32];
        neon_transpose_4x32(c_l, cf_l);
        neon_transpose_4x32(c_r, cf_r);

        for (int lane = 0; lane < 4; ++lane) {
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
            neon_scatter_synthesis_head_1(cf_l[lane], synth_buf_l + ring_pos_l);
            neon_scatter_synthesis_head_1(cf_r[lane], synth_buf_r + ring_pos_r);
            neon_synthesis_window_stereo(
                synth_buf_l + ring_pos_l,
                synth_buf_r + ring_pos_r,
                filter,
                pcm_out + ((t0 + lane) * 64));
        }
    }

    /* Final 2 time steps: pack L(16,17) and R(16,17) into ONE 4-lane NEON DCT-32 */
    {
        const int max_sb = active_sb_l > active_sb_r ? active_sb_l : active_sb_r;
        float32x4_t in4[32], c4[32];
        const float32x2_t z2 = vdup_n_f32(0.0f);
        for (int b = 0; b < max_sb; ++b) {
            float32x2_t l2 = (b < active_sb_l) ? vld1_f32(&time_samples_l[b][16]) : z2;
            float32x2_t r2 = (b < active_sb_r) ? vld1_f32(&time_samples_r[b][16]) : z2;
            in4[b] = vcombine_f32(l2, r2);
        }
        neon_dct32_ii_4x_active(in4, c4, max_sb);

        float cf_l[2][32], cf_r[2][32];
        for (int b = 0; b < 32; b += 4) {
            float32x4_t o0, o1, o2, o3;
            neon_transpose_4x4(c4[b + 0], c4[b + 1], c4[b + 2], c4[b + 3], &o0, &o1, &o2, &o3);
            vst1q_f32(&cf_l[0][b], o0);
            vst1q_f32(&cf_l[1][b], o1);
            vst1q_f32(&cf_r[0][b], o2);
            vst1q_f32(&cf_r[1][b], o3);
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
            neon_scatter_synthesis_head_1(cf_l[lane], synth_buf_l + ring_pos_l);
            neon_scatter_synthesis_head_1(cf_r[lane], synth_buf_r + ring_pos_r);
            neon_synthesis_window_stereo(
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
/* NEON FMA 36-point IMDCT                                            */
/* ------------------------------------------------------------------ */

void mpeg_layer3_neon_imdct36(
    const float *MPEG_LAYER3_RESTRICT in,
    float       *MPEG_LAYER3_RESTRICT out)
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

    static const float cos_ev1[4] = { 0.93969262f,  0.50000000f, -0.17364818f, -0.76604444f };
    static const float cos_ev3[4] = { 0.76604444f, -0.50000000f, -0.93969262f,  0.17364818f };
    static const float cos_ev5[4] = { 0.50000000f, -1.00000000f,  0.50000000f,  0.50000000f };
    static const float cos_ev7[4] = { 0.17364818f, -0.50000000f,  0.76604444f, -0.93969262f };
    static const float cos_od0[4] = { 0.98480775f,  0.86602540f,  0.64278761f,  0.34202014f };
    static const float cos_od2[4] = { 0.86602540f,  0.00000000f, -0.86602540f, -0.86602540f };
    static const float cos_od4[4] = { 0.64278761f, -0.86602540f, -0.34202014f,  0.98480775f };
    static const float cos_od6[4] = { 0.34202014f, -0.86602540f,  0.98480775f, -0.64278761f };

    const float32x4_t c_ev1 = vld1q_f32(cos_ev1);
    const float32x4_t c_ev3 = vld1q_f32(cos_ev3);
    const float32x4_t c_ev5 = vld1q_f32(cos_ev5);
    const float32x4_t c_ev7 = vld1q_f32(cos_ev7);
    const float32x4_t c_od0 = vld1q_f32(cos_od0);
    const float32x4_t c_od2 = vld1q_f32(cos_od2);
    const float32x4_t c_od4 = vld1q_f32(cos_od4);
    const float32x4_t c_od6 = vld1q_f32(cos_od6);

    float32x4_t ev_e = vdupq_n_f32(e0);
    ev_e = vfmaq_n_f32(ev_e, c_ev1, e2);
    ev_e = vfmaq_n_f32(ev_e, c_ev3, e4);
    ev_e = vfmaq_n_f32(ev_e, c_ev5, e6);
    ev_e = vfmaq_n_f32(ev_e, c_ev7, e8);

    float32x4_t ev_o = vdupq_n_f32(o0);
    ev_o = vfmaq_n_f32(ev_o, c_ev1, o2);
    ev_o = vfmaq_n_f32(ev_o, c_ev3, o4);
    ev_o = vfmaq_n_f32(ev_o, c_ev5, o6);
    ev_o = vfmaq_n_f32(ev_o, c_ev7, o8);

    float32x4_t od_e = vmulq_n_f32(c_od0, e1);
    od_e = vfmaq_n_f32(od_e, c_od2, e3);
    od_e = vfmaq_n_f32(od_e, c_od4, e5);
    od_e = vfmaq_n_f32(od_e, c_od6, e7);

    float32x4_t od_o = vmulq_n_f32(c_od0, o1);
    od_o = vfmaq_n_f32(od_o, c_od2, o3);
    od_o = vfmaq_n_f32(od_o, c_od4, o5);
    od_o = vfmaq_n_f32(od_o, c_od6, o7);

    float32x4_t E_lo = vaddq_f32(ev_e, od_e);
    float32x4_t O_lo = vaddq_f32(ev_o, od_o);
    float32x4_t E_hi = vsubq_f32(ev_e, od_e);
    float32x4_t O_hi = vsubq_f32(ev_o, od_o);

    static const float inv36_lo[4]    = { 0.50190992f, 0.51763809f, 0.55168896f, 0.61038729f };
    static const float inv36_hi_rev[4]= { 5.73685662f, 1.93185165f, 1.18310079f, 0.87172340f };
    static const float inv72_0_3[4]   = { 0.50047634f, 0.50431448f, 0.51213976f, 0.52426456f };
    static const float inv72_17_14[4] = { 11.46279281f, 3.83064879f, 2.31011316f, 1.66275476f };
    static const float inv72_8_5[4]   = { 0.67817085f, 0.63023621f, 0.59284452f, 0.56369097f };
    static const float inv72_9_12[4]  = { 0.74009362f, 0.82133982f, 0.93057950f, 1.08284029f };

    float32x4_t ov_lo   = vmulq_f32(O_lo, vld1q_f32(inv36_lo));
    float32x4_t f_0_3   = vmulq_f32(vaddq_f32(E_lo, ov_lo), vld1q_f32(inv72_0_3));
    float32x4_t f_17_14 = vmulq_f32(vsubq_f32(E_lo, ov_lo), vld1q_f32(inv72_17_14));

    float32x4_t ov_hi   = vmulq_f32(O_hi, vld1q_f32(inv36_hi_rev));
    float32x4_t f_8_5   = vmulq_f32(vaddq_f32(E_hi, ov_hi), vld1q_f32(inv72_8_5));
    float32x4_t f_9_12  = vmulq_f32(vsubq_f32(E_hi, ov_hi), vld1q_f32(inv72_9_12));

    float E4  = e0 - e2 + e4 - e6 + e8;
    float O4  = o0 - o2 + o4 - o6 + o8;
    float ov4 = O4 * 0.70710678f;
    float t4  = (E4 + ov4) * 0.54119610f;
    float t13 = (E4 - ov4) * 1.30656296f;

    vst1q_f32(out + 0,  f_9_12);
    out[4] = t13;
    vst1q_f32(out + 5,  neon_rev4_f32(f_17_14));

    vst1q_f32(out + 9,  vnegq_f32(f_17_14));
    out[13] = -t13;
    vst1q_f32(out + 14, vnegq_f32(neon_rev4_f32(f_9_12)));

    vst1q_f32(out + 18, vnegq_f32(f_8_5));
    out[22] = -t4;
    vst1q_f32(out + 23, vnegq_f32(neon_rev4_f32(f_0_3)));

    vst1q_f32(out + 27, vnegq_f32(f_0_3));
    out[31] = -t4;
    vst1q_f32(out + 32, vnegq_f32(neon_rev4_f32(f_8_5)));
}

/* ------------------------------------------------------------------ */
/* NEON |x|^(3/4) using native vsqrtq_f32                             */
/* ------------------------------------------------------------------ */

void mpeg_layer3_neon_pow34(
    const float *MPEG_LAYER3_RESTRICT in,
    float       *MPEG_LAYER3_RESTRICT out,
    size_t                             n)
{
    const uint32x4_t sign_mask = vdupq_n_u32(0x80000000u);
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        float32x4_t v0 = vld1q_f32(in + i);
        float32x4_t v1 = vld1q_f32(in + i + 4);
        uint32x4_t s0  = vandq_u32(vreinterpretq_u32_f32(v0), sign_mask);
        uint32x4_t s1  = vandq_u32(vreinterpretq_u32_f32(v1), sign_mask);
        float32x4_t a0 = vabsq_f32(v0);
        float32x4_t a1 = vabsq_f32(v1);
        float32x4_t r0 = vsqrtq_f32(vmulq_f32(a0, vsqrtq_f32(a0)));
        float32x4_t r1 = vsqrtq_f32(vmulq_f32(a1, vsqrtq_f32(a1)));
        vst1q_f32(out + i,     vreinterpretq_f32_u32(vorrq_u32(vreinterpretq_u32_f32(r0), s0)));
        vst1q_f32(out + i + 4, vreinterpretq_f32_u32(vorrq_u32(vreinterpretq_u32_f32(r1), s1)));
    }
    for (; i + 4 <= n; i += 4) {
        float32x4_t v = vld1q_f32(in + i);
        uint32x4_t s  = vandq_u32(vreinterpretq_u32_f32(v), sign_mask);
        float32x4_t a = vabsq_f32(v);
        float32x4_t r = vsqrtq_f32(vmulq_f32(a, vsqrtq_f32(a)));
        vst1q_f32(out + i, vreinterpretq_f32_u32(vorrq_u32(vreinterpretq_u32_f32(r), s)));
    }
    for (; i < n; ++i) {
        float x  = in[i];
        float ax = x < 0.0f ? -x : x;
        float r  = sqrtf(ax * sqrtf(ax));
        out[i]   = x < 0.0f ? -r : r;
    }
}

float mpeg_layer3_neon_quantization_error(
    const float *MPEG_LAYER3_RESTRICT values,
    const float *MPEG_LAYER3_RESTRICT values_pow_3_4,
    const float *MPEG_LAYER3_RESTRICT pow_4_3_table,
    size_t                             count,
    int                                max_quantized_value,
    float                              quantizer_scale,
    float                              reconstruction_factor)
{
    const float32x4_t scale         = vdupq_n_f32(quantizer_scale);
    const float32x4_t rounding      = vdupq_n_f32(0.36f);
    const int32x4_t   maximum       = vdupq_n_s32(max_quantized_value);
    const float32x4_t zero          = vdupq_n_f32(0.0f);
    const float32x4_t positive_sign = vdupq_n_f32(1.0f);
    const float32x4_t negative_sign = vdupq_n_f32(-1.0f);
    const float32x4_t factor        = vdupq_n_f32(reconstruction_factor);
    float error = 0.0f;
    float differences[4];
    int32_t mags[4];
    size_t i = 0;

    for (; i + 4 <= count; i += 4) {
        const float32x4_t input  = vld1q_f32(values + i);
        const float32x4_t powers = vld1q_f32(values_pow_3_4 + i);
        const float32x4_t scaled = vaddq_f32(vmulq_f32(powers, scale), rounding);
        const int32x4_t   mag    = vminq_s32(vcvtq_s32_f32(scaled), maximum);
        vst1q_s32(mags, mag);
        const float tbl_arr[4] = {
            mags[0] == 0 ? 0.0f : pow_4_3_table[mags[0]],
            mags[1] == 0 ? 0.0f : pow_4_3_table[mags[1]],
            mags[2] == 0 ? 0.0f : pow_4_3_table[mags[2]],
            mags[3] == 0 ? 0.0f : pow_4_3_table[mags[3]]
        };
        const float32x4_t tbl_vals = vld1q_f32(tbl_arr);
        const uint32x4_t  is_neg = vcltq_f32(input, zero);
        const float32x4_t signs  = vbslq_f32(is_neg, negative_sign, positive_sign);
        const float32x4_t recon  = vmulq_f32(vmulq_f32(signs, tbl_vals), factor);
        const float32x4_t delta  = vsubq_f32(input, recon);
        vst1q_f32(differences, delta);
        for (size_t lane = 0; lane < 4; ++lane)
            error += differences[lane] * differences[lane];
    }

    for (; i < count; ++i) {
        int magnitude = (int)(values_pow_3_4[i] * quantizer_scale + 0.36f);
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
/* NEON+FMA 4-subband parallel 36-point forward MDCT (all 32 bands)   */
/* ------------------------------------------------------------------ */

static inline void neon_dct9_ii_4x(const float32x4_t x[9], float32x4_t y[9]) {
    const float c1 = 0.9848077530f;
    const float c2 = 0.9396926208f;
    const float c3 = 0.8660254038f;
    const float c4 = 0.7660444431f;
    const float c5 = 0.6427876097f;
    const float c6 = 0.5000000000f;
    const float c7 = 0.3420201433f;
    const float c8 = 0.1736481777f;

    const float32x4_t s0 = vaddq_f32(x[0], x[8]);
    const float32x4_t s1 = vaddq_f32(x[1], x[7]);
    const float32x4_t s2 = vaddq_f32(x[2], x[6]);
    const float32x4_t s3 = vaddq_f32(x[3], x[5]);
    const float32x4_t s4 = x[4];

    const float32x4_t d0 = vsubq_f32(x[0], x[8]);
    const float32x4_t d1 = vsubq_f32(x[1], x[7]);
    const float32x4_t d2 = vsubq_f32(x[2], x[6]);
    const float32x4_t d3 = vsubq_f32(x[3], x[5]);

    const float32x4_t s1_c6 = vmulq_n_f32(s1, c6);

    y[0] = vaddq_f32(vaddq_f32(vaddq_f32(s0, s1), vaddq_f32(s2, s3)), s4);
    y[6] = vsubq_f32(vmulq_n_f32(vaddq_f32(s0, vaddq_f32(s2, s3)), c6),
                     vaddq_f32(s1, s4));
    y[2] = vsubq_f32(
               vfmsq_n_f32(
                   vfmsq_n_f32(
                       vfmaq_n_f32(s1_c6, s0, c2),
                       s2, c8),
                   s3, c4),
               s4);
    y[4] = vaddq_f32(
               vfmaq_n_f32(
                   vfmsq_n_f32(
                       vfmaq_n_f32(vnegq_f32(s1_c6), s0, c4),
                       s2, c2),
                   s3, c8),
               s4);
    y[8] = vaddq_f32(
               vfmsq_n_f32(
                   vfmaq_n_f32(
                       vfmaq_n_f32(vnegq_f32(s1_c6), s0, c8),
                       s2, c4),
                   s3, c2),
               s4);

    const float32x4_t d1_c3 = vmulq_n_f32(d1, c3);
    y[3] = vmulq_n_f32(vsubq_f32(d0, vaddq_f32(d2, d3)), c3);
    y[1] = vfmaq_n_f32(
               vfmaq_n_f32(
                   vfmaq_n_f32(d1_c3, d0, c1),
                   d2, c5),
               d3, c7);
    y[5] = vfmaq_n_f32(
               vfmsq_n_f32(
                   vfmaq_n_f32(vnegq_f32(d1_c3), d0, c5),
                   d2, c7),
               d3, c1);
    y[7] = vfmsq_n_f32(
               vfmaq_n_f32(
                   vfmaq_n_f32(vnegq_f32(d1_c3), d0, c7),
                   d2, c1),
               d3, c5);
}

void mpeg_layer3_neon_mdct36_forward_32(
    const float  subband[18][32],
    float        overlap[32][18],
    const float *MPEG_LAYER3_RESTRICT window,
    float       *MPEG_LAYER3_RESTRICT out_mdct)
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
    const float half = 0.5f;
    const float inv9 = 1.0f / 9.0f;

    /* Process 4 subbands in parallel per iteration (8 iterations = 32 subbands) */
    for (int sb0 = 0; sb0 < 32; sb0 += 4) {
        float32x4_t y[36];

        /* Transpose overlap[sb0..sb0+3][0..15] in registers and multiply by window */
        for (int i = 0; i < 16; i += 4) {
            float32x4_t o0, o1, o2, o3;
            neon_transpose_4x4(
                vld1q_f32(&overlap[sb0 + 0][i]),
                vld1q_f32(&overlap[sb0 + 1][i]),
                vld1q_f32(&overlap[sb0 + 2][i]),
                vld1q_f32(&overlap[sb0 + 3][i]),
                &o0, &o1, &o2, &o3);
            y[i + 0] = vmulq_n_f32(o0, window[i + 0]);
            y[i + 1] = vmulq_n_f32(o1, window[i + 1]);
            y[i + 2] = vmulq_n_f32(o2, window[i + 2]);
            y[i + 3] = vmulq_n_f32(o3, window[i + 3]);
        }
        for (int i = 16; i < 18; ++i) {
            const float ov_arr[4] = {
                overlap[sb0 + 0][i], overlap[sb0 + 1][i],
                overlap[sb0 + 2][i], overlap[sb0 + 3][i]
            };
            y[i] = vmulq_n_f32(vld1q_f32(ov_arr), window[i]);
        }

        /* Load 18 new subband samples (contiguous across sb0..sb0+3), window, and store overlap */
        float32x4_t ov_new[18];
        for (int i = 0; i < 18; ++i) {
            float32x4_t cur = vld1q_f32(&subband[i][sb0]);
            ov_new[i] = cur;
            y[18 + i] = vmulq_n_f32(cur, window[18 + i]);
        }
        for (int i = 0; i < 16; i += 4) {
            float32x4_t s0, s1, s2, s3;
            neon_transpose_4x4(ov_new[i + 0], ov_new[i + 1], ov_new[i + 2], ov_new[i + 3],
                               &s0, &s1, &s2, &s3);
            vst1q_f32(&overlap[sb0 + 0][i], s0);
            vst1q_f32(&overlap[sb0 + 1][i], s1);
            vst1q_f32(&overlap[sb0 + 2][i], s2);
            vst1q_f32(&overlap[sb0 + 3][i], s3);
        }
        for (int i = 16; i < 18; ++i) {
            overlap[sb0 + 0][i] = vgetq_lane_f32(ov_new[i], 0);
            overlap[sb0 + 1][i] = vgetq_lane_f32(ov_new[i], 1);
            overlap[sb0 + 2][i] = vgetq_lane_f32(ov_new[i], 2);
            overlap[sb0 + 3][i] = vgetq_lane_f32(ov_new[i], 3);
        }

        float32x4_t w[18];
        for (int j = 0; j < 9; ++j) {
            float32x4_t z_lo = vnegq_f32(vaddq_f32(y[26 - j], y[27 + j]));
            float32x4_t z_hi = vsubq_f32(y[j], y[17 - j]);
            w[j]     = vmulq_n_f32(z_lo, p18[j]);
            w[9 + j] = vmulq_n_f32(z_hi, p18[9 + j]);
        }

        float32x4_t ev[9], od[9];
        for (int r = 0; r < 9; ++r) {
            ev[r] = vaddq_f32(w[r], w[17 - r]);
            od[r] = vmulq_n_f32(vsubq_f32(w[r], w[17 - r]), p9[r]);
        }

        float32x4_t de[9], do2[9];
        neon_dct9_ii_4x(ev, de);
        neon_dct9_ii_4x(od, do2);

        float32x4_t d[18];
        d[0] = de[0];
        d[1] = vmulq_n_f32(do2[0], half);
        for (int m = 1; m < 9; ++m) {
            d[2 * m]     = de[m];
            d[2 * m + 1] = vsubq_f32(do2[m], d[2 * m - 1]);
        }

        float32x4_t c_vec[18];
        float32x4_t acc = vmulq_n_f32(d[0], half);
        c_vec[0] = vmulq_n_f32(acc, inv9);
        for (int k = 1; k < 18; ++k) {
            acc = vsubq_f32(d[k], acc);
            c_vec[k] = vmulq_n_f32(acc, inv9);
        }

        /* Transpose c_vec[18] -> out_mdct[(sb0 + s)*18 + k] */
        for (int k = 0; k < 16; k += 4) {
            float32x4_t s0, s1, s2, s3;
            neon_transpose_4x4(c_vec[k + 0], c_vec[k + 1], c_vec[k + 2], c_vec[k + 3],
                               &s0, &s1, &s2, &s3);
            vst1q_f32(out_mdct + (sb0 + 0) * 18 + k, s0);
            vst1q_f32(out_mdct + (sb0 + 1) * 18 + k, s1);
            vst1q_f32(out_mdct + (sb0 + 2) * 18 + k, s2);
            vst1q_f32(out_mdct + (sb0 + 3) * 18 + k, s3);
        }
        for (int k = 16; k < 18; ++k) {
            out_mdct[(sb0 + 0) * 18 + k] = vgetq_lane_f32(c_vec[k], 0);
            out_mdct[(sb0 + 1) * 18 + k] = vgetq_lane_f32(c_vec[k], 1);
            out_mdct[(sb0 + 2) * 18 + k] = vgetq_lane_f32(c_vec[k], 2);
            out_mdct[(sb0 + 3) * 18 + k] = vgetq_lane_f32(c_vec[k], 3);
        }
    }
}

/* ------------------------------------------------------------------ */
/* NEON Quantization & Distortion Kernels                             */
/* ------------------------------------------------------------------ */

void mpeg_layer3_neon_quantize_flat_abs(
    const float *MPEG_LAYER3_RESTRICT xr34,
    int                                active_n,
    float                              istep,
    int         *MPEG_LAYER3_RESTRICT out_ix_abs)
{
    const float32x4_t v_istep = vdupq_n_f32(istep);
    const float32x4_t v_round = vdupq_n_f32(0.4054f);
    int i = 0;
    for (; i + 8 <= active_n; i += 8) {
        int32x4_t q0 = vcvtq_s32_f32(vfmaq_f32(v_round, vld1q_f32(xr34 + i),     v_istep));
        int32x4_t q1 = vcvtq_s32_f32(vfmaq_f32(v_round, vld1q_f32(xr34 + i + 4), v_istep));
        vst1q_s32(out_ix_abs + i,     q0);
        vst1q_s32(out_ix_abs + i + 4, q1);
    }
    for (; i + 4 <= active_n; i += 4) {
        int32x4_t q = vcvtq_s32_f32(vfmaq_f32(v_round, vld1q_f32(xr34 + i), v_istep));
        vst1q_s32(out_ix_abs + i, q);
    }
    for (; i < active_n; ++i) {
        out_ix_abs[i] = (int)(xr34[i] * istep + 0.4054f);
    }
}

int mpeg_layer3_neon_quantize_sf_long_abs(
    const float    *MPEG_LAYER3_RESTRICT xr34,
    const uint16_t *MPEG_LAYER3_RESTRICT sfb_tbl,
    const int      *MPEG_LAYER3_RESTRICT sf,
    const int      *MPEG_LAYER3_RESTRICT pretab,
    const float    *MPEG_LAYER3_RESTRICT istep_lut,
    int                                   active_n,
    int                                   gain_base,
    int                                   sf_shift,
    int                                   preflag,
    int            *MPEG_LAYER3_RESTRICT out_ix_abs)
{
    const float32x4_t v_round = vdupq_n_f32(0.4054f);
    int32x4_t v_max4 = vdupq_n_s32(0);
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
        if (s1 - s0 >= 4) {
            const float32x4_t v_istep = vdupq_n_f32(istep);
            for (; i + 8 <= s1; i += 8) {
                int32x4_t q0 = vcvtq_s32_f32(vfmaq_f32(v_round, vld1q_f32(xr34 + i),     v_istep));
                int32x4_t q1 = vcvtq_s32_f32(vfmaq_f32(v_round, vld1q_f32(xr34 + i + 4), v_istep));
                vst1q_s32(out_ix_abs + i,     q0);
                vst1q_s32(out_ix_abs + i + 4, q1);
                v_max4 = vmaxq_s32(v_max4, vmaxq_s32(q0, q1));
            }
            for (; i + 4 <= s1; i += 4) {
                int32x4_t q = vcvtq_s32_f32(vfmaq_f32(v_round, vld1q_f32(xr34 + i), v_istep));
                vst1q_s32(out_ix_abs + i, q);
                v_max4 = vmaxq_s32(v_max4, q);
            }
        }
        for (; i < s1; ++i) {
            int q = (int)(xr34[i] * istep + 0.4054f);
            if (q > max_q) max_q = q;
            out_ix_abs[i] = q;
        }
    }

    int mq4 = vmaxvq_s32(v_max4);
    return mq4 > max_q ? mq4 : max_q;
}

float mpeg_layer3_neon_band_sq_err(
    const float *MPEG_LAYER3_RESTRICT abs_xr,
    const int   *MPEG_LAYER3_RESTRICT ix_abs,
    const float *MPEG_LAYER3_RESTRICT pow43_table,
    int                                count,
    float                              step)
{
    float32x4_t v_acc = vdupq_n_f32(0.0f);
    const float32x4_t v_step = vdupq_n_f32(step);
    int i = 0;
    for (; i + 4 <= count; i += 4) {
        const float p43_arr[4] = {
            pow43_table[ix_abs[i + 0]],
            pow43_table[ix_abs[i + 1]],
            pow43_table[ix_abs[i + 2]],
            pow43_table[ix_abs[i + 3]]
        };
        const float32x4_t p43 = vld1q_f32(p43_arr);
        const float32x4_t d = vfmsq_f32(vld1q_f32(abs_xr + i), v_step, p43);
        v_acc = vfmaq_f32(v_acc, d, d);
    }
    float err = vaddvq_f32(v_acc);
    for (; i < count; ++i) {
        float d = abs_xr[i] - step * pow43_table[ix_abs[i]];
        err += d * d;
    }
    return err;
}
