// ============================================================
// Datei:    mpeg_layer3_frame_header_format.h
// Zweck:    Lookup-Tabellen und Konstanten für Frame-Header-Felder:
//           MPEG-Version, Bitrate-Index, Samplerate-Index, Kanal-Modi.
//           Rein statische Daten, keine Logik.
// Davor:    — (Fundament, wird von parser und writer genutzt)
// Danach:   mpeg_layer3_frame_header_parser.h (Decoder)
//           mpeg_layer3_bitstream_writer.h (Encoder)
// ============================================================

#ifndef MPEG_LAYER3_FRAME_HEADER_FORMAT_H
#define MPEG_LAYER3_FRAME_HEADER_FORMAT_H

#include <stdint.h>

/* ------------------------------------------------------------------ */
/* MPEG version IDs (bits 20-19 of the sync word)                     */
/* ------------------------------------------------------------------ */

#define MPEG_VERSION_25  0  /* MPEG-2.5 (unofficial extension)        */
#define MPEG_VERSION_RES 1  /* reserved — invalid                     */
#define MPEG_VERSION_2   2  /* MPEG-2 (ISO/IEC 13818-3)               */
#define MPEG_VERSION_1   3  /* MPEG-1 (ISO/IEC 11172-3)               */

/* ------------------------------------------------------------------ */
/* Sample rates (Hz) indexed by [mpeg_version_id][samplerate_index]   */
/*   version_id: 0=MPEG-2.5, 2=MPEG-2, 3=MPEG-1                      */
/*   samplerate_index: 0,1,2 (3 = reserved/invalid)                  */
/* ------------------------------------------------------------------ */

static const int mpeg_layer3_samplerate_table[4][4] = {
    /* MPEG-2.5 */ { 11025, 12000,  8000, 0 },
    /* reserved */ {     0,     0,     0, 0 },
    /* MPEG-2   */ { 22050, 24000, 16000, 0 },
    /* MPEG-1   */ { 44100, 48000, 32000, 0 },
};

/* ------------------------------------------------------------------ */
/* Bitrates (kbps) indexed by [mpeg_version_id][bitrate_index]        */
/*   mpeg_version_id: 3=MPEG-1, 0/2=MPEG-2/2.5                       */
/*   bitrate_index: 0=free, 1-14=valid, 15=invalid                   */
/* ------------------------------------------------------------------ */

static const int mpeg_layer3_bitrate_table[2][16] = {
    /* MPEG-1   */ {  0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, -1 },
    /* MPEG-2/2.5*/ {  0,  8, 16, 24, 32, 40, 48, 56,  64,  80,  96, 112, 128, 144, 160, -1 },
};

/* Convenience: map version_id to row index in bitrate_table */
static inline int mpeg_layer3_bitrate_row(int version_id) {
    return (version_id == MPEG_VERSION_1) ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* Samples per frame (always 1152 for Layer III, granule = 576)       */
/* ------------------------------------------------------------------ */

#define MPEG_LAYER3_SAMPLES_PER_FRAME   1152
#define MPEG_LAYER3_SAMPLES_PER_GRANULE  576
#define MPEG_LAYER3_GRANULES_PER_FRAME_MPEG1  2
#define MPEG_LAYER3_GRANULES_PER_FRAME_MPEG2  1  /* MPEG-2/2.5 */

/* ------------------------------------------------------------------ */
/* Channel mode field (bits 7-6 of header byte 3)                     */
/* ------------------------------------------------------------------ */

#define MPEG_LAYER3_HDR_CH_STEREO        0
#define MPEG_LAYER3_HDR_CH_JOINT_STEREO  1
#define MPEG_LAYER3_HDR_CH_DUAL          2
#define MPEG_LAYER3_HDR_CH_MONO          3

/* ------------------------------------------------------------------ */
/* Scalefactor-band counts per mode                                    */
/* ------------------------------------------------------------------ */

#define MPEG_LAYER3_SFB_COUNT_LONG   21   /* long blocks:  21 bands    */
#define MPEG_LAYER3_SFB_COUNT_SHORT  12   /* short blocks: 12 bands    */

/* ------------------------------------------------------------------ */
/* Side information sizes (bytes)                                      */
/* ------------------------------------------------------------------ */

#define MPEG_LAYER3_SIDE_INFO_SIZE_MPEG1_STEREO  32
#define MPEG_LAYER3_SIDE_INFO_SIZE_MPEG1_MONO    17
#define MPEG_LAYER3_SIDE_INFO_SIZE_MPEG2_STEREO  17
#define MPEG_LAYER3_SIDE_INFO_SIZE_MPEG2_MONO     9

/* ------------------------------------------------------------------ */
/* Frame header byte layout (sync word + 4 bytes)                     */
/* ------------------------------------------------------------------ */

/* Bit positions within the 32-bit header word (MSB first):
 *  [31:21] sync word (11 bits, all 1s)
 *  [20:19] MPEG version
 *  [18:17] layer (always 01 for Layer III)
 *  [16]    protection bit (0 = CRC protected)
 *  [15:12] bitrate index
 *  [11:10] samplerate index
 *  [9]     padding bit
 *  [8]     private bit
 *  [7:6]   channel mode
 *  [5:4]   mode extension (joint stereo only)
 *  [3]     copyright
 *  [2]     original
 *  [1:0]   emphasis
 */

#define MPEG_LAYER3_HDR_LAYER_III  0x1u  /* binary: 01 */

static inline uint32_t mpeg_layer3_frame_header_build(
    int version_id,         /* MPEG_VERSION_x          */
    int bitrate_index,      /* 0-14                    */
    int samplerate_index,   /* 0-2                     */
    int padding,            /* 0 or 1                  */
    int channel_mode,       /* MPEG_LAYER3_HDR_CH_x    */
    int mode_extension,     /* 0-3                     */
    int crc_protected)      /* 1 = protected           */
{
    uint32_t h = 0;
    h |= 0xFFE00000u;                              /* sync word            */
    h |= ((uint32_t)version_id    & 0x3u) << 19;
    h |= ((uint32_t)MPEG_LAYER3_HDR_LAYER_III & 0x3u) << 17;
    h |= ((uint32_t)(crc_protected ? 0 : 1) & 0x1u) << 16; /* protection_bit: 0=protected */
    h |= ((uint32_t)bitrate_index & 0xFu) << 12;
    h |= ((uint32_t)samplerate_index & 0x3u) << 10;
    h |= ((uint32_t)padding       & 0x1u) <<  9;
    h |= ((uint32_t)channel_mode  & 0x3u) <<  6;
    h |= ((uint32_t)mode_extension & 0x3u) << 4;
    return h;
}

#endif /* MPEG_LAYER3_FRAME_HEADER_FORMAT_H */
