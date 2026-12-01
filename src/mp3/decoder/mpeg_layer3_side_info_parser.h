// ============================================================
// Datei:    mpeg_layer3_side_info_parser.h
// Zweck:    Liest die Side-Information aus dem Bit-Stream:
//           main_data_begin, scfsi, und pro Granule/Kanal alle
//           Quantisierungs- und Huffman-Parameter.
// Davor:    mpeg_layer3_frame_header_parser.h
// Danach:   mpeg_layer3_bit_reservoir_reader.h
// ============================================================

#ifndef MPEG_LAYER3_SIDE_INFO_PARSER_H
#define MPEG_LAYER3_SIDE_INFO_PARSER_H

#include <stdint.h>
#include "../common/mpeg_layer3_bit_reader.h"
#include "mpeg_layer3_frame_header_parser.h"

/* ------------------------------------------------------------------ */
/* Per-granule, per-channel side-info                                 */
/* ------------------------------------------------------------------ */

typedef struct {
    int part2_3_length;      /* bits used for scalefactors+Huffman  */
    int big_values;          /* pairs in big_values region           */
    int global_gain;         /* 0-255                                */
    int scalefac_compress;   /* index into scalefac_compress table   */
    int window_switching;    /* 1 = short or mixed block             */
    int block_type;          /* 0=long,1=start,2=short,3=stop        */
    int mixed_block;         /* 1 = mixed long+short                 */
    int table_select[3];     /* Huffman table indices for 3 regions  */
    int subblock_gain[3];    /* gain for each short window           */
    int region0_count;       /* scalefactor bands in region0         */
    int region1_count;       /* scalefactor bands in region1         */
    int preflag;
    int scalefac_scale;      /* 0 = step=2, 1 = step=4              */
    int count1table_select;  /* 0=table32, 1=table33                 */
} mpeg_layer3_granule_side_info;

/* ------------------------------------------------------------------ */
/* Full frame side info                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    int main_data_begin;              /* bytes back into reservoir    */
    int private_bits;
    int scfsi[2][4];                  /* scalefactor select info [ch][band] */
    mpeg_layer3_granule_side_info gr[2][2]; /* [granule][channel]    */
    int n_granules;                   /* 1 (MPEG-2/2.5) or 2 (MPEG-1)*/
    int n_channels;
} mpeg_layer3_parsed_side_info;

/* ------------------------------------------------------------------ */
/* Parse side info from bit reader                                    */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_side_info_parse(
    mpeg_layer3_bit_reader           *r,
    const mpeg_layer3_parsed_header  *hdr,
    mpeg_layer3_parsed_side_info     *out)
{
    int n_gr  = (hdr->mpeg_version == MPEG_VERSION_1) ? 2 : 1;
    int n_ch  = hdr->n_channels;
    out->n_granules = n_gr;
    out->n_channels = n_ch;

    if (hdr->mpeg_version == MPEG_VERSION_1) {
        out->main_data_begin = mpeg_layer3_bit_reader_read(r, 9);
        out->private_bits    = mpeg_layer3_bit_reader_read(r, (n_ch == 1) ? 5 : 3);

        /* scfsi: 4 bands × n_channels (only MPEG-1) */
        for (int ch = 0; ch < n_ch; ++ch)
            for (int b = 0; b < 4; ++b)
                out->scfsi[ch][b] = mpeg_layer3_bit_reader_read1(r);
    } else {
        out->main_data_begin = mpeg_layer3_bit_reader_read(r, 8);
        out->private_bits    = mpeg_layer3_bit_reader_read(r, (n_ch == 1) ? 1 : 2);
        /* No scfsi in MPEG-2/2.5 */
    }

    for (int gr = 0; gr < n_gr; ++gr) {
        for (int ch = 0; ch < n_ch; ++ch) {
            mpeg_layer3_granule_side_info *g = &out->gr[gr][ch];

            g->part2_3_length  = mpeg_layer3_bit_reader_read(r, 12);
            g->big_values      = mpeg_layer3_bit_reader_read(r, 9);
            g->global_gain     = mpeg_layer3_bit_reader_read(r, 8);
            g->scalefac_compress = mpeg_layer3_bit_reader_read(r,
                (hdr->mpeg_version == MPEG_VERSION_1) ? 4 : 9);

            g->window_switching = mpeg_layer3_bit_reader_read1(r);

            if (g->window_switching) {
                g->block_type  = mpeg_layer3_bit_reader_read(r, 2);
                g->mixed_block = mpeg_layer3_bit_reader_read1(r);

                for (int i = 0; i < 2; ++i)
                    g->table_select[i] = mpeg_layer3_bit_reader_read(r, 5);
                g->table_select[2] = 0;

                for (int w = 0; w < 3; ++w)
                    g->subblock_gain[w] = mpeg_layer3_bit_reader_read(r, 3);

                /* Switched blocks have two Huffman regions; region 1
                 * extends through the remaining scalefactor bands. */
                g->region0_count = (g->block_type == 2 && !g->mixed_block)
                    ? 8 : 7;
                g->region1_count = 36;
            } else {
                g->block_type  = 0;  /* long block */
                g->mixed_block = 0;

                for (int i = 0; i < 3; ++i)
                    g->table_select[i] = mpeg_layer3_bit_reader_read(r, 5);

                g->region0_count = mpeg_layer3_bit_reader_read(r, 4);
                g->region1_count = mpeg_layer3_bit_reader_read(r, 3);
            }

            g->preflag = (hdr->mpeg_version == MPEG_VERSION_1)
                ? mpeg_layer3_bit_reader_read1(r)
                : ((hdr->intensity_stereo && ch == 1)
                    ? 0 : (g->scalefac_compress >= 500));
            g->scalefac_scale   = mpeg_layer3_bit_reader_read1(r);
            g->count1table_select = mpeg_layer3_bit_reader_read1(r);
        }
    }
}

#endif /* MPEG_LAYER3_SIDE_INFO_PARSER_H */
