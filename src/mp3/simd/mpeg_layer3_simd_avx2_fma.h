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
void mpeg_layer3_avx2_synthesis_window(
    const float *restrict ring,
    const float *restrict filter,
    float       *restrict pcm_out,
    int                   channel_stride);
void mpeg_layer3_avx2_synthesis_filter_18(
    const float  time_samples[32][18],
    int          active_sb,
    float       *restrict synth_buf,
    int         *restrict synth_pos,
    const float *restrict filter,
    float       *restrict pcm_out,
    int                   channel_stride);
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
    float       *restrict pcm_out);
void mpeg_layer3_avx2_imdct36(
    const float *restrict in,
    float       *restrict out);
void mpeg_layer3_avx2_pow34(
    const float *restrict in,
    float       *restrict out,
    size_t                n);
float mpeg_layer3_avx2_quantization_error(
    const float *restrict values,
    const float *restrict values_pow_3_4,
    const float *restrict pow_4_3_table,
    size_t count,
    int max_quantized_value,
    float quantizer_scale,
    float reconstruction_factor);
void mpeg_layer3_avx2_mdct36_forward_32(
    const float  subband[18][32],
    float        overlap[32][18],
    const float *restrict window,
    float       *restrict out_mdct);
void mpeg_layer3_avx2_quantize_flat_abs(
    const float *restrict xr34,
    int                   active_n,
    float                 istep,
    int         *restrict out_ix_abs);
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
    int            *restrict out_ix_abs);
float mpeg_layer3_avx2_band_sq_err(
    const float *restrict abs_xr,
    const int   *restrict ix_abs,
    const float *restrict pow43_table,
    int                   count,
    float                 step);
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
static inline void mpeg_layer3_avx2_synthesis_window(
    const float *restrict ring,
    const float *restrict filter,
    float       *restrict pcm_out,
    int                   channel_stride)
{
    mpeg_layer3_sse2_synthesis_window(ring, filter, pcm_out, channel_stride);
}
static inline void mpeg_layer3_avx2_imdct36(
    const float *restrict in,
    float       *restrict out)
{
    mpeg_layer3_scalar_imdct36(in, out);
}
static inline void mpeg_layer3_avx2_pow34(
    const float *restrict in,
    float       *restrict out,
    size_t                n)
{
    mpeg_layer3_sse2_pow34(in, out, n);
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
