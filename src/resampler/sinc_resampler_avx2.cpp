#include <cstddef>
#include <cstdint>
#include <cstring>
#include <immintrin.h>

namespace audio_io {
namespace resampler {

#if defined(__FMA__) || (defined(_MSC_VER) && defined(__AVX2__))
#define AUDIO_IO_FMADD_PS(a, b, c) _mm256_fmadd_ps((a), (b), (c))
#else
#define AUDIO_IO_FMADD_PS(a, b, c) _mm256_add_ps((c), _mm256_mul_ps((a), (b)))
#endif

static inline float hsum256_ps(__m256 v) noexcept {
    __m128 lo = _mm256_castps256_ps128(v);
    __m128 hi = _mm256_extractf128_ps(v, 1);
    __m128 sum = _mm_add_ps(lo, hi);
    __m128 shuf = _mm_movehl_ps(sum, sum);
    sum = _mm_add_ps(sum, shuf);
    shuf = _mm_shuffle_ps(sum, sum, 1);
    sum = _mm_add_ss(sum, shuf);
    return _mm_cvtss_f32(sum);
}

void resampler_process_mono_avx2(
    const float* __restrict padded_input,
    const float* __restrict poly_table,
    size_t out_frames,
    int L,
    int M,
    uint64_t start_out_frame,
    uint64_t physical_origin,
    float* __restrict output) noexcept
{
    if (out_frames == 0) return;

    const uint64_t uL = static_cast<uint64_t>(L);
    const uint64_t uM = static_cast<uint64_t>(M);
    const uint64_t q0 = start_out_frame / uL;
    const uint64_t r0 = start_out_frame % uL;
    const uint64_t rM = r0 * uM;
    uint64_t center = q0 * uM + rM / uL;
    int phase = static_cast<int>(rM % uL);

    const uint64_t step_int = uM / uL;
    const int step_rem = static_cast<int>(uM % uL);

    size_t n_in = static_cast<size_t>(center - physical_origin);

    for (size_t i = 0; i < out_frames; ++i) {
        const float* __restrict in = padded_input + n_in;
        const float* __restrict f = poly_table + static_cast<size_t>(phase) * 64;

        __m256 s0 = _mm256_mul_ps(_mm256_loadu_ps(in +  0), _mm256_load_ps(f +  0));
        __m256 s1 = _mm256_mul_ps(_mm256_loadu_ps(in +  8), _mm256_load_ps(f +  8));
        __m256 s2 = _mm256_mul_ps(_mm256_loadu_ps(in + 16), _mm256_load_ps(f + 16));
        __m256 s3 = _mm256_mul_ps(_mm256_loadu_ps(in + 24), _mm256_load_ps(f + 24));

        s0 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in + 32), _mm256_load_ps(f + 32), s0);
        s1 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in + 40), _mm256_load_ps(f + 40), s1);
        s2 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in + 48), _mm256_load_ps(f + 48), s2);
        s3 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in + 56), _mm256_load_ps(f + 56), s3);

        const __m256 sum = _mm256_add_ps(_mm256_add_ps(s0, s1), _mm256_add_ps(s2, s3));
        output[i] = hsum256_ps(sum);

        n_in += static_cast<size_t>(step_int);
        phase += step_rem;
        if (phase >= L) {
            phase -= L;
            ++n_in;
        }
    }
}

void resampler_process_stereo_avx2(
    const float* __restrict padded_interleaved,
    const float* __restrict poly_table_stereo,
    size_t out_frames,
    int L,
    int M,
    uint64_t start_out_frame,
    uint64_t physical_origin,
    float* __restrict output) noexcept
{
    if (out_frames == 0) return;

    const uint64_t uL = static_cast<uint64_t>(L);
    const uint64_t uM = static_cast<uint64_t>(M);
    const uint64_t q0 = start_out_frame / uL;
    const uint64_t r0 = start_out_frame % uL;
    const uint64_t rM = r0 * uM;
    uint64_t center = q0 * uM + rM / uL;
    int phase = static_cast<int>(rM % uL);

    const uint64_t step_int = uM / uL;
    const int step_rem = static_cast<int>(uM % uL);

    size_t n_in = static_cast<size_t>(center - physical_origin);

    for (size_t i = 0; i < out_frames; ++i) {
        const float* __restrict in = padded_interleaved + n_in * 2;
        const float* __restrict fs = poly_table_stereo + static_cast<size_t>(phase) * 128;

        __m256 s0 = _mm256_mul_ps(_mm256_loadu_ps(in +   0), _mm256_load_ps(fs +   0));
        __m256 s1 = _mm256_mul_ps(_mm256_loadu_ps(in +   8), _mm256_load_ps(fs +   8));
        __m256 s2 = _mm256_mul_ps(_mm256_loadu_ps(in +  16), _mm256_load_ps(fs +  16));
        __m256 s3 = _mm256_mul_ps(_mm256_loadu_ps(in +  24), _mm256_load_ps(fs +  24));

        s0 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in +  32), _mm256_load_ps(fs +  32), s0);
        s1 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in +  40), _mm256_load_ps(fs +  40), s1);
        s2 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in +  48), _mm256_load_ps(fs +  48), s2);
        s3 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in +  56), _mm256_load_ps(fs +  56), s3);

        s0 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in +  64), _mm256_load_ps(fs +  64), s0);
        s1 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in +  72), _mm256_load_ps(fs +  72), s1);
        s2 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in +  80), _mm256_load_ps(fs +  80), s2);
        s3 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in +  88), _mm256_load_ps(fs +  88), s3);

        s0 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in +  96), _mm256_load_ps(fs +  96), s0);
        s1 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in + 104), _mm256_load_ps(fs + 104), s1);
        s2 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in + 112), _mm256_load_ps(fs + 112), s2);
        s3 = AUDIO_IO_FMADD_PS(_mm256_loadu_ps(in + 120), _mm256_load_ps(fs + 120), s3);

        const __m256 sum = _mm256_add_ps(_mm256_add_ps(s0, s1), _mm256_add_ps(s2, s3));
        const __m128 lo = _mm256_castps256_ps128(sum);
        const __m128 hi = _mm256_extractf128_ps(sum, 1);
        __m128 pair = _mm_add_ps(lo, hi);           // [L0+L2, R0+R2, L1+L3, R1+R3]
        pair = _mm_add_ps(pair, _mm_movehl_ps(pair, pair)); // [L_tot, R_tot, ...]
        _mm_storel_pi(reinterpret_cast<__m64*>(output + i * 2), pair);

        n_in += static_cast<size_t>(step_int);
        phase += step_rem;
        if (phase >= L) {
            phase -= L;
            ++n_in;
        }
    }
}

} // namespace resampler
} // namespace audio_io
