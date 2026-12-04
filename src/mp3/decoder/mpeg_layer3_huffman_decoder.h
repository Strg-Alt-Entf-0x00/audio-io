// ============================================================
// Datei:    mpeg_layer3_huffman_decoder.h
// Zweck:    Dekodiert die quantisierten Koeffizienten ix[576] aus
//           dem main_data-Bit-Stream mittels zweistufiger O(1)-LUTs
//           (9-Bit-Root + Subtables, vor-entpackte x/y-Paare)
//           und lokalem 64-Bit-Bitpuffer mit BSWAP-Refill.
// Davor:    mpeg_layer3_scalefactor_decoder.h
// Danach:   mpeg_layer3_requantizer.h
// ============================================================

#ifndef MPEG_LAYER3_HUFFMAN_DECODER_H
#define MPEG_LAYER3_HUFFMAN_DECODER_H

#include <stdint.h>
#include <string.h>
#include "../common/mpeg_layer3_bit_reader.h"
#include "../common/mpeg_layer3_scalefactor_bands.h"
#include "../common/mpeg_layer3_tables.h"
#include "mpeg_layer3_side_info_parser.h"

#if defined(_MSC_VER)
#  include <intrin.h>
#  include <stdlib.h>
#endif

/* ------------------------------------------------------------------ */
/* Two-level O(1) lookup tables for MP3 Huffman tables 0..31          */
/* Leaf entry (bit15 == 0): (len << 10) | (y << 4) | x                */
/* Subtable pointer (bit15 == 1): 0x8000 | sub_id                     */
/* ------------------------------------------------------------------ */

#define MPEG_LAYER3_HUFF_LUT_BITS  9
#define MPEG_LAYER3_HUFF_LUT_SIZE  (1 << MPEG_LAYER3_HUFF_LUT_BITS)
#define MPEG_LAYER3_HUFF_MAX_SUBS  1024
#define MPEG_LAYER3_HUFF_SUB_POOL  8192

typedef struct {
    uint16_t lut[MPEG_LAYER3_HUFF_LUT_SIZE];
    uint8_t  width;
    uint8_t  linbits;
} mpeg_layer3_huff_fast_table;

typedef struct {
    uint16_t offset;
    uint8_t  bits;
} mpeg_layer3_huff_sub_meta;

typedef struct {
    mpeg_layer3_huff_fast_table tables[32];
    mpeg_layer3_huff_sub_meta   subs[MPEG_LAYER3_HUFF_MAX_SUBS];
    uint16_t                    sub_pool[MPEG_LAYER3_HUFF_SUB_POOL];
    uint8_t                     count1_a_lut[64]; /* (len << 4) | sym */
} mpeg_layer3_huff_lut_bank;

static mpeg_layer3_huff_lut_bank g_mpeg_layer3_huff_bank;
#if defined(_MSC_VER)
static volatile long g_mpeg_layer3_huff_bank_state = 0;
#else
static int g_mpeg_layer3_huff_bank_state = 0;
#endif

static inline void mpeg_layer3_huff_lut_ensure_init(void) {
#if defined(_MSC_VER)
    if (InterlockedCompareExchange(&g_mpeg_layer3_huff_bank_state, 0, 0) == 2)
        return;
    if (InterlockedCompareExchange(&g_mpeg_layer3_huff_bank_state, 1, 0) != 0) {
        while (InterlockedCompareExchange(&g_mpeg_layer3_huff_bank_state, 0, 0) != 2) {}
        return;
    }
#else
    if (__atomic_load_n(&g_mpeg_layer3_huff_bank_state, __ATOMIC_ACQUIRE) == 2)
        return;
    int expected = 0;
    if (!__atomic_compare_exchange_n(
            &g_mpeg_layer3_huff_bank_state, &expected, 1, 0,
            __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        while (__atomic_load_n(&g_mpeg_layer3_huff_bank_state, __ATOMIC_ACQUIRE) != 2) {}
        return;
    }
#endif

    memset(&g_mpeg_layer3_huff_bank, 0, sizeof(g_mpeg_layer3_huff_bank));
    uint32_t sub_count = 0;
    uint32_t pool_used = 0;

    for (int t = 0; t < 32; ++t) {
        mpeg_layer3_huff_fast_table *ft = &g_mpeg_layer3_huff_bank.tables[t];
        const mpeg_layer3_huffman_table *tbl = mpeg_layer3_tables_get_huffman(t);
        if (!tbl || !tbl->codes || !tbl->lengths || tbl->count <= 0)
            continue;
        int w = 0;
        while (w * w < tbl->count) ++w;
        if (w * w != tbl->count) continue;
        ft->width = (uint8_t)w;
        ft->linbits = (uint8_t)tbl->linbits;

        uint8_t prefix_max_rem[MPEG_LAYER3_HUFF_LUT_SIZE];
        memset(prefix_max_rem, 0, sizeof(prefix_max_rem));

        for (int i = 0; i < tbl->count; ++i) {
            int len = tbl->lengths[i];
            if (len <= 0) continue;
            int x = i % w;
            int y = i / w;
            if (len <= MPEG_LAYER3_HUFF_LUT_BITS) {
                int shift = MPEG_LAYER3_HUFF_LUT_BITS - len;
                uint32_t base = tbl->codes[i] << shift;
                uint32_t fill = 1u << shift;
                uint16_t entry = (uint16_t)((len << 10) | (y << 4) | x);
                for (uint32_t f = 0; f < fill; ++f)
                    ft->lut[base | f] = entry;
            } else {
                int rem = len - MPEG_LAYER3_HUFF_LUT_BITS;
                uint32_t pfx = tbl->codes[i] >> rem;
                if ((uint8_t)rem > prefix_max_rem[pfx])
                    prefix_max_rem[pfx] = (uint8_t)rem;
            }
        }

        /* Allocate compact secondary tables for all long prefixes */
        for (uint32_t pfx = 0; pfx < MPEG_LAYER3_HUFF_LUT_SIZE; ++pfx) {
            uint8_t sbits = prefix_max_rem[pfx];
            if (sbits == 0) continue;
            uint32_t ssize = 1u << sbits;
            if (sub_count >= MPEG_LAYER3_HUFF_MAX_SUBS ||
                pool_used + ssize > MPEG_LAYER3_HUFF_SUB_POOL)
                continue;
            uint32_t sid = sub_count++;
            g_mpeg_layer3_huff_bank.subs[sid].offset = (uint16_t)pool_used;
            g_mpeg_layer3_huff_bank.subs[sid].bits   = sbits;
            ft->lut[pfx] = (uint16_t)(0x8000u | sid);
            pool_used += ssize;
        }

        /* Populate secondary tables with pre-unpacked (len, y, x) */
        for (int i = 0; i < tbl->count; ++i) {
            int len = tbl->lengths[i];
            if (len <= MPEG_LAYER3_HUFF_LUT_BITS) continue;
            int rem = len - MPEG_LAYER3_HUFF_LUT_BITS;
            uint32_t pfx = tbl->codes[i] >> rem;
            uint16_t root = ft->lut[pfx];
            if ((root & 0x8000u) == 0) continue;
            uint32_t sid = root & 0x7FFFu;
            uint8_t sbits = g_mpeg_layer3_huff_bank.subs[sid].bits;
            uint16_t *sub = g_mpeg_layer3_huff_bank.sub_pool +
                            g_mpeg_layer3_huff_bank.subs[sid].offset;
            int shift = (int)sbits - rem;
            uint32_t suffix = tbl->codes[i] & ((1u << rem) - 1u);
            uint32_t base = suffix << shift;
            uint32_t fill = 1u << shift;
            int x = i % w;
            int y = i / w;
            uint16_t entry = (uint16_t)((len << 10) | (y << 4) | x);
            for (uint32_t f = 0; f < fill; ++f)
                sub[base | f] = entry;
        }
    }

    const mpeg_layer3_huffman_table *c1a = mpeg_layer3_tables_get_count1(0);
    if (c1a && c1a->codes && c1a->lengths && c1a->count == 16) {
        for (int i = 0; i < 16; ++i) {
            int len = c1a->lengths[i];
            if (len > 0 && len <= 6) {
                int shift = 6 - len;
                uint32_t base = c1a->codes[i] << shift;
                uint32_t fill = 1u << shift;
                uint8_t entry = (uint8_t)((len << 4) | i);
                for (uint32_t f = 0; f < fill; ++f)
                    g_mpeg_layer3_huff_bank.count1_a_lut[base | f] = entry;
            }
        }
    }

#if defined(_MSC_VER)
    InterlockedExchange(&g_mpeg_layer3_huff_bank_state, 2);
#else
    __atomic_store_n(&g_mpeg_layer3_huff_bank_state, 2, __ATOMIC_RELEASE);
#endif
}

/* ------------------------------------------------------------------ */
/* Legacy single-symbol helpers (retained for API compatibility)      */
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

/* ------------------------------------------------------------------ */
/* Fast local 64-bit MSB-first bit cache with 64-bit BSWAP refill     */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *buf;
    size_t         len;
    size_t         next_byte;
    size_t         bit_pos;
    size_t         bit_limit;
    uint64_t       bits;
    int            cnt;
} mpeg_layer3_fast_br;

static inline uint64_t mpeg_layer3_load_be64(const uint8_t *p) {
#if (defined(__GNUC__) || defined(__clang__)) && \
    defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    uint64_t v;
    memcpy(&v, p, 8);
    return __builtin_bswap64(v);
#elif defined(_MSC_VER)
    uint64_t v;
    memcpy(&v, p, 8);
    return _byteswap_uint64(v);
#else
    return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) |
           ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) |
           ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
           ((uint64_t)p[6] <<  8) |  (uint64_t)p[7];
#endif
}

static inline uint32_t mpeg_layer3_load_be32(const uint8_t *p) {
#if (defined(__GNUC__) || defined(__clang__)) && \
    defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    uint32_t v;
    memcpy(&v, p, 4);
    return __builtin_bswap32(v);
#elif defined(_MSC_VER)
    uint32_t v;
    memcpy(&v, p, 4);
    return _byteswap_ulong(v);
#else
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] <<  8) |  (uint32_t)p[3];
#endif
}

static inline void mpeg_layer3_fast_br_refill(mpeg_layer3_fast_br *br) {
    if (br->cnt <= 32 && br->next_byte + 4 <= br->len) {
        uint32_t w = mpeg_layer3_load_be32(br->buf + br->next_byte);
        br->bits |= (uint64_t)w << (32 - br->cnt);
        br->cnt += 32;
        br->next_byte += 4;
    }
    while (br->cnt <= 56 && br->next_byte < br->len) {
        br->bits |= (uint64_t)br->buf[br->next_byte++] << (56 - br->cnt);
        br->cnt += 8;
    }
}

static inline void mpeg_layer3_fast_br_init(
    mpeg_layer3_fast_br          *br,
    const mpeg_layer3_bit_reader *r,
    size_t                        bit_limit)
{
    size_t cur_pos = mpeg_layer3_bit_reader_pos(r);
    size_t max_bits = r->len * 8u;
    if (bit_limit > max_bits) bit_limit = max_bits;
    br->buf       = r->buf;
    br->len       = r->len;
    br->bit_pos   = cur_pos;
    br->bit_limit = bit_limit;
    br->bits      = 0;
    br->cnt       = 0;
    br->next_byte = r->byte;
    if (r->byte < r->len) {
        int skip = 7 - r->bit;
        uint8_t first = (uint8_t)(r->buf[r->byte] << skip);
        int avail = 8 - skip;
        br->bits = (uint64_t)first << 56;
        br->cnt  = avail;
        br->next_byte = r->byte + 1;
        mpeg_layer3_fast_br_refill(br);
    }
}

static inline uint32_t mpeg_layer3_fast_br_peek(
    const mpeg_layer3_fast_br *br, int n)
{
    return (uint32_t)(br->bits >> (64 - n));
}

static inline void mpeg_layer3_fast_br_consume(
    mpeg_layer3_fast_br *br, int n)
{
    br->bits    <<= n;
    br->cnt      -= n;
    br->bit_pos  += (size_t)n;
}

static inline uint32_t mpeg_layer3_fast_br_read(
    mpeg_layer3_fast_br *br, int n)
{
    uint32_t v = (uint32_t)(br->bits >> (64 - n));
    br->bits    <<= n;
    br->cnt      -= n;
    br->bit_pos  += (size_t)n;
    return v;
}

/* ------------------------------------------------------------------ */
/* Decode all ix[576] for one granule/channel                         */
/* Returns nonzero_end (indices [0..nonzero_end-1] are written).      */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_huffman_decode_fast(
    mpeg_layer3_bit_reader             *r,
    const mpeg_layer3_parsed_side_info *si,
    const mpeg_layer3_parsed_header    *hdr,
    int                                 gr,
    int                                 ch,
    int                                *ix,
    size_t                              bit_limit)
{
    mpeg_layer3_huff_lut_ensure_init();
    const mpeg_layer3_granule_side_info *g = &si->gr[gr][ch];

    int pos = 0;
    int region_end[3];
    int sfb_index = hdr ? mpeg_layer3_sfb_index(hdr->sample_rate) : -1;
    const int big_values_end = g->big_values * 2;
    if (sfb_index >= 0 && g->block_type != 2) {
        const uint16_t *sfb = mpeg_layer3_sfb_long[sfb_index];
        int region0_band = g->region0_count + 1;
        int region1_band = g->region0_count + g->region1_count + 2;
        if (region0_band < 1) region0_band = 1;
        if (region1_band <= region0_band) region1_band = region0_band + 1;
        if (region0_band > 22) region0_band = 22;
        if (region1_band > 22) region1_band = 22;
        region_end[0] = sfb[region0_band];
        region_end[1] = sfb[region1_band];
        region_end[2] = big_values_end;
    } else if (sfb_index >= 0 &&
               g->window_switching && g->block_type == 2 &&
               !g->mixed_block) {
        region_end[0] = hdr->sample_rate == 8000 ? 72 : 36;
        region_end[1] = big_values_end;
        region_end[2] = big_values_end;
    } else if (sfb_index >= 0 && g->mixed_block) {
        int region0_band = g->region0_count + 1;
        int long_band_count = si->n_granules == 2 ? 8 : 6;
        if (region0_band < 1) region0_band = 1;
        if (region0_band > long_band_count) region0_band = long_band_count;
        region_end[0] = mpeg_layer3_sfb_long[sfb_index][region0_band];
        region_end[1] = big_values_end;
        region_end[2] = big_values_end;
    } else {
        region_end[0] = big_values_end / 3;
        region_end[1] = (big_values_end * 2) / 3;
        region_end[2] = big_values_end;
    }

    for (int region = 0; region < 3; ++region) {
        if (region_end[region] > big_values_end)
            region_end[region] = big_values_end;
        if (region_end[region] > 576)
            region_end[region] = 576;
        if (region > 0 && region_end[region] < region_end[region - 1])
            region_end[region] = region_end[region - 1];
    }

    const uint8_t *const buf = r->buf;
    const size_t buf_len = r->len;
    const size_t max_bits = buf_len * 8u;
    if (bit_limit > max_bits) bit_limit = max_bits;
    size_t bit_pos = mpeg_layer3_bit_reader_pos(r);

    const mpeg_layer3_huff_sub_meta *const subs = g_mpeg_layer3_huff_bank.subs;
    const uint16_t *const sub_pool = g_mpeg_layer3_huff_bank.sub_pool;

    for (int region = 0; region < 3; ++region) {
        int end = region_end[region];
        if (pos >= end) continue;
        int table_index = g->window_switching
            ? (region == 0 ? g->table_select[0] : g->table_select[1])
            : g->table_select[region];

        if (table_index <= 0 || table_index >= 32) {
            int pairs = (end - pos) & ~1;
            if (pairs > 0) {
                memset(ix + pos, 0, (size_t)pairs * sizeof(int));
                pos += pairs;
            }
            continue;
        }

        const mpeg_layer3_huff_fast_table *ft =
            &g_mpeg_layer3_huff_bank.tables[table_index];
        const int linbits = ft->linbits;
        if (ft->width == 0) {
            int pairs = (end - pos) & ~1;
            if (pairs > 0) {
                memset(ix + pos, 0, (size_t)pairs * sizeof(int));
                pos += pairs;
            }
            continue;
        }

        const uint16_t *const lut = ft->lut;

        /* Zero-refill fast path: single 64-bit BSWAP load gives 57..64 valid bits */
        if (linbits == 0) {
            /* Unrolled 2 pairs per 64-bit load (max 2*(19+2)=42 <= 57 bits!) */
            while (pos + 3 < end && bit_pos + 44u <= bit_limit && bit_pos + 64u <= max_bits) {
                uint64_t bits = mpeg_layer3_load_be64(buf + (bit_pos >> 3)) << (bit_pos & 7u);
                size_t used = 0;

                uint16_t e0 = lut[bits >> (64 - MPEG_LAYER3_HUFF_LUT_BITS)];
                if (e0 & 0x8000u) {
                    const mpeg_layer3_huff_sub_meta *sm = &subs[e0 & 0x7FFFu];
                    uint32_t sidx = (uint32_t)((bits << MPEG_LAYER3_HUFF_LUT_BITS) >> (64 - sm->bits));
                    e0 = sub_pool[sm->offset + sidx];
                }
                if (e0 == 0) {
                    bit_pos = bit_limit;
                    ix[pos++] = 0; ix[pos++] = 0;
                    break;
                }
                int len0 = e0 >> 10;
                bits <<= len0; used += (size_t)len0;
                int x0 = e0 & 0xF;
                int y0 = (e0 >> 4) & 0xF;
                if (x0) { int s = (int)((int64_t)bits >> 63); x0 = (x0 ^ s) - s; bits <<= 1; ++used; }
                if (y0) { int s = (int)((int64_t)bits >> 63); y0 = (y0 ^ s) - s; bits <<= 1; ++used; }
                ix[pos++] = x0;
                ix[pos++] = y0;

                uint16_t e1 = lut[bits >> (64 - MPEG_LAYER3_HUFF_LUT_BITS)];
                if (e1 & 0x8000u) {
                    const mpeg_layer3_huff_sub_meta *sm = &subs[e1 & 0x7FFFu];
                    uint32_t sidx = (uint32_t)((bits << MPEG_LAYER3_HUFF_LUT_BITS) >> (64 - sm->bits));
                    e1 = sub_pool[sm->offset + sidx];
                }
                if (e1 == 0) {
                    bit_pos = bit_limit;
                    ix[pos++] = 0; ix[pos++] = 0;
                    break;
                }
                int len1 = e1 >> 10;
                bits <<= len1; used += (size_t)len1;
                int x1 = e1 & 0xF;
                int y1 = (e1 >> 4) & 0xF;
                if (x1) { int s = (int)((int64_t)bits >> 63); x1 = (x1 ^ s) - s; bits <<= 1; ++used; }
                if (y1) { int s = (int)((int64_t)bits >> 63); y1 = (y1 ^ s) - s; bits <<= 1; ++used; }
                ix[pos++] = x1;
                ix[pos++] = y1;
                bit_pos += used;
            }
            while (pos + 1 < end && bit_pos + 22u <= bit_limit && bit_pos + 64u <= max_bits) {
                uint64_t bits = mpeg_layer3_load_be64(buf + (bit_pos >> 3)) << (bit_pos & 7u);
                uint16_t entry = lut[bits >> (64 - MPEG_LAYER3_HUFF_LUT_BITS)];
                if (entry & 0x8000u) {
                    const mpeg_layer3_huff_sub_meta *sm = &subs[entry & 0x7FFFu];
                    uint32_t sidx = (uint32_t)((bits << MPEG_LAYER3_HUFF_LUT_BITS) >> (64 - sm->bits));
                    entry = sub_pool[sm->offset + sidx];
                }
                if (entry == 0) {
                    bit_pos = bit_limit;
                    ix[pos++] = 0; ix[pos++] = 0;
                    break;
                }
                int len = entry >> 10;
                bits <<= len;
                size_t used = (size_t)len;
                int x = entry & 0xF;
                int y = (entry >> 4) & 0xF;
                if (x) { int s = (int)((int64_t)bits >> 63); x = (x ^ s) - s; bits <<= 1; ++used; }
                if (y) { int s = (int)((int64_t)bits >> 63); y = (y ^ s) - s; bits <<= 1; ++used; }
                bit_pos += used;
                ix[pos++] = x;
                ix[pos++] = y;
            }
        } else {
            /* Max bits per pair: 19 + 13 + 1 + 13 + 1 = 47 <= 57 bits! */
            while (pos + 1 < end && bit_pos + 48u <= bit_limit && bit_pos + 64u <= max_bits) {
                uint64_t bits = mpeg_layer3_load_be64(buf + (bit_pos >> 3)) << (bit_pos & 7u);
                uint16_t entry = lut[bits >> (64 - MPEG_LAYER3_HUFF_LUT_BITS)];
                if (entry & 0x8000u) {
                    const mpeg_layer3_huff_sub_meta *sm = &subs[entry & 0x7FFFu];
                    uint32_t sidx = (uint32_t)((bits << MPEG_LAYER3_HUFF_LUT_BITS) >> (64 - sm->bits));
                    entry = sub_pool[sm->offset + sidx];
                }
                if (entry == 0) {
                    bit_pos = bit_limit;
                    ix[pos++] = 0; ix[pos++] = 0;
                    break;
                }
                int len = entry >> 10;
                bits <<= len;
                size_t used = (size_t)len;
                int x = entry & 0xF;
                int y = (entry >> 4) & 0xF;
                if (x == 15) {
                    x += (int)(bits >> (64 - linbits));
                    bits <<= linbits; used += (size_t)linbits;
                }
                if (x) { int s = (int)((int64_t)bits >> 63); x = (x ^ s) - s; bits <<= 1; ++used; }
                if (y == 15) {
                    y += (int)(bits >> (64 - linbits));
                    bits <<= linbits; used += (size_t)linbits;
                }
                if (y) { int s = (int)((int64_t)bits >> 63); y = (y ^ s) - s; bits <<= 1; ++used; }
                bit_pos += used;
                ix[pos++] = x;
                ix[pos++] = y;
            }
        }

        /* Safe tail loop near bit_limit or end of buffer */
        if (pos + 1 < end && bit_pos < bit_limit) {
            mpeg_layer3_bit_reader_seek(r, bit_pos);
            mpeg_layer3_fast_br br;
            mpeg_layer3_fast_br_init(&br, r, bit_limit);
            while (pos + 1 < end && br.bit_pos < br.bit_limit) {
                if (br.cnt < 32) mpeg_layer3_fast_br_refill(&br);
                size_t rem = br.bit_limit - br.bit_pos;

                uint16_t entry = lut[br.bits >> (64 - MPEG_LAYER3_HUFF_LUT_BITS)];
                if (entry & 0x8000u) {
                    const mpeg_layer3_huff_sub_meta *sm = &subs[entry & 0x7FFFu];
                    uint32_t sidx = (uint32_t)((br.bits << MPEG_LAYER3_HUFF_LUT_BITS) >> (64 - sm->bits));
                    entry = sub_pool[sm->offset + sidx];
                }
                int len = entry >> 10;
                if (entry == 0 || (size_t)len > rem) {
                    br.bit_pos = br.bit_limit;
                    ix[pos++] = 0; ix[pos++] = 0;
                    break;
                }
                mpeg_layer3_fast_br_consume(&br, len);

                int x = entry & 0xF;
                int y = (entry >> 4) & 0xF;

                if (br.cnt < 32) mpeg_layer3_fast_br_refill(&br);
                if (x == 15 && linbits > 0 && br.bit_pos + (size_t)linbits <= br.bit_limit)
                    x += (int)mpeg_layer3_fast_br_read(&br, linbits);
                if (x != 0 && br.bit_pos < br.bit_limit) {
                    if (mpeg_layer3_fast_br_read(&br, 1)) x = -x;
                }
                if (y == 15 && linbits > 0 && br.bit_pos + (size_t)linbits <= br.bit_limit)
                    y += (int)mpeg_layer3_fast_br_read(&br, linbits);
                if (y != 0 && br.bit_pos < br.bit_limit) {
                    if (mpeg_layer3_fast_br_read(&br, 1)) y = -y;
                }
                ix[pos++] = x;
                ix[pos++] = y;
            }
            bit_pos = br.bit_pos;
        }
    }

    /* count1 region: quadruples until bits exhausted */
    if (g->count1table_select == 0) {
        const uint8_t *const c1lut = g_mpeg_layer3_huff_bank.count1_a_lut;
        while (pos <= 576 - 4 && bit_pos + 12u <= bit_limit && bit_pos + 64u <= max_bits) {
            uint64_t bits = mpeg_layer3_load_be64(buf + (bit_pos >> 3)) << (bit_pos & 7u);
            uint8_t entry = c1lut[bits >> 58];
            int len = entry >> 4;
            if (len == 0) { bit_pos = bit_limit; break; }
            bits <<= len;
            size_t used = (size_t)len;
            int sym = entry & 0xF;
            int v = (sym >> 3) & 1;
            int w = (sym >> 2) & 1;
            int x = (sym >> 1) & 1;
            int y = sym & 1;
            if (v) { int s = (int)((int64_t)bits >> 63); v = (v ^ s) - s; bits <<= 1; ++used; }
            if (w) { int s = (int)((int64_t)bits >> 63); w = (w ^ s) - s; bits <<= 1; ++used; }
            if (x) { int s = (int)((int64_t)bits >> 63); x = (x ^ s) - s; bits <<= 1; ++used; }
            if (y) { int s = (int)((int64_t)bits >> 63); y = (y ^ s) - s; bits <<= 1; ++used; }
            bit_pos += used;
            ix[pos++] = v; ix[pos++] = w; ix[pos++] = x; ix[pos++] = y;
        }
        if (pos <= 576 - 4 && bit_pos < bit_limit) {
            mpeg_layer3_bit_reader_seek(r, bit_pos);
            mpeg_layer3_fast_br br;
            mpeg_layer3_fast_br_init(&br, r, bit_limit);
            while (pos <= 576 - 4 && br.bit_pos < br.bit_limit) {
                if (br.cnt < 16) mpeg_layer3_fast_br_refill(&br);
                size_t rem = br.bit_limit - br.bit_pos;
                uint8_t entry = c1lut[br.bits >> 58];
                int len = entry >> 4;
                if (len == 0 || (size_t)len > rem) {
                    br.bit_pos = br.bit_limit;
                    break;
                }
                int sym = entry & 0xF;
                mpeg_layer3_fast_br_consume(&br, len);

                int v = (sym >> 3) & 1;
                int w = (sym >> 2) & 1;
                int x = (sym >> 1) & 1;
                int y = sym & 1;
                if (v && br.bit_pos < br.bit_limit && mpeg_layer3_fast_br_read(&br, 1)) v = -1;
                if (w && br.bit_pos < br.bit_limit && mpeg_layer3_fast_br_read(&br, 1)) w = -1;
                if (x && br.bit_pos < br.bit_limit && mpeg_layer3_fast_br_read(&br, 1)) x = -1;
                if (y && br.bit_pos < br.bit_limit && mpeg_layer3_fast_br_read(&br, 1)) y = -1;
                ix[pos++] = v; ix[pos++] = w; ix[pos++] = x; ix[pos++] = y;
            }
            bit_pos = br.bit_pos;
        }
    } else {
        /* count1 table B: 4-bit inverted codes (0 -> 1111, ..., 15 -> 0000) */
        while (pos <= 576 - 4 && bit_pos + 10u <= bit_limit && bit_pos + 64u <= max_bits) {
            uint64_t bits = mpeg_layer3_load_be64(buf + (bit_pos >> 3)) << (bit_pos & 7u);
            int sym = (int)((bits >> 60) ^ 0xFu);
            bits <<= 4;
            size_t used = 4;
            int v = (sym >> 3) & 1;
            int w = (sym >> 2) & 1;
            int x = (sym >> 1) & 1;
            int y = sym & 1;
            if (v) { int s = (int)((int64_t)bits >> 63); v = (v ^ s) - s; bits <<= 1; ++used; }
            if (w) { int s = (int)((int64_t)bits >> 63); w = (w ^ s) - s; bits <<= 1; ++used; }
            if (x) { int s = (int)((int64_t)bits >> 63); x = (x ^ s) - s; bits <<= 1; ++used; }
            if (y) { int s = (int)((int64_t)bits >> 63); y = (y ^ s) - s; bits <<= 1; ++used; }
            bit_pos += used;
            ix[pos++] = v; ix[pos++] = w; ix[pos++] = x; ix[pos++] = y;
        }
        if (pos <= 576 - 4 && bit_pos + 4 <= bit_limit) {
            mpeg_layer3_bit_reader_seek(r, bit_pos);
            mpeg_layer3_fast_br br;
            mpeg_layer3_fast_br_init(&br, r, bit_limit);
            while (pos <= 576 - 4 && br.bit_pos + 4 <= br.bit_limit) {
                if (br.cnt < 16) mpeg_layer3_fast_br_refill(&br);
                int sym = (int)(mpeg_layer3_fast_br_read(&br, 4) ^ 0xFu);
                int v = (sym >> 3) & 1;
                int w = (sym >> 2) & 1;
                int x = (sym >> 1) & 1;
                int y = sym & 1;
                if (v && br.bit_pos < br.bit_limit && mpeg_layer3_fast_br_read(&br, 1)) v = -1;
                if (w && br.bit_pos < br.bit_limit && mpeg_layer3_fast_br_read(&br, 1)) w = -1;
                if (x && br.bit_pos < br.bit_limit && mpeg_layer3_fast_br_read(&br, 1)) x = -1;
                if (y && br.bit_pos < br.bit_limit && mpeg_layer3_fast_br_read(&br, 1)) y = -1;
                ix[pos++] = v; ix[pos++] = w; ix[pos++] = x; ix[pos++] = y;
            }
            bit_pos = br.bit_pos;
        }
    }

    mpeg_layer3_bit_reader_seek(r, bit_pos);
    return pos;
}

static inline void mpeg_layer3_huffman_decode(
    mpeg_layer3_bit_reader             *r,
    const mpeg_layer3_parsed_side_info *si,
    const mpeg_layer3_parsed_header    *hdr,
    int                                 gr,
    int                                 ch,
    int                                *ix,
    size_t                              bit_limit)
{
    int pos = mpeg_layer3_huffman_decode_fast(r, si, hdr, gr, ch, ix, bit_limit);
    if (pos < 576)
        memset(ix + pos, 0, (size_t)(576 - pos) * sizeof(int));
}

#endif /* MPEG_LAYER3_HUFFMAN_DECODER_H */
