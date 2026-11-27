// ============================================================
// Datei:    mpeg_layer3_antialias_reduction.h
// Zweck:    Alias-Reduktions-Butterfly (8 cs/ca-Koeffizientenpaare
//           an den 17 Subband-Grenzen) für Long-Block-Anteile.
//           Bei reinen Short-Blocks komplett übersprungen.
// Davor:    mpeg_layer3_stereo_reconstruction.h
// Danach:   mpeg_layer3_mdct_inverse.h
// ============================================================

#ifndef MPEG_LAYER3_ANTIALIAS_REDUCTION_H
#define MPEG_LAYER3_ANTIALIAS_REDUCTION_H

#include "../common/mpeg_layer3_window_functions.h"
#include "mpeg_layer3_side_info_parser.h"

/*
 * Apply alias-reduction butterflies to xr[576] for one granule/channel.
 *
 * For each of the 17 (or 1 for mixed blocks) subband boundaries:
 *   for i = 0..7:
 *     u = xr[boundary - 1 - i]
 *     v = xr[boundary + i]
 *     xr[boundary - 1 - i] = u * cs[i] - v * ca[i]
 *     xr[boundary + i]     = v * cs[i] + u * ca[i]
 */

static inline void mpeg_layer3_antialias_apply(
    const mpeg_layer3_parsed_side_info *si,
    int                                 gr,
    int                                 ch,
    float                              *xr)   /* in/out: 576 floats */
{
    const mpeg_layer3_granule_side_info *g = &si->gr[gr][ch];

    /* Pure short blocks: skip alias reduction entirely */
    if (g->window_switching && g->block_type == 2 && !g->mixed_block)
        return;

    /* Compute antialias coefficients once (compiler will constant-fold) */
    float cs[8], ca[8];
    mpeg_layer3_antialias_coeffs(cs, ca);

    /* Number of subband boundaries to process:
     *   31 subbands × 18 samples = 558 samples total (+ 18 = 576)
     *   Mixed block: only first subband boundary (boundary at 36) */
    int n_butterflies = g->mixed_block ? 1 : 31;

    for (int sb = 0; sb < n_butterflies; ++sb) {
        int boundary = (sb + 1) * 18;
        for (int i = 0; i < 8; ++i) {
            float u = xr[boundary - 1 - i];
            float v = xr[boundary     + i];
            xr[boundary - 1 - i] = u * cs[i] - v * ca[i];
            xr[boundary     + i] = v * cs[i] + u * ca[i];
        }
    }
}

#endif /* MPEG_LAYER3_ANTIALIAS_REDUCTION_H */
