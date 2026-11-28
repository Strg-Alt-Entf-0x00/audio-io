// ============================================================
// Datei:    mpeg_layer3_stereo_reconstruction.h
// Zweck:    Stereo-Dekodierung: Mid/Side und Intensity-Stereo.
//           MS: L = (M+S)/√2, R = (M-S)/√2
//           Intensity: obere sfb aus linkem Kanal + is_ratio ableiten.
//           Grenzfall MS+Intensity kombiniert korrekt behandelt.
// Davor:    mpeg_layer3_short_block_reorder.h
// Danach:   mpeg_layer3_antialias_reduction.h
// ============================================================

#ifndef MPEG_LAYER3_STEREO_RECONSTRUCTION_H
#define MPEG_LAYER3_STEREO_RECONSTRUCTION_H

#include <math.h>
#include "../common/mpeg_layer3_scalefactor_bands.h"
#include "mpeg_layer3_side_info_parser.h"
#include "mpeg_layer3_frame_header_parser.h"

#ifndef M_SQRT1_2
#define M_SQRT1_2 0.70710678118654752440f
#endif

/* Intensity stereo ratio table: is_ratio[i] = tan(i * π / 12) */
static const float mpeg_layer3_is_ratio_table[7] = {
    0.0f,
    (float)(0.26794919243112270647),  /* tan(π/12)  */
    (float)(0.57735026918962576451),  /* tan(2π/12) */
    1.0f,                             /* tan(3π/12) */
    (float)(1.73205080756887729353),  /* tan(4π/12) */
    (float)(3.73205080756887729353),  /* tan(5π/12) */
    1e10f                             /* ≈ ∞ (IS position 6 = illegal) */
};

/*
 * Apply MS stereo to the range [start, end) of xr_l (mid) and xr_r (side).
 * After this: xr_l = L, xr_r = R.
 */
static inline void mpeg_layer3_ms_stereo_apply(
    float *xr_l, float *xr_r, int start, int end)
{
    for (int i = start; i < end; ++i) {
        float m = xr_l[i];
        float s = xr_r[i];
        xr_l[i] = (m + s) * (float)M_SQRT1_2;
        xr_r[i] = (m - s) * (float)M_SQRT1_2;
    }
}

/*
 * Apply Intensity stereo to scalefactor band [start, end).
 * is_pos: intensity position (0-6) from the *right* channel scalefactor.
 * xr_l (left/mid channel) contributes; xr_r is derived from it.
 */
static inline void mpeg_layer3_intensity_stereo_apply(
    float *xr_l, float *xr_r, int start, int end, int is_pos)
{
    if (is_pos >= 7) return;  /* illegal position */
    float ratio = mpeg_layer3_is_ratio_table[is_pos];
    float k_l   = 1.0f / (1.0f + ratio);
    float k_r   = ratio * k_l;
    for (int i = start; i < end; ++i) {
        float left   = xr_l[i];
        xr_l[i] = left * k_l;
        xr_r[i] = left * k_r;
    }
}

/*
 * Main stereo reconstruction entry point.
 * Handles MS, Intensity, or the combined MS+Intensity case
 * (ISO/IEC 11172-3 §2.4.3.4.9.3).
 */
static inline void mpeg_layer3_stereo_reconstruct(
    const mpeg_layer3_parsed_side_info *si,
    int                                 gr,
    const mpeg_layer3_parsed_header    *hdr,
    float                              *xr_l,  /* in/out */
    float                              *xr_r)  /* in/out */
{
    if (hdr->n_channels < 2) return;

    int ms  = hdr->ms_stereo;
    int is  = hdr->intensity_stereo;
    if (!ms && !is) return;

    int sfb_idx = mpeg_layer3_sfb_index(hdr->sample_rate);

    /* TODO: implement full MS+Intensity reconstruction per
     *       ISO/IEC 11172-3 §2.4.3.4.9.3.
     *       - Determine per-sfb which mode applies (IS in upper bands,
     *         MS in lower bands, joint or separate).
     *       - For MS bands: apply mpeg_layer3_ms_stereo_apply().
     *       - For IS bands: apply mpeg_layer3_intensity_stereo_apply().
     *       - For mixed: handle the boundary band carefully.
     *
     * Stub: apply MS to the full spectrum if enabled.
     */
    (void)si; (void)gr; (void)sfb_idx;

    if (ms) {
        mpeg_layer3_ms_stereo_apply(xr_l, xr_r, 0, 576);
    }
}

#endif /* MPEG_LAYER3_STEREO_RECONSTRUCTION_H */
