// ============================================================
// Datei:    mpeg_layer3_huffman_decoder.h
// Zweck:    Dekodiert die quantisierten Koeffizienten ix[576] aus
//           dem main_data-Bit-Stream:
//           - big_values-Region (3 Huffman-Tabellen, 2 Regionsgrenzen)
//           - count1-Region (Quadrupel-Tabellen 32/33)
//           - rzero-Region (Rest wird 0 gesetzt)
// Davor:    mpeg_layer3_scalefactor_decoder.h
// Danach:   mpeg_layer3_requantizer.h
// ============================================================

#ifndef MPEG_LAYER3_HUFFMAN_DECODER_H
#define MPEG_LAYER3_HUFFMAN_DECODER_H

#include <stdint.h>
#include "../common/mpeg_layer3_bit_reader.h"
#include "../common/mpeg_layer3_scalefactor_bands.h"
#include "../common/mpeg_layer3_tables.h"
#include "mpeg_layer3_side_info_parser.h"

/* ------------------------------------------------------------------ */
/* Decode one Huffman symbol from a table by walking the actual codeword */
/* tree; this is more robust than the earlier stop-at-first-match logic. */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_huffman_decode_symbol(
    mpeg_layer3_bit_reader          *r,
    const mpeg_layer3_huffman_table *tbl,
    int                             *symbol,
    size_t                           bit_limit)
{
    if (!r || !tbl || !tbl->codes || !tbl->lengths || tbl->count <= 0)
        return 0;

    uint32_t code = 0;
    int bits = 0;

        while (mpeg_layer3_bit_reader_bits_left(r) > 0 &&
            mpeg_layer3_bit_reader_pos(r) < bit_limit) {
        int bit = mpeg_layer3_bit_reader_read1(r);
        code = (code << 1) | (uint32_t)(bit & 1u);
        ++bits;

        for (int i = 0; i < tbl->count; ++i) {
            if ((int)tbl->lengths[i] == bits && tbl->codes[i] == code) {
                *symbol = i;
                return bits;
            }
        }
    }

    *symbol = -1;
    return 0;
}

static inline void mpeg_layer3_huffman_decode_pair(
    mpeg_layer3_bit_reader            *r,
    const mpeg_layer3_huffman_table   *tbl,
    int                               *x,
    int                               *y,
    size_t                             bit_limit)
{
    *x = 0;
    *y = 0;
    if (!tbl || !tbl->codes || !tbl->lengths || tbl->count <= 0)
        return;

    int width = 0;
    while (width * width < tbl->count) ++width;
    if (width * width != tbl->count) return;

    int symbol = -1;
    if (mpeg_layer3_huffman_decode_symbol(r, tbl, &symbol, bit_limit) == 0)
        return;

    *x = symbol % width;
    *y = symbol / width;

    if (*x == 15 && tbl->linbits > 0 &&
        mpeg_layer3_bit_reader_pos(r) + (size_t)tbl->linbits <= bit_limit) {
        *x += (int)mpeg_layer3_bit_reader_read(r, tbl->linbits);
    }
    if (*x != 0 && mpeg_layer3_bit_reader_bits_left(r) > 0 &&
        mpeg_layer3_bit_reader_pos(r) < bit_limit &&
        mpeg_layer3_bit_reader_read1(r)) *x = -*x;
    if (*y == 15 && tbl->linbits > 0 &&
        mpeg_layer3_bit_reader_pos(r) + (size_t)tbl->linbits <= bit_limit) {
        *y += (int)mpeg_layer3_bit_reader_read(r, tbl->linbits);
    }
    if (*y != 0 && mpeg_layer3_bit_reader_bits_left(r) > 0 &&
        mpeg_layer3_bit_reader_pos(r) < bit_limit &&
        mpeg_layer3_bit_reader_read1(r)) *y = -*y;
}

/* ------------------------------------------------------------------ */
/* Decode one count1 quadruple {v,w,x,y} ∈ {0,1}.                  */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_huffman_decode_quad(
    mpeg_layer3_bit_reader            *r,
    const mpeg_layer3_huffman_table   *tbl,
    int                               *v,
    int                               *w,
    int                               *x,
    int                               *y,
    size_t                             bit_limit)
{
    *v = *w = *x = *y = 0;
    if (!tbl || !tbl->codes || !tbl->lengths || tbl->count != 16)
        return;

    int symbol = -1;
    if (mpeg_layer3_huffman_decode_symbol(r, tbl, &symbol, bit_limit) == 0)
        return;

    int values[4] = {
        (symbol >> 3) & 1,
        (symbol >> 2) & 1,
        (symbol >> 1) & 1,
        symbol & 1
    };
    int *outputs[4] = { v, w, x, y };
    for (int i = 0; i < 4; ++i) {
        *outputs[i] = values[i];
        if (values[i] && mpeg_layer3_bit_reader_bits_left(r) > 0 &&
            mpeg_layer3_bit_reader_pos(r) < bit_limit &&
            mpeg_layer3_bit_reader_read1(r))
            *outputs[i] = -1;
    }
}

/* ------------------------------------------------------------------ */
/* Decode all ix[576] for one granule/channel.                       */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_huffman_decode(
    mpeg_layer3_bit_reader             *r,
    const mpeg_layer3_parsed_side_info *si,
    const mpeg_layer3_parsed_header    *hdr,
    int                                 gr,
    int                                 ch,
    int                                *ix,
    size_t                              bit_limit) /* out: 576 ints */
{
    const mpeg_layer3_granule_side_info *g = &si->gr[gr][ch];

    /* Zero the entire array first (rzero region is implicit) */
    for (int i = 0; i < 576; ++i) ix[i] = 0;

    /* big_values region: 2 * big_values pairs */
    int pos = 0;
    int region_end[3];
    int sfb_index = hdr ? mpeg_layer3_sfb_index(hdr->sample_rate) : -1;
    const int big_values_end = g->big_values * 2;
    if (sfb_index >= 0 && g->block_type != 2) {
        const uint16_t *sfb = mpeg_layer3_sfb_long[sfb_index];
        int long_band_count = 22;
        int region0_band = g->region0_count + 1;
        int region1_band = g->region0_count + g->region1_count + 2;
        if (region0_band < 1) region0_band = 1;
        if (region1_band <= region0_band) region1_band = region0_band + 1;
        if (region0_band > long_band_count) region0_band = long_band_count;
        if (region1_band > long_band_count) region1_band = long_band_count;
        region_end[0] = sfb[region0_band];
        region_end[1] = sfb[region1_band];
        region_end[2] = big_values_end;
    } else if (sfb_index >= 0 &&
               g->window_switching && g->block_type == 2 &&
               !g->mixed_block) {
        /* Short-block region 0 is fixed at 18 pairs, or 36 at 8 kHz. */
        region_end[0] = hdr->sample_rate == 8000 ? 72 : 36;
        region_end[1] = big_values_end;
        region_end[2] = big_values_end;
    } else if (sfb_index >= 0 && g->mixed_block) {
        int region0_band = g->region0_count + 1;
        int long_band_count = si->n_granules == 2 ? 8 : 6;
        if (region0_band < 1) region0_band = 1;
        if (region0_band > long_band_count)
            region0_band = long_band_count;
        /* Region 0 ends at the mixed block's long/short boundary. */
        region_end[0] =
            mpeg_layer3_sfb_long[sfb_index][region0_band];
        region_end[1] = big_values_end;
        region_end[2] = big_values_end;
    } else {
        /* MPEG-2/2.5 mixed-block geometry still needs its version-specific
         * scalefactor-band mapping. */
        region_end[0] = big_values_end / 3;
        region_end[1] = (big_values_end * 2) / 3;
        region_end[2] = big_values_end;
    }

    for (int region = 0; region < 3; ++region) {
        if (region_end[region] > big_values_end)
            region_end[region] = big_values_end;
        if (region > 0 && region_end[region] < region_end[region - 1])
            region_end[region] = region_end[region - 1];
    }

    for (int region = 0; region < 3; ++region) {
        int table_index = g->window_switching
            ? (region == 0 ? g->table_select[0] : g->table_select[1])
            : g->table_select[region];
        const mpeg_layer3_huffman_table *tbl =
            mpeg_layer3_tables_get_huffman(table_index);
        while (pos < region_end[region] && pos < 576 - 1 &&
               mpeg_layer3_bit_reader_pos(r) < bit_limit) {
            int x, y;
            mpeg_layer3_huffman_decode_pair(r, tbl, &x, &y, bit_limit);
            ix[pos++] = x;
            ix[pos++] = y;
        }
    }

    /* count1 region: quadruples until bits exhausted */
    const mpeg_layer3_huffman_table *count1_tbl =
        mpeg_layer3_tables_get_count1(g->count1table_select);
    while (pos <= 576 - 4 && mpeg_layer3_bit_reader_pos(r) < bit_limit) {
        int v, w, x, y;
        mpeg_layer3_huffman_decode_quad(r, count1_tbl, &v, &w, &x, &y,
                                        bit_limit);
        ix[pos++] = v; ix[pos++] = w; ix[pos++] = x; ix[pos++] = y;
        if (mpeg_layer3_bit_reader_pos(r) >= bit_limit)
            break;
    }
}

#endif /* MPEG_LAYER3_HUFFMAN_DECODER_H */
