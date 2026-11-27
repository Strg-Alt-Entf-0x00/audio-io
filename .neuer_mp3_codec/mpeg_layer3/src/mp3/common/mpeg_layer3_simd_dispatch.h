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
    MPEG_LAYER3_SIMD_AVX2_FMA= 2,  /* fast path                       */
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

/* ------------------------------------------------------------------ */
/* Dispatch table                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    mpeg_layer3_simd_level level;
    mpeg_layer3_filterbank_fn analysis_filterbank;
    mpeg_layer3_filterbank_fn synthesis_filterbank;
    mpeg_layer3_imdct36_fn    imdct36;
    mpeg_layer3_imdct12_fn    imdct12;
    mpeg_layer3_pow34_fn      pow34;
} mpeg_layer3_simd_table;

/* ------------------------------------------------------------------ */
/* CPUID helpers (x86 only)                                           */
/* ------------------------------------------------------------------ */

#if defined(_MSC_VER)
#  include <intrin.h>
static inline void mpeg_layer3_cpuid(int leaf, int regs[4]) {
    __cpuid(regs, leaf);
}
static inline void mpeg_layer3_cpuidex(int leaf, int sub, int regs[4]) {
    __cpuidex(regs, leaf, sub);
}
#elif defined(__GNUC__) || defined(__clang__)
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

/* Returns the highest supported SIMD level on the current CPU. */
static inline mpeg_layer3_simd_level mpeg_layer3_detect_simd(void) {
    int regs[4] = {0};

    /* Check SSE2 (ECX bit 26 of CPUID leaf 1) — guaranteed on all x86-64 */
    mpeg_layer3_cpuid(1, regs);
    int has_sse2 = (regs[3] >> 26) & 1;
    if (!has_sse2) return MPEG_LAYER3_SIMD_SCALAR;

    /* Check AVX2 (EBX bit 5 of CPUID leaf 7 sub-leaf 0) */
    mpeg_layer3_cpuidex(7, 0, regs);
    int has_avx2 = (regs[1] >> 5) & 1;

    /* Check FMA (ECX bit 12 of CPUID leaf 1) */
    mpeg_layer3_cpuid(1, regs);
    int has_fma  = (regs[2] >> 12) & 1;

    if (has_avx2 && has_fma) return MPEG_LAYER3_SIMD_AVX2_FMA;
    return MPEG_LAYER3_SIMD_SSE2;
}

/*
 * Forward-declare kernel implementations (defined in simd/ headers).
 * Included here so mpeg_layer3_simd_table_init() can reference them.
 */
#include "../simd/mpeg_layer3_simd_scalar.h"
#include "../simd/mpeg_layer3_simd_sse2.h"
#include "../simd/mpeg_layer3_simd_avx2_fma.h"

/* ------------------------------------------------------------------ */
/* Populate the dispatch table based on cpu caps or manual override.  */
/* simd_override: -1 = auto, 0 = scalar, 1 = SSE2, 2 = AVX2+FMA      */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_simd_table_init(
    mpeg_layer3_simd_table *t, int simd_override)
{
    mpeg_layer3_simd_level level;
    if (simd_override < 0)
        level = mpeg_layer3_detect_simd();
    else
        level = (mpeg_layer3_simd_level)simd_override;

    t->level = level;

    switch (level) {
        case MPEG_LAYER3_SIMD_AVX2_FMA:
            t->analysis_filterbank  = mpeg_layer3_avx2_analysis_filterbank;
            t->synthesis_filterbank = mpeg_layer3_avx2_synthesis_filterbank;
            t->imdct36              = mpeg_layer3_avx2_imdct36;
            t->imdct12              = mpeg_layer3_avx2_imdct12;
            t->pow34                = mpeg_layer3_avx2_pow34;
            break;
        case MPEG_LAYER3_SIMD_SSE2:
            t->analysis_filterbank  = mpeg_layer3_sse2_analysis_filterbank;
            t->synthesis_filterbank = mpeg_layer3_sse2_synthesis_filterbank;
            t->imdct36              = mpeg_layer3_sse2_imdct36;
            t->imdct12              = mpeg_layer3_sse2_imdct12;
            t->pow34                = mpeg_layer3_sse2_pow34;
            break;
        default:
            t->analysis_filterbank  = mpeg_layer3_scalar_analysis_filterbank;
            t->synthesis_filterbank = mpeg_layer3_scalar_synthesis_filterbank;
            t->imdct36              = mpeg_layer3_scalar_imdct36;
            t->imdct12              = mpeg_layer3_scalar_imdct12;
            t->pow34                = mpeg_layer3_scalar_pow34;
            break;
    }
}

#endif /* MPEG_LAYER3_SIMD_DISPATCH_H */
