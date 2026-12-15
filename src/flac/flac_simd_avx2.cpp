#include "flac/flac_simd_avx2.h"

#include <immintrin.h>
#include <cstddef>
#include <cstdint>

namespace audio_io::flac::simd {

static inline double hsum256_pd(__m256d v) noexcept {
    const __m128d lo = _mm256_castpd256_pd128(v);
    const __m128d hi = _mm256_extractf128_pd(v, 1);
    const __m128d sum = _mm_add_pd(lo, hi);
    const __m128d hi64 = _mm_unpackhi_pd(sum, sum);
    return _mm_cvtsd_f64(_mm_add_sd(sum, hi64));
}

static inline uint64_t extract_low_u64(__m128i x) noexcept {
#if defined(__x86_64__) || defined(_M_X64)
    return static_cast<uint64_t>(_mm_cvtsi128_si64(x));
#else
    const uint32_t lo = static_cast<uint32_t>(_mm_cvtsi128_si32(x));
    const uint32_t hi = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_srli_si128(x, 4)));
    return static_cast<uint64_t>(lo) | (static_cast<uint64_t>(hi) << 32);
#endif
}

static inline uint64_t hsum256_u64(__m256i v) noexcept {
    const __m128i lo = _mm256_castsi256_si128(v);
    const __m128i hi = _mm256_extracti128_si256(v, 1);
    const __m128i sum = _mm_add_epi64(lo, hi);
    const __m128i hi64 = _mm_unpackhi_epi64(sum, sum);
    return extract_low_u64(_mm_add_epi64(sum, hi64));
}

static inline uint64_t hor256_u64(__m256i v) noexcept {
    const __m128i lo = _mm256_castsi256_si128(v);
    const __m128i hi = _mm256_extracti128_si256(v, 1);
    const __m128i o = _mm_or_si128(lo, hi);
    const __m128i hi64 = _mm_unpackhi_epi64(o, o);
    return extract_low_u64(_mm_or_si128(o, hi64));
}

void autocorrelationAvx2Fma(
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
                const __m128i s32 = _mm_loadu_si128(
                    reinterpret_cast<const __m128i*>(samples32 + i));
                const __m256d s = _mm256_cvtepi32_pd(s32);
                const __m256d win = _mm256_loadu_pd(window + i);
                _mm256_storeu_pd(windowed + i, _mm256_mul_pd(s, win));
            }
            for (; i < n; ++i) {
                windowed[i] = static_cast<double>(samples32[i]) * window[i];
            }
        } else {
            for (; i + 3 < n; i += 4) {
                const __m128i s32 = _mm_loadu_si128(
                    reinterpret_cast<const __m128i*>(samples32 + i));
                _mm256_storeu_pd(windowed + i, _mm256_cvtepi32_pd(s32));
            }
            for (; i < n; ++i) {
                windowed[i] = static_cast<double>(samples32[i]);
            }
        }
    } else if (window != nullptr) {
        for (; i + 3 < n; i += 4) {
            const __m256d s = _mm256_set_pd(
                static_cast<double>(samples[i + 3]),
                static_cast<double>(samples[i + 2]),
                static_cast<double>(samples[i + 1]),
                static_cast<double>(samples[i + 0]));
            const __m256d win = _mm256_loadu_pd(window + i);
            _mm256_storeu_pd(windowed + i, _mm256_mul_pd(s, win));
        }
        for (; i < n; ++i) {
            windowed[i] = static_cast<double>(samples[i]) * window[i];
        }
    } else {
        for (; i + 3 < n; i += 4) {
            const __m256d s = _mm256_set_pd(
                static_cast<double>(samples[i + 3]),
                static_cast<double>(samples[i + 2]),
                static_cast<double>(samples[i + 1]),
                static_cast<double>(samples[i + 0]));
            _mm256_storeu_pd(windowed + i, s);
        }
        for (; i < n; ++i) {
            windowed[i] = static_cast<double>(samples[i]);
        }
    }

    unsigned lag = 0;
    for (; lag + 7 <= maxOrder; lag += 8) {
        double s[8]{};
        const size_t start = static_cast<size_t>(lag) + 7;
        for (size_t k = 0; k < 7; ++k) {
            const size_t idx = static_cast<size_t>(lag) + k;
            if (idx >= n) break;
            const double x = windowed[idx];
            for (size_t l = 0; l <= k; ++l) {
                s[l] += x * windowed[k - l];
            }
        }

        __m256d acc0 = _mm256_setzero_pd();
        __m256d acc1 = _mm256_setzero_pd();
        __m256d acc2 = _mm256_setzero_pd();
        __m256d acc3 = _mm256_setzero_pd();
        __m256d acc4 = _mm256_setzero_pd();
        __m256d acc5 = _mm256_setzero_pd();
        __m256d acc6 = _mm256_setzero_pd();
        __m256d acc7 = _mm256_setzero_pd();

        size_t j = start;
        for (; j + 3 < n; j += 4) {
            const __m256d x = _mm256_loadu_pd(windowed + j);
            const double* base = windowed + j - lag;
            acc0 = _mm256_fmadd_pd(x, _mm256_loadu_pd(base),     acc0);
            acc1 = _mm256_fmadd_pd(x, _mm256_loadu_pd(base - 1), acc1);
            acc2 = _mm256_fmadd_pd(x, _mm256_loadu_pd(base - 2), acc2);
            acc3 = _mm256_fmadd_pd(x, _mm256_loadu_pd(base - 3), acc3);
            acc4 = _mm256_fmadd_pd(x, _mm256_loadu_pd(base - 4), acc4);
            acc5 = _mm256_fmadd_pd(x, _mm256_loadu_pd(base - 5), acc5);
            acc6 = _mm256_fmadd_pd(x, _mm256_loadu_pd(base - 6), acc6);
            acc7 = _mm256_fmadd_pd(x, _mm256_loadu_pd(base - 7), acc7);
        }
        s[0] += hsum256_pd(acc0);
        s[1] += hsum256_pd(acc1);
        s[2] += hsum256_pd(acc2);
        s[3] += hsum256_pd(acc3);
        s[4] += hsum256_pd(acc4);
        s[5] += hsum256_pd(acc5);
        s[6] += hsum256_pd(acc6);
        s[7] += hsum256_pd(acc7);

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
        for (unsigned l = 0; l < 8; ++l) {
            ac[lag + l] = s[l];
        }
    }

    for (; lag + 3 <= maxOrder; lag += 4) {
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
        const size_t start = static_cast<size_t>(lag) + 3;
        if (lag < n) {
            s0 += windowed[lag] * windowed[0];
        }
        if (static_cast<size_t>(lag) + 1 < n) {
            s0 += windowed[lag + 1] * windowed[1];
            s1 += windowed[lag + 1] * windowed[0];
        }
        if (static_cast<size_t>(lag) + 2 < n) {
            s0 += windowed[lag + 2] * windowed[2];
            s1 += windowed[lag + 2] * windowed[1];
            s2 += windowed[lag + 2] * windowed[0];
        }

        __m256d acc0 = _mm256_setzero_pd();
        __m256d acc1 = _mm256_setzero_pd();
        __m256d acc2 = _mm256_setzero_pd();
        __m256d acc3 = _mm256_setzero_pd();

        size_t j = start;
        for (; j + 3 < n; j += 4) {
            const __m256d x = _mm256_loadu_pd(windowed + j);
            acc0 = _mm256_fmadd_pd(x, _mm256_loadu_pd(windowed + j - lag),     acc0);
            acc1 = _mm256_fmadd_pd(x, _mm256_loadu_pd(windowed + j - lag - 1), acc1);
            acc2 = _mm256_fmadd_pd(x, _mm256_loadu_pd(windowed + j - lag - 2), acc2);
            acc3 = _mm256_fmadd_pd(x, _mm256_loadu_pd(windowed + j - lag - 3), acc3);
        }
        s0 += hsum256_pd(acc0);
        s1 += hsum256_pd(acc1);
        s2 += hsum256_pd(acc2);
        s3 += hsum256_pd(acc3);

        for (; j < n; ++j) {
            const double x = windowed[j];
            s0 += x * windowed[j - lag];
            s1 += x * windowed[j - lag - 1];
            s2 += x * windowed[j - lag - 2];
            s3 += x * windowed[j - lag - 3];
        }
        ac[lag + 0] = s0;
        ac[lag + 1] = s1;
        ac[lag + 2] = s2;
        ac[lag + 3] = s3;
    }

    for (; lag <= maxOrder; ++lag) {
        __m256d acc = _mm256_setzero_pd();
        size_t j = lag;
        for (; j + 3 < n; j += 4) {
            const __m256d x = _mm256_loadu_pd(windowed + j);
            acc = _mm256_fmadd_pd(x, _mm256_loadu_pd(windowed + j - lag), acc);
        }
        double s = hsum256_pd(acc);
        for (; j < n; ++j) {
            s += windowed[j] * windowed[j - lag];
        }
        ac[lag] = s;
    }
}

void computeLpcResidualsAvx2(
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

    if (use32BitSafe) {
        // Pre-broadcast coefficients once outside the sample loop.
        __m256i qVec[32];
        for (unsigned c = 0; c < order; ++c) {
            qVec[c] = _mm256_set1_epi32(static_cast<int32_t>(q[c]));
        }
        for (; i + 15 < n; i += 16) {
            __m256i a0 = _mm256_setzero_si256();
            __m256i a1 = _mm256_setzero_si256();
            __m256i b0 = _mm256_setzero_si256();
            __m256i b1 = _mm256_setzero_si256();
            unsigned c = 0;
            for (; c + 1 < order; c += 2) {
                const int32_t* p0 = samples32 + i - 1 - c;
                const int32_t* p1 = p0 - 1;
                a0 = _mm256_add_epi32(a0, _mm256_mullo_epi32(
                    qVec[c],     _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p0))));
                b0 = _mm256_add_epi32(b0, _mm256_mullo_epi32(
                    qVec[c],     _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p0 + 8))));
                a1 = _mm256_add_epi32(a1, _mm256_mullo_epi32(
                    qVec[c + 1], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p1))));
                b1 = _mm256_add_epi32(b1, _mm256_mullo_epi32(
                    qVec[c + 1], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p1 + 8))));
            }
            if (c < order) {
                const int32_t* p0 = samples32 + i - 1 - c;
                a0 = _mm256_add_epi32(a0, _mm256_mullo_epi32(
                    qVec[c], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p0))));
                b0 = _mm256_add_epi32(b0, _mm256_mullo_epi32(
                    qVec[c], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p0 + 8))));
            }
            const __m256i predA = _mm256_srai_epi32(_mm256_add_epi32(a0, a1), shift);
            const __m256i predB = _mm256_srai_epi32(_mm256_add_epi32(b0, b1), shift);
            const __m256i resA = _mm256_sub_epi32(
                _mm256_loadu_si256(reinterpret_cast<const __m256i*>(samples32 + i)), predA);
            const __m256i resB = _mm256_sub_epi32(
                _mm256_loadu_si256(reinterpret_cast<const __m256i*>(samples32 + i + 8)), predB);

            _mm256_storeu_si256(
                reinterpret_cast<__m256i*>(out + i - order),
                _mm256_cvtepi32_epi64(_mm256_castsi256_si128(resA)));
            _mm256_storeu_si256(
                reinterpret_cast<__m256i*>(out + i - order + 4),
                _mm256_cvtepi32_epi64(_mm256_extracti128_si256(resA, 1)));
            _mm256_storeu_si256(
                reinterpret_cast<__m256i*>(out + i - order + 8),
                _mm256_cvtepi32_epi64(_mm256_castsi256_si128(resB)));
            _mm256_storeu_si256(
                reinterpret_cast<__m256i*>(out + i - order + 12),
                _mm256_cvtepi32_epi64(_mm256_extracti128_si256(resB, 1)));
        }
        for (; i + 7 < n; i += 8) {
            __m256i acc0 = _mm256_setzero_si256();
            __m256i acc1 = _mm256_setzero_si256();
            unsigned c = 0;
            for (; c + 1 < order; c += 2) {
                const __m256i sv0 = _mm256_loadu_si256(
                    reinterpret_cast<const __m256i*>(samples32 + i - 1 - c));
                const __m256i sv1 = _mm256_loadu_si256(
                    reinterpret_cast<const __m256i*>(samples32 + i - 2 - c));
                acc0 = _mm256_add_epi32(acc0, _mm256_mullo_epi32(qVec[c], sv0));
                acc1 = _mm256_add_epi32(acc1, _mm256_mullo_epi32(qVec[c + 1], sv1));
            }
            if (c < order) {
                const __m256i sv0 = _mm256_loadu_si256(
                    reinterpret_cast<const __m256i*>(samples32 + i - 1 - c));
                acc0 = _mm256_add_epi32(acc0, _mm256_mullo_epi32(qVec[c], sv0));
            }
            const __m256i pred = _mm256_srai_epi32(_mm256_add_epi32(acc0, acc1), shift);
            const __m256i cur = _mm256_loadu_si256(
                reinterpret_cast<const __m256i*>(samples32 + i));
            const __m256i res = _mm256_sub_epi32(cur, pred);

            const __m128i lo = _mm256_castsi256_si128(res);
            const __m128i hi = _mm256_extracti128_si256(res, 1);
            _mm256_storeu_si256(
                reinterpret_cast<__m256i*>(out + i - order),
                _mm256_cvtepi32_epi64(lo));
            _mm256_storeu_si256(
                reinterpret_cast<__m256i*>(out + i - order + 4),
                _mm256_cvtepi32_epi64(hi));
        }
    } else {
        __m256i qVec[32];
        for (unsigned c = 0; c < order; ++c) {
            qVec[c] = _mm256_set1_epi64x(q[c]);
        }
        for (; i + 3 < n; i += 4) {
            __m256i acc = _mm256_setzero_si256();
            for (unsigned c = 0; c < order; ++c) {
                const __m128i sv32 = _mm_loadu_si128(
                    reinterpret_cast<const __m128i*>(samples32 + i - 1 - c));
                const __m256i sv64 = _mm256_cvtepi32_epi64(sv32);
                acc = _mm256_add_epi64(acc, _mm256_mul_epi32(qVec[c], sv64));
            }
            alignas(32) int64_t p[4];
            _mm256_store_si256(reinterpret_cast<__m256i*>(p), acc);
            out[i - order + 0] = samples[i + 0] - (p[0] >> shift);
            out[i - order + 1] = samples[i + 1] - (p[1] >> shift);
            out[i - order + 2] = samples[i + 2] - (p[2] >> shift);
            out[i - order + 3] = samples[i + 3] - (p[3] >> shift);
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

void foldAndSumResidualsAvx2(
    const int64_t* __restrict res,
    size_t count,
    uint64_t* __restrict folded,
    uint64_t& outSum,
    uint64_t& outOr) noexcept
{
    const __m256i zero = _mm256_setzero_si256();
    __m256i vSum0 = zero;
    __m256i vSum1 = zero;
    __m256i vOr0 = zero;
    __m256i vOr1 = zero;

    size_t i = 0;
    for (; i + 7 < count; i += 8) {
        const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(res + i));
        const __m256i v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(res + i + 4));
        const __m256i s0 = _mm256_cmpgt_epi64(zero, v0);
        const __m256i s1 = _mm256_cmpgt_epi64(zero, v1);
        const __m256i f0 = _mm256_xor_si256(_mm256_slli_epi64(v0, 1), s0);
        const __m256i f1 = _mm256_xor_si256(_mm256_slli_epi64(v1, 1), s1);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(folded + i), f0);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(folded + i + 4), f1);
        vSum0 = _mm256_add_epi64(vSum0, f0);
        vSum1 = _mm256_add_epi64(vSum1, f1);
        vOr0 = _mm256_or_si256(vOr0, f0);
        vOr1 = _mm256_or_si256(vOr1, f1);
    }
    for (; i + 3 < count; i += 4) {
        const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(res + i));
        const __m256i s0 = _mm256_cmpgt_epi64(zero, v0);
        const __m256i f0 = _mm256_xor_si256(_mm256_slli_epi64(v0, 1), s0);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(folded + i), f0);
        vSum0 = _mm256_add_epi64(vSum0, f0);
        vOr0 = _mm256_or_si256(vOr0, f0);
    }

    uint64_t sum = hsum256_u64(_mm256_add_epi64(vSum0, vSum1));
    uint64_t orv = hor256_u64(_mm256_or_si256(vOr0, vOr1));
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

void evalRiceSums3Avx2(
    const uint64_t* __restrict folded,
    size_t count,
    unsigned s0,
    uint64_t& outQ0,
    uint64_t& outQ1,
    uint64_t& outQ2) noexcept
{
    const __m128i sh = _mm_cvtsi32_si128(static_cast<int>(s0));
    __m256i vq0 = _mm256_setzero_si256();
    __m256i vq1 = _mm256_setzero_si256();
    __m256i vq2 = _mm256_setzero_si256();

    size_t i = 0;
    for (; i + 3 < count; i += 4) {
        const __m256i f = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(folded + i));
        const __m256i a0 = _mm256_srl_epi64(f, sh);
        const __m256i a1 = _mm256_srli_epi64(a0, 1);
        const __m256i a2 = _mm256_srli_epi64(a1, 1);
        vq0 = _mm256_add_epi64(vq0, a0);
        vq1 = _mm256_add_epi64(vq1, a1);
        vq2 = _mm256_add_epi64(vq2, a2);
    }

    uint64_t q0 = hsum256_u64(vq0);
    uint64_t q1 = hsum256_u64(vq1);
    uint64_t q2 = hsum256_u64(vq2);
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

void computeLpcResiduals32Avx2(
    const int32_t* __restrict samples32,
    size_t n,
    const int64_t* __restrict q,
    unsigned order,
    int shift,
    int32_t* __restrict out) noexcept
{
    __m256i qVec[32];
    for (unsigned c = 0; c < order; ++c) {
        qVec[c] = _mm256_set1_epi32(static_cast<int32_t>(q[c]));
    }
    size_t i = order;
    for (; i + 15 < n; i += 16) {
        __m256i a0 = _mm256_setzero_si256();
        __m256i a1 = _mm256_setzero_si256();
        __m256i b0 = _mm256_setzero_si256();
        __m256i b1 = _mm256_setzero_si256();
        unsigned c = 0;
        for (; c + 1 < order; c += 2) {
            const int32_t* p0 = samples32 + i - 1 - c;
            const int32_t* p1 = p0 - 1;
            a0 = _mm256_add_epi32(a0, _mm256_mullo_epi32(
                qVec[c],     _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p0))));
            b0 = _mm256_add_epi32(b0, _mm256_mullo_epi32(
                qVec[c],     _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p0 + 8))));
            a1 = _mm256_add_epi32(a1, _mm256_mullo_epi32(
                qVec[c + 1], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p1))));
            b1 = _mm256_add_epi32(b1, _mm256_mullo_epi32(
                qVec[c + 1], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p1 + 8))));
        }
        if (c < order) {
            const int32_t* p0 = samples32 + i - 1 - c;
            a0 = _mm256_add_epi32(a0, _mm256_mullo_epi32(
                qVec[c], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p0))));
            b0 = _mm256_add_epi32(b0, _mm256_mullo_epi32(
                qVec[c], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p0 + 8))));
        }
        const __m256i predA = _mm256_srai_epi32(_mm256_add_epi32(a0, a1), shift);
        const __m256i predB = _mm256_srai_epi32(_mm256_add_epi32(b0, b1), shift);
        const __m256i resA = _mm256_sub_epi32(
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(samples32 + i)), predA);
        const __m256i resB = _mm256_sub_epi32(
            _mm256_loadu_si256(reinterpret_cast<const __m256i*>(samples32 + i + 8)), predB);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i - order), resA);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i - order + 8), resB);
    }
    for (; i + 7 < n; i += 8) {
        __m256i acc0 = _mm256_setzero_si256();
        __m256i acc1 = _mm256_setzero_si256();
        unsigned c = 0;
        for (; c + 1 < order; c += 2) {
            acc0 = _mm256_add_epi32(acc0, _mm256_mullo_epi32(
                qVec[c], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(samples32 + i - 1 - c))));
            acc1 = _mm256_add_epi32(acc1, _mm256_mullo_epi32(
                qVec[c + 1], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(samples32 + i - 2 - c))));
        }
        if (c < order) {
            acc0 = _mm256_add_epi32(acc0, _mm256_mullo_epi32(
                qVec[c], _mm256_loadu_si256(reinterpret_cast<const __m256i*>(samples32 + i - 1 - c))));
        }
        const __m256i pred = _mm256_srai_epi32(_mm256_add_epi32(acc0, acc1), shift);
        const __m256i cur = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(samples32 + i));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + i - order), _mm256_sub_epi32(cur, pred));
    }
    for (; i < n; ++i) {
        int32_t p = 0;
        for (unsigned c = 0; c < order; ++c) {
            p += static_cast<int32_t>(q[c]) * samples32[i - 1 - c];
        }
        out[i - order] = samples32[i] - (p >> shift);
    }
}

void foldAndSumResiduals32Avx2(
    const int32_t* __restrict res,
    size_t count,
    uint32_t* __restrict folded,
    uint64_t& outSum,
    uint64_t& outOr) noexcept
{
    const __m256i zero = _mm256_setzero_si256();
    __m256i vSumLo = zero;
    __m256i vSumHi = zero;
    __m256i vOr0 = zero;
    __m256i vOr1 = zero;

    size_t i = 0;
    for (; i + 15 < count; i += 16) {
        const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(res + i));
        const __m256i v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(res + i + 8));
        const __m256i f0 = _mm256_xor_si256(_mm256_slli_epi32(v0, 1), _mm256_srai_epi32(v0, 31));
        const __m256i f1 = _mm256_xor_si256(_mm256_slli_epi32(v1, 1), _mm256_srai_epi32(v1, 31));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(folded + i), f0);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(folded + i + 8), f1);
        vOr0 = _mm256_or_si256(vOr0, f0);
        vOr1 = _mm256_or_si256(vOr1, f1);
        vSumLo = _mm256_add_epi64(vSumLo, _mm256_unpacklo_epi32(f0, zero));
        vSumHi = _mm256_add_epi64(vSumHi, _mm256_unpackhi_epi32(f0, zero));
        vSumLo = _mm256_add_epi64(vSumLo, _mm256_unpacklo_epi32(f1, zero));
        vSumHi = _mm256_add_epi64(vSumHi, _mm256_unpackhi_epi32(f1, zero));
    }
    for (; i + 7 < count; i += 8) {
        const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(res + i));
        const __m256i f0 = _mm256_xor_si256(_mm256_slli_epi32(v0, 1), _mm256_srai_epi32(v0, 31));
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(folded + i), f0);
        vOr0 = _mm256_or_si256(vOr0, f0);
        vSumLo = _mm256_add_epi64(vSumLo, _mm256_unpacklo_epi32(f0, zero));
        vSumHi = _mm256_add_epi64(vSumHi, _mm256_unpackhi_epi32(f0, zero));
    }

    uint64_t sum = hsum256_u64(_mm256_add_epi64(vSumLo, vSumHi));
    const __m256i orAllVec = _mm256_or_si256(vOr0, vOr1);
    const __m128i or128 = _mm_or_si128(
        _mm256_castsi256_si128(orAllVec), _mm256_extracti128_si256(orAllVec, 1));
    const __m128i or64 = _mm_or_si128(or128, _mm_unpackhi_epi64(or128, or128));
    const __m128i or32 = _mm_or_si128(or64, _mm_srli_epi64(or64, 32));
    uint64_t orv = static_cast<uint32_t>(_mm_cvtsi128_si32(or32));

    for (; i < count; ++i) {
        const int32_t v = res[i];
        const uint32_t f = (static_cast<uint32_t>(v) << 1)
            ^ static_cast<uint32_t>(v >> 31);
        folded[i] = f;
        sum += f;
        orv |= f;
    }
    outSum = sum;
    outOr = orv;
}

void evalRiceSums3_32Avx2(
    const uint32_t* __restrict folded,
    size_t count,
    unsigned s0,
    uint64_t& outQ0,
    uint64_t& outQ1,
    uint64_t& outQ2) noexcept
{
    const __m256i zero = _mm256_setzero_si256();
    const __m128i sh = _mm_cvtsi32_si128(static_cast<int>(s0));
    __m256i vq0 = zero;
    __m256i vq1 = zero;
    __m256i vq2 = zero;

    size_t i = 0;
    for (; i + 7 < count; i += 8) {
        const __m256i f = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(folded + i));
        const __m256i a0 = _mm256_srl_epi32(f, sh);
        const __m256i a1 = _mm256_srli_epi32(a0, 1);
        const __m256i a2 = _mm256_srli_epi32(a1, 1);
        vq0 = _mm256_add_epi64(vq0, _mm256_add_epi64(_mm256_unpacklo_epi32(a0, zero), _mm256_unpackhi_epi32(a0, zero)));
        vq1 = _mm256_add_epi64(vq1, _mm256_add_epi64(_mm256_unpacklo_epi32(a1, zero), _mm256_unpackhi_epi32(a1, zero)));
        vq2 = _mm256_add_epi64(vq2, _mm256_add_epi64(_mm256_unpacklo_epi32(a2, zero), _mm256_unpackhi_epi32(a2, zero)));
    }

    uint64_t q0 = hsum256_u64(vq0);
    uint64_t q1 = hsum256_u64(vq1);
    uint64_t q2 = hsum256_u64(vq2);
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

void packInt32ToLe16Avx2(
    const int32_t* __restrict samples,
    size_t count,
    uint8_t* __restrict dst) noexcept
{
    size_t i = 0;
    for (; i + 15 < count; i += 16) {
        const __m256i a = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(samples + i));
        const __m256i b = _mm256_loadu_si256(
            reinterpret_cast<const __m256i*>(samples + i + 8));
        const __m256i packed = _mm256_packs_epi32(a, b);
        const __m256i ordered = _mm256_permute4x64_epi64(packed, 0xD8);
        _mm256_storeu_si256(
            reinterpret_cast<__m256i*>(dst + i * 2), ordered);
    }
    for (; i < count; ++i) {
        const uint32_t v = static_cast<uint32_t>(samples[i]);
        dst[i * 2 + 0] = static_cast<uint8_t>(v);
        dst[i * 2 + 1] = static_cast<uint8_t>(v >> 8);
    }
}

} // namespace audio_io::flac::simd
