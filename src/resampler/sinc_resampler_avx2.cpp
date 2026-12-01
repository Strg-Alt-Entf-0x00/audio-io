#include <immintrin.h>

namespace audio_io {
namespace resampler {

float resampler_dot_product_avx2(const float* input, const float* filter) {
    __m256 sum = _mm256_setzero_ps();
    for (int tap = 0; tap < 64; tap += 8) {
        const __m256 samples = _mm256_loadu_ps(input + tap);
        const __m256 coefficients = _mm256_loadu_ps(filter + tap);
        sum = _mm256_add_ps(sum, _mm256_mul_ps(samples, coefficients));
    }

    __m128 low = _mm256_castps256_ps128(sum);
    const __m128 high = _mm256_extractf128_ps(sum, 1);
    low = _mm_add_ps(low, high);
    low = _mm_hadd_ps(low, low);
    low = _mm_hadd_ps(low, low);
    return _mm_cvtss_f32(low);
}

}
}
