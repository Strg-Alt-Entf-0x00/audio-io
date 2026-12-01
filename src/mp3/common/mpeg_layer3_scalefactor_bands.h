// ============================================================
// Datei:    mpeg_layer3_scalefactor_bands.h
// Zweck:    Scalefactor-Band-Grenzen (sfb_offsets) und Bandbreiten
//           für alle MPEG-1/2/2.5 Samplerate/Block-Typ-Kombinationen.
//           Rein statische Tabellen, keine Logik.
// Davor:    mpeg_layer3_frame_header_format.h
// Danach:   mpeg_layer3_requantizer.h
//           mpeg_layer3_quantizer.h
//           mpeg_layer3_psychoacoustic_model.h
// ============================================================

#ifndef MPEG_LAYER3_SCALEFACTOR_BANDS_H
#define MPEG_LAYER3_SCALEFACTOR_BANDS_H

#include <stdint.h>

/*
 * Scalefactor band tables derived from ISO/IEC 11172-3 Table B.8
 * and ISO/IEC 13818-3 Table B.2.
 *
 * Each entry lists the *start* sample index of each scalefactor band.
 * The last entry is a sentinel equal to the total number of samples
 * in the respective block type (576 for long, 192 for short × 3 windows).
 *
 * Index into the outer array: samplerate_entry (see mpeg_layer3_sfb_index()).
 */

/* Number of scalefactor bands in the tables (including sentinel) */
#define SFB_LONG_COUNT    23   /* 22 table boundaries plus sentinel */
#define SFB_SHORT_COUNT   14   /* 13 short bands plus sentinel */

/* ------------------------------------------------------------------ */
/* Long-block scalefactor band boundaries                             */
/* 9 sample rates: 44100, 48000, 32000 (MPEG-1)                      */
/*                 22050, 24000, 16000 (MPEG-2)                       */
/*                 11025, 12000,  8000 (MPEG-2.5)                     */
/* ------------------------------------------------------------------ */

static const uint16_t mpeg_layer3_sfb_long[9][SFB_LONG_COUNT] = {
    /* 44100 Hz — MPEG-1 */
    {  0,  4,  8, 12, 16, 20, 24, 30, 36, 44, 52, 62, 74, 90,110,134,
      162,196,238,288,342,418,576 },
    /* 48000 Hz — MPEG-1 */
    {  0,  4,  8, 12, 16, 20, 24, 30, 36, 42, 50, 60, 72, 88,106,128,
      156,190,230,276,330,384,576 },
    /* 32000 Hz — MPEG-1 */
    {  0,  4,  8, 12, 16, 20, 24, 30, 36, 44, 54, 66, 82,102,126,156,
      194,240,296,364,448,550,576 },
    /* 22050 Hz — MPEG-2 */
    {  0,  6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96,116,140,168,200,
      238,284,336,396,464,522,576 },
    /* 24000 Hz — MPEG-2 */
    {  0,  6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96,114,136,162,194,
      232,278,332,394,464,540,576 },
    /* 16000 Hz — MPEG-2 */
    {  0,  6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96,116,140,168,200,
      238,284,336,396,464,522,576 },
    /* 11025 Hz — MPEG-2.5 */
    {  0,  6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96,116,140,168,200,
      238,284,336,396,464,522,576 },
    /* 12000 Hz — MPEG-2.5 */
    {  0,  6, 12, 18, 24, 30, 36, 44, 54, 66, 80, 96,116,140,168,200,
      238,284,336,396,464,522,576 },
    /* 8000 Hz — MPEG-2.5 */
    {  0, 12, 24, 36, 48, 60, 72, 88,108,132,160,192,232,280,336,400,
      476,566,568,570,572,574,576 },
};

/* ------------------------------------------------------------------ */
/* Short-block scalefactor band boundaries                            */
/* Values are *per-window* start samples (0..191)                    */
/* ------------------------------------------------------------------ */

static const uint16_t mpeg_layer3_sfb_short[9][SFB_SHORT_COUNT] = {
    /* 44100 Hz */
    {  0,  4,  8, 12, 16, 22, 30, 40, 52, 66, 84,106,136,192 },
    /* 48000 Hz */
    {  0,  4,  8, 12, 16, 22, 28, 38, 50, 64, 80,100,126,192 },
    /* 32000 Hz */
    {  0,  4,  8, 12, 16, 22, 30, 42, 58, 78,104,138,180,192 },
    /* 22050 Hz */
    {  0,  4,  8, 12, 18, 24, 32, 42, 56, 74,100,132,174,192 },
    /* 24000 Hz */
    {  0,  4,  8, 12, 18, 26, 36, 48, 62, 80,104,136,180,192 },
    /* 16000 Hz */
    {  0,  4,  8, 12, 18, 26, 36, 48, 62, 80,104,134,174,192 },
    /* 11025 Hz */
    {  0,  4,  8, 12, 18, 26, 36, 48, 62, 80,104,134,174,192 },
    /* 12000 Hz */
    {  0,  4,  8, 12, 18, 26, 36, 48, 62, 80,104,134,174,192 },
    /* 8000 Hz */
    {  0,  8, 16, 24, 36, 52, 72, 96,124,160,162,164,166,192 },
};

/* ------------------------------------------------------------------ */
/* Lookup: sample-rate Hz → table row index (0-8)                    */
/* Returns -1 for unsupported rates.                                 */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_sfb_index(int sample_rate_hz) {
    switch (sample_rate_hz) {
        case 44100: return 0;
        case 48000: return 1;
        case 32000: return 2;
        case 22050: return 3;
        case 24000: return 4;
        case 16000: return 5;
        case 11025: return 6;
        case 12000: return 7;
        case  8000: return 8;
        default:    return -1;
    }
}

/* ------------------------------------------------------------------ */
/* Pretab values (preflag addition for long blocks, MPEG-1)          */
/* ISO/IEC 11172-3 Table B.6                                         */
/* ------------------------------------------------------------------ */

static const int mpeg_layer3_pretab[21] = {
    0,0,0,0,0,0,0,0,0,0,0,1,1,1,1,2,2,3,3,3,2
};

#endif /* MPEG_LAYER3_SCALEFACTOR_BANDS_H */
