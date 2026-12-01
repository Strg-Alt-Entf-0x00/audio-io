// ============================================================
// Datei:    mpeg_layer3_requantizer.h
// Zweck:    Wandelt quantisierte Integer-Koeffizienten ix[576] in
//           Gleitkomma-Frequenzlinien xr[576] um.
//
//   Formel (long block):
//     xr[i] = sign(ix) * |ix|^(4/3)
//              * 2^((global_gain - 210) / 4)
//              * 2^(-(scalefac_scale?2:1) * (sf[sfb] + preflag*pretab[sfb]))
//
//   Short-Block-Zusatz:
//     * 2^(-2 * subblock_gain[w])
//
//   Long/Short/Mixed sauber getrennt — kein monolithischer Ternary-Ausdruck.
// Davor:    mpeg_layer3_huffman_decoder.h
// Danach:   mpeg_layer3_short_block_reorder.h
// ============================================================

#ifndef MPEG_LAYER3_REQUANTIZER_H
#define MPEG_LAYER3_REQUANTIZER_H

#include <math.h>
#include "../common/mpeg_layer3_scalefactor_bands.h"
#include "mpeg_layer3_side_info_parser.h"
#include "mpeg_layer3_frame_header_parser.h"

/* ------------------------------------------------------------------ */
/* Requantize long-block scalefactor band [sfb_start, sfb_end)       */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_requantize_long_band(
    const int    *ix,
    float        *xr,
    int           sfb_start,
    int           sfb_end,
    float         global_factor,    /* 2^((global_gain-210)/4)       */
    int           scalefac,         /* sf[sfb]                        */
    int           preflag_add,      /* preflag * pretab[sfb]          */
    int           scalefac_step)    /* 1 or 2                         */
{
        float sf_factor = powf(2.0f, -0.5f * (float)(scalefac_step * (scalefac + preflag_add)));
    float factor = global_factor * sf_factor;

    for (int i = sfb_start; i < sfb_end; ++i) {
        int   v  = ix[i];
        float av = (float)(v < 0 ? -v : v);
        xr[i]    = (v < 0 ? -1.0f : 1.0f) * powf(av, 4.0f / 3.0f) * factor;
    }
}

/* ------------------------------------------------------------------ */
/* Requantize short-block scalefactor band [sfb_start, sfb_end)      */
/* (one of the three windows, indexed by w=0,1,2)                    */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_requantize_short_band(
    const int    *ix,
    float        *xr,
    int           sfb_start,
    int           sfb_end,
    float         global_factor,
    int           scalefac,
    int           subblock_gain,
    int           scalefac_step)
{
    float sf_factor = powf(2.0f,
        -0.5f * (float)(scalefac_step * scalefac) -
        2.0f * (float)subblock_gain);
    float factor = global_factor * sf_factor;

    for (int i = sfb_start; i < sfb_end; ++i) {
        int   v  = ix[i];
        float av = (float)(v < 0 ? -v : v);
        xr[i]    = (v < 0 ? -1.0f : 1.0f) * powf(av, 4.0f / 3.0f) * factor;
    }
}

/* ------------------------------------------------------------------ */
/* Dispatch: requantize all 576 samples for one granule/channel      */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_requantize(
    const mpeg_layer3_parsed_side_info *si,
    int                                 gr,
    int                                 ch,
    const int                          *ix,       /* 576 ints in       */
    const int                          *scalefac, /* 39 ints           */
    const mpeg_layer3_parsed_header    *hdr,
    float                              *xr)       /* 576 floats out    */
{
    const mpeg_layer3_granule_side_info *g = &si->gr[gr][ch];
    int sfb_idx = mpeg_layer3_sfb_index(hdr->sample_rate);

    float global_factor = powf(2.0f, (float)(g->global_gain - 210) / 4.0f);
    int   sfac_step     = g->scalefac_scale ? 2 : 1;

    if (!g->window_switching || g->block_type != 2) {
        /* Long block */
        int n_bands = 22;
        for (int sfb = 0; sfb < n_bands; ++sfb) {
            int s0 = mpeg_layer3_sfb_long[sfb_idx][sfb];
            int s1 = mpeg_layer3_sfb_long[sfb_idx][sfb + 1];
            int scale_factor = sfb < 21 ? scalefac[sfb] : 0;
            int pretab = sfb < 21 && g->preflag
                ? mpeg_layer3_pretab[sfb]
                : 0;
            mpeg_layer3_requantize_long_band(ix, xr, s0, s1,
                global_factor, scale_factor, pretab, sfac_step);
        }
    } else {
        /* Short or Mixed block */
        int mixed_long_sfbs = g->mixed_block
            ? (si->n_granules == 2 ? 8 : 6) : 0;
        int short_sfb_start = g->mixed_block ? 3 : 0;
        int short_sfb_count = 13;

        /* Mixed long part */
        for (int sfb = 0; sfb < mixed_long_sfbs; ++sfb) {
            int s0 = mpeg_layer3_sfb_long[sfb_idx][sfb];
            int s1 = mpeg_layer3_sfb_long[sfb_idx][sfb + 1];
            int pretab = g->preflag
                ? mpeg_layer3_pretab[sfb]
                : 0;
            mpeg_layer3_requantize_long_band(ix, xr, s0, s1,
                global_factor, scalefac[sfb], pretab, sfac_step);
        }

        /* Short part */
        for (int sfb = short_sfb_start; sfb < short_sfb_count; ++sfb) {
            int band_start = mpeg_layer3_sfb_short[sfb_idx][sfb];
            int band_end = mpeg_layer3_sfb_short[sfb_idx][sfb + 1];
            int band_width = band_end - band_start;
            for (int w = 0; w < 3; ++w) {
                int s0 = 3 * band_start + w * band_width;
                int s1 = s0 + band_width;
                int scale_factor = sfb < 12
                    ? scalefac[21 + sfb * 3 + w]
                    : 0;
                mpeg_layer3_requantize_short_band(ix, xr, s0, s1,
                    global_factor, scale_factor,
                    g->subblock_gain[w], sfac_step);
            }
        }
    }
}

#endif /* MPEG_LAYER3_REQUANTIZER_H */
