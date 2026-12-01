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

/* LSF value counts [normal/IS class][long/short/mixed block][partition]. */
static const uint8_t mpeg_layer3_mpeg2_scf_partitions[6][3][4] = {
    { { 6, 5, 5, 5 }, { 9, 9, 9, 9 }, { 6, 9, 9, 9 } },
    { { 6, 5, 7, 3 }, { 9, 9,12, 6 }, { 6, 9,12, 6 } },
    { {11,10, 0, 0 }, {18,18, 0, 0 }, {15,18, 0, 0 } },
    { { 7, 7, 7, 0 }, {12,12,12, 0 }, { 6,15,12, 0 } },
    { { 6, 6, 6, 3 }, {12, 9, 9, 6 }, { 6,12, 9, 6 } },
    { { 8, 8, 5, 0 }, {15,12, 9, 0 }, { 6,18, 9, 0 } }
};

/* ------------------------------------------------------------------ */
/* Decode scalefactors for one granule / one channel                  */
/*                                                                    */
/* out_scalefac — array of 57 ints:                                  */
/*   [0..20]  long-block scalefactors (21 bands)                     */
/*   [21..56] short-block scalefactors (3 windows × 12 bands = 36)  */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_scalefactor_decode(
    mpeg_layer3_bit_reader           *r,
    const mpeg_layer3_parsed_side_info *si,
    const mpeg_layer3_parsed_header   *hdr,
    int                               gr,
    int                               ch,
    int                              *out_scalefac,
    const int                        *previous_scalefac,
    int                              *intensity_pos_invalid)
{
    const mpeg_layer3_granule_side_info *g = &si->gr[gr][ch];
    for (int i = 0; i < 57; ++i)
        intensity_pos_invalid[i] = 0;

    if (si->n_granules == 2) {
        /* MPEG-1 */
        int slen1 = mpeg_layer3_slen_mpeg1[g->scalefac_compress][0];
        int slen2 = mpeg_layer3_slen_mpeg1[g->scalefac_compress][1];

        if (g->window_switching && g->block_type == 2) {
            int mixed_long_sfb_count = g->mixed_block ? 8 : 0;
            int short_sfb_start = g->mixed_block ? 3 : 0;

            for (int sfb = 0; sfb < mixed_long_sfb_count; ++sfb) {
                out_scalefac[sfb] = (slen1 > 0) ?
                    (int)mpeg_layer3_bit_reader_read(r, slen1) : 0;
            }

            for (int sfb = short_sfb_start; sfb < 12; ++sfb) {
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
        /* 0 = long, 1 = pure short, 2 = mixed. */
        int block_class = (g->window_switching && g->block_type == 2)
            ? (g->mixed_block ? 2 : 1) : 0;
        int intensity_channel = hdr->intensity_stereo &&
            hdr->n_channels == 2 && ch == 1;
        int table;

        if (intensity_channel) {
            int scalar = compress >> 1;
            if (scalar < 180) {
                slen[0] = scalar / 36;
                slen[1] = (scalar % 36) / 6;
                slen[2] = scalar % 6;
                table = 3;
            } else if (scalar < 244) {
                scalar -= 180;
                slen[0] = (scalar % 64) >> 4;
                slen[1] = (scalar % 16) >> 2;
                slen[2] = scalar % 4;
                table = 4;
            } else {
                scalar -= 244;
                slen[0] = scalar / 3;
                slen[1] = scalar % 3;
                table = 5;
            }
        } else if (compress < 400) {
            slen[0] = (compress >> 4) / 5;
            slen[1] = (compress >> 4) % 5;
            slen[2] = (compress % 16) >> 2;
            slen[3] = compress % 4;
            table = 0;
        } else if (compress < 500) {
            compress -= 400;
            slen[0] = (compress >> 2) / 5;
            slen[1] = (compress >> 2) % 5;
            slen[2] = compress % 4;
            table = 1;
        } else {
            compress -= 500;
            slen[0] = compress / 3;
            slen[1] = compress % 3;
            table = 2;
        }

        for (int i = 0; i < 57; ++i)
            out_scalefac[i] = 0;
        int sequential_index = 0;
        int expected_count = block_class == 0 ? 21 :
            (block_class == 1 ? 36 : 33);
        const uint8_t *counts =
            mpeg_layer3_mpeg2_scf_partitions[table][block_class];
        for (int group = 0; group < 4; ++group) {
            int bits = slen[group];
            int max_value = bits ? (1 << bits) - 1 : 0;
            for (int i = 0; i < counts[group]; ++i) {
                int value = bits
                    ? (int)mpeg_layer3_bit_reader_read(r, bits) : 0;
                if (sequential_index < expected_count) {
                    int output_index;
                    if (block_class == 0) {
                        output_index = sequential_index;
                    } else if (block_class == 1) {
                        output_index = 21 + sequential_index;
                    } else if (sequential_index < 6) {
                        output_index = sequential_index;
                    } else {
                        int short_index = sequential_index - 6;
                        int sfb = 3 + short_index / 3;
                        int window = short_index % 3;
                        output_index = 21 + sfb * 3 + window;
                    }
                    out_scalefac[output_index] = value;
                    if (intensity_channel && value == max_value)
                        intensity_pos_invalid[output_index] = 1;
                }
                ++sequential_index;
            }
        }
    }
}

#endif /* MPEG_LAYER3_SCALEFACTOR_DECODER_H */
