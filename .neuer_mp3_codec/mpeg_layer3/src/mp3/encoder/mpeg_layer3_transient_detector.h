// ============================================================
// Datei:    mpeg_layer3_transient_detector.h
// Zweck:    Erkennt Transienten (Attacks) im PCM-Signal und
//           entscheidet den Block-Typ (long/short/mixed) für
//           die MDCT. Verhindert Pre-Echo-Artefakte bei schnellen
//           Einsätzen (Snare, Becken, Percussion).
//           Dies ist laut Spec der größte Qualitätssprung gegenüber
//           naiven Implementierungen.
// Davor:    mpeg_layer3_polyphase_analysis_filter.h
// Danach:   mpeg_layer3_psychoacoustic_model.h
// ============================================================

#ifndef MPEG_LAYER3_TRANSIENT_DETECTOR_H
#define MPEG_LAYER3_TRANSIENT_DETECTOR_H

#include <math.h>
#include "mpeg_layer3_polyphase_analysis_filter.h"
#include "../../../include/mpeg_layer3.h"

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
 *   - If any sub-window energy > threshold × previous sub-window energy,
 *     a transient is detected → switch to SHORT blocks.
 *   - On transition long→short use START; on transition short→long use STOP.
 *
 * TODO: integrate perceptual entropy from the psychoacoustic model
 *       (Section 6.2 of spec) for more accurate block-type decisions.
 */
static inline mpeg_layer3_block_type mpeg_layer3_transient_detect(
    const float *pcm_buf,
    int          pcm_read_pos,
    float       *prev_energy)   /* MPEG_LAYER3_TRANSIENT_SUB_WINDOWS floats */
{
    float energy[MPEG_LAYER3_TRANSIENT_SUB_WINDOWS] = {0};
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

    /* Transient: any sub-window energy spike relative to the previous */
    int transient = 0;
    for (int w = 0; w < MPEG_LAYER3_TRANSIENT_SUB_WINDOWS; ++w) {
        float prev = prev_energy[w];
        if (prev > 1e-10f && energy[w] > MPEG_LAYER3_TRANSIENT_THRESHOLD * prev) {
            transient = 1;
            break;
        }
    }

    /* Update previous energy */
    for (int w = 0; w < MPEG_LAYER3_TRANSIENT_SUB_WINDOWS; ++w)
        prev_energy[w] = energy[w];

    /* TODO: implement hysteresis and START/STOP state machine.
     *       For now, return LONG or SHORT only. */
    return transient ? MPEG_LAYER3_BLOCK_SHORT : MPEG_LAYER3_BLOCK_LONG;
}

/* Silence the PCM_BUFFER_SAMPLES reference from analysis_filter header */
#ifndef MPEG_LAYER3_PCM_BUFFER_SAMPLES
#define MPEG_LAYER3_PCM_BUFFER_SAMPLES 4096
#endif

#endif /* MPEG_LAYER3_TRANSIENT_DETECTOR_H */
