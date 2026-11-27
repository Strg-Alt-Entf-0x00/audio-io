// ============================================================
// Datei:    mpeg_layer3_frame_header_parser.h
// Zweck:    Findet den 11-Bit-Sync-Word im Byte-Strom und liest
//           alle Header-Felder (Version, Bitrate, Samplerate,
//           Kanalmode, CRC-Flag, Padding etc.) aus den 4 Header-
//           Bytes. Robuste Re-Sync-Logik bei defektem Header.
// Davor:    — (erster Schritt der Decoder-Pipeline)
// Danach:   mpeg_layer3_side_info_parser.h
// ============================================================

#ifndef MPEG_LAYER3_FRAME_HEADER_PARSER_H
#define MPEG_LAYER3_FRAME_HEADER_PARSER_H

#include <stddef.h>
#include <stdint.h>
#include "../../../include/mpeg_layer3.h"
#include "../common/mpeg_layer3_frame_header_format.h"

/* ------------------------------------------------------------------ */
/* Parsed header fields                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    /* MPEG version and basic geometry */
    int mpeg_version;       /* MPEG_VERSION_1 / _2 / _25            */
    int sample_rate;        /* Hz                                   */
    int bitrate_kbps;       /* 0 = free-format                      */
    int n_channels;         /* 1 or 2                               */
    int channel_mode;       /* MPEG_LAYER3_HDR_CH_x                 */
    int mode_extension;     /* 0-3 (joint stereo only)              */

    /* Frame geometry */
    int frame_size;         /* total frame size in bytes            */
    int side_info_size;     /* bytes of side information            */
    int padding;            /* 1 if padding byte added              */

    /* Flags */
    int crc_protected;      /* 1 if CRC present                     */
    int copyright;
    int original;
    int emphasis;           /* 0-3                                  */

    /* Mode extension bits (joint stereo) */
    int ms_stereo;          /* mid/side stereo enabled              */
    int intensity_stereo;   /* intensity stereo enabled             */
} mpeg_layer3_parsed_header;

/* ------------------------------------------------------------------ */
/* Scan forward in `data` for an 11-bit sync word.                   */
/* On success, sets *offset to the byte position of the sync word    */
/* and returns MPEG_LAYER3_OK.                                        */
/* Returns MPEG_LAYER3_ERR_SYNC_LOST if no sync found.               */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_frame_header_find_sync(
    const uint8_t *data,
    size_t         len,
    size_t        *offset)
{
    for (size_t i = 0; i + 3 < len; ++i) {
        /* 11-bit sync: byte 0 = 0xFF, top 3 bits of byte 1 = 0b111 */
        if (data[i] == 0xFF && (data[i+1] & 0xE0u) == 0xE0u) {
            /* Quick sanity: layer bits (17-16 of 32-bit header) must be 01 (Layer III) */
            int layer = (data[i+1] >> 1) & 0x3u;
            if (layer == MPEG_LAYER3_HDR_LAYER_III) {
                *offset = i;
                return MPEG_LAYER3_OK;
            }
        }
    }
    return MPEG_LAYER3_ERR_SYNC_LOST;
}

/* ------------------------------------------------------------------ */
/* Parse 4 header bytes at `data` into `out`.                        */
/* Returns MPEG_LAYER3_OK or MPEG_LAYER3_ERR_CORRUPT.                */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_frame_header_parse(
    const uint8_t           *data,
    size_t                   available,
    mpeg_layer3_parsed_header *out)
{
    if (available < 4) return MPEG_LAYER3_ERR_CORRUPT;

    uint32_t h = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
                 ((uint32_t)data[2] <<  8) |  (uint32_t)data[3];

    int version_id       = (h >> 19) & 0x3;
    int layer            = (h >> 17) & 0x3;
    int protection_bit   = (h >> 16) & 0x1;
    int bitrate_index    = (h >> 12) & 0xF;
    int samplerate_index = (h >> 10) & 0x3;
    int padding          = (h >>  9) & 0x1;
    int channel_mode     = (h >>  6) & 0x3;
    int mode_extension   = (h >>  4) & 0x3;
    int copyright        = (h >>  3) & 0x1;
    int original         = (h >>  2) & 0x1;
    int emphasis         = (h >>  0) & 0x3;

    /* Validate */
    if (version_id == MPEG_VERSION_RES) return MPEG_LAYER3_ERR_CORRUPT;
    if (layer != MPEG_LAYER3_HDR_LAYER_III) return MPEG_LAYER3_ERR_CORRUPT;
    if (bitrate_index == 15)               return MPEG_LAYER3_ERR_CORRUPT;
    if (samplerate_index == 3)             return MPEG_LAYER3_ERR_CORRUPT;

    int sample_rate = mpeg_layer3_samplerate_table[version_id][samplerate_index];
    int br_row      = mpeg_layer3_bitrate_row(version_id);
    int bitrate     = mpeg_layer3_bitrate_table[br_row][bitrate_index];

    out->mpeg_version     = version_id;
    out->sample_rate      = sample_rate;
    out->bitrate_kbps     = bitrate;
    out->n_channels       = (channel_mode == MPEG_LAYER3_HDR_CH_MONO) ? 1 : 2;
    out->channel_mode     = channel_mode;
    out->mode_extension   = mode_extension;
    out->padding          = padding;
    out->crc_protected    = (protection_bit == 0) ? 1 : 0;
    out->copyright        = copyright;
    out->original         = original;
    out->emphasis         = emphasis;

    /* Joint-stereo mode extension bits */
    out->ms_stereo        = (channel_mode == MPEG_LAYER3_HDR_CH_JOINT_STEREO) ?
                            ((mode_extension >> 1) & 1) : 0;
    out->intensity_stereo = (channel_mode == MPEG_LAYER3_HDR_CH_JOINT_STEREO) ?
                            ((mode_extension >> 0) & 1) : 0;

    /* MPEG-1 has 1152 samples/frame; MPEG-2/2.5 has 576. */
    if (bitrate > 0 && sample_rate > 0) {
        int coefficient = (version_id == MPEG_VERSION_1) ? 144 : 72;
        out->frame_size = (coefficient * bitrate * 1000 / sample_rate) + padding;
    } else {
        out->frame_size = 0;  /* free-format: caller must determine */
    }

    /* Side-info size */
    if (version_id == MPEG_VERSION_1) {
        out->side_info_size = (out->n_channels == 1) ?
            MPEG_LAYER3_SIDE_INFO_SIZE_MPEG1_MONO :
            MPEG_LAYER3_SIDE_INFO_SIZE_MPEG1_STEREO;
    } else {
        out->side_info_size = (out->n_channels == 1) ?
            MPEG_LAYER3_SIDE_INFO_SIZE_MPEG2_MONO :
            MPEG_LAYER3_SIDE_INFO_SIZE_MPEG2_STEREO;
    }

    return MPEG_LAYER3_OK;
}

#endif /* MPEG_LAYER3_FRAME_HEADER_PARSER_H */
