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

static inline void mpeg_layer3_synthesis_filter_run_active(
    float                        time_samples[32][18],
    int                          active_sb,
    float                       *synth_buf,
    int                         *synth_pos,
    float                       *pcm_out,
    int                          channel_stride,
    const mpeg_layer3_simd_table *simd)
{
    const float *filter = mpeg_layer3_tables_get_synthesis_filter();
    if (simd->synthesis_filter_18 != NULL) {
        simd->synthesis_filter_18(
            (const float (*)[18])time_samples, active_sb,
            synth_buf, synth_pos, filter, pcm_out, channel_stride);
        return;
    }
    int ring_pos = *synth_pos;
    if (active_sb < 0) active_sb = 0;
    if (active_sb > 32) active_sb = 32;

    for (int time = 0; time < 18; ++time) {
        if (ring_pos < 64) {
            memmove(synth_buf + MPEG_LAYER3_SYNTHESIS_FIFO_TOP + 64,
                    synth_buf + ring_pos,
                    (1024 - 64) * sizeof(float));
            ring_pos = MPEG_LAYER3_SYNTHESIS_FIFO_TOP + 64;
        }
        ring_pos -= 64;

        float subband[32];
        for (int band = 0; band < active_sb; ++band)
            subband[band] = time_samples[band][time];
        for (int band = active_sb; band < 32; ++band)
            subband[band] = 0.0f;
        simd->synthesis_head(subband, synth_buf + ring_pos);
        simd->synthesis_window(
            synth_buf + ring_pos,
            filter,
            pcm_out + (time * 32) * channel_stride,
            channel_stride);
    }

    *synth_pos = ring_pos;
}

static inline void mpeg_layer3_synthesis_filter_run_stereo(
    float                        time_samples_l[32][18],
    int                          active_sb_l,
    float                        time_samples_r[32][18],
    int                          active_sb_r,
    float                       *synth_buf_l,
    int                         *synth_pos_l,
    float                       *synth_buf_r,
    int                         *synth_pos_r,
    float                       *pcm_out,
    const mpeg_layer3_simd_table *simd)
{
    const float *filter = mpeg_layer3_tables_get_synthesis_filter();
    if (simd->synthesis_filter_18_stereo != NULL) {
        simd->synthesis_filter_18_stereo(
            (const float (*)[18])time_samples_l, active_sb_l,
            (const float (*)[18])time_samples_r, active_sb_r,
            synth_buf_l, synth_pos_l,
            synth_buf_r, synth_pos_r,
            filter, pcm_out);
        return;
    }
    mpeg_layer3_synthesis_filter_run_active(
        time_samples_l, active_sb_l, synth_buf_l, synth_pos_l,
        pcm_out + 0, 2, simd);
    mpeg_layer3_synthesis_filter_run_active(
        time_samples_r, active_sb_r, synth_buf_r, synth_pos_r,
        pcm_out + 1, 2, simd);
}

static inline void mpeg_layer3_synthesis_filter_run(
    float                        time_samples[32][18],
    float                       *synth_buf,
    int                         *synth_pos,
    float                       *pcm_out,
    int                          channel_stride,
    const mpeg_layer3_simd_table *simd)
{
    mpeg_layer3_synthesis_filter_run_active(
        time_samples, 32, synth_buf, synth_pos, pcm_out, channel_stride, simd);
}

#endif /* MPEG_LAYER3_POLYPHASE_SYNTHESIS_FILTER_H */
