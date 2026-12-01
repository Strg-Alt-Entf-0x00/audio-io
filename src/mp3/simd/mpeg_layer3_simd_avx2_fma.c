#include <immintrin.h>

#include "mpeg_layer3_simd_scalar.h"
#include "mpeg_layer3_simd_avx2_fma.h"

void mpeg_layer3_avx2_analysis_filterbank(
    const float *restrict in,
    float       *restrict out)
{
    const float *filter = mpeg_layer3_tables_get_analysis_filter();
    const float (*matrix)[64] =
        mpeg_layer3_tables_get_analysis_cosine_matrix();
    float polyphase[64];

    for (int phase = 0; phase < 64; phase += 8) {
        __m256 sum = _mm256_setzero_ps();
        for (int section = 0; section < 8; ++section) {
            const int offset = phase + section * 64;
            const __m256 samples = _mm256_loadu_ps(in + offset);
            const __m256 coefficients = _mm256_loadu_ps(filter + offset);
            sum = _mm256_fmadd_ps(samples, coefficients, sum);
        }
        _mm256_storeu_ps(polyphase + phase, sum);
    }

    for (int band = 0; band < 32; ++band) {
        __m256d low_sum = _mm256_setzero_pd();
        __m256d high_sum = _mm256_setzero_pd();
        for (int phase = 0; phase < 64; phase += 8) {
            const __m256 samples = _mm256_loadu_ps(polyphase + phase);
            const __m256 coefficients = _mm256_loadu_ps(matrix[band] + phase);
            const __m128 samples_low = _mm256_castps256_ps128(samples);
            const __m128 coefficients_low =
                _mm256_castps256_ps128(coefficients);
            const __m128 samples_high = _mm256_extractf128_ps(samples, 1);
            const __m128 coefficients_high =
                _mm256_extractf128_ps(coefficients, 1);
            low_sum = _mm256_fmadd_pd(
                _mm256_cvtps_pd(samples_low),
                _mm256_cvtps_pd(coefficients_low), low_sum);
            high_sum = _mm256_fmadd_pd(
                _mm256_cvtps_pd(samples_high),
                _mm256_cvtps_pd(coefficients_high), high_sum);
        }
        double lanes[4];
        _mm256_storeu_pd(lanes, low_sum);
        double sum = lanes[0] + lanes[1] + lanes[2] + lanes[3];
        _mm256_storeu_pd(lanes, high_sum);
        sum += lanes[0] + lanes[1] + lanes[2] + lanes[3];
        out[band] = (float)sum;
    }
}

void mpeg_layer3_avx2_synthesis_head(
    const float *restrict in,
    float       *restrict out)
{
    const float (*matrix)[32] =
        mpeg_layer3_tables_get_synthesis_cosine_matrix();
    for (int sample = 0; sample < 64; ++sample) {
        __m256d low_sum = _mm256_setzero_pd();
        __m256d high_sum = _mm256_setzero_pd();
        for (int band = 0; band < 32; band += 8) {
            const __m256 samples = _mm256_loadu_ps(in + band);
            const __m256 coefficients =
                _mm256_loadu_ps(matrix[sample] + band);
            const __m128 samples_low = _mm256_castps256_ps128(samples);
            const __m128 coefficients_low =
                _mm256_castps256_ps128(coefficients);
            const __m128 samples_high = _mm256_extractf128_ps(samples, 1);
            const __m128 coefficients_high =
                _mm256_extractf128_ps(coefficients, 1);
            low_sum = _mm256_fmadd_pd(
                _mm256_cvtps_pd(samples_low),
                _mm256_cvtps_pd(coefficients_low), low_sum);
            high_sum = _mm256_fmadd_pd(
                _mm256_cvtps_pd(samples_high),
                _mm256_cvtps_pd(coefficients_high), high_sum);
        }
        double lanes[4];
        _mm256_storeu_pd(lanes, low_sum);
        double sum = lanes[0] + lanes[1] + lanes[2] + lanes[3];
        _mm256_storeu_pd(lanes, high_sum);
        sum += lanes[0] + lanes[1] + lanes[2] + lanes[3];
        out[sample] = (float)sum;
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
