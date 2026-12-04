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

void autocorrelationAvx2Fma(
    const int64_t* __restrict samples,
    size_t n,
    unsigned maxOrder,
    const double* __restrict window,
    double* __restrict windowed,
    double* __restrict ac) noexcept
{
    size_t i = 0;
    if (window != nullptr) {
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
        // 8-wide exact int32_t AVX2 path (guaranteed no 32-bit overflow).
        // Shift count is 0..15.
        for (; i + 7 < n; i += 8) {
            __m256i acc = _mm256_setzero_si256();
            for (unsigned c = 0; c < order; ++c) {
                const __m256i qc = _mm256_set1_epi32(static_cast<int32_t>(q[c]));
                const __m256i sv = _mm256_loadu_si256(
                    reinterpret_cast<const __m256i*>(samples32 + i - 1 - c));
                acc = _mm256_add_epi32(acc, _mm256_mullo_epi32(qc, sv));
            }
            const __m256i pred = _mm256_srai_epi32(acc, shift);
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
        // 4-wide exact int64_t AVX2 path using _mm256_mul_epi32 (32x32->64).
        // Handles 20-bit, 24-bit, and up to 31-bit samples with zero overflow.
        for (; i + 3 < n; i += 4) {
            __m256i acc = _mm256_setzero_si256();
            for (unsigned c = 0; c < order; ++c) {
                const __m256i qc = _mm256_set1_epi64x(q[c]);
                const __m128i sv32 = _mm_loadu_si128(
                    reinterpret_cast<const __m128i*>(samples32 + i - 1 - c));
                const __m256i sv64 = _mm256_cvtepi32_epi64(sv32);
                acc = _mm256_add_epi64(acc, _mm256_mul_epi32(qc, sv64));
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

} // namespace audio_io::flac::simd
