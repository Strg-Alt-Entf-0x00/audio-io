// ============================================================
// Datei:    mpeg_layer3_transient_detector.h
// Zweck:    Erkennt Transienten im PCM-Signal und entscheidet zwischen
//           Long- und Short-Bloecken. Uebergaenge werden als START/STOP
//           codiert; Mixed Blocks sind noch nicht implementiert.
// Davor:    mpeg_layer3_polyphase_analysis_filter.h
// Danach:   mpeg_layer3_psychoacoustic_model.h
// ============================================================

#ifndef MPEG_LAYER3_TRANSIENT_DETECTOR_H
#define MPEG_LAYER3_TRANSIENT_DETECTOR_H

#include <math.h>
#include "../common/mpeg_layer3_frame_header_format.h"
#include "mpeg_layer3_polyphase_analysis_filter.h"
#include "../include/mpeg_layer3.h"

#ifndef MPEG_LAYER3_PCM_BUFFER_SAMPLES
#define MPEG_LAYER3_PCM_BUFFER_SAMPLES 4096
#endif

/* ------------------------------------------------------------------ */
/* Transient detection parameters (empirically tuned)                */
/* ------------------------------------------------------------------ */

#define MPEG_LAYER3_TRANSIENT_THRESHOLD      50.0f  /* energy ratio trigger */
#define MPEG_LAYER3_TRANSIENT_SUB_WINDOWS     8     /* sub-windows per granule */

/*
 * Detect transients in the current granule's PCM and decide the block type.
 *
 * pcm_buf          — circular PCM input buffer
 * pcm_read_pos     — start of the current granule
 * prev_energy      — per-sub-window energy from the previous granule (updated)
 *
 * Returns one of MPEG_LAYER3_BLOCK_LONG / _SHORT / _START / _STOP.
 *
 * Algorithm:
 *   - Divide the 576-sample granule into 8 sub-windows of 72 samples.
 *   - Compute energy in each sub-window.
 *   - Compare each sub-window with both adjacent windows and the corresponding
 *     window from the previous granule. A large isolated rise indicates an
 *     attack; a steady onset such as a sine wave should not.
 */
static inline int mpeg_layer3_transient_measure(
    const float *pcm_buf,
    int          pcm_read_pos,
    const float *prev_energy,
    float        energy[MPEG_LAYER3_TRANSIENT_SUB_WINDOWS])
{
    int sw_len = MPEG_LAYER3_SAMPLES_PER_GRANULE / MPEG_LAYER3_TRANSIENT_SUB_WINDOWS;

    for (int w = 0; w < MPEG_LAYER3_TRANSIENT_SUB_WINDOWS; ++w) {
        float e = 0.0f;
        for (int i = 0; i < sw_len; ++i) {
            int pos = (pcm_read_pos + w * sw_len + i) % MPEG_LAYER3_PCM_BUFFER_SAMPLES;
            float s = pcm_buf[pos];
            e += s * s;
        }
        energy[w] = e;
    }

    int transient = 0;
    for (int w = 0; w < MPEG_LAYER3_TRANSIENT_SUB_WINDOWS; ++w) {
        float local_reference = prev_energy[w];
        if (w > 0 && energy[w - 1] > local_reference)
            local_reference = energy[w - 1];
        if (w + 1 < MPEG_LAYER3_TRANSIENT_SUB_WINDOWS &&
            energy[w + 1] > local_reference)
            local_reference = energy[w + 1];
        float reference = fmaxf(local_reference, 1e-10f);
        if (energy[w] >
            MPEG_LAYER3_TRANSIENT_THRESHOLD * reference) {
            transient = 1;
            break;
        }
    }

    return transient;
}

static inline int mpeg_layer3_transient_peek(
    const float *pcm_buf,
    int          pcm_read_pos,
    const float *prev_energy)
{
    float energy[MPEG_LAYER3_TRANSIENT_SUB_WINDOWS];
    return mpeg_layer3_transient_measure(
        pcm_buf, pcm_read_pos, prev_energy, energy);
}

static inline mpeg_layer3_block_type mpeg_layer3_transient_detect(
    const float *pcm_buf,
    int          pcm_read_pos,
    float       *prev_energy)   /* MPEG_LAYER3_TRANSIENT_SUB_WINDOWS floats */
{
    float energy[MPEG_LAYER3_TRANSIENT_SUB_WINDOWS];
    int transient = mpeg_layer3_transient_measure(
        pcm_buf, pcm_read_pos, prev_energy, energy);
    for (int w = 0; w < MPEG_LAYER3_TRANSIENT_SUB_WINDOWS; ++w)
        prev_energy[w] = energy[w];

    return transient ? MPEG_LAYER3_BLOCK_SHORT : MPEG_LAYER3_BLOCK_LONG;
}

static inline mpeg_layer3_block_type mpeg_layer3_transient_select_block_type(
    mpeg_layer3_block_type previous,
    int                    transient)
{
    switch (previous) {
        case MPEG_LAYER3_BLOCK_START:
            return MPEG_LAYER3_BLOCK_SHORT;
        case MPEG_LAYER3_BLOCK_SHORT:
            return transient ? MPEG_LAYER3_BLOCK_SHORT : MPEG_LAYER3_BLOCK_STOP;
        case MPEG_LAYER3_BLOCK_STOP:
            return transient ? MPEG_LAYER3_BLOCK_START : MPEG_LAYER3_BLOCK_LONG;
        default:
            return transient ? MPEG_LAYER3_BLOCK_START : MPEG_LAYER3_BLOCK_LONG;
    }
}

#endif /* MPEG_LAYER3_TRANSIENT_DETECTOR_H */
