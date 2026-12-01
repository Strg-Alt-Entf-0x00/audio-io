// ============================================================
// Datei:    mpeg_layer3_simd_avx2_fma.h
// Zweck:    Deklarationen fuer den isoliert kompilierten AVX2+FMA-Pfad.
// ============================================================

#ifndef MPEG_LAYER3_SIMD_AVX2_FMA_H
#define MPEG_LAYER3_SIMD_AVX2_FMA_H

#include <stddef.h>

#if defined(AUDIO_IO_HAS_AVX2_FMA)
#  define MPEG_LAYER3_HAS_AVX2_FMA 1
void mpeg_layer3_avx2_analysis_filterbank(
    const float *restrict in,
    float       *restrict out);
void mpeg_layer3_avx2_synthesis_head(
    const float *restrict in,
    float       *restrict out);
float mpeg_layer3_avx2_quantization_error(
    const float *restrict values,
    const float *restrict values_pow_3_4,
    const float *restrict pow_4_3_table,
    size_t count,
    int max_quantized_value,
    float quantizer_scale,
    float reconstruction_factor);
#else
#  define MPEG_LAYER3_HAS_AVX2_FMA 0
static inline void mpeg_layer3_avx2_analysis_filterbank(
    const float *restrict in,
    float       *restrict out)
{
    mpeg_layer3_sse2_analysis_filterbank(in, out);
}
static inline void mpeg_layer3_avx2_synthesis_head(
    const float *restrict in,
    float       *restrict out)
{
    mpeg_layer3_sse2_synthesis_head(in, out);
}
static inline float mpeg_layer3_avx2_quantization_error(
    const float *restrict values,
    const float *restrict values_pow_3_4,
    const float *restrict pow_4_3_table,
    size_t count,
    int max_quantized_value,
    float quantizer_scale,
    float reconstruction_factor)
{
    return mpeg_layer3_scalar_quantization_error(
        values, values_pow_3_4, pow_4_3_table, count,
        max_quantized_value, quantizer_scale, reconstruction_factor);
}
#endif

#endif /* MPEG_LAYER3_SIMD_AVX2_FMA_H */
