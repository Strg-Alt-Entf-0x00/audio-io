// ============================================================
// Datei:    mpeg_layer3_bit_reservoir_writer.h
// Zweck:    Bit-Reservoir-Buchhaltung für den Encoder.
//           Berechnet main_data_begin für jeden Frame und
//           respektiert die 511-Byte-Obergrenze.
// Davor:    mpeg_layer3_huffman_encoder.h
// Danach:   mpeg_layer3_bitstream_writer.h
// ============================================================

#ifndef MPEG_LAYER3_BIT_RESERVOIR_WRITER_H
#define MPEG_LAYER3_BIT_RESERVOIR_WRITER_H

#include "../../../include/mpeg_layer3.h"

#define MPEG_LAYER3_RESERVOIR_MAX_BITS (511 * 8)

/*
 * Update reservoir after encoding a frame.
 *
 * bits_in_frame  — bits available in this frame's main_data slot
 *                  = (frame_size - header - side_info) * 8
 * bits_used      — bits actually used by Huffman data
 * reservoir_bits — current reservoir level (in/out)
 *
 * Returns: main_data_begin for the frame header (bytes back into reservoir)
 */
static inline int mpeg_layer3_reservoir_update(
    int  bits_in_frame,
    int  bits_used,
    int *reservoir_bits)
{
    /* How many of the frame's bits come from the reservoir vs. new bits */
    int bits_needed = bits_used;
    int from_frame  = bits_in_frame;

    /* main_data_begin: how far back into the reservoir main_data starts */
    int main_data_begin = 0;

    if (bits_needed > from_frame) {
        /* Need bytes from reservoir */
        int from_res     = bits_needed - from_frame;
        main_data_begin  = (from_res + 7) / 8;
        *reservoir_bits -= from_res;
    }

    /* Any leftover bits in this frame go into the reservoir */
    int leftover = from_frame - bits_needed;
    *reservoir_bits += leftover;

    /* Clamp reservoir to maximum */
    if (*reservoir_bits > MPEG_LAYER3_RESERVOIR_MAX_BITS)
        *reservoir_bits = MPEG_LAYER3_RESERVOIR_MAX_BITS;
    if (*reservoir_bits < 0)
        *reservoir_bits = 0;

    return main_data_begin;
}

/*
 * Compute the frame-size-dependent bit budget for main_data.
 *
 * frame_size_bytes — total frame size in bytes
 * side_info_size   — side info size in bytes
 * crc_enabled      — 1 if CRC present
 */
static inline int mpeg_layer3_reservoir_frame_bit_capacity(
    int frame_size_bytes,
    int side_info_size,
    int crc_enabled)
{
    int overhead = 4 + (crc_enabled ? 2 : 0) + side_info_size;
    return (frame_size_bytes - overhead) * 8;
}

#endif /* MPEG_LAYER3_BIT_RESERVOIR_WRITER_H */
