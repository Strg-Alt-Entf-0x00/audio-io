// ============================================================
// Datei:    mpeg_layer3_polyphase_synthesis_filter.h
// Zweck:    32-Band-Polyphasen-Synthese-Filterbank (Schritt 13).
//           Wandelt 32 Subband-Samples/Zeitschritt in 32 PCM-Samples um.
//           Schnelle Matrixierung via Lee-DCT-II + SIMD-Windowing.
// Davor:    mpeg_layer3_frequency_inversion.h
// Danach:   — (letzte Stufe des Decoders, liefert PCM)
// ============================================================

#ifndef MPEG_LAYER3_POLYPHASE_SYNTHESIS_FILTER_H
#define MPEG_LAYER3_POLYPHASE_SYNTHESIS_FILTER_H

#include "../common/mpeg_layer3_tables.h"
#include "../common/mpeg_layer3_simd_dispatch.h"

#define MPEG_LAYER3_SYNTHESIS_RING_SIZE 2048
#define MPEG_LAYER3_SYNTHESIS_FIFO_TOP 1024

static inline void mpeg_layer3_synthesis_filter_run(
    float                        time_samples[32][18],
    float                       *synth_buf,
    int                         *synth_pos,
    float                       *pcm_out,
    int                          channel_stride,
    const mpeg_layer3_simd_table *simd)
{
    const float *filter = mpeg_layer3_tables_get_synthesis_filter();
    if (simd->synthesis_filter_18 != NULL) {
        simd->synthesis_filter_18(
            (const float (*)[18])time_samples,
            synth_buf, synth_pos, filter, pcm_out, channel_stride);
        return;
    }
    int ring_pos = *synth_pos;

    for (int time = 0; time < 18; ++time) {
        if (ring_pos < 64) {
            memmove(synth_buf + MPEG_LAYER3_SYNTHESIS_FIFO_TOP + 64,
                    synth_buf + ring_pos,
                    (1024 - 64) * sizeof(float));
            ring_pos = MPEG_LAYER3_SYNTHESIS_FIFO_TOP + 64;
        }
        ring_pos -= 64;

        float subband[32];
        for (int band = 0; band < 32; ++band)
            subband[band] = time_samples[band][time];
        simd->synthesis_head(subband, synth_buf + ring_pos);
        simd->synthesis_window(
            synth_buf + ring_pos,
            filter,
            pcm_out + (time * 32) * channel_stride,
            channel_stride);
    }

    *synth_pos = ring_pos;
}

#endif /* MPEG_LAYER3_POLYPHASE_SYNTHESIS_FILTER_H */
