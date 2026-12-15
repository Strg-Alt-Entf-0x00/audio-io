// vorbis_mdct_avx2.cpp - Isolated AVX2+FMA radix-2 FFT kernel for Vorbis MDCT/IMDCT
// Compiled in an isolated translation unit with -mavx2 -mfma (GCC/Clang) or /arch:AVX2 (MSVC).

#include "vorbis/vorbis_mdct_simd.h"

#include <immintrin.h>

namespace audio_io::vorbis::detail::simd {

void fftRadix2Avx2Fma(
    float* re,
    float* im,
    size_t n4,
    const float* stageCos,
    const float* stageSin) noexcept
{
    if (n4 < 2) return;

    // Stage 1: half = 1 (twiddle = 1 + 0j, multiply-free)
    for (size_t base = 0; base < n4; base += 2) {
        const float ur = re[base];
        const float ui = im[base];
        const float vr = re[base + 1];
        const float vi = im[base + 1];
        re[base]     = ur + vr;
        im[base]     = ui + vi;
        re[base + 1] = ur - vr;
        im[base + 1] = ui - vi;
    }

    if (n4 < 4) return;

    // Stage 2: half = 2 (j=0: w=1, j=1: w=-j, multiply-free)
    for (size_t base = 0; base < n4; base += 4) {
        const float ur0 = re[base + 0];
        const float ui0 = im[base + 0];
        const float vr0 = re[base + 2];
        const float vi0 = im[base + 2];
        re[base + 0] = ur0 + vr0;
        im[base + 0] = ui0 + vi0;
        re[base + 2] = ur0 - vr0;
        im[base + 2] = ui0 - vi0;

        const float ur1 = re[base + 1];
        const float ui1 = im[base + 1];
        const float vr1 = re[base + 3];
        const float vi1 = im[base + 3];
        re[base + 1] = ur1 + vi1;
        im[base + 1] = ui1 - vr1;
        re[base + 3] = ur1 - vi1;
        im[base + 3] = ui1 + vr1;
    }

    if (n4 < 8) return;

    // Stage 3: half = 4 (4-wide SSE+FMA, constant twiddle load outside loop)
    {
        const __m128 vc = _mm_loadu_ps(stageCos + 3);
        const __m128 vs = _mm_loadu_ps(stageSin + 3);
        for (size_t base = 0; base < n4; base += 8) {
            float* urPtr = re + base;
            float* uiPtr = im + base;
            float* vrPtr = urPtr + 4;
            float* viPtr = uiPtr + 4;

            const __m128 ur = _mm_loadu_ps(urPtr);
            const __m128 ui = _mm_loadu_ps(uiPtr);
            const __m128 vr = _mm_loadu_ps(vrPtr);
            const __m128 vi = _mm_loadu_ps(viPtr);

            const __m128 tr = _mm_fmadd_ps(vr, vc, _mm_mul_ps(vi, vs));
            const __m128 ti = _mm_fmsub_ps(vi, vc, _mm_mul_ps(vr, vs));

            _mm_storeu_ps(urPtr, _mm_add_ps(ur, tr));
            _mm_storeu_ps(uiPtr, _mm_add_ps(ui, ti));
            _mm_storeu_ps(vrPtr, _mm_sub_ps(ur, tr));
            _mm_storeu_ps(viPtr, _mm_sub_ps(ui, ti));
        }
    }

    // Stages 4+: half >= 8 (8-wide AVX2+FMA, exact power-of-two width with zero tail)
    for (size_t len = 16; len <= n4; len <<= 1) {
        const size_t half = len >> 1;
        const float* twCos = stageCos + (half - 1);
        const float* twSin = stageSin + (half - 1);

        for (size_t base = 0; base < n4; base += len) {
            float* urBase = re + base;
            float* uiBase = im + base;
            float* vrBase = urBase + half;
            float* viBase = uiBase + half;

            for (size_t j = 0; j < half; j += 8) {
                const __m256 vc = _mm256_loadu_ps(twCos + j);
                const __m256 vs = _mm256_loadu_ps(twSin + j);

                const __m256 ur = _mm256_loadu_ps(urBase + j);
                const __m256 ui = _mm256_loadu_ps(uiBase + j);
                const __m256 vr = _mm256_loadu_ps(vrBase + j);
                const __m256 vi = _mm256_loadu_ps(viBase + j);

                const __m256 tr = _mm256_fmadd_ps(vr, vc, _mm256_mul_ps(vi, vs));
                const __m256 ti = _mm256_fmsub_ps(vi, vc, _mm256_mul_ps(vr, vs));

                _mm256_storeu_ps(urBase + j, _mm256_add_ps(ur, tr));
                _mm256_storeu_ps(uiBase + j, _mm256_add_ps(ui, ti));
                _mm256_storeu_ps(vrBase + j, _mm256_sub_ps(ur, tr));
                _mm256_storeu_ps(viBase + j, _mm256_sub_ps(ui, ti));
            }
        }
    }
}

} // namespace audio_io::vorbis::detail::simd
