// ============================================================
// Datei:    mpeg_layer3_simd_dispatch.h
// Zweck:    Laufzeit-CPUID-Dispatch für SIMD-Kernel.
//           Wählt beim ersten Aufruf (encoder/decoder _create) zwischen
//           Scalar, SSE2 und AVX2+FMA per Funktionszeiger-Tabelle.
//           Kein Makro-Wirrwarr — ein struct, ein Init-Aufruf.
// Davor:    — (wird von encoder_create und decoder_create genutzt)
// Danach:   mpeg_layer3_encoder.h / mpeg_layer3_decoder.h
// ============================================================

#ifndef MPEG_LAYER3_SIMD_DISPATCH_H
#define MPEG_LAYER3_SIMD_DISPATCH_H

#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ */
/* SIMD level identifiers                                             */
/* ------------------------------------------------------------------ */

typedef enum {
    MPEG_LAYER3_SIMD_SCALAR  = 0,  /* always correct, no intrinsics   */
    MPEG_LAYER3_SIMD_SSE2    = 1,  /* baseline x86-64                 */
    MPEG_LAYER3_SIMD_AVX2_FMA= 2,  /* fast path (x86)                 */
    MPEG_LAYER3_SIMD_NEON    = 3,  /* ARM64 AdvSIMD + FMA             */
} mpeg_layer3_simd_level;

/* ------------------------------------------------------------------ */
/* Kernel function pointer typedefs                                   */
/* ------------------------------------------------------------------ */

/*
 * Analysis/synthesis filterbank kernel:
 *   in  — 512 history + 32 new samples (544 total)
 *   out — 32 subband values
 */
typedef void (*mpeg_layer3_filterbank_fn)(
    const float *restrict in,
    float       *restrict out);

typedef void (*mpeg_layer3_analysis_filter_18_fn)(
    const float *restrict pcm_buf,
    int                   pcm_read_pos,
    int                   pcm_count,
    float       *restrict history,
    int         *restrict history_offset,
    float       *restrict out_subband);

typedef void (*mpeg_layer3_synthesis_head_fn)(
    const float *restrict in,
    float       *restrict out);

typedef void (*mpeg_layer3_synthesis_window_fn)(
    const float *restrict ring,
    const float *restrict filter,
    float       *restrict pcm_out,
    int                   channel_stride);

typedef void (*mpeg_layer3_synthesis_filter_18_fn)(
    const float  time_samples[32][18],
    int          active_sb,
    float       *restrict synth_buf,
    int         *restrict synth_pos,
    const float *restrict filter,
    float       *restrict pcm_out,
    int                   channel_stride);

typedef void (*mpeg_layer3_synthesis_filter_18_stereo_fn)(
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

/*
 * 36-point IMDCT kernel (long block):
 *   in[18] → out[36]
 */
typedef void (*mpeg_layer3_imdct36_fn)(
    const float *restrict in,
    float       *restrict out);

/*
 * 12-point IMDCT kernel (short block):
 *   in[6] → out[12]
 */
typedef void (*mpeg_layer3_imdct12_fn)(
    const float *restrict in,
    float       *restrict out);

/*
 * |x|^(4/3) raised to the 3/4 power approximation used in requantization:
 *   out[n] = sign(in[n]) * |in[n]|^(3/4)
 *   (used in the quantization inner loop)
 */
typedef void (*mpeg_layer3_pow34_fn)(
    const float *restrict in,
    float       *restrict out,
    size_t                n);

typedef float (*mpeg_layer3_quantization_error_fn)(
    const float *restrict values,
    const float *restrict values_pow_3_4,
    const float *restrict pow_4_3_table,
    size_t                count,
    int                   max_quantized_value,
    float                 quantizer_scale,
    float                 reconstruction_factor);

typedef void (*mpeg_layer3_mdct36_forward_32_fn)(
    const float  subband[18][32],
    float        overlap[32][18],
    const float *restrict window,
    float       *restrict out_mdct);

typedef void (*mpeg_layer3_quantize_flat_abs_fn)(
    const float *restrict xr34,
    int                   active_n,
    float                 istep,
    int         *restrict out_ix_abs);

typedef int (*mpeg_layer3_quantize_sf_long_abs_fn)(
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

typedef float (*mpeg_layer3_band_sq_err_fn)(
    const float *restrict abs_xr,
    const int   *restrict ix_abs,
    const float *restrict pow43_table,
    int                   count,
    float                 step);

/* ------------------------------------------------------------------ */
/* Dispatch table                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    mpeg_layer3_simd_level level;
    mpeg_layer3_filterbank_fn analysis_filterbank;
    mpeg_layer3_analysis_filter_18_fn analysis_filter_18;
    mpeg_layer3_filterbank_fn synthesis_filterbank;
    mpeg_layer3_synthesis_head_fn synthesis_head;
    mpeg_layer3_synthesis_window_fn synthesis_window;
    mpeg_layer3_synthesis_filter_18_fn synthesis_filter_18;
    mpeg_layer3_synthesis_filter_18_stereo_fn synthesis_filter_18_stereo;
    mpeg_layer3_imdct36_fn    imdct36;
    mpeg_layer3_imdct12_fn    imdct12;
    mpeg_layer3_pow34_fn      pow34;
    mpeg_layer3_quantization_error_fn quantization_error;
    mpeg_layer3_mdct36_forward_32_fn  mdct36_forward_32;
    mpeg_layer3_quantize_flat_abs_fn  quantize_flat_abs;
    mpeg_layer3_quantize_sf_long_abs_fn quantize_sf_long_abs;
    mpeg_layer3_band_sq_err_fn        band_sq_err;
} mpeg_layer3_simd_table;

/* ------------------------------------------------------------------ */
/* CPUID helpers (x86 only)                                           */
/* ------------------------------------------------------------------ */

#if !defined(MPEG_LAYER3_TEST_FORCE_PORTABLE_DISPATCH) && \
    defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
#  include <intrin.h>
static inline void mpeg_layer3_cpuid(int leaf, int regs[4]) {
    __cpuid(regs, leaf);
}
static inline void mpeg_layer3_cpuidex(int leaf, int sub, int regs[4]) {
    __cpuidex(regs, leaf, sub);
}
#elif !defined(MPEG_LAYER3_TEST_FORCE_PORTABLE_DISPATCH) && \
      (defined(__GNUC__) || defined(__clang__)) && \
      (defined(__i386__) || defined(__x86_64__))
#  include <cpuid.h>
static inline void mpeg_layer3_cpuid(int leaf, int regs[4]) {
    __cpuid(leaf, regs[0], regs[1], regs[2], regs[3]);
}
static inline void mpeg_layer3_cpuidex(int leaf, int sub, int regs[4]) {
    __cpuid_count(leaf, sub, regs[0], regs[1], regs[2], regs[3]);
}
#else
/* Fallback: no CPUID → scalar only */
static inline void mpeg_layer3_cpuid(int leaf, int regs[4]) {
    (void)leaf; regs[0]=regs[1]=regs[2]=regs[3]=0;
}
static inline void mpeg_layer3_cpuidex(int leaf, int sub, int regs[4]) {
    (void)leaf; (void)sub; regs[0]=regs[1]=regs[2]=regs[3]=0;
}
#endif

#if defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
static inline uint64_t mpeg_layer3_read_xcr0(void) {
    return _xgetbv(0);
}
#elif (defined(__GNUC__) || defined(__clang__)) && \
      (defined(__i386__) || defined(__x86_64__))
static inline uint64_t mpeg_layer3_read_xcr0(void) {
    uint32_t eax, edx;
    __asm__ volatile ("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0));
    return ((uint64_t)edx << 32) | eax;
}
#else
static inline uint64_t mpeg_layer3_read_xcr0(void) {
    return 0;
}
#endif

/* Returns the highest supported SIMD level on the current CPU. */
static inline mpeg_layer3_simd_level mpeg_layer3_detect_simd(void) {
#if !defined(MPEG_LAYER3_TEST_FORCE_PORTABLE_DISPATCH) && \
    (defined(__aarch64__) || defined(_M_ARM64)) && defined(AUDIO_IO_HAS_NEON)
    return MPEG_LAYER3_SIMD_NEON;
#else
    int regs[4] = {0};

    mpeg_layer3_cpuid(0, regs);
    int max_basic_leaf = regs[0];
    if (max_basic_leaf < 1) return MPEG_LAYER3_SIMD_SCALAR;

    /* Check SSE2 (EDX bit 26 of CPUID leaf 1) — guaranteed on all x86-64 */
    mpeg_layer3_cpuid(1, regs);
    int has_sse2 = (regs[3] >> 26) & 1;
    if (!has_sse2) return MPEG_LAYER3_SIMD_SCALAR;

    int has_osxsave = (regs[2] >> 27) & 1;
    int has_avx = (regs[2] >> 28) & 1;
    int has_fma = (regs[2] >> 12) & 1;
    if (!has_osxsave || !has_avx || max_basic_leaf < 7)
        return MPEG_LAYER3_SIMD_SSE2;

    /* AVX state must be enabled by the OS before YMM instructions are safe. */
    if ((mpeg_layer3_read_xcr0() & 0x6) != 0x6)
        return MPEG_LAYER3_SIMD_SSE2;

    /* Check AVX2 (EBX bit 5 of CPUID leaf 7 sub-leaf 0). */
    mpeg_layer3_cpuidex(7, 0, regs);
    int has_avx2 = (regs[1] >> 5) & 1;
    if (has_avx2 && has_fma) return MPEG_LAYER3_SIMD_AVX2_FMA;
    return MPEG_LAYER3_SIMD_SSE2;
#endif
}

/*
 * Forward-declare kernel implementations (defined in simd/ headers).
 * Included here so mpeg_layer3_simd_table_init() can reference them.
 */
#include "../simd/mpeg_layer3_simd_scalar.h"
#include "../simd/mpeg_layer3_simd_sse2.h"
#include "../simd/mpeg_layer3_simd_avx2_fma.h"
#include "../simd/mpeg_layer3_simd_neon.h"

/* ------------------------------------------------------------------ */
/* Populate the dispatch table based on cpu caps or manual override.  */
/* simd_override: -1 = auto, 0 = scalar, 1 = SSE2, 2 = AVX2+FMA,      */
/*                3 = NEON                                            */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_simd_table_init(
    mpeg_layer3_simd_table *t, int simd_override)
{
    mpeg_layer3_simd_level level;
    if (simd_override < 0)
        level = mpeg_layer3_detect_simd();
    else
        level = (mpeg_layer3_simd_level)simd_override;

    if (level == MPEG_LAYER3_SIMD_NEON && !MPEG_LAYER3_HAS_NEON)
        level = MPEG_LAYER3_SIMD_SCALAR;
    if (level == MPEG_LAYER3_SIMD_AVX2_FMA &&
        !MPEG_LAYER3_HAS_AVX2_FMA)
        level = MPEG_LAYER3_SIMD_SSE2;
    if (level == MPEG_LAYER3_SIMD_SSE2 && !MPEG_LAYER3_HAS_SSE2)
        level = MPEG_LAYER3_SIMD_SCALAR;

    t->level = level;

    switch (level) {
        case MPEG_LAYER3_SIMD_NEON:
#if MPEG_LAYER3_HAS_NEON
            t->analysis_filterbank        = mpeg_layer3_neon_analysis_filterbank;
            t->analysis_filter_18         = mpeg_layer3_neon_analysis_filter_18;
            t->synthesis_filterbank       = mpeg_layer3_scalar_synthesis_filterbank;
            t->synthesis_head             = mpeg_layer3_neon_synthesis_head;
            t->synthesis_window           = mpeg_layer3_neon_synthesis_window;
            t->synthesis_filter_18        = mpeg_layer3_neon_synthesis_filter_18;
            t->synthesis_filter_18_stereo = mpeg_layer3_neon_synthesis_filter_18_stereo;
            t->imdct36                    = mpeg_layer3_neon_imdct36;
            t->imdct12                    = mpeg_layer3_scalar_imdct12;
            t->pow34                      = mpeg_layer3_neon_pow34;
            t->quantization_error         = mpeg_layer3_neon_quantization_error;
            t->mdct36_forward_32          = mpeg_layer3_neon_mdct36_forward_32;
            t->quantize_flat_abs          = mpeg_layer3_neon_quantize_flat_abs;
            t->quantize_sf_long_abs       = mpeg_layer3_neon_quantize_sf_long_abs;
            t->band_sq_err                = mpeg_layer3_neon_band_sq_err;
            break;
#endif
        case MPEG_LAYER3_SIMD_AVX2_FMA:
            t->analysis_filterbank  = mpeg_layer3_avx2_analysis_filterbank;
            t->analysis_filter_18   = NULL;
            t->synthesis_filterbank = mpeg_layer3_scalar_synthesis_filterbank;
            t->synthesis_head       = mpeg_layer3_avx2_synthesis_head;
            t->synthesis_window     = mpeg_layer3_avx2_synthesis_window;
#if MPEG_LAYER3_HAS_AVX2_FMA
            t->synthesis_filter_18        = mpeg_layer3_avx2_synthesis_filter_18;
            t->synthesis_filter_18_stereo = mpeg_layer3_avx2_synthesis_filter_18_stereo;
            t->mdct36_forward_32          = mpeg_layer3_avx2_mdct36_forward_32;
            t->quantize_flat_abs          = mpeg_layer3_avx2_quantize_flat_abs;
            t->quantize_sf_long_abs       = mpeg_layer3_avx2_quantize_sf_long_abs;
            t->band_sq_err                = mpeg_layer3_avx2_band_sq_err;
#else
            t->synthesis_filter_18        = NULL;
            t->synthesis_filter_18_stereo = NULL;
            t->mdct36_forward_32          = NULL;
            t->quantize_flat_abs          = NULL;
            t->quantize_sf_long_abs       = NULL;
            t->band_sq_err                = NULL;
#endif
            t->imdct36              = mpeg_layer3_avx2_imdct36;
            t->imdct12              = mpeg_layer3_scalar_imdct12;
            t->pow34                = mpeg_layer3_avx2_pow34;
            t->quantization_error  = mpeg_layer3_avx2_quantization_error;
            break;
        case MPEG_LAYER3_SIMD_SSE2:
            t->analysis_filterbank  = mpeg_layer3_sse2_analysis_filterbank;
            t->analysis_filter_18   = NULL;
            t->synthesis_filterbank = mpeg_layer3_scalar_synthesis_filterbank;
            t->synthesis_head       = mpeg_layer3_sse2_synthesis_head;
            t->synthesis_window     = mpeg_layer3_sse2_synthesis_window;
            t->synthesis_filter_18        = NULL;
            t->synthesis_filter_18_stereo = NULL;
            t->mdct36_forward_32          = NULL;
            t->quantize_flat_abs          = NULL;
            t->quantize_sf_long_abs       = NULL;
            t->band_sq_err                = NULL;
            t->imdct36              = mpeg_layer3_scalar_imdct36;
            t->imdct12              = mpeg_layer3_scalar_imdct12;
            t->pow34                = mpeg_layer3_sse2_pow34;
            t->quantization_error  = mpeg_layer3_scalar_quantization_error;
            break;
        default:
            t->analysis_filterbank  = mpeg_layer3_scalar_analysis_filterbank;
            t->analysis_filter_18   = NULL;
            t->synthesis_filterbank = mpeg_layer3_scalar_synthesis_filterbank;
            t->synthesis_head       = mpeg_layer3_scalar_synthesis_head;
            t->synthesis_window     = mpeg_layer3_scalar_synthesis_window;
            t->synthesis_filter_18        = NULL;
            t->synthesis_filter_18_stereo = NULL;
            t->mdct36_forward_32          = NULL;
            t->quantize_flat_abs          = NULL;
            t->quantize_sf_long_abs       = NULL;
            t->band_sq_err                = NULL;
            t->imdct36              = mpeg_layer3_scalar_imdct36;
            t->imdct12              = mpeg_layer3_scalar_imdct12;
            t->pow34                = mpeg_layer3_scalar_pow34;
            t->quantization_error  = mpeg_layer3_scalar_quantization_error;
            break;
    }
}

#endif /* MPEG_LAYER3_SIMD_DISPATCH_H */
