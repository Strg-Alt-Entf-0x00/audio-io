// ============================================================
// Datei:    mpeg_layer3_scalefactor_decoder.h
// Zweck:    Liest die Scalefactoren aus dem main_data-Bit-Stream
//           inkl. scfsi-Übernahme von Granule 0 nach Granule 1
//           (MPEG-1) und den MPEG-2/2.5-Scalefactor-Compress-
//           Tabellen.
// Davor:    mpeg_layer3_bit_reservoir_reader.h
// Danach:   mpeg_layer3_huffman_decoder.h
// ============================================================

#ifndef MPEG_LAYER3_SCALEFACTOR_DECODER_H
#define MPEG_LAYER3_SCALEFACTOR_DECODER_H

#include "../common/mpeg_layer3_bit_reader.h"
#include "mpeg_layer3_side_info_parser.h"
#include "mpeg_layer3_frame_header_parser.h"

/* ------------------------------------------------------------------ */
/* MPEG-1 scalefac_compress bit counts (slen1, slen2)                */
/* ISO/IEC 11172-3 Table B.8 — [scalefac_compress][0/1]             */
/* ------------------------------------------------------------------ */

static const int mpeg_layer3_slen_mpeg1[16][2] = {
    {0,0},{0,1},{0,2},{0,3},{3,0},{1,1},{1,2},{1,3},
    {2,1},{2,2},{2,3},{3,1},{3,2},{3,3},{4,2},{4,3}
};

static const uint8_t mpeg_layer3_mpeg2_scf_partitions[3][28] = {
    { 6,5,5,5,6,5,5,5,6,5,7,3,11,10,0,0,7,7,7,0,6,6,6,3,8,8,5,0 },
    { 9,9,9,9,9,9,12,6,18,18,0,0,12,12,12,0,12,9,9,6,15,12,9,0,0,0,0,0 },
    { 6,9,9,9,6,9,12,6,15,18,0,0,6,15,12,0,6,12,9,6,6,18,9,0,0,0,0,0 }
};

static const uint8_t mpeg_layer3_mpeg2_scf_mod[24] = {
    5,5,4,4,5,5,4,1,4,3,1,1,5,6,6,1,4,4,4,1,4,3,1,1
};

/* ------------------------------------------------------------------ */
/* Decode scalefactors for one granule / one channel                  */
/*                                                                    */
/* out_scalefac — array of 39 ints:                                  */
/*   [0..20]  long-block scalefactors (21 bands)                     */
/*   [21..38] short-block scalefactors (3 windows × 6 bands = 18)   */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_scalefactor_decode(
    mpeg_layer3_bit_reader           *r,
    const mpeg_layer3_parsed_side_info *si,
    int                               gr,
    int                               ch,
    int                              *out_scalefac,
    const int                        *previous_scalefac)
{
    const mpeg_layer3_granule_side_info *g = &si->gr[gr][ch];

    if (si->n_granules == 2) {
        /* MPEG-1 */
        int slen1 = mpeg_layer3_slen_mpeg1[g->scalefac_compress][0];
        int slen2 = mpeg_layer3_slen_mpeg1[g->scalefac_compress][1];

        if (g->window_switching && g->block_type == 2) {
            /* Short blocks (including mixed) */
            int sfb_start = g->mixed_block ? 8 : 0;
            /* Mixed long part */
            for (int sfb = 0; sfb < sfb_start; ++sfb) {
                int bits = (sfb < 11) ? slen1 : slen2;
                out_scalefac[sfb] = (bits > 0) ?
                    (int)mpeg_layer3_bit_reader_read(r, bits) : 0;
            }
            /* Short part */
            for (int sfb = sfb_start; sfb < 12; ++sfb) {
                int bits = (sfb < 6) ? slen1 : slen2;
                for (int w = 0; w < 3; ++w) {
                    out_scalefac[21 + sfb * 3 + w] = (bits > 0) ?
                        (int)mpeg_layer3_bit_reader_read(r, bits) : 0;
                }
            }
        } else {
            /* Long block */
            static const int long_sfb_per_slen1 = 11;
            static const int long_sfb_per_slen2 = 10;

            int n_bands = 21;
            for (int sfb = 0; sfb < n_bands; ++sfb) {
                /* scfsi: copy from granule 0 if bit set */
                int band = (sfb < 6) ? 0 : (sfb < 11) ? 1 :
                           (sfb < 16) ? 2 : 3;
                if (gr == 1 && si->scfsi[ch][band]) {
                    out_scalefac[sfb] = previous_scalefac[sfb];
                    continue;
                }
                int bits = (sfb < long_sfb_per_slen1) ? slen1 : slen2;
                out_scalefac[sfb] = (bits > 0) ?
                    (int)mpeg_layer3_bit_reader_read(r, bits) : 0;
            }
            (void)long_sfb_per_slen2;
        }
    } else {
        int compress = g->scalefac_compress;
        int slen[4] = { 0, 0, 0, 0 };
        int partition = (g->window_switching && g->block_type == 2)
            ? (g->mixed_block ? 1 : 2) : 0;
        int scalar = compress;
        int offset = 0;
        while (scalar >= 0 && offset <= 20) {
            int product = 1;
            for (int i = 3; i >= 0; --i) {
                int modulus = mpeg_layer3_mpeg2_scf_mod[offset + i];
                slen[i] = (scalar / product) % modulus;
                product *= modulus;
            }
            scalar -= product;
            offset += 4;
        }
        for (int i = 0; i < 57; ++i) out_scalefac[i] = 0;
        const uint8_t *counts = mpeg_layer3_mpeg2_scf_partitions[partition];
        if (g->window_switching && g->block_type == 2) {
            int index = g->mixed_block ? 6 : 21;
            int count = g->mixed_block ? 30 : 36;
            for (int group = 0; group < 4 && count > 0; ++group) {
                int take = counts[offset + group];
                if (take > count) take = count;
                for (int i = 0; i < take; ++i) {
                    int bits = slen[group];
                    out_scalefac[index++] =
                        bits ? (int)mpeg_layer3_bit_reader_read(r, bits) : 0;
                }
                count -= take;
            }
        } else {
            int index = 0;
            int count = 21;
            for (int group = 0; group < 4 && count > 0; ++group) {
                int take = counts[offset + group];
                if (take > count) take = count;
                for (int i = 0; i < take; ++i) {
                    int bits = slen[group];
                    out_scalefac[index++] = bits ?
                        (int)mpeg_layer3_bit_reader_read(r, bits) : 0;
                }
                count -= take;
            }
        }
    }
}

#endif /* MPEG_LAYER3_SCALEFACTOR_DECODER_H */
