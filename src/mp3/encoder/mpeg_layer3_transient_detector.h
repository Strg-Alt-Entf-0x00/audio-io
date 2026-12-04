// ============================================================
// Datei:    mpeg_layer3_transient_detector.h
// Zweck:    Kausaler Hochpass-Transienten-Detektor fuer MP3:
//           Erkennt scharfe Angriffe (Castanets, Gitarre, Drums,
//           Glockenspiel) ohne Fehltrigger auf stationaeren Toenen.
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
/* Transient detection parameters                                     */
/* ------------------------------------------------------------------ */

#define MPEG_LAYER3_TRANSIENT_THRESHOLD      8.5f  /* ~9.3 dB HP attack jump */
#define MPEG_LAYER3_TRANSIENT_SUB_WINDOWS     8    /* 72 samples (~1.6 ms) */

/*
 * Causal high-pass attack detector over 8 sub-windows (72 samples each).
 *
 * Returns bitmask aligned with the 240-sample polyphase analysis delay:
 *   0 = no transient
 *   1 = early attack (w = 0..1, samples 0..143)   -> reaches in36[24..29] of current gr
 *   2 = mid attack   (w = 2..4, samples 144..359) -> lands in MDCT of gr+1
 *   4 = late attack  (w = 5..7, samples 360..575) -> spans MDCT of gr+1 and gr+2
 */
static inline int mpeg_layer3_transient_measure(
    const float *pcm_buf,
    int          pcm_read_pos,
    const float *prev_energy,
    float        energy[MPEG_LAYER3_TRANSIENT_SUB_WINDOWS])
{
    const int mask = MPEG_LAYER3_PCM_BUFFER_SAMPLES - 1;
    const int sw_len = MPEG_LAYER3_SAMPLES_PER_GRANULE / MPEG_LAYER3_TRANSIENT_SUB_WINDOWS;

    int prev_pos = (pcm_read_pos - 1) & mask;
    float prev_s = pcm_buf[prev_pos];

    /* Check whether prev_energy is completely empty (cold start) */
    float prev_sum = 0.0f;
    for (int w = 0; w < MPEG_LAYER3_TRANSIENT_SUB_WINDOWS; ++w)
        prev_sum += prev_energy[w];
    const int cold_start = (prev_sum <= 1e-12f);

    if (cold_start)
        prev_s = pcm_buf[pcm_read_pos & mask];

    for (int w = 0; w < MPEG_LAYER3_TRANSIENT_SUB_WINDOWS; ++w) {
        float e_hp = 0.0f;
        int pos = (pcm_read_pos + w * sw_len) & mask;
        for (int i = 0; i < sw_len; ++i) {
            float s = pcm_buf[pos];
            /* First-order high-pass emphasizes attacks, suppresses bass rumble */
            float hp = s - 0.80f * prev_s;
            e_hp += hp * hp;
            prev_s = s;
            pos = (pos + 1) & mask;
        }
        energy[w] = e_hp;
    }

    float prev_avg = prev_sum * (1.0f / (float)MPEG_LAYER3_TRANSIENT_SUB_WINDOWS);
    int flags = 0;

    for (int w = 0; w < MPEG_LAYER3_TRANSIENT_SUB_WINDOWS; ++w) {
        float e = energy[w];
        /* Ignore digital silence / micro-dither below -62 dBFS */
        if (e < 4.0e-5f)
            continue;

        float ref;
        if (w == 0) {
            if (cold_start) {
                /* On cold start, a steady tone starting at sample 0 has e[0] ~ e[1]. */
                ref = energy[1];
                if (ref < 1e-10f) ref = 1e-10f;
            } else {
                float p7 = prev_energy[MPEG_LAYER3_TRANSIENT_SUB_WINDOWS - 1];
                float p6 = prev_energy[MPEG_LAYER3_TRANSIENT_SUB_WINDOWS - 2];
                ref = p7 > p6 ? p7 : p6;
                if (prev_avg * 0.5f > ref) ref = prev_avg * 0.5f;
                if (ref < 1e-10f) ref = 1e-10f;
            }
        } else {
            float p1 = energy[w - 1];
            float p2 = (w >= 2) ? energy[w - 2] : prev_energy[MPEG_LAYER3_TRANSIENT_SUB_WINDOWS - 1];
            ref = p1 > p2 ? p1 : p2;
            if (ref < 1e-10f) ref = 1e-10f;
        }

        if (e > MPEG_LAYER3_TRANSIENT_THRESHOLD * ref) {
            if (w <= 1)      flags |= 1;
            else if (w <= 4) flags |= 2;
            else             flags |= 4;
        }
    }

    return flags;
}

static inline int mpeg_layer3_transient_peek_flags(
    const float *pcm_buf,
    int          pcm_read_pos,
    const float *prev_energy)
{
    float energy[MPEG_LAYER3_TRANSIENT_SUB_WINDOWS];
    return mpeg_layer3_transient_measure(
        pcm_buf, pcm_read_pos, prev_energy, energy);
}

static inline int mpeg_layer3_transient_peek(
    const float *pcm_buf,
    int          pcm_read_pos,
    const float *prev_energy)
{
    return mpeg_layer3_transient_peek_flags(pcm_buf, pcm_read_pos, prev_energy) != 0;
}

static inline int mpeg_layer3_transient_detect_flags(
    const float *pcm_buf,
    int          pcm_read_pos,
    float       *prev_energy)
{
    float energy[MPEG_LAYER3_TRANSIENT_SUB_WINDOWS];
    int flags = mpeg_layer3_transient_measure(
        pcm_buf, pcm_read_pos, prev_energy, energy);
    for (int w = 0; w < MPEG_LAYER3_TRANSIENT_SUB_WINDOWS; ++w)
        prev_energy[w] = energy[w];
    return flags;
}

static inline mpeg_layer3_block_type mpeg_layer3_transient_detect(
    const float *pcm_buf,
    int          pcm_read_pos,
    float       *prev_energy)   /* MPEG_LAYER3_TRANSIENT_SUB_WINDOWS floats */
{
    return mpeg_layer3_transient_detect_flags(pcm_buf, pcm_read_pos, prev_energy)
        ? MPEG_LAYER3_BLOCK_SHORT : MPEG_LAYER3_BLOCK_LONG;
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
