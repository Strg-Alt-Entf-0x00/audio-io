#include "flac/flac_simd_neon.h"

#include <cstddef>
#include <cstdint>
#include <cstring>

#if defined(_MSC_VER) && !defined(__clang__)
#include <arm64_neon.h>
#else
#include <arm_neon.h>
#endif

namespace audio_io::flac::simd {

static inline uint64_t hor128_u64(uint64x2_t v) noexcept {
    return vgetq_lane_u64(v, 0) | vgetq_lane_u64(v, 1);
}

void autocorrelationNeon(
    const int64_t* __restrict samples,
    const int32_t* __restrict samples32,
    size_t n,
    unsigned maxOrder,
    const double* __restrict window,
    double* __restrict windowed,
    double* __restrict ac) noexcept
{
    size_t i = 0;
    if (samples32 != nullptr) {
        if (window != nullptr) {
            for (; i + 3 < n; i += 4) {
                const int32x4_t s32 = vld1q_s32(samples32 + i);
                const float64x2_t d0 = vcvtq_f64_s64(vmovl_s32(vget_low_s32(s32)));
                const float64x2_t d1 = vcvtq_f64_s64(vmovl_s32(vget_high_s32(s32)));
                const float64x2_t w0 = vld1q_f64(window + i);
                const float64x2_t w1 = vld1q_f64(window + i + 2);
                vst1q_f64(windowed + i, vmulq_f64(d0, w0));
                vst1q_f64(windowed + i + 2, vmulq_f64(d1, w1));
            }
            for (; i < n; ++i) {
                windowed[i] = static_cast<double>(samples32[i]) * window[i];
            }
        } else {
            for (; i + 3 < n; i += 4) {
                const int32x4_t s32 = vld1q_s32(samples32 + i);
                vst1q_f64(windowed + i, vcvtq_f64_s64(vmovl_s32(vget_low_s32(s32))));
                vst1q_f64(windowed + i + 2, vcvtq_f64_s64(vmovl_s32(vget_high_s32(s32))));
            }
            for (; i < n; ++i) {
                windowed[i] = static_cast<double>(samples32[i]);
            }
        }
    } else if (window != nullptr) {
        for (; i + 3 < n; i += 4) {
            const float64x2_t d0 = vcvtq_f64_s64(vld1q_s64(samples + i));
            const float64x2_t d1 = vcvtq_f64_s64(vld1q_s64(samples + i + 2));
            vst1q_f64(windowed + i, vmulq_f64(d0, vld1q_f64(window + i)));
            vst1q_f64(windowed + i + 2, vmulq_f64(d1, vld1q_f64(window + i + 2)));
        }
        for (; i < n; ++i) {
            windowed[i] = static_cast<double>(samples[i]) * window[i];
        }
    } else {
        for (; i + 3 < n; i += 4) {
            vst1q_f64(windowed + i, vcvtq_f64_s64(vld1q_s64(samples + i)));
            vst1q_f64(windowed + i + 2, vcvtq_f64_s64(vld1q_s64(samples + i + 2)));
        }
        for (; i < n; ++i) {
            windowed[i] = static_cast<double>(samples[i]);
        }
    }

    unsigned lag = 0;
    if (maxOrder >= 15 && n > 32) {
        double s[16]{};
        const size_t start = 16;
        for (size_t k = 0; k < 16; ++k) {
            if (k >= n) break;
            const double x = windowed[k];
            for (size_t l = 0; l <= k; ++l) {
                s[l] += x * windowed[k - l];
            }
        }
        float64x2_t acc0 = vdupq_n_f64(0.0), acc1 = vdupq_n_f64(0.0);
        float64x2_t acc2 = vdupq_n_f64(0.0), acc3 = vdupq_n_f64(0.0);
        float64x2_t acc4 = vdupq_n_f64(0.0), acc5 = vdupq_n_f64(0.0);
        float64x2_t acc6 = vdupq_n_f64(0.0), acc7 = vdupq_n_f64(0.0);
        float64x2_t acc8 = vdupq_n_f64(0.0), acc9 = vdupq_n_f64(0.0);
        float64x2_t acc10 = vdupq_n_f64(0.0), acc11 = vdupq_n_f64(0.0);
        float64x2_t acc12 = vdupq_n_f64(0.0), acc13 = vdupq_n_f64(0.0);
        float64x2_t acc14 = vdupq_n_f64(0.0), acc15 = vdupq_n_f64(0.0);

        size_t j = start;
        const double* init_base = windowed + start;
        float64x2_t v2  = vld1q_f64(init_base - 2);
        float64x2_t v4  = vld1q_f64(init_base - 4);
        float64x2_t v6  = vld1q_f64(init_base - 6);
        float64x2_t v8  = vld1q_f64(init_base - 8);
        float64x2_t v10 = vld1q_f64(init_base - 10);
        float64x2_t v12 = vld1q_f64(init_base - 12);
        float64x2_t v14 = vld1q_f64(init_base - 14);
        float64x2_t v16 = vld1q_f64(init_base - 16);

        for (; j + 1 < n; j += 2) {
            const float64x2_t x = vld1q_f64(windowed + j);
            const float64x2_t v1  = vextq_f64(v2, x, 1);
            const float64x2_t v3  = vextq_f64(v4, v2, 1);
            const float64x2_t v5  = vextq_f64(v6, v4, 1);
            const float64x2_t v7  = vextq_f64(v8, v6, 1);
            const float64x2_t v9  = vextq_f64(v10, v8, 1);
            const float64x2_t v11 = vextq_f64(v12, v10, 1);
            const float64x2_t v13 = vextq_f64(v14, v12, 1);
            const float64x2_t v15 = vextq_f64(v16, v14, 1);

            acc0  = vfmaq_f64(acc0,  x, x);
            acc1  = vfmaq_f64(acc1,  x, v1);
            acc2  = vfmaq_f64(acc2,  x, v2);
            acc3  = vfmaq_f64(acc3,  x, v3);
            acc4  = vfmaq_f64(acc4,  x, v4);
            acc5  = vfmaq_f64(acc5,  x, v5);
            acc6  = vfmaq_f64(acc6,  x, v6);
            acc7  = vfmaq_f64(acc7,  x, v7);
            acc8  = vfmaq_f64(acc8,  x, v8);
            acc9  = vfmaq_f64(acc9,  x, v9);
            acc10 = vfmaq_f64(acc10, x, v10);
            acc11 = vfmaq_f64(acc11, x, v11);
            acc12 = vfmaq_f64(acc12, x, v12);
            acc13 = vfmaq_f64(acc13, x, v13);
            acc14 = vfmaq_f64(acc14, x, v14);
            acc15 = vfmaq_f64(acc15, x, v15);

            v16 = v14; v14 = v12; v12 = v10; v10 = v8;
            v8  = v6;  v6  = v4;  v4  = v2;  v2  = x;
        }
        s[0]  += vaddvq_f64(acc0);  s[1]  += vaddvq_f64(acc1);
        s[2]  += vaddvq_f64(acc2);  s[3]  += vaddvq_f64(acc3);
        s[4]  += vaddvq_f64(acc4);  s[5]  += vaddvq_f64(acc5);
        s[6]  += vaddvq_f64(acc6);  s[7]  += vaddvq_f64(acc7);
        s[8]  += vaddvq_f64(acc8);  s[9]  += vaddvq_f64(acc9);
        s[10] += vaddvq_f64(acc10); s[11] += vaddvq_f64(acc11);
        s[12] += vaddvq_f64(acc12); s[13] += vaddvq_f64(acc13);
        s[14] += vaddvq_f64(acc14); s[15] += vaddvq_f64(acc15);

        for (; j < n; ++j) {
            const double x = windowed[j];
            const double* base = windowed + j;
            for (unsigned l = 0; l < 16; ++l) {
                s[l] += x * base[-static_cast<ptrdiff_t>(l)];
            }
        }
        for (unsigned l = 0; l < 16; ++l) {
            ac[l] = s[l];
        }
        lag = 16;
    }
    for (; lag + 7 <= maxOrder; lag += 8) {
        double s[8]{};
        const size_t start = static_cast<size_t>(lag) + 8;
        for (size_t k = 0; k < 8; ++k) {
            const size_t idx = static_cast<size_t>(lag) + k;
            if (idx >= n) break;
            const double x = windowed[idx];
            for (size_t l = 0; l <= k; ++l) {
                s[l] += x * windowed[k - l];
            }
        }

        if (start + 1 < n) {
            float64x2_t acc0 = vdupq_n_f64(0.0);
            float64x2_t acc1 = vdupq_n_f64(0.0);
            float64x2_t acc2 = vdupq_n_f64(0.0);
            float64x2_t acc3 = vdupq_n_f64(0.0);
            float64x2_t acc4 = vdupq_n_f64(0.0);
            float64x2_t acc5 = vdupq_n_f64(0.0);
            float64x2_t acc6 = vdupq_n_f64(0.0);
            float64x2_t acc7 = vdupq_n_f64(0.0);

            size_t j = start;
            const double* init_base = windowed + j - lag; // windowed + 8
            float64x2_t v2 = vld1q_f64(init_base - 2);
            float64x2_t v4 = vld1q_f64(init_base - 4);
            float64x2_t v6 = vld1q_f64(init_base - 6);
            float64x2_t v8 = vld1q_f64(init_base - 8);

            for (; j + 1 < n; j += 2) {
                const float64x2_t x = vld1q_f64(windowed + j);
                const float64x2_t v0 = vld1q_f64(windowed + j - lag);
                const float64x2_t v1 = vextq_f64(v2, v0, 1);
                const float64x2_t v3 = vextq_f64(v4, v2, 1);
                const float64x2_t v5 = vextq_f64(v6, v4, 1);
                const float64x2_t v7 = vextq_f64(v8, v6, 1);

                acc0 = vfmaq_f64(acc0, x, v0);
                acc1 = vfmaq_f64(acc1, x, v1);
                acc2 = vfmaq_f64(acc2, x, v2);
                acc3 = vfmaq_f64(acc3, x, v3);
                acc4 = vfmaq_f64(acc4, x, v4);
                acc5 = vfmaq_f64(acc5, x, v5);
                acc6 = vfmaq_f64(acc6, x, v6);
                acc7 = vfmaq_f64(acc7, x, v7);

                v8 = v6;
                v6 = v4;
                v4 = v2;
                v2 = v0;
            }
            s[0] += vaddvq_f64(acc0);
            s[1] += vaddvq_f64(acc1);
            s[2] += vaddvq_f64(acc2);
            s[3] += vaddvq_f64(acc3);
            s[4] += vaddvq_f64(acc4);
            s[5] += vaddvq_f64(acc5);
            s[6] += vaddvq_f64(acc6);
            s[7] += vaddvq_f64(acc7);

            for (; j < n; ++j) {
                const double x = windowed[j];
                const double* base = windowed + j - lag;
                s[0] += x * base[0];
                s[1] += x * base[-1];
                s[2] += x * base[-2];
                s[3] += x * base[-3];
                s[4] += x * base[-4];
                s[5] += x * base[-5];
                s[6] += x * base[-6];
                s[7] += x * base[-7];
            }
        } else {
            for (size_t j = start; j < n; ++j) {
                const double x = windowed[j];
                const double* base = windowed + j - lag;
                s[0] += x * base[0];
                s[1] += x * base[-1];
                s[2] += x * base[-2];
                s[3] += x * base[-3];
                s[4] += x * base[-4];
                s[5] += x * base[-5];
                s[6] += x * base[-6];
                s[7] += x * base[-7];
            }
        }
        for (unsigned l = 0; l < 8; ++l) {
            ac[lag + l] = s[l];
        }
    }

    for (; lag + 3 <= maxOrder; lag += 4) {
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
        const size_t start = static_cast<size_t>(lag) + 4;
        for (size_t k = 0; k < 4; ++k) {
            const size_t idx = static_cast<size_t>(lag) + k;
            if (idx >= n) break;
            const double x = windowed[idx];
            if (k >= 0) s0 += x * windowed[k];
            if (k >= 1) s1 += x * windowed[k - 1];
            if (k >= 2) s2 += x * windowed[k - 2];
            if (k >= 3) s3 += x * windowed[k - 3];
        }

        if (start + 1 < n) {
            float64x2_t acc0 = vdupq_n_f64(0.0);
            float64x2_t acc1 = vdupq_n_f64(0.0);
            float64x2_t acc2 = vdupq_n_f64(0.0);
            float64x2_t acc3 = vdupq_n_f64(0.0);

            size_t j = start;
            const double* init_base = windowed + j - lag; // windowed + 4
            float64x2_t v2 = vld1q_f64(init_base - 2);
            float64x2_t v4 = vld1q_f64(init_base - 4);

            for (; j + 1 < n; j += 2) {
                const float64x2_t x = vld1q_f64(windowed + j);
                const float64x2_t v0 = vld1q_f64(windowed + j - lag);
                const float64x2_t v1 = vextq_f64(v2, v0, 1);
                const float64x2_t v3 = vextq_f64(v4, v2, 1);

                acc0 = vfmaq_f64(acc0, x, v0);
                acc1 = vfmaq_f64(acc1, x, v1);
                acc2 = vfmaq_f64(acc2, x, v2);
                acc3 = vfmaq_f64(acc3, x, v3);

                v4 = v2;
                v2 = v0;
            }
            s0 += vaddvq_f64(acc0);
            s1 += vaddvq_f64(acc1);
            s2 += vaddvq_f64(acc2);
            s3 += vaddvq_f64(acc3);

            for (; j < n; ++j) {
                const double x = windowed[j];
                s0 += x * windowed[j - lag];
                s1 += x * windowed[j - lag - 1];
                s2 += x * windowed[j - lag - 2];
                s3 += x * windowed[j - lag - 3];
            }
        } else {
            for (size_t j = start; j < n; ++j) {
                const double x = windowed[j];
                s0 += x * windowed[j - lag];
                s1 += x * windowed[j - lag - 1];
                s2 += x * windowed[j - lag - 2];
                s3 += x * windowed[j - lag - 3];
            }
        }
        ac[lag + 0] = s0;
        ac[lag + 1] = s1;
        ac[lag + 2] = s2;
        ac[lag + 3] = s3;
    }

    for (; lag <= maxOrder; ++lag) {
        float64x2_t acc = vdupq_n_f64(0.0);
        size_t j = lag;
        for (; j + 1 < n; j += 2) {
            const float64x2_t x = vld1q_f64(windowed + j);
            acc = vfmaq_f64(acc, x, vld1q_f64(windowed + j - lag));
        }
        double s = vaddvq_f64(acc);
        for (; j < n; ++j) {
            s += windowed[j] * windowed[j - lag];
        }
        ac[lag] = s;
    }
}

void computeLpcResidualsNeon(
    const int64_t* __restrict samples,
    const int32_t* __restrict samples32,
    size_t n,
    const int64_t* __restrict q,
    unsigned order,
    int shift,
    bool use32BitSafe,
    int64_t* __restrict out) noexcept
{
    size_t i = order;
    const int32x4_t vShift32 = vdupq_n_s32(-shift);

    if (use32BitSafe && samples32 != nullptr) {
        int32x4_t qVec[32];
        for (unsigned c = 0; c < order; ++c) {
            qVec[c] = vdupq_n_s32(static_cast<int32_t>(q[c]));
        }

        for (; i + 15 < n; i += 16) {
            int32x4_t a0 = vdupq_n_s32(0), a1 = vdupq_n_s32(0);
            int32x4_t b0 = vdupq_n_s32(0), b1 = vdupq_n_s32(0);
            int32x4_t c0 = vdupq_n_s32(0), c1 = vdupq_n_s32(0);
            int32x4_t d0 = vdupq_n_s32(0), d1 = vdupq_n_s32(0);

            unsigned c = 0;
            for (; c + 1 < order; c += 2) {
                const int32_t* p0 = samples32 + i - 1 - c;
                const int32_t* p1 = p0 - 1;
                const int32x4_t q0v = qVec[c];
                const int32x4_t q1v = qVec[c + 1];

                a0 = vmlaq_s32(a0, q0v, vld1q_s32(p0 + 0));
                b0 = vmlaq_s32(b0, q0v, vld1q_s32(p0 + 4));
                c0 = vmlaq_s32(c0, q0v, vld1q_s32(p0 + 8));
                d0 = vmlaq_s32(d0, q0v, vld1q_s32(p0 + 12));

                a1 = vmlaq_s32(a1, q1v, vld1q_s32(p1 + 0));
                b1 = vmlaq_s32(b1, q1v, vld1q_s32(p1 + 4));
                c1 = vmlaq_s32(c1, q1v, vld1q_s32(p1 + 8));
                d1 = vmlaq_s32(d1, q1v, vld1q_s32(p1 + 12));
            }
            if (c < order) {
                const int32_t* p0 = samples32 + i - 1 - c;
                const int32x4_t q0v = qVec[c];
                a0 = vmlaq_s32(a0, q0v, vld1q_s32(p0 + 0));
                b0 = vmlaq_s32(b0, q0v, vld1q_s32(p0 + 4));
                c0 = vmlaq_s32(c0, q0v, vld1q_s32(p0 + 8));
                d0 = vmlaq_s32(d0, q0v, vld1q_s32(p0 + 12));
            }

            const int32x4_t predA = vshlq_s32(vaddq_s32(a0, a1), vShift32);
            const int32x4_t predB = vshlq_s32(vaddq_s32(b0, b1), vShift32);
            const int32x4_t predC = vshlq_s32(vaddq_s32(c0, c1), vShift32);
            const int32x4_t predD = vshlq_s32(vaddq_s32(d0, d1), vShift32);

            const int32x4_t resA = vsubq_s32(vld1q_s32(samples32 + i + 0), predA);
            const int32x4_t resB = vsubq_s32(vld1q_s32(samples32 + i + 4), predB);
            const int32x4_t resC = vsubq_s32(vld1q_s32(samples32 + i + 8), predC);
            const int32x4_t resD = vsubq_s32(vld1q_s32(samples32 + i + 12), predD);

            int64_t* dst = out + i - order;
            vst1q_s64(dst + 0,  vmovl_s32(vget_low_s32(resA)));
            vst1q_s64(dst + 2,  vmovl_s32(vget_high_s32(resA)));
            vst1q_s64(dst + 4,  vmovl_s32(vget_low_s32(resB)));
            vst1q_s64(dst + 6,  vmovl_s32(vget_high_s32(resB)));
            vst1q_s64(dst + 8,  vmovl_s32(vget_low_s32(resC)));
            vst1q_s64(dst + 10, vmovl_s32(vget_high_s32(resC)));
            vst1q_s64(dst + 12, vmovl_s32(vget_low_s32(resD)));
            vst1q_s64(dst + 14, vmovl_s32(vget_high_s32(resD)));
        }

        for (; i + 3 < n; i += 4) {
            int32x4_t acc0 = vdupq_n_s32(0);
            int32x4_t acc1 = vdupq_n_s32(0);
            unsigned c = 0;
            for (; c + 1 < order; c += 2) {
                acc0 = vmlaq_s32(acc0, qVec[c],     vld1q_s32(samples32 + i - 1 - c));
                acc1 = vmlaq_s32(acc1, qVec[c + 1], vld1q_s32(samples32 + i - 2 - c));
            }
            if (c < order) {
                acc0 = vmlaq_s32(acc0, qVec[c], vld1q_s32(samples32 + i - 1 - c));
            }
            const int32x4_t pred = vshlq_s32(vaddq_s32(acc0, acc1), vShift32);
            const int32x4_t res = vsubq_s32(vld1q_s32(samples32 + i), pred);
            vst1q_s64(out + i - order + 0, vmovl_s32(vget_low_s32(res)));
            vst1q_s64(out + i - order + 2, vmovl_s32(vget_high_s32(res)));
        }
    } else if (samples32 != nullptr) {
        // Exact 32x32->64-bit MAC using NEON vmlal_s32 / vmlal_high_s32!
        int32x4_t qVec[32];
        for (unsigned c = 0; c < order; ++c) {
            qVec[c] = vdupq_n_s32(static_cast<int32_t>(q[c]));
        }
        const int64x2_t vShift64 = vdupq_n_s64(-static_cast<int64_t>(shift));

        for (; i + 3 < n; i += 4) {
            int64x2_t accLo = vdupq_n_s64(0);
            int64x2_t accHi = vdupq_n_s64(0);
            for (unsigned c = 0; c < order; ++c) {
                const int32x4_t sv = vld1q_s32(samples32 + i - 1 - c);
                accLo = vmlal_s32(accLo, vget_low_s32(qVec[c]), vget_low_s32(sv));
                accHi = vmlal_s32(accHi, vget_high_s32(qVec[c]), vget_high_s32(sv));
            }
            const int64x2_t predLo = vshlq_s64(accLo, vShift64);
            const int64x2_t predHi = vshlq_s64(accHi, vShift64);
            vst1q_s64(out + i - order + 0, vsubq_s64(vld1q_s64(samples + i + 0), predLo));
            vst1q_s64(out + i - order + 2, vsubq_s64(vld1q_s64(samples + i + 2), predHi));
        }
    }

    for (; i < n; ++i) {
        int64_t p = 0;
        for (unsigned c = 0; c < order; ++c) {
            p += q[c] * samples[i - 1 - c];
        }
        out[i - order] = samples[i] - (p >> shift);
    }
}

void foldAndSumResidualsNeon(
    const int64_t* __restrict res,
    size_t count,
    uint64_t* __restrict folded,
    uint64_t& outSum,
    uint64_t& outOr) noexcept
{
    uint64x2_t vSum0 = vdupq_n_u64(0);
    uint64x2_t vSum1 = vdupq_n_u64(0);
    uint64x2_t vOr0 = vdupq_n_u64(0);
    uint64x2_t vOr1 = vdupq_n_u64(0);

    size_t i = 0;
    for (; i + 3 < count; i += 4) {
        const int64x2_t v0 = vld1q_s64(res + i);
        const int64x2_t v1 = vld1q_s64(res + i + 2);
        const uint64x2_t s0 = vreinterpretq_u64_s64(vshrq_n_s64(v0, 63));
        const uint64x2_t s1 = vreinterpretq_u64_s64(vshrq_n_s64(v1, 63));
        const uint64x2_t f0 = veorq_u64(vshlq_n_u64(vreinterpretq_u64_s64(v0), 1), s0);
        const uint64x2_t f1 = veorq_u64(vshlq_n_u64(vreinterpretq_u64_s64(v1), 1), s1);
        vst1q_u64(folded + i, f0);
        vst1q_u64(folded + i + 2, f1);
        vSum0 = vaddq_u64(vSum0, f0);
        vSum1 = vaddq_u64(vSum1, f1);
        vOr0 = vorrq_u64(vOr0, f0);
        vOr1 = vorrq_u64(vOr1, f1);
    }
    for (; i + 1 < count; i += 2) {
        const int64x2_t v0 = vld1q_s64(res + i);
        const uint64x2_t s0 = vreinterpretq_u64_s64(vshrq_n_s64(v0, 63));
        const uint64x2_t f0 = veorq_u64(vshlq_n_u64(vreinterpretq_u64_s64(v0), 1), s0);
        vst1q_u64(folded + i, f0);
        vSum0 = vaddq_u64(vSum0, f0);
        vOr0 = vorrq_u64(vOr0, f0);
    }

    uint64_t sum = vaddvq_u64(vaddq_u64(vSum0, vSum1));
    uint64_t orv = hor128_u64(vorrq_u64(vOr0, vOr1));
    for (; i < count; ++i) {
        const int64_t v = res[i];
        const uint64_t f = (static_cast<uint64_t>(v) << 1)
            ^ static_cast<uint64_t>(v >> 63);
        folded[i] = f;
        sum += f;
        orv |= f;
    }
    outSum = sum;
    outOr = orv;
}

void evalRiceSums3Neon(
    const uint64_t* __restrict folded,
    size_t count,
    unsigned s0,
    uint64_t& outQ0,
    uint64_t& outQ1,
    uint64_t& outQ2) noexcept
{
    const int64x2_t sh = vdupq_n_s64(-static_cast<int64_t>(s0));
    uint64x2_t vq0a = vdupq_n_u64(0), vq0b = vdupq_n_u64(0);
    uint64x2_t vq1a = vdupq_n_u64(0), vq1b = vdupq_n_u64(0);
    uint64x2_t vq2a = vdupq_n_u64(0), vq2b = vdupq_n_u64(0);

    size_t i = 0;
    for (; i + 3 < count; i += 4) {
        const uint64x2_t f0 = vld1q_u64(folded + i);
        const uint64x2_t f1 = vld1q_u64(folded + i + 2);
        const uint64x2_t a0 = vshlq_u64(f0, sh);
        const uint64x2_t b0 = vshlq_u64(f1, sh);
        const uint64x2_t a1 = vshrq_n_u64(a0, 1);
        const uint64x2_t b1 = vshrq_n_u64(b0, 1);
        const uint64x2_t a2 = vshrq_n_u64(a1, 1);
        const uint64x2_t b2 = vshrq_n_u64(b1, 1);
        vq0a = vaddq_u64(vq0a, a0);
        vq0b = vaddq_u64(vq0b, b0);
        vq1a = vaddq_u64(vq1a, a1);
        vq1b = vaddq_u64(vq1b, b1);
        vq2a = vaddq_u64(vq2a, a2);
        vq2b = vaddq_u64(vq2b, b2);
    }

    uint64_t q0 = vaddvq_u64(vaddq_u64(vq0a, vq0b));
    uint64_t q1 = vaddvq_u64(vaddq_u64(vq1a, vq1b));
    uint64_t q2 = vaddvq_u64(vaddq_u64(vq2a, vq2b));
    const unsigned s1 = s0 + 1;
    const unsigned s2 = s0 + 2;
    for (; i < count; ++i) {
        const uint64_t f = folded[i];
        q0 += f >> s0;
        q1 += f >> s1;
        q2 += f >> s2;
    }
    outQ0 = q0;
    outQ1 = q1;
    outQ2 = q2;
}

void packInt32ToLe16Neon(
    const int32_t* __restrict samples,
    size_t count,
    uint8_t* __restrict dst) noexcept
{
    size_t i = 0;
    for (; i + 15 < count; i += 16) {
        const int32x4_t a = vld1q_s32(samples + i + 0);
        const int32x4_t b = vld1q_s32(samples + i + 4);
        const int32x4_t c = vld1q_s32(samples + i + 8);
        const int32x4_t d = vld1q_s32(samples + i + 12);
        const int16x8_t ab = vcombine_s16(vqmovn_s32(a), vqmovn_s32(b));
        const int16x8_t cd = vcombine_s16(vqmovn_s32(c), vqmovn_s32(d));
        std::memcpy(dst + i * 2, &ab, sizeof(ab));
        std::memcpy(dst + (i + 8) * 2, &cd, sizeof(cd));
    }
    for (; i + 7 < count; i += 8) {
        const int32x4_t a = vld1q_s32(samples + i + 0);
        const int32x4_t b = vld1q_s32(samples + i + 4);
        const int16x8_t ab = vcombine_s16(vqmovn_s32(a), vqmovn_s32(b));
        std::memcpy(dst + i * 2, &ab, sizeof(ab));
    }
    for (; i < count; ++i) {
        const uint32_t v = static_cast<uint32_t>(samples[i]);
        dst[i * 2 + 0] = static_cast<uint8_t>(v);
        dst[i * 2 + 1] = static_cast<uint8_t>(v >> 8);
    }
}

void computeLpcResiduals32Neon(
    const int32_t* __restrict samples32,
    size_t n,
    const int64_t* __restrict q,
    unsigned order,
    int shift,
    int32_t* __restrict out32) noexcept
{
    int32x4_t qVec[32];
    for (unsigned c = 0; c < order; ++c) {
        qVec[c] = vdupq_n_s32(static_cast<int32_t>(q[c]));
    }
    const int32x4_t vShift32 = vdupq_n_s32(-shift);

    size_t i = order;
    for (; i + 15 < n; i += 16) {
        int32x4_t a0 = vdupq_n_s32(0), a1 = vdupq_n_s32(0);
        int32x4_t b0 = vdupq_n_s32(0), b1 = vdupq_n_s32(0);
        int32x4_t c0 = vdupq_n_s32(0), c1 = vdupq_n_s32(0);
        int32x4_t d0 = vdupq_n_s32(0), d1 = vdupq_n_s32(0);

        unsigned c = 0;
        for (; c + 1 < order; c += 2) {
            const int32_t* p0 = samples32 + i - 1 - c;
            const int32_t* p1 = p0 - 1;
            const int32x4_t q0v = qVec[c];
            const int32x4_t q1v = qVec[c + 1];

            a0 = vmlaq_s32(a0, q0v, vld1q_s32(p0 + 0));
            b0 = vmlaq_s32(b0, q0v, vld1q_s32(p0 + 4));
            c0 = vmlaq_s32(c0, q0v, vld1q_s32(p0 + 8));
            d0 = vmlaq_s32(d0, q0v, vld1q_s32(p0 + 12));

            a1 = vmlaq_s32(a1, q1v, vld1q_s32(p1 + 0));
            b1 = vmlaq_s32(b1, q1v, vld1q_s32(p1 + 4));
            c1 = vmlaq_s32(c1, q1v, vld1q_s32(p1 + 8));
            d1 = vmlaq_s32(d1, q1v, vld1q_s32(p1 + 12));
        }
        if (c < order) {
            const int32_t* p0 = samples32 + i - 1 - c;
            const int32x4_t q0v = qVec[c];
            a0 = vmlaq_s32(a0, q0v, vld1q_s32(p0 + 0));
            b0 = vmlaq_s32(b0, q0v, vld1q_s32(p0 + 4));
            c0 = vmlaq_s32(c0, q0v, vld1q_s32(p0 + 8));
            d0 = vmlaq_s32(d0, q0v, vld1q_s32(p0 + 12));
        }

        const int32x4_t predA = vshlq_s32(vaddq_s32(a0, a1), vShift32);
        const int32x4_t predB = vshlq_s32(vaddq_s32(b0, b1), vShift32);
        const int32x4_t predC = vshlq_s32(vaddq_s32(c0, c1), vShift32);
        const int32x4_t predD = vshlq_s32(vaddq_s32(d0, d1), vShift32);

        int32_t* dst = out32 + i - order;
        vst1q_s32(dst + 0,  vsubq_s32(vld1q_s32(samples32 + i + 0),  predA));
        vst1q_s32(dst + 4,  vsubq_s32(vld1q_s32(samples32 + i + 4),  predB));
        vst1q_s32(dst + 8,  vsubq_s32(vld1q_s32(samples32 + i + 8),  predC));
        vst1q_s32(dst + 12, vsubq_s32(vld1q_s32(samples32 + i + 12), predD));
    }

    for (; i + 3 < n; i += 4) {
        int32x4_t acc0 = vdupq_n_s32(0);
        int32x4_t acc1 = vdupq_n_s32(0);
        unsigned c = 0;
        for (; c + 1 < order; c += 2) {
            acc0 = vmlaq_s32(acc0, qVec[c],     vld1q_s32(samples32 + i - 1 - c));
            acc1 = vmlaq_s32(acc1, qVec[c + 1], vld1q_s32(samples32 + i - 2 - c));
        }
        if (c < order) {
            acc0 = vmlaq_s32(acc0, qVec[c], vld1q_s32(samples32 + i - 1 - c));
        }
        const int32x4_t pred = vshlq_s32(vaddq_s32(acc0, acc1), vShift32);
        vst1q_s32(out32 + i - order, vsubq_s32(vld1q_s32(samples32 + i), pred));
    }

    for (; i < n; ++i) {
        int32_t p = 0;
        for (unsigned c = 0; c < order; ++c) {
            p += static_cast<int32_t>(q[c]) * samples32[i - 1 - c];
        }
        out32[i - order] = samples32[i] - (p >> shift);
    }
}

void foldAndSumResiduals32Neon(
    const int32_t* __restrict res32,
    size_t count,
    uint32_t* __restrict folded32,
    uint64_t& outSum,
    uint64_t& outOr) noexcept
{
    uint64x2_t vSum0 = vdupq_n_u64(0);
    uint64x2_t vSum1 = vdupq_n_u64(0);
    uint32x4_t vOr0 = vdupq_n_u32(0);
    uint32x4_t vOr1 = vdupq_n_u32(0);

    size_t i = 0;
    for (; i + 7 < count; i += 8) {
        const int32x4_t v0 = vld1q_s32(res32 + i + 0);
        const int32x4_t v1 = vld1q_s32(res32 + i + 4);
        const uint32x4_t s0 = vreinterpretq_u32_s32(vshrq_n_s32(v0, 31));
        const uint32x4_t s1 = vreinterpretq_u32_s32(vshrq_n_s32(v1, 31));
        const uint32x4_t f0 = veorq_u32(vshlq_n_u32(vreinterpretq_u32_s32(v0), 1), s0);
        const uint32x4_t f1 = veorq_u32(vshlq_n_u32(vreinterpretq_u32_s32(v1), 1), s1);
        vst1q_u32(folded32 + i + 0, f0);
        vst1q_u32(folded32 + i + 4, f1);
        vSum0 = vpadalq_u32(vSum0, f0);
        vSum1 = vpadalq_u32(vSum1, f1);
        vOr0 = vorrq_u32(vOr0, f0);
        vOr1 = vorrq_u32(vOr1, f1);
    }
    for (; i + 3 < count; i += 4) {
        const int32x4_t v0 = vld1q_s32(res32 + i);
        const uint32x4_t s0 = vreinterpretq_u32_s32(vshrq_n_s32(v0, 31));
        const uint32x4_t f0 = veorq_u32(vshlq_n_u32(vreinterpretq_u32_s32(v0), 1), s0);
        vst1q_u32(folded32 + i, f0);
        vSum0 = vpadalq_u32(vSum0, f0);
        vOr0 = vorrq_u32(vOr0, f0);
    }

    uint64_t sum = vaddvq_u64(vaddq_u64(vSum0, vSum1));
    const uint32x4_t orAllVec = vorrq_u32(vOr0, vOr1);
    uint64_t orv = hor128_u64(vreinterpretq_u64_u32(orAllVec));
    orv = (orv & 0xFFFFFFFFULL) | (orv >> 32);

    for (; i < count; ++i) {
        const int32_t v = res32[i];
        const uint32_t f = (static_cast<uint32_t>(v) << 1)
            ^ static_cast<uint32_t>(v >> 31);
        folded32[i] = f;
        sum += f;
        orv |= f;
    }
    outSum = sum;
    outOr = orv;
}

void evalRiceSums3_32Neon(
    const uint32_t* __restrict folded32,
    size_t count,
    unsigned s0,
    uint64_t& outQ0,
    uint64_t& outQ1,
    uint64_t& outQ2) noexcept
{
    const int32x4_t sh = vdupq_n_s32(-static_cast<int32_t>(s0));
    uint64x2_t vq0a = vdupq_n_u64(0), vq0b = vdupq_n_u64(0);
    uint64x2_t vq1a = vdupq_n_u64(0), vq1b = vdupq_n_u64(0);
    uint64x2_t vq2a = vdupq_n_u64(0), vq2b = vdupq_n_u64(0);

    size_t i = 0;
    for (; i + 7 < count; i += 8) {
        const uint32x4_t f0 = vld1q_u32(folded32 + i + 0);
        const uint32x4_t f1 = vld1q_u32(folded32 + i + 4);
        const uint32x4_t a0 = vshlq_u32(f0, sh);
        const uint32x4_t b0 = vshlq_u32(f1, sh);
        const uint32x4_t a1 = vshrq_n_u32(a0, 1);
        const uint32x4_t b1 = vshrq_n_u32(b0, 1);
        const uint32x4_t a2 = vshrq_n_u32(a1, 1);
        const uint32x4_t b2 = vshrq_n_u32(b1, 1);
        vq0a = vpadalq_u32(vq0a, a0);
        vq0b = vpadalq_u32(vq0b, b0);
        vq1a = vpadalq_u32(vq1a, a1);
        vq1b = vpadalq_u32(vq1b, b1);
        vq2a = vpadalq_u32(vq2a, a2);
        vq2b = vpadalq_u32(vq2b, b2);
    }
    for (; i + 3 < count; i += 4) {
        const uint32x4_t f0 = vld1q_u32(folded32 + i);
        const uint32x4_t a0 = vshlq_u32(f0, sh);
        const uint32x4_t a1 = vshrq_n_u32(a0, 1);
        const uint32x4_t a2 = vshrq_n_u32(a1, 1);
        vq0a = vpadalq_u32(vq0a, a0);
        vq1a = vpadalq_u32(vq1a, a1);
        vq2a = vpadalq_u32(vq2a, a2);
    }

    uint64_t q0 = vaddvq_u64(vaddq_u64(vq0a, vq0b));
    uint64_t q1 = vaddvq_u64(vaddq_u64(vq1a, vq1b));
    uint64_t q2 = vaddvq_u64(vaddq_u64(vq2a, vq2b));
    const unsigned s1 = s0 + 1;
    const unsigned s2 = s0 + 2;
    for (; i < count; ++i) {
        const uint32_t f = folded32[i];
        q0 += f >> s0;
        q1 += f >> s1;
        q2 += f >> s2;
    }
    outQ0 = q0;
    outQ1 = q1;
    outQ2 = q2;
}

void estimateFixedOrders32Neon(
    const int64_t* __restrict samples,
    size_t n,
    bool& outIsConst,
    uint64_t& outOrAll,
    uint64_t outRawSumAbs[5]) noexcept
{
    for (int k = 0; k < 5; ++k) outRawSumAbs[k] = 0;
    if (n == 0) {
        outIsConst = true;
        outOrAll = 0;
        return;
    }

    const int32_t first = static_cast<int32_t>(samples[0]);
    bool isConst = true;
    uint32_t orAll32 = 0;
    uint64_t raw0 = 0, raw1 = 0, raw2 = 0, raw3 = 0, raw4 = 0;

    if (n < 8) {
        int32_t p0 = 0, p1 = 0, p2 = 0, p3 = 0;
        for (size_t i = 0; i < n; ++i) {
            const int32_t d0 = static_cast<int32_t>(samples[i]);
            if (d0 != first) isConst = false;
            orAll32 |= static_cast<uint32_t>(d0);
            raw0 += static_cast<uint32_t>(d0 < 0 ? -d0 : d0);
            if (i >= 1) {
                const int32_t d1 = d0 - p0;
                raw1 += static_cast<uint32_t>(d1 < 0 ? -d1 : d1);
                if (i >= 2) {
                    const int32_t d2 = d1 - p1;
                    raw2 += static_cast<uint32_t>(d2 < 0 ? -d2 : d2);
                    if (i >= 3) {
                        const int32_t d3 = d2 - p2;
                        raw3 += static_cast<uint32_t>(d3 < 0 ? -d3 : d3);
                        if (i >= 4) {
                            const int32_t d4 = d3 - p3;
                            raw4 += static_cast<uint32_t>(d4 < 0 ? -d4 : d4);
                        }
                        p3 = d3;
                    }
                    p2 = d2;
                }
                p1 = d1;
            }
            p0 = d0;
        }
        outIsConst = isConst;
        outOrAll = orAll32;
        outRawSumAbs[0] = raw0;
        outRawSumAbs[1] = raw1;
        outRawSumAbs[2] = raw2;
        outRawSumAbs[3] = raw3;
        outRawSumAbs[4] = raw4;
        return;
    }

    int32_t initX[4]{}, initD1[4]{}, initD2[4]{}, initD3[4]{};
    {
        int32_t p0 = 0, p1 = 0, p2 = 0;
        for (size_t i = 0; i < 4; ++i) {
            const int32_t d0 = static_cast<int32_t>(samples[i]);
            if (d0 != first) isConst = false;
            orAll32 |= static_cast<uint32_t>(d0);
            initX[i] = d0;
            raw0 += static_cast<uint32_t>(d0 < 0 ? -d0 : d0);
            if (i >= 1) {
                const int32_t d1 = d0 - p0;
                initD1[i] = d1;
                raw1 += static_cast<uint32_t>(d1 < 0 ? -d1 : d1);
                if (i >= 2) {
                    const int32_t d2 = d1 - p1;
                    initD2[i] = d2;
                    raw2 += static_cast<uint32_t>(d2 < 0 ? -d2 : d2);
                    if (i >= 3) {
                        const int32_t d3 = d2 - p2;
                        initD3[i] = d3;
                        raw3 += static_cast<uint32_t>(d3 < 0 ? -d3 : d3);
                    }
                    p2 = d2;
                }
                p1 = d1;
            }
            p0 = d0;
        }
    }

    int32x4_t px  = vld1q_s32(initX);
    int32x4_t pd1 = vld1q_s32(initD1);
    int32x4_t pd2 = vld1q_s32(initD2);
    int32x4_t pd3 = vld1q_s32(initD3);

    uint64x2_t sum0 = vdupq_n_u64(0), sum1 = vdupq_n_u64(0), sum2 = vdupq_n_u64(0);
    uint64x2_t sum3 = vdupq_n_u64(0), sum4 = vdupq_n_u64(0);
    const int32x4_t vFirst = vdupq_n_s32(first);
    uint32x4_t vAllEq = vdupq_n_u32(0xFFFFFFFFu);
    uint32x4_t vOr = vdupq_n_u32(orAll32);

    size_t i = 4;
    for (; i + 3 < n; i += 4) {
        const int32x4_t lo = vreinterpretq_s32_s64(vld1q_s64(samples + i));
        const int32x4_t hi = vreinterpretq_s32_s64(vld1q_s64(samples + i + 2));
        const int32x4_t x = vuzp1q_s32(lo, hi);

        vOr = vorrq_u32(vOr, vreinterpretq_u32_s32(x));
        vAllEq = vandq_u32(vAllEq, vceqq_s32(x, vFirst));

        const int32x4_t x_m1  = vextq_s32(px,  x,  3);
        const int32x4_t d1    = vsubq_s32(x, x_m1);
        const int32x4_t d1_m1 = vextq_s32(pd1, d1, 3);
        const int32x4_t d2    = vsubq_s32(d1, d1_m1);
        const int32x4_t d2_m1 = vextq_s32(pd2, d2, 3);
        const int32x4_t d3    = vsubq_s32(d2, d2_m1);
        const int32x4_t d3_m1 = vextq_s32(pd3, d3, 3);
        const int32x4_t d4    = vsubq_s32(d3, d3_m1);

        sum0 = vpadalq_u32(sum0, vreinterpretq_u32_s32(vabsq_s32(x)));
        sum1 = vpadalq_u32(sum1, vreinterpretq_u32_s32(vabsq_s32(d1)));
        sum2 = vpadalq_u32(sum2, vreinterpretq_u32_s32(vabsq_s32(d2)));
        sum3 = vpadalq_u32(sum3, vreinterpretq_u32_s32(vabsq_s32(d3)));
        sum4 = vpadalq_u32(sum4, vreinterpretq_u32_s32(vabsq_s32(d4)));

        px = x; pd1 = d1; pd2 = d2; pd3 = d3;
    }

    raw0 += vaddvq_u64(sum0);
    raw1 += vaddvq_u64(sum1);
    raw2 += vaddvq_u64(sum2);
    raw3 += vaddvq_u64(sum3);
    raw4 += vaddvq_u64(sum4);

    if (vminvq_u32(vAllEq) == 0) isConst = false;
    uint64_t orVec64 = hor128_u64(vreinterpretq_u64_u32(vOr));
    orAll32 |= static_cast<uint32_t>(orVec64) | static_cast<uint32_t>(orVec64 >> 32);

    int32_t p0 = vgetq_lane_s32(px,  3);
    int32_t p1 = vgetq_lane_s32(pd1, 3);
    int32_t p2 = vgetq_lane_s32(pd2, 3);
    int32_t p3 = vgetq_lane_s32(pd3, 3);
    for (; i < n; ++i) {
        const int32_t d0 = static_cast<int32_t>(samples[i]);
        if (d0 != first) isConst = false;
        orAll32 |= static_cast<uint32_t>(d0);
        const int32_t d1 = d0 - p0;
        const int32_t d2 = d1 - p1;
        const int32_t d3 = d2 - p2;
        const int32_t d4 = d3 - p3;
        raw0 += static_cast<uint32_t>(d0 < 0 ? -d0 : d0);
        raw1 += static_cast<uint32_t>(d1 < 0 ? -d1 : d1);
        raw2 += static_cast<uint32_t>(d2 < 0 ? -d2 : d2);
        raw3 += static_cast<uint32_t>(d3 < 0 ? -d3 : d3);
        raw4 += static_cast<uint32_t>(d4 < 0 ? -d4 : d4);
        p3 = d3; p2 = d2; p1 = d1; p0 = d0;
    }

    outIsConst = isConst;
    outOrAll = orAll32;
    outRawSumAbs[0] = raw0;
    outRawSumAbs[1] = raw1;
    outRawSumAbs[2] = raw2;
    outRawSumAbs[3] = raw3;
    outRawSumAbs[4] = raw4;
}

void narrowInt64ToInt32Neon(
    const int64_t* __restrict src,
    size_t count,
    int32_t* __restrict dst) noexcept
{
    size_t i = 0;
    for (; i + 7 < count; i += 8) {
        const int32x4_t a0 = vreinterpretq_s32_s64(vld1q_s64(src + i + 0));
        const int32x4_t a1 = vreinterpretq_s32_s64(vld1q_s64(src + i + 2));
        const int32x4_t b0 = vreinterpretq_s32_s64(vld1q_s64(src + i + 4));
        const int32x4_t b1 = vreinterpretq_s32_s64(vld1q_s64(src + i + 6));
        vst1q_s32(dst + i + 0, vuzp1q_s32(a0, a1));
        vst1q_s32(dst + i + 4, vuzp1q_s32(b0, b1));
    }
    for (; i + 3 < count; i += 4) {
        const int32x4_t a0 = vreinterpretq_s32_s64(vld1q_s64(src + i + 0));
        const int32x4_t a1 = vreinterpretq_s32_s64(vld1q_s64(src + i + 2));
        vst1q_s32(dst + i, vuzp1q_s32(a0, a1));
    }
    for (; i < count; ++i) {
        dst[i] = static_cast<int32_t>(src[i]);
    }
}

bool stereoUndecorrelateNeon(
    const int64_t* __restrict c0,
    const int64_t* __restrict c1,
    size_t nBlock,
    uint64_t channelAssignment,
    int32_t minVal,
    int32_t maxVal,
    int32_t* __restrict dst) noexcept
{
    int32x4_t vMin = vdupq_n_s32(maxVal);
    int32x4_t vMax = vdupq_n_s32(minVal);
    const int32x4_t ones = vdupq_n_s32(1);

    size_t i = 0;
    if (channelAssignment == 8) {
        for (; i + 3 < nBlock; i += 4) {
            const int32x4_t s0 = vuzp1q_s32(vreinterpretq_s32_s64(vld1q_s64(c0 + i)),
                                            vreinterpretq_s32_s64(vld1q_s64(c0 + i + 2)));
            const int32x4_t side = vuzp1q_s32(vreinterpretq_s32_s64(vld1q_s64(c1 + i)),
                                              vreinterpretq_s32_s64(vld1q_s64(c1 + i + 2)));
            const int32x4_t s1 = vsubq_s32(s0, side);
            vMin = vminq_s32(vMin, vminq_s32(s0, s1));
            vMax = vmaxq_s32(vMax, vmaxq_s32(s0, s1));
            int32x4x2_t pair;
            pair.val[0] = s0;
            pair.val[1] = s1;
            vst2q_s32(dst + i * 2, pair);
        }
    } else if (channelAssignment == 9) {
        for (; i + 3 < nBlock; i += 4) {
            const int32x4_t side = vuzp1q_s32(vreinterpretq_s32_s64(vld1q_s64(c0 + i)),
                                              vreinterpretq_s32_s64(vld1q_s64(c0 + i + 2)));
            const int32x4_t s1 = vuzp1q_s32(vreinterpretq_s32_s64(vld1q_s64(c1 + i)),
                                            vreinterpretq_s32_s64(vld1q_s64(c1 + i + 2)));
            const int32x4_t s0 = vaddq_s32(side, s1);
            vMin = vminq_s32(vMin, vminq_s32(s0, s1));
            vMax = vmaxq_s32(vMax, vmaxq_s32(s0, s1));
            int32x4x2_t pair;
            pair.val[0] = s0;
            pair.val[1] = s1;
            vst2q_s32(dst + i * 2, pair);
        }
    } else if (channelAssignment == 10) {
        for (; i + 3 < nBlock; i += 4) {
            const int32x4_t mid = vuzp1q_s32(vreinterpretq_s32_s64(vld1q_s64(c0 + i)),
                                             vreinterpretq_s32_s64(vld1q_s64(c0 + i + 2)));
            const int32x4_t side = vuzp1q_s32(vreinterpretq_s32_s64(vld1q_s64(c1 + i)),
                                              vreinterpretq_s32_s64(vld1q_s64(c1 + i + 2)));
            const int32x4_t halfSide = vshrq_n_s32(side, 1);
            const int32x4_t odd = vandq_s32(side, ones);
            const int32x4_t s0 = vaddq_s32(vaddq_s32(mid, halfSide), odd);
            const int32x4_t s1 = vsubq_s32(mid, halfSide);
            vMin = vminq_s32(vMin, vminq_s32(s0, s1));
            vMax = vmaxq_s32(vMax, vmaxq_s32(s0, s1));
            int32x4x2_t pair;
            pair.val[0] = s0;
            pair.val[1] = s1;
            vst2q_s32(dst + i * 2, pair);
        }
    } else {
        for (; i + 3 < nBlock; i += 4) {
            const int32x4_t s0 = vuzp1q_s32(vreinterpretq_s32_s64(vld1q_s64(c0 + i)),
                                            vreinterpretq_s32_s64(vld1q_s64(c0 + i + 2)));
            const int32x4_t s1 = vuzp1q_s32(vreinterpretq_s32_s64(vld1q_s64(c1 + i)),
                                            vreinterpretq_s32_s64(vld1q_s64(c1 + i + 2)));
            vMin = vminq_s32(vMin, vminq_s32(s0, s1));
            vMax = vmaxq_s32(vMax, vmaxq_s32(s0, s1));
            int32x4x2_t pair;
            pair.val[0] = s0;
            pair.val[1] = s1;
            vst2q_s32(dst + i * 2, pair);
        }
    }

    if (vminvq_s32(vMin) < minVal || vmaxvq_s32(vMax) > maxVal) {
        return false;
    }

    for (; i < nBlock; ++i) {
        int32_t s0, s1;
        if (channelAssignment == 8) {
            s0 = static_cast<int32_t>(c0[i]);
            s1 = s0 - static_cast<int32_t>(c1[i]);
        } else if (channelAssignment == 9) {
            s1 = static_cast<int32_t>(c1[i]);
            s0 = static_cast<int32_t>(c0[i]) + s1;
        } else if (channelAssignment == 10) {
            const int32_t mid = static_cast<int32_t>(c0[i]);
            const int32_t side = static_cast<int32_t>(c1[i]);
            const int32_t halfSide = side >> 1;
            s0 = mid + halfSide + (side & 1);
            s1 = mid - halfSide;
        } else {
            s0 = static_cast<int32_t>(c0[i]);
            s1 = static_cast<int32_t>(c1[i]);
        }
        if (s0 < minVal || s0 > maxVal || s1 < minVal || s1 > maxVal) {
            return false;
        }
        dst[i * 2] = s0;
        dst[i * 2 + 1] = s1;
    }
    return true;
}

void scaleInt32ToFloatNeon(
    const int32_t* __restrict src,
    size_t count,
    float invScale,
    float* __restrict dst) noexcept
{
    const float32x4_t vInv = vdupq_n_f32(invScale);
    size_t i = 0;
    for (; i + 15 < count; i += 16) {
        const float32x4_t f0 = vmulq_f32(vcvtq_f32_s32(vld1q_s32(src + i + 0)),  vInv);
        const float32x4_t f1 = vmulq_f32(vcvtq_f32_s32(vld1q_s32(src + i + 4)),  vInv);
        const float32x4_t f2 = vmulq_f32(vcvtq_f32_s32(vld1q_s32(src + i + 8)),  vInv);
        const float32x4_t f3 = vmulq_f32(vcvtq_f32_s32(vld1q_s32(src + i + 12)), vInv);
        vst1q_f32(dst + i + 0,  f0);
        vst1q_f32(dst + i + 4,  f1);
        vst1q_f32(dst + i + 8,  f2);
        vst1q_f32(dst + i + 12, f3);
    }
    for (; i + 3 < count; i += 4) {
        vst1q_f32(dst + i, vmulq_f32(vcvtq_f32_s32(vld1q_s32(src + i)), vInv));
    }
    for (; i < count; ++i) {
        dst[i] = static_cast<float>(src[i]) * invScale;
    }
}

bool scaleFloatToInt32Neon(
    const float* __restrict src,
    size_t count,
    float scale,
    int32_t minVal,
    int32_t maxVal,
    int32_t* __restrict dst) noexcept
{
    const float32x4_t vScale = vdupq_n_f32(scale);
    const float32x4_t vMinF = vdupq_n_f32(static_cast<float>(minVal));
    const float32x4_t vMaxF = vdupq_n_f32(static_cast<float>(maxVal));
    const uint32x4_t vExpMask = vdupq_n_u32(0x7F800000u);

    size_t i = 0;
    for (; i + 3 < count; i += 4) {
        const float32x4_t x = vld1q_f32(src + i);
        const uint32x4_t nanInf = vceqq_u32(vandq_u32(vreinterpretq_u32_f32(x), vExpMask), vExpMask);
        if (vmaxvq_u32(nanInf) != 0) return false;
        const float32x4_t r = vrndaq_f32(vmulq_f32(x, vScale));
        const float32x4_t c = vminq_f32(vmaxq_f32(r, vMinF), vMaxF);
        vst1q_s32(dst + i, vcvtq_s32_f32(c));
    }
    for (; i < count; ++i) {
        const float x = src[i];
        if (!((x == x) && (x - x == 0.0f))) return false;
        double scaled = static_cast<double>(x) * static_cast<double>(scale);
        const int32_t q = static_cast<int32_t>(scaled >= 0.0 ? scaled + 0.5 : scaled - 0.5);
        if (scaled < static_cast<double>(minVal)) dst[i] = minVal;
        else if (scaled > static_cast<double>(maxVal)) dst[i] = maxVal;
        else dst[i] = q;
    }
    return true;
}

} // namespace audio_io::flac::simd
