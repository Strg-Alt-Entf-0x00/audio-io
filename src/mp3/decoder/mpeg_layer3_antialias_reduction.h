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
 *     xr[boundary - 1 - i] = u * cs[i] + v * ca[i]
 *     xr[boundary + i]     = v * cs[i] - u * ca[i]
 */

static inline int mpeg_layer3_antialias_apply_limit(
    const mpeg_layer3_parsed_side_info *si,
    int                                 gr,
    int                                 ch,
    float                              *xr,   /* in/out: 576 floats */
    int                                 nonzero_end)
{
    const mpeg_layer3_granule_side_info *g = &si->gr[gr][ch];
    int xr_active_sb = (nonzero_end > 0) ? ((nonzero_end + 17) / 18) : 0;
    if (xr_active_sb > 32) xr_active_sb = 32;

    if (g->window_switching && g->block_type == 2 && !g->mixed_block)
        return xr_active_sb;

    float cs[8], ca[8];
    mpeg_layer3_antialias_coeffs(cs, ca);
    int n_butterflies =
        g->window_switching && g->block_type == 2 && g->mixed_block ? 1 : 31;

    /* Boundary (sb+1)*18 touches [sb*18 + 10 .. sb*18 + 25].
     * If nonzero_end <= sb*18 + 10, both sides are guaranteed zero. */
    int max_sb = (nonzero_end > 10) ? ((nonzero_end - 11) / 18 + 1) : 0;
    if (max_sb < n_butterflies) n_butterflies = max_sb;

    for (int sb = 0; sb < n_butterflies; ++sb) {
        int boundary = (sb + 1) * 18;
        for (int i = 0; i < 8; ++i) {
            float u = xr[boundary - 1 - i];
            float v = xr[boundary + i];
            xr[boundary - 1 - i] = u * cs[i] + v * ca[i];
            xr[boundary + i] = v * cs[i] - u * ca[i];
        }
    }

    if (n_butterflies > 0 && n_butterflies + 1 > xr_active_sb) {
        xr_active_sb = n_butterflies + 1;
        if (xr_active_sb > 32) xr_active_sb = 32;
    }
    return xr_active_sb;
}

static inline void mpeg_layer3_antialias_apply(
    const mpeg_layer3_parsed_side_info *si,
    int                                 gr,
    int                                 ch,
    float                              *xr)   /* in/out: 576 floats */
{
    (void)mpeg_layer3_antialias_apply_limit(si, gr, ch, xr, 576);
}

#endif /* MPEG_LAYER3_ANTIALIAS_REDUCTION_H */
