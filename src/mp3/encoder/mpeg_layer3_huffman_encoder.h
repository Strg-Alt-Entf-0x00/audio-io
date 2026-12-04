// ============================================================
// Datei:    mpeg_layer3_huffman_encoder.h
// Zweck:    ISO/IEC 11172-3 Huffman-Kodierung mit echter
//           3-Regionen-Aufteilung (Long) bzw. 2-Regionen (Switched),
//           optimaler Tabellenwahl pro Region und count1-Kodierung.
// Davor:    mpeg_layer3_quantizer.h
// Danach:   mpeg_layer3_bit_reservoir_writer.h
// ============================================================

#ifndef MPEG_LAYER3_HUFFMAN_ENCODER_H
#define MPEG_LAYER3_HUFFMAN_ENCODER_H

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include "../common/mpeg_layer3_bit_writer.h"
#include "../common/mpeg_layer3_scalefactor_bands.h"
#include "../common/mpeg_layer3_tables.h"

static const uint8_t mpeg_layer3_huffman_pair_widths[34] = {
    0, 2, 3, 3, 0, 4, 4, 6, 6, 6, 8, 8, 8, 16, 0,
    16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16, 16,
    16, 16, 16, 16, 16, 4, 4
};

/* ------------------------------------------------------------------ */
/* Choose optimal Huffman table for non-negative |ix|[start..end)     */
/* Evaluates all 1-3 valid candidate tables in ONE single pass!       */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_huff_best_table_abs_known_max(
    const int *ix_abs, int start, int end, int max_abs, int *out_table)
{
    if (start >= end || max_abs == 0) {
        *out_table = 0;
        return 0;
    }
    if (max_abs > 8206) {
        *out_table = 0;
        return 1 << 26;
    }

    if (max_abs == 1) {
        const uint8_t *l1 = mpeg_layer3_huffman_tables[1].lengths;
        int b = 0;
        for (int i = start; i < end; i += 2) {
            int x = ix_abs[i], y = ix_abs[i + 1];
            b += (int)l1[(y << 1) | x] + x + y;
        }
        *out_table = 1;
        return b;
    }

    if (max_abs == 2) {
        const uint8_t *l2 = mpeg_layer3_huffman_tables[2].lengths;
        const uint8_t *l3 = mpeg_layer3_huffman_tables[3].lengths;
        int b2 = 0, b3 = 0, signs = 0;
        for (int i = start; i < end; i += 2) {
            int x = ix_abs[i], y = ix_abs[i + 1];
            int idx = y * 3 + x;
            b2 += (int)l2[idx];
            b3 += (int)l3[idx];
            signs += (x != 0) + (y != 0);
        }
        if (b3 < b2) { *out_table = 3; return b3 + signs; }
        *out_table = 2; return b2 + signs;
    }

    if (max_abs == 3) {
        const uint8_t *l5 = mpeg_layer3_huffman_tables[5].lengths;
        const uint8_t *l6 = mpeg_layer3_huffman_tables[6].lengths;
        int b5 = 0, b6 = 0, signs = 0;
        for (int i = start; i < end; i += 2) {
            int x = ix_abs[i], y = ix_abs[i + 1];
            int idx = (y << 2) | x;
            b5 += (int)l5[idx];
            b6 += (int)l6[idx];
            signs += (x != 0) + (y != 0);
        }
        if (b6 < b5) { *out_table = 6; return b6 + signs; }
        *out_table = 5; return b5 + signs;
    }

    if (max_abs <= 5) {
        const uint8_t *l7 = mpeg_layer3_huffman_tables[7].lengths;
        const uint8_t *l8 = mpeg_layer3_huffman_tables[8].lengths;
        const uint8_t *l9 = mpeg_layer3_huffman_tables[9].lengths;
        int b7 = 0, b8 = 0, b9 = 0, signs = 0;
        for (int i = start; i < end; i += 2) {
            int x = ix_abs[i], y = ix_abs[i + 1];
            int idx = y * 6 + x;
            b7 += (int)l7[idx];
            b8 += (int)l8[idx];
            b9 += (int)l9[idx];
            signs += (x != 0) + (y != 0);
        }
        int best = b7, tbl = 7;
        if (b8 < best) { best = b8; tbl = 8; }
        if (b9 < best) { best = b9; tbl = 9; }
        *out_table = tbl;
        return best + signs;
    }

    if (max_abs <= 7) {
        const uint8_t *l10 = mpeg_layer3_huffman_tables[10].lengths;
        const uint8_t *l11 = mpeg_layer3_huffman_tables[11].lengths;
        const uint8_t *l12 = mpeg_layer3_huffman_tables[12].lengths;
        int b10 = 0, b11 = 0, b12 = 0, signs = 0;
        for (int i = start; i < end; i += 2) {
            int x = ix_abs[i], y = ix_abs[i + 1];
            int idx = (y << 3) | x;
            b10 += (int)l10[idx];
            b11 += (int)l11[idx];
            b12 += (int)l12[idx];
            signs += (x != 0) + (y != 0);
        }
        int best = b10, tbl = 10;
        if (b11 < best) { best = b11; tbl = 11; }
        if (b12 < best) { best = b12; tbl = 12; }
        *out_table = tbl;
        return best + signs;
    }

    if (max_abs <= 15) {
        const uint8_t *l13 = mpeg_layer3_huffman_tables[13].lengths;
        const uint8_t *l15 = mpeg_layer3_huffman_tables[15].lengths;
        int b13 = 0, b15 = 0, signs = 0;
        for (int i = start; i < end; i += 2) {
            int x = ix_abs[i], y = ix_abs[i + 1];
            int idx = (y << 4) | x;
            b13 += (int)l13[idx];
            b15 += (int)l15[idx];
            signs += (x != 0) + (y != 0);
        }
        if (b15 < b13) { *out_table = 15; return b15 + signs; }
        *out_table = 13; return b13 + signs;
    }

    /* ESC tables: minimal sufficient linbits from Group A (16..23) & Group B (24..31) */
    int ext = max_abs - 15;
    int ta, tb;
    if      (ext <= 1)    ta = 16;
    else if (ext <= 3)    ta = 17;
    else if (ext <= 7)    ta = 18;
    else if (ext <= 15)   ta = 19;
    else if (ext <= 63)   ta = 20;
    else if (ext <= 255)  ta = 21;
    else if (ext <= 1023) ta = 22;
    else                  ta = 23;

    if      (ext <= 15)   tb = 24;
    else if (ext <= 31)   tb = 25;
    else if (ext <= 63)   tb = 26;
    else if (ext <= 127)  tb = 27;
    else if (ext <= 255)  tb = 28;
    else if (ext <= 511)  tb = 29;
    else if (ext <= 2047) tb = 30;
    else                  tb = 31;

    const mpeg_layer3_huffman_table *t_a = &mpeg_layer3_huffman_tables[ta];
    const mpeg_layer3_huffman_table *t_b = &mpeg_layer3_huffman_tables[tb];
    const uint8_t *la = t_a->lengths;
    const uint8_t *lb = t_b->lengths;
    int ba = 0, bb = 0, signs = 0, n_esc = 0;

    for (int i = start; i < end; i += 2) {
        int x = ix_abs[i], y = ix_abs[i + 1];
        int lx = x, ly = y;
        if (x >= 15) { lx = 15; ++n_esc; }
        if (y >= 15) { ly = 15; ++n_esc; }
        int idx = (ly << 4) | lx;
        ba += (int)la[idx];
        bb += (int)lb[idx];
        signs += (x != 0) + (y != 0);
    }
    ba += n_esc * t_a->linbits + signs;
    bb += n_esc * t_b->linbits + signs;
    if (bb < ba) { *out_table = tb; return bb; }
    *out_table = ta; return ba;
}

static inline int mpeg_layer3_huff_best_table_for_range_abs(
    const int *ix_abs, int start, int end, int *out_table)
{
    if (start >= end) {
        *out_table = 0;
        return 0;
    }
    int max_abs = 0;
    for (int i = start; i < end; ++i) {
        int a = ix_abs[i];
        if (a > max_abs) max_abs = a;
    }
    return mpeg_layer3_huff_best_table_abs_known_max(
        ix_abs, start, end, max_abs, out_table);
}

/* ------------------------------------------------------------------ */
/* Exact ISO region boundaries matching decoder & FFmpeg              */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_huff_compute_regions(
    int sample_rate,
    int window_switching,
    int block_type,
    int mixed_block,
    int big_end,
    int region0_count,
    int region1_count,
    int region_end[3])
{
    int sfb_index = mpeg_layer3_sfb_index(sample_rate);
    if (sfb_index < 0) sfb_index = 0;

    if (!window_switching && block_type != 2) {
        const uint16_t *sfb = mpeg_layer3_sfb_long[sfb_index];
        int r0_band = region0_count + 1;
        int r1_band = region0_count + region1_count + 2;
        if (r0_band < 1) r0_band = 1;
        if (r1_band <= r0_band) r1_band = r0_band + 1;
        if (r0_band > 22) r0_band = 22;
        if (r1_band > 22) r1_band = 22;
        region_end[0] = sfb[r0_band];
        region_end[1] = sfb[r1_band];
        region_end[2] = big_end;
    } else if (window_switching && block_type == 2 && !mixed_block) {
        region_end[0] = (sample_rate == 8000) ? 72 : 36;
        region_end[1] = big_end;
        region_end[2] = big_end;
    } else if (window_switching && block_type != 2) {
        const uint16_t *sfb = mpeg_layer3_sfb_long[sfb_index];
        region_end[0] = sfb[8];
        region_end[1] = big_end;
        region_end[2] = big_end;
    } else {
        const uint16_t *sfb = mpeg_layer3_sfb_long[sfb_index];
        int r0_band = region0_count + 1;
        if (r0_band < 1) r0_band = 1;
        if (r0_band > 8) r0_band = 8;
        region_end[0] = sfb[r0_band];
        region_end[1] = big_end;
        region_end[2] = big_end;
    }

    for (int r = 0; r < 3; ++r) {
        if (region_end[r] > big_end) region_end[r] = big_end;
        if (region_end[r] > 576)     region_end[r] = 576;
        if (r > 0 && region_end[r] < region_end[r - 1])
            region_end[r] = region_end[r - 1];
    }
}

/* ------------------------------------------------------------------ */
/* Ultra-fast Huffman bit counter on non-negative |ix_abs[0..n)|      */
/* fast_mode=1: single LAME subdivision (~1 us)                       */
/* fast_mode=0: smart windowed boundary search around subdivision     */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_huffman_count_bits_abs(
    const int *ix_abs, int n,
    int sample_rate,
    int window_switching,
    int block_type,
    int mixed_block,
    int fast_mode,
    int *out_big_values,
    int  table_select[3],
    int *out_region0,
    int *out_region1,
    int *out_count1_table)
{
    /* 1. Find last non-zero bin */
    int last_nz = 0;
    for (int i = n - 1; i >= 0; --i) {
        if (ix_abs[i] != 0) { last_nz = i + 1; break; }
    }

    if (last_nz == 0) {
        *out_big_values = 0;
        table_select[0] = table_select[1] = table_select[2] = 0;
        *out_region0 = (window_switching && block_type == 2 && !mixed_block) ? 8 :
                       (window_switching ? 7 : 0);
        *out_region1 = window_switching ? 36 : 0;
        *out_count1_table = 0;
        return 0;
    }

    /* 2. Partition into big_values (even) + count1 (quads of {0,1}) */
    int big_end = 0;
    for (int i = last_nz - 1; i >= 0; --i) {
        if (ix_abs[i] > 1) {
            big_end = (i + 2) & ~1;
            break;
        }
    }
    if (big_end > n) big_end = n & ~1;

    int count1_quads = (last_nz > big_end) ? ((last_nz - big_end + 3) >> 2) : 0;
    if (big_end + count1_quads * 4 > n) {
        big_end += 2;
        if (big_end > n) big_end = n & ~1;
        count1_quads = (last_nz > big_end) ? ((last_nz - big_end + 3) >> 2) : 0;
    }

    int c1_bits = 0;
    int c1_tbl = 0;
    if (count1_quads > 0) {
        const uint8_t *lens32 = mpeg_layer3_huffman_tables[32].lengths;
        int b0 = 0;
        int signs = 0;
        for (int q = 0; q < count1_quads; ++q) {
            int i = big_end + (q << 2);
            int v = ix_abs[i];
            int w = ix_abs[i + 1];
            int x = ix_abs[i + 2];
            int y = ix_abs[i + 3];
            int sym = (v << 3) | (w << 2) | (x << 1) | y;
            b0 += (int)lens32[sym];
            signs += v + w + x + y;
        }
        int b1 = (count1_quads << 2);
        if (b1 < b0) {
            c1_bits = b1 + signs;
            c1_tbl = 1;
        } else {
            c1_bits = b0 + signs;
            c1_tbl = 0;
        }
    }

    *out_big_values = big_end >> 1;
    *out_count1_table = c1_tbl;

    if (big_end == 0) {
        table_select[0] = table_select[1] = table_select[2] = 0;
        *out_region0 = (window_switching && block_type == 2 && !mixed_block) ? 8 :
                       (window_switching ? 7 : 0);
        *out_region1 = window_switching ? 36 : 0;
        return c1_bits;
    }

    int sfb_index = mpeg_layer3_sfb_index(sample_rate);
    if (sfb_index < 0) sfb_index = 0;

    /* 3. Switched blocks (SHORT / START / STOP): fixed 2-region ISO split */
    if (window_switching || block_type == 2) {
        int r0 = (block_type == 2 && !mixed_block) ? 8 : 7;
        int r1 = 36;
        int reg_end[3];
        mpeg_layer3_huff_compute_regions(
            sample_rate, 1, block_type, mixed_block, big_end, r0, r1, reg_end);
        int t0 = 0, t1 = 0;
        int b0 = mpeg_layer3_huff_best_table_for_range_abs(ix_abs, 0, reg_end[0], &t0);
        int b1 = mpeg_layer3_huff_best_table_for_range_abs(ix_abs, reg_end[0], reg_end[1], &t1);
        table_select[0] = t0;
        table_select[1] = t1;
        table_select[2] = 0;
        *out_region0 = r0;
        *out_region1 = r1;
        return b0 + b1 + c1_bits;
    }

    /* 4. Long blocks (window_switching == 0): 3-region optimization */
    const uint16_t *sfb = mpeg_layer3_sfb_long[sfb_index];

    int max_band = 1;
    while (max_band < 22 && sfb[max_band] < big_end)
        ++max_band;

    static const uint8_t subdv_r0[23] = {
        0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 7, 8, 9, 9
    };
    static const uint8_t subdv_r1[23] = {
        0, 0, 0, 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 6, 6, 6, 7
    };

    int init_r0 = subdv_r0[max_band];
    int init_r1 = subdv_r1[max_band];
    if (init_r0 > 15) init_r0 = 15;
    if (init_r1 > 7)  init_r1 = 7;
    if (init_r0 + init_r1 + 2 > 22) init_r1 = 20 - init_r0;
    if (init_r1 < 0) init_r1 = 0;

    int best_r0 = init_r0;
    int best_r1 = init_r1;
    int e0 = sfb[best_r0 + 1]; if (e0 > big_end) e0 = big_end;
    int e1 = sfb[best_r0 + best_r1 + 2]; if (e1 > big_end) e1 = big_end;
    int bt0 = 0, bt1 = 0, bt2 = 0;
    int best_bits =
        mpeg_layer3_huff_best_table_for_range_abs(ix_abs, 0,  e0, &bt0) +
        mpeg_layer3_huff_best_table_for_range_abs(ix_abs, e0, e1, &bt1) +
        mpeg_layer3_huff_best_table_for_range_abs(ix_abs, e1, big_end, &bt2);

    if (!fast_mode && max_band >= 3) {
        /* Precompute per-SFB max_abs ONCE (eliminates all inner max scans) */
        int sfb_max[22];
        for (int b = 0; b < max_band; ++b) {
            int a = sfb[b];
            int z = sfb[b + 1];
            if (z > big_end) z = big_end;
            int m = 0;
            for (int i = a; i < z; ++i) {
                if (ix_abs[i] > m) m = ix_abs[i];
            }
            sfb_max[b] = m;
        }

        /* Compact ±3 window around LAME subdivision captures >99.8% of full search */
        int r0_lo = init_r0 - 3; if (r0_lo < 0) r0_lo = 0;
        int r0_hi = init_r0 + 3;
        if (r0_hi > max_band - 2) r0_hi = max_band - 2;
        if (r0_hi > 15) r0_hi = 15;

        int r0_cost[16], r0_tbl[16];
        int pref_max = 0;
        for (int b = 0; b < r0_lo; ++b)
            if (sfb_max[b] > pref_max) pref_max = sfb_max[b];
        for (int r0 = r0_lo; r0 <= r0_hi; ++r0) {
            if (sfb_max[r0] > pref_max) pref_max = sfb_max[r0];
            int end0 = sfb[r0 + 1];
            if (end0 > big_end) end0 = big_end;
            r0_cost[r0] = mpeg_layer3_huff_best_table_abs_known_max(
                ix_abs, 0, end0, pref_max, &r0_tbl[r0]);
        }

        int b2_lo = r0_lo + 2;
        int b2_hi = r0_hi + 9;
        if (b2_hi > max_band) b2_hi = max_band;
        if (b2_hi > 22) b2_hi = 22;

        int r2_cost[23], r2_tbl[23];
        int suff_max = 0;
        for (int b = max_band - 1; b >= b2_hi; --b)
            if (sfb_max[b] > suff_max) suff_max = sfb_max[b];
        for (int b2 = b2_hi; b2 >= b2_lo; --b2) {
            if (b2 < max_band && sfb_max[b2] > suff_max) suff_max = sfb_max[b2];
            int st2 = sfb[b2];
            if (st2 >= big_end) {
                r2_cost[b2] = 0;
                r2_tbl[b2] = 0;
            } else {
                r2_cost[b2] = mpeg_layer3_huff_best_table_abs_known_max(
                    ix_abs, st2, big_end, suff_max, &r2_tbl[b2]);
            }
        }

        for (int r0 = r0_lo; r0 <= r0_hi; ++r0) {
            int end0 = sfb[r0 + 1];
            if (end0 >= big_end) break;
            int c0 = r0_cost[r0];
            if (c0 >= best_bits) continue;

            int r1_lo = init_r1 - 3; if (r1_lo < 0) r1_lo = 0;
            int r1_hi = init_r1 + 3; if (r1_hi > 7) r1_hi = 7;
            if (r0 + r1_hi + 2 > 22) r1_hi = 20 - r0;

            int mid_max = 0;
            for (int b = r0 + 1; b < r0 + 1 + r1_lo && b < max_band; ++b)
                if (sfb_max[b] > mid_max) mid_max = sfb_max[b];

            for (int r1 = r1_lo; r1 <= r1_hi; ++r1) {
                int b_add = r0 + 1 + r1;
                if (b_add < max_band && sfb_max[b_add] > mid_max)
                    mid_max = sfb_max[b_add];
                int b2 = r0 + r1 + 2;
                if (b2 > b2_hi) break;
                int c2 = r2_cost[b2];
                if (c0 + c2 >= best_bits) continue;
                int end1 = sfb[b2];
                if (end1 > big_end) end1 = big_end;
                int t1 = 0;
                int c1 = mpeg_layer3_huff_best_table_abs_known_max(
                    ix_abs, end0, end1, mid_max, &t1);
                int tot = c0 + c1 + c2;
                if (tot < best_bits) {
                    best_bits = tot;
                    best_r0 = r0;
                    best_r1 = r1;
                    bt0 = r0_tbl[r0];
                    bt1 = t1;
                    bt2 = r2_tbl[b2];
                }
                if (end1 >= big_end) break;
            }
        }
    }

    table_select[0] = bt0;
    table_select[1] = bt1;
    table_select[2] = bt2;
    *out_region0 = best_r0;
    *out_region1 = best_r1;

    return best_bits + c1_bits;
}

/* Signed-input wrapper for external/legacy callers */
static inline int mpeg_layer3_huffman_count_bits_ex(
    const int *ix, int n,
    int sample_rate,
    int window_switching,
    int block_type,
    int mixed_block,
    int fast_mode,
    int *out_big_values,
    int  table_select[3],
    int *out_region0,
    int *out_region1,
    int *out_count1_table)
{
    int ix_abs[576];
    int lim = n < 576 ? n : 576;
    for (int i = 0; i < lim; ++i)
        ix_abs[i] = ix[i] < 0 ? -ix[i] : ix[i];
    return mpeg_layer3_huffman_count_bits_abs(
        ix_abs, lim, sample_rate, window_switching, block_type, mixed_block,
        fast_mode, out_big_values, table_select, out_region0, out_region1,
        out_count1_table);
}

static inline int mpeg_layer3_huffman_count_bits(
    const int *ix, int n,
    int *out_big_values,
    int  table_select[3],
    int *out_region0, int *out_region1,
    int *out_count1_table)
{
    return mpeg_layer3_huffman_count_bits_ex(
        ix, n, 44100, 0, 0, 0, 0,
        out_big_values, table_select, out_region0, out_region1,
        out_count1_table);
}

/* ------------------------------------------------------------------ */
/* Write Huffman-encoded data into a bit writer (exact region match)  */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_huffman_encode_granule_ex(
    mpeg_layer3_bit_writer *w,
    const int              *ix,     /* 576 quantized coefficients */
    int                     sample_rate,
    int                     window_switching,
    int                     block_type,
    int                     mixed_block,
    int                     big_values,
    const int               table_select[3],
    int                     region0_count,
    int                     region1_count,
    int                     count1_table_select)
{
    size_t start_pos = mpeg_layer3_bit_writer_pos(w);

    const int big_end = big_values * 2;
    int region_end[3];
    mpeg_layer3_huff_compute_regions(
        sample_rate, window_switching, block_type, mixed_block,
        big_end, region0_count, region1_count, region_end);

    int pos = 0;
    for (int r = 0; r < 3; ++r) {
        int end = region_end[r];
        if (pos >= end) continue;
        int tbl_idx = window_switching
            ? (r == 0 ? table_select[0] : table_select[1])
            : table_select[r];
        if (tbl_idx <= 0 || tbl_idx >= 32) {
            pos = end;
            continue;
        }
        const mpeg_layer3_huffman_table *tbl =
            mpeg_layer3_tables_get_huffman(tbl_idx);
        const int width = mpeg_layer3_huffman_pair_widths[tbl_idx];
        const int linbits = tbl->linbits;
        const uint16_t *codes = tbl->codes;
        const uint8_t  *lens  = tbl->lengths;

        if (linbits == 0) {
            for (; pos < end; pos += 2) {
                int x = ix[pos];
                int y = ix[pos + 1];
                int ax = x < 0 ? -x : x;
                int ay = y < 0 ? -y : y;
                int idx = ay * width + ax;
                mpeg_layer3_bit_writer_write(w, codes[idx], lens[idx]);
                if (x != 0) mpeg_layer3_bit_writer_write(w, x < 0, 1);
                if (y != 0) mpeg_layer3_bit_writer_write(w, y < 0, 1);
            }
        } else {
            for (; pos < end; pos += 2) {
                int x = ix[pos];
                int y = ix[pos + 1];
                int ax = x < 0 ? -x : x;
                int ay = y < 0 ? -y : y;
                int lx = ax < 15 ? ax : 15;
                int ly = ay < 15 ? ay : 15;
                int idx = (ly << 4) | lx;
                mpeg_layer3_bit_writer_write(w, codes[idx], lens[idx]);
                if (ax >= 15)
                    mpeg_layer3_bit_writer_write(w, (uint32_t)(ax - 15), linbits);
                if (x != 0)
                    mpeg_layer3_bit_writer_write(w, x < 0, 1);
                if (ay >= 15)
                    mpeg_layer3_bit_writer_write(w, (uint32_t)(ay - 15), linbits);
                if (y != 0)
                    mpeg_layer3_bit_writer_write(w, y < 0, 1);
            }
        }
    }

    /* count1 region: encode up to the last non-zero quad */
    int last_nz = big_end;
    for (int i = 575; i >= big_end; --i) {
        if (ix[i] != 0) { last_nz = i + 1; break; }
    }
    if (last_nz > big_end) {
        int count1_quads = (last_nz - big_end + 3) >> 2;
        if (big_end + count1_quads * 4 > 576)
            count1_quads = (576 - big_end) >> 2;
        const mpeg_layer3_huffman_table *c1 =
            mpeg_layer3_tables_get_count1(count1_table_select);
        const uint16_t *codes = c1->codes;
        const uint8_t  *lens  = c1->lengths;
        for (int q = 0; q < count1_quads; ++q) {
            int i = big_end + q * 4;
            int x0 = ix[i], x1 = ix[i + 1], x2 = ix[i + 2], x3 = ix[i + 3];
            int sym = ((x0 != 0) << 3) | ((x1 != 0) << 2) |
                      ((x2 != 0) << 1) |  (x3 != 0);
            mpeg_layer3_bit_writer_write(w, codes[sym], lens[sym]);
            if (x0 != 0) mpeg_layer3_bit_writer_write(w, x0 < 0, 1);
            if (x1 != 0) mpeg_layer3_bit_writer_write(w, x1 < 0, 1);
            if (x2 != 0) mpeg_layer3_bit_writer_write(w, x2 < 0, 1);
            if (x3 != 0) mpeg_layer3_bit_writer_write(w, x3 < 0, 1);
        }
    }

    size_t end_pos = mpeg_layer3_bit_writer_pos(w);
    return (int)(end_pos - start_pos);
}

static inline int mpeg_layer3_huffman_encode_granule(
    mpeg_layer3_bit_writer *w,
    const int              *ix,
    int                     big_values,
    const int               table_select[3],
    int                     region0_count,
    int                     region1_count,
    int                     count1_table_select)
{
    return mpeg_layer3_huffman_encode_granule_ex(
        w, ix, 44100, 0, 0, 0,
        big_values, table_select, region0_count, region1_count,
        count1_table_select);
}

#endif /* MPEG_LAYER3_HUFFMAN_ENCODER_H */
