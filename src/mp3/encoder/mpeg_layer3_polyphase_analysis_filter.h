// ============================================================
// Datei:    mpeg_layer3_polyphase_analysis_filter.h
// Zweck:    32-Band-Polyphasen-Analyse-Filterbank (Schritt 1 des
//           Encoders). Wandelt PCM-Samples in 32 Subband-Samples
//           pro Zeitschritt um — Spiegelbild zur Synthese-Filterbank
//           im Decoder.
// Davor:    — (erster Schritt des Encoders, nach PCM-Puffer-Füllen)
// Danach:   mpeg_layer3_transient_detector.h
// ============================================================

#ifndef MPEG_LAYER3_POLYPHASE_ANALYSIS_FILTER_H
#define MPEG_LAYER3_POLYPHASE_ANALYSIS_FILTER_H

#include <string.h>
#include "../common/mpeg_layer3_tables.h"
#include "../common/mpeg_layer3_simd_dispatch.h"
#include "../include/mpeg_layer3.h"

/* Block type enum shared between encoder stages */
typedef enum {
    MPEG_LAYER3_BLOCK_LONG  = 0,
    MPEG_LAYER3_BLOCK_START = 1,
    MPEG_LAYER3_BLOCK_SHORT = 2,
    MPEG_LAYER3_BLOCK_STOP  = 3,
} mpeg_layer3_block_type;

/*
 * Advance the analysis filterbank by 576 input samples.
 *
 * pcm_buf[MPEG_LAYER3_PCM_BUFFER_SAMPLES] — circular PCM input buffer
 * pcm_read_pos                            — start index into pcm_buf
 * history[512]                            — filterbank history (updated)
 * out_subband[18][32]                     — 18 time slices x 32 bands
 * simd                                    — SIMD dispatch table
 *
 * Internally iterates 18 times (576/32 = 18) calling the SIMD kernel once
 * per time step to fill the 32-sample subband output.
 */
static inline void mpeg_layer3_analysis_filter_step(
    const float                  *pcm_buf,
    int                           pcm_read_pos,
    float                        *history,        /* 512 floats */
    int                          *history_offset, /* circular write offset in history */
    float                        *out_subband,    /* 18 x 32 floats */
    const mpeg_layer3_simd_table *simd,
    int                           pcm_count)
{
    float window[512];
    float subband[32];
    int off = history_offset ? *history_offset : 0;
    if (pcm_count <= 0) {
        memset(out_subband, 0, 18 * 32 * sizeof(float));
        return;
    }
    if (simd != NULL && simd->analysis_filter_18 != NULL) {
        simd->analysis_filter_18(
            pcm_buf, pcm_read_pos, pcm_count, history, history_offset, out_subband);
        return;
    }
    memset(out_subband, 0, 18 * 32 * sizeof(float));

    for (int step = 0; step < 18; ++step) {
        off = (off - 32) & 511;
        if (history_offset) *history_offset = off;

        int src_offset = (pcm_count >= 576) ? (step * 32) : 0;
        for (int i = 0; i < 32; ++i) {
            int position = (pcm_read_pos + src_offset + (31 - i)) % pcm_count;
            history[(off + i) & 511] = pcm_buf[position];
        }

        for (int i = 0; i < 512; ++i)
            window[i] = history[(off + i) & 511];

        simd->analysis_filterbank(window, subband);
        for (int band = 0; band < 32; ++band) {
            float value = subband[band];
            int slot = (pcm_read_pos / 32 + step) & 127;
            if ((band & 1) && (slot & 1))
                value = -value;
            out_subband[step * 32 + band] = value;
        }
    }
}

#endif /* MPEG_LAYER3_POLYPHASE_ANALYSIS_FILTER_H */
