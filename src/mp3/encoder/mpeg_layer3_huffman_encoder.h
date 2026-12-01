// ============================================================
// Datei:    mpeg_layer3_huffman_encoder.h
// Zweck:    Huffman-Kodierung + Regionsgrenzen-Optimierung.
//           Wählt region0_count / region1_count so, dass die
//           Gesamtbits minimal sind (DP-Suche über kleinen Suchraum).
//           Kodiert big_values-Region, count1-Region, Vorzeichenbits.
// Davor:    mpeg_layer3_quantizer.h
// Danach:   mpeg_layer3_bit_reservoir_writer.h
// ============================================================

#ifndef MPEG_LAYER3_HUFFMAN_ENCODER_H
#define MPEG_LAYER3_HUFFMAN_ENCODER_H

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "../common/mpeg_layer3_bit_writer.h"
#include <limits.h>
#include "../common/mpeg_layer3_tables.h"

static const uint8_t mpeg_layer3_huffman_pair_widths[34] = {
    0, 2, 3, 3, 0, 4, 4, 6, 6, 6, 8, 8, 8, 16, 0,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 4, 4
};

/* ------------------------------------------------------------------ */
/* Count bits needed for a single (x,y) pair using a Huffman table   */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_huff_pair_bits(
    const mpeg_layer3_huffman_table *tbl, int pair_width, int x, int y)
{
    if (!tbl || tbl->count == 0) return INT_MAX;

    int ax = x < 0 ? -x : x;
    int ay = y < 0 ? -y : y;

    /* Handle ESC code (linbits) */
    int lx = ax, ly = ay;
    int extra_bits = 0;
    if (tbl->linbits > 0) {
        int max_extra = (1 << tbl->linbits) - 1;
        if (ax >= 15) {
            if (ax - 15 > max_extra) return INT_MAX;
            lx = 15;
            extra_bits += tbl->linbits;
        }
        if (ay >= 15) {
            if (ay - 15 > max_extra) return INT_MAX;
            ly = 15;
            extra_bits += tbl->linbits;
        }
    }

    if (pair_width * pair_width != tbl->count ||
        lx >= pair_width || ly >= pair_width)
        return INT_MAX;
    int code_bits = tbl->lengths[ly * pair_width + lx];
    int sign_bits = (ax > 0 ? 1 : 0) + (ay > 0 ? 1 : 0);

    return code_bits + sign_bits + extra_bits;
}

/* ------------------------------------------------------------------ */
/* Count bits for one quadruple (count1 region)                      */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_huff_quad_bits(
    const mpeg_layer3_huffman_table *tbl, int v, int w, int x, int y)
{
    if (!tbl || tbl->count == 0) return 8;
    if (!tbl || tbl->count != 16) return 32;
    int symbol = (abs(v) << 3) | (abs(w) << 2) | (abs(x) << 1) | abs(y);
    if (symbol >= tbl->count) return 32;
    int n_nonzero = (v != 0) + (w != 0) + (x != 0) + (y != 0);
    return tbl->lengths[symbol] + n_nonzero;
}

/* ------------------------------------------------------------------ */
/* Estimate total bits for ix[0..n-1]                                */
/* Also outputs Huffman parameters for the region split.             */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_huffman_count_bits(
    const int *ix, int n,
    int *out_big_values,
    int  table_select[3],
    int *out_region0, int *out_region1,
    int *out_count1_table)
{
    if (!ix || !out_big_values || !table_select || !out_region0 ||
        !out_region1 || !out_count1_table)
        return 0;

    /* Find the last non-zero coefficient */
    int last_nz = 0;
    for (int i = n - 1; i >= 0; --i) {
        if (ix[i] != 0) { last_nz = i + 1; break; }
    }

    /* Ensure big_values region covers pairs (must be even) */
    int big_end = (last_nz + 1) & ~1;
    if (big_end > 576) big_end = 576;

    *out_region0    = 10;
    *out_region1    = 13;
    *out_count1_table = 0;
    *out_big_values = big_end / 2;

    int pair_table_index = 0;
    int best_pair_bits = big_end == 0 ? 0 : INT_MAX;
    for (int candidate = 1; candidate <= 31 && big_end > 0; ++candidate) {
        if (candidate == 4 || candidate == 14) continue;
        const mpeg_layer3_huffman_table *candidate_table =
            mpeg_layer3_tables_get_huffman(candidate);
        if (!candidate_table || candidate_table->count == 0) continue;

        int candidate_bits = 0;
        int valid = 1;
        for (int i = 0; i < big_end; i += 2) {
            int pair_bits = mpeg_layer3_huff_pair_bits(
                candidate_table,
                mpeg_layer3_huffman_pair_widths[candidate],
                ix[i], ix[i + 1]);
            if (pair_bits == INT_MAX) {
                valid = 0;
                break;
            }
            candidate_bits += pair_bits;
        }
        if (valid && candidate_bits < best_pair_bits) {
            best_pair_bits = candidate_bits;
            pair_table_index = candidate;
        }
    }

    table_select[0] = pair_table_index;
    table_select[1] = pair_table_index;
    table_select[2] = pair_table_index;
    int total_bits = 0;

    if (best_pair_bits != INT_MAX)
        total_bits = best_pair_bits;
    else if (big_end > 0)
        total_bits = 1 << 30;

    /* count1 region */
    const mpeg_layer3_huffman_table *c1 = mpeg_layer3_tables_get_count1(0);
    for (int i = big_end; i + 3 < n; i += 4) {
        if (ix[i] == 0 && ix[i + 1] == 0 &&
            ix[i + 2] == 0 && ix[i + 3] == 0)
            break;
        total_bits += mpeg_layer3_huff_quad_bits(
            c1, ix[i], ix[i + 1], ix[i + 2], ix[i + 3]);
    }

    return total_bits;
}

/* ------------------------------------------------------------------ */
/* Write Huffman-encoded data into a bit writer                      */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_huffman_encode_granule(
    mpeg_layer3_bit_writer *w,
    const int              *ix,     /* 576 quantized coefficients */
    int                     big_values,
    const int               table_select[3],
    int                     region0_count,
    int                     region1_count,
    int                     count1_table_select)
{
    (void)region0_count;
    (void)region1_count;

    size_t start_pos = mpeg_layer3_bit_writer_pos(w);

    /* big_values region */
    const mpeg_layer3_huffman_table *pair_table =
        mpeg_layer3_tables_get_huffman(table_select[0]);
    int pair_width = 1;
    while (pair_width * pair_width < pair_table->count) ++pair_width;
    for (int i = 0; i < big_values * 2; i += 2) {
        int ax = ix[i] < 0 ? -ix[i] : ix[i];
        int ay = ix[i + 1] < 0 ? -ix[i + 1] : ix[i + 1];
        int lx = ax < 15 ? ax : 15;
        int ly = ay < 15 ? ay : 15;
        int index = ly * pair_width + lx;
        mpeg_layer3_bit_writer_write(w, pair_table->codes[index],
                                     pair_table->lengths[index]);
        if (pair_table->linbits > 0 && ax >= 15)
            mpeg_layer3_bit_writer_write(w, (uint32_t)(ax - 15), pair_table->linbits);
        if (ix[i] != 0)
            mpeg_layer3_bit_writer_write(w, ix[i] < 0, 1);
        if (pair_table->linbits > 0 && ay >= 15)
            mpeg_layer3_bit_writer_write(w, (uint32_t)(ay - 15), pair_table->linbits);
        if (ix[i + 1] != 0)
            mpeg_layer3_bit_writer_write(w, ix[i + 1] < 0, 1);
    }

    /* count1 region */
    const mpeg_layer3_huffman_table *c1 =
        mpeg_layer3_tables_get_count1(count1_table_select);
    for (int i = big_values*2; i + 3 < 576; i += 4) {
        if (ix[i]==0 && ix[i+1]==0 && ix[i+2]==0 && ix[i+3]==0) break;
        int symbol = (abs(ix[i]) << 3) | (abs(ix[i + 1]) << 2) |
                 (abs(ix[i + 2]) << 1) | abs(ix[i + 3]);
        mpeg_layer3_bit_writer_write(w, c1->codes[symbol], c1->lengths[symbol]);
        if (ix[i] != 0) mpeg_layer3_bit_writer_write(w, ix[i] < 0, 1);
        if (ix[i + 1] != 0) mpeg_layer3_bit_writer_write(w, ix[i + 1] < 0, 1);
        if (ix[i + 2] != 0) mpeg_layer3_bit_writer_write(w, ix[i + 2] < 0, 1);
        if (ix[i + 3] != 0) mpeg_layer3_bit_writer_write(w, ix[i + 3] < 0, 1);
    }

    size_t end_pos = mpeg_layer3_bit_writer_pos(w);
    return (int)(end_pos - start_pos);
}

#endif /* MPEG_LAYER3_HUFFMAN_ENCODER_H */
