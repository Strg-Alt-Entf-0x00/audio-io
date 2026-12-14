// ============================================================
// Datei:    mpeg_layer3_simd_neon.h
// Zweck:    Deklarationen fuer den ARM64-NEON-Pfad.
// ============================================================

#ifndef MPEG_LAYER3_SIMD_NEON_H
#define MPEG_LAYER3_SIMD_NEON_H

#include <stddef.h>
#include <stdint.h>

#if defined(_MSC_VER) && !defined(__clang__) && \
    (!defined(__STDC_VERSION__) || __STDC_VERSION__ < 199901L)
#  define MPEG_LAYER3_RESTRICT __restrict
#else
#  define MPEG_LAYER3_RESTRICT restrict
#endif

#if defined(AUDIO_IO_HAS_NEON) && (defined(__aarch64__) || defined(_M_ARM64))
#  define MPEG_LAYER3_HAS_NEON 1
void mpeg_layer3_neon_analysis_filterbank(
    const float *MPEG_LAYER3_RESTRICT in,
    float       *MPEG_LAYER3_RESTRICT out);
void mpeg_layer3_neon_analysis_filter_18(
    const float *MPEG_LAYER3_RESTRICT pcm_buf,
    int                                pcm_read_pos,
    int                                pcm_count,
    float       *MPEG_LAYER3_RESTRICT history,
    int         *MPEG_LAYER3_RESTRICT history_offset,
    float       *MPEG_LAYER3_RESTRICT out_subband);
void mpeg_layer3_neon_synthesis_head(
    const float *MPEG_LAYER3_RESTRICT in,
    float       *MPEG_LAYER3_RESTRICT out);
void mpeg_layer3_neon_synthesis_window(
    const float *MPEG_LAYER3_RESTRICT ring,
    const float *MPEG_LAYER3_RESTRICT filter,
    float       *MPEG_LAYER3_RESTRICT pcm_out,
    int                                channel_stride);
void mpeg_layer3_neon_synthesis_filter_18(
    const float  time_samples[32][18],
    int          active_sb,
    float       *MPEG_LAYER3_RESTRICT synth_buf,
    int         *MPEG_LAYER3_RESTRICT synth_pos,
    const float *MPEG_LAYER3_RESTRICT filter,
    float       *MPEG_LAYER3_RESTRICT pcm_out,
    int                                channel_stride);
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
    float       *MPEG_LAYER3_RESTRICT pcm_out);
void mpeg_layer3_neon_imdct36(
    const float *MPEG_LAYER3_RESTRICT in,
    float       *MPEG_LAYER3_RESTRICT out);
void mpeg_layer3_neon_pow34(
    const float *MPEG_LAYER3_RESTRICT in,
    float       *MPEG_LAYER3_RESTRICT out,
    size_t                             n);
float mpeg_layer3_neon_quantization_error(
    const float *MPEG_LAYER3_RESTRICT values,
    const float *MPEG_LAYER3_RESTRICT values_pow_3_4,
    const float *MPEG_LAYER3_RESTRICT pow_4_3_table,
    size_t                             count,
    int                                max_quantized_value,
    float                              quantizer_scale,
    float                              reconstruction_factor);
void mpeg_layer3_neon_mdct36_forward_32(
    const float  subband[18][32],
    float        overlap[32][18],
    const float *MPEG_LAYER3_RESTRICT window,
    float       *MPEG_LAYER3_RESTRICT out_mdct);
void mpeg_layer3_neon_quantize_flat_abs(
    const float *MPEG_LAYER3_RESTRICT xr34,
    int                                active_n,
    float                              istep,
    int         *MPEG_LAYER3_RESTRICT out_ix_abs);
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
    int            *MPEG_LAYER3_RESTRICT out_ix_abs);
float mpeg_layer3_neon_band_sq_err(
    const float *MPEG_LAYER3_RESTRICT abs_xr,
    const int   *MPEG_LAYER3_RESTRICT ix_abs,
    const float *MPEG_LAYER3_RESTRICT pow43_table,
    int                                count,
    float                              step);
#else
#  define MPEG_LAYER3_HAS_NEON 0
#endif

#endif /* MPEG_LAYER3_SIMD_NEON_H */
