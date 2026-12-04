// ============================================================
// Datei:    mpeg_layer3_bit_writer.h
// Zweck:    Zustandsbehafteter Bit-Stream-Writer für die Encoder-Pipeline.
//           Schreibt einzelne Bits und Felder beliebiger Breite (1–32 Bit)
//           in einen Byte-Puffer, MSB-first.
// Davor:    — (wird von bitstream_writer und huffman_encoder genutzt)
// Danach:   mpeg_layer3_bitstream_writer.h
//           mpeg_layer3_huffman_encoder.h
// ============================================================

#ifndef MPEG_LAYER3_BIT_WRITER_H
#define MPEG_LAYER3_BIT_WRITER_H

#include <stddef.h>
#include <stdint.h>
#include <assert.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* State struct                                                        */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *buf;     /* pointer to the output buffer                 */
    size_t   cap;     /* capacity in bytes                            */
    size_t   byte;    /* current byte index                           */
    int      bit;     /* next free bit index (7 = MSB of byte)       */
    int      overflow; /* set to 1 if a write exceeded capacity       */
} mpeg_layer3_bit_writer;

/* ------------------------------------------------------------------ */
/* Initialise (zeroes the entire buffer)                              */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_bit_writer_init(
    mpeg_layer3_bit_writer *w,
    uint8_t                *buf,
    size_t                  cap)
{
    memset(buf, 0, cap);
    w->buf      = buf;
    w->cap      = cap;
    w->byte     = 0;
    w->bit      = 7;
    w->overflow = 0;
}

/* ------------------------------------------------------------------ */
/* Query                                                              */
/* ------------------------------------------------------------------ */

/* Total bits written so far. */
static inline size_t mpeg_layer3_bit_writer_pos(
    const mpeg_layer3_bit_writer *w)
{
    return w->byte * 8u + (size_t)(7 - w->bit);
}

/* Bytes fully or partially filled. */
static inline size_t mpeg_layer3_bit_writer_bytes_used(
    const mpeg_layer3_bit_writer *w)
{
    return w->byte + (w->bit < 7 ? 1u : 0u);
}

/* ------------------------------------------------------------------ */
/* Write n bits (1–32), MSB first.                                    */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_bit_writer_write(
    mpeg_layer3_bit_writer *w,
    uint32_t                value,
    int                     n)
{
    assert(n >= 1 && n <= 32);
    if (n < 32) value &= (1u << n) - 1u;
    int rem = n;
    while (rem > 0) {
        if (w->byte >= w->cap) { w->overflow = 1; return; }
        int avail = w->bit + 1;
        if (rem >= avail) {
            int shift = rem - avail;
            w->buf[w->byte] |= (uint8_t)(value >> shift);
            rem -= avail;
            if (rem > 0) value &= (1u << rem) - 1u;
            w->bit = 7;
            ++w->byte;
        } else {
            w->buf[w->byte] |= (uint8_t)(value << (avail - rem));
            w->bit -= rem;
            rem = 0;
        }
    }
}

/* Write a single bit (convenience). */
static inline void mpeg_layer3_bit_writer_write1(
    mpeg_layer3_bit_writer *w, int bit) {
    mpeg_layer3_bit_writer_write(w, (uint32_t)(bit & 1), 1);
}

/* ------------------------------------------------------------------ */
/* Pad with zeros to the next byte boundary.                          */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_bit_writer_align(mpeg_layer3_bit_writer *w) {
    if (w->bit < 7) {
        /* advance to the start of the next byte */
        w->bit = 7;
        ++w->byte;
    }
}

/* ------------------------------------------------------------------ */
/* Seek to an absolute bit position (for rewriting already-written    */
/* fields, e.g. the Xing VBR header).                                */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_bit_writer_seek(
    mpeg_layer3_bit_writer *w,
    size_t                  bit_pos)
{
    w->byte = bit_pos / 8;
    w->bit  = 7 - (int)(bit_pos % 8);
    if (w->byte > w->cap) w->byte = w->cap;
}

#endif /* MPEG_LAYER3_BIT_WRITER_H */
