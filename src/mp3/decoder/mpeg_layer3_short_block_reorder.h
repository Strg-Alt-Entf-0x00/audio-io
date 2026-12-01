// ============================================================
// Datei:    mpeg_layer3_short_block_reorder.h
// Zweck:    Umsortierung der Short-Block-Koeffizienten von
//           subband-interleaved nach fenster-kontiguierlich,
//           *vor* Stereo-Verarbeitung und Antialiasing.
// Davor:    mpeg_layer3_requantizer.h
// Danach:   mpeg_layer3_stereo_reconstruction.h
// ============================================================

#ifndef MPEG_LAYER3_SHORT_BLOCK_REORDER_H
#define MPEG_LAYER3_SHORT_BLOCK_REORDER_H

#include "../common/mpeg_layer3_scalefactor_bands.h"
#include "mpeg_layer3_side_info_parser.h"
#include "mpeg_layer3_frame_header_parser.h"
#include <string.h>

/*
 * Reorder short-block samples for one granule/channel.
 * Only called when block_type == 2 (short blocks).
 *
 * Input layout is scalefactor-band-major, with the three windows grouped
 * inside each short band.
 *
 * Output layout is subband-major. Each subband has 18 values: 6 samples for
 * window 0, followed by 6 for window 1 and 6 for window 2.
 *
 * Mixed blocks keep the first 2×18 long-block samples untouched.
 */

static inline void mpeg_layer3_short_block_reorder(
    const mpeg_layer3_parsed_side_info *si,
    int                                 gr,
    int                                 ch,
    const mpeg_layer3_parsed_header     *hdr,
    float                              *xr)   /* in/out: 576 floats */
{
    const mpeg_layer3_granule_side_info *g = &si->gr[gr][ch];
    if (!g->window_switching || g->block_type != 2) return;  /* only short/mixed */

    int sfb_idx = mpeg_layer3_sfb_index(hdr->sample_rate);
    if (sfb_idx < 0) return;
    float tmp[576];
    memcpy(tmp, xr, 576 * sizeof(float));
    int short_sfb_start = g->mixed_block ? 3 : 0;
    int short_sfb_count = 13;
    for (int sfb = short_sfb_start; sfb < short_sfb_count; ++sfb) {
        int band_start = mpeg_layer3_sfb_short[sfb_idx][sfb];
        int band_end = mpeg_layer3_sfb_short[sfb_idx][sfb + 1];
        int band_width = band_end - band_start;
        for (int w = 0; w < 3; ++w) {
            int source = 3 * band_start + w * band_width;
            for (int k = 0; k < band_width; ++k) {
                int line = band_start + k;
                int subband = line / 6;
                int in_subband = line % 6;
                int destination = subband * 18 + w * 6 +in_subband;
                xr[destination] = tmp[source + k];
            }
        }
    }
}

#endif /* MPEG_LAYER3_SHORT_BLOCK_REORDER_H */
