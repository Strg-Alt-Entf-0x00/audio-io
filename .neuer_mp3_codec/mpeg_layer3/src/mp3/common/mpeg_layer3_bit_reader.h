// ============================================================
// Datei:    mpeg_layer3_bit_reader.h
// Zweck:    Zustandsbehafteter Bit-Stream-Reader für die Decoder-Pipeline.
//           Liest einzelne Bits, Nibbles und Felder beliebiger Breite
//           (1–32 Bit) aus einem Byte-Puffer, MSB-first.
// Davor:    — (wird von side_info_parser und allen Huffman/Scalefactor-
//              Stufen des Decoders verwendet)
// Danach:   mpeg_layer3_side_info_parser.h
//           mpeg_layer3_huffman_decoder.h
// ============================================================

#ifndef MPEG_LAYER3_BIT_READER_H
#define MPEG_LAYER3_BIT_READER_H

#include <stddef.h>
#include <stdint.h>
#include <assert.h>

/* ------------------------------------------------------------------ */
/* State struct                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    const uint8_t *buf;   /* pointer to the byte buffer               */
    size_t         len;   /* total length of buffer in bytes          */
    size_t         byte;  /* current byte index                       */
    int            bit;   /* current bit index within byte (7 = MSB) */
} mpeg_layer3_bit_reader;

/* ------------------------------------------------------------------ */
/* Initialise                                                         */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_bit_reader_init(
    mpeg_layer3_bit_reader *r,
    const uint8_t          *buf,
    size_t                  len)
{
    r->buf  = buf;
    r->len  = len;
    r->byte = 0;
    r->bit  = 7;
}

/* ------------------------------------------------------------------ */
/* Query                                                              */
/* ------------------------------------------------------------------ */

/* Number of bits remaining in the buffer. */
static inline size_t mpeg_layer3_bit_reader_bits_left(
    const mpeg_layer3_bit_reader *r)
{
    if (r->byte >= r->len) return 0;
    return (r->len - r->byte) * 8u - (size_t)(7 - r->bit);
}

/* Current bit position as a flat index from the start of the buffer. */
static inline size_t mpeg_layer3_bit_reader_pos(
    const mpeg_layer3_bit_reader *r)
{
    return r->byte * 8u + (size_t)(7 - r->bit);
}

/* ------------------------------------------------------------------ */
/* Read n bits (1–32), MSB first.  Returns 0 if buffer exhausted.    */
/* ------------------------------------------------------------------ */

static inline uint32_t mpeg_layer3_bit_reader_read(
    mpeg_layer3_bit_reader *r,
    int                     n)
{
    assert(n >= 1 && n <= 32);
    uint32_t value = 0;
    for (int i = 0; i < n; ++i) {
        if (r->byte >= r->len) break;   /* underflow guard */
        value = (value << 1) | ((r->buf[r->byte] >> r->bit) & 1u);
        if (r->bit == 0) { r->bit = 7; ++r->byte; }
        else             { --r->bit; }
    }
    return value;
}

/* Read a single bit (convenience). */
static inline int mpeg_layer3_bit_reader_read1(mpeg_layer3_bit_reader *r) {
    return (int)mpeg_layer3_bit_reader_read(r, 1);
}

/* ------------------------------------------------------------------ */
/* Skip n bits without returning them.                                */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_bit_reader_skip(
    mpeg_layer3_bit_reader *r,
    int                     n)
{
    assert(n >= 0);
    size_t total_bit = mpeg_layer3_bit_reader_pos(r) + (size_t)n;
    r->byte = total_bit / 8;
    r->bit  = 7 - (int)(total_bit % 8);
    if (r->byte > r->len) r->byte = r->len;  /* clamp to end */
}

/* ------------------------------------------------------------------ */
/* Seek to an absolute bit position.                                  */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_bit_reader_seek(
    mpeg_layer3_bit_reader *r,
    size_t                  bit_pos)
{
    r->byte = bit_pos / 8;
    r->bit  = 7 - (int)(bit_pos % 8);
    if (r->byte > r->len) r->byte = r->len;
}

#endif /* MPEG_LAYER3_BIT_READER_H */
