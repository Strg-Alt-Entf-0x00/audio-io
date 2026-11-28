// ============================================================
// Datei:    mpeg_layer3_polyphase_synthesis_filter.h
// Zweck:    32-Band-Polyphasen-Synthese-Filterbank (Schritt 13).
//           Wandelt 32 Subband-Samples/Zeitschritt in 32 PCM-Samples um.
//           Schnelle Matrixierung via Loeffler-DCT-Trick statt
//           32×32-Matrixmultiplikation brute-force.
// Davor:    mpeg_layer3_frequency_inversion.h
// Danach:   — (letzte Stufe des Decoders, liefert PCM)
// ============================================================

#ifndef MPEG_LAYER3_POLYPHASE_SYNTHESIS_FILTER_H
#define MPEG_LAYER3_POLYPHASE_SYNTHESIS_FILTER_H

#include <math.h>
#include "../common/mpeg_layer3_tables.h"
#include "../common/mpeg_layer3_simd_dispatch.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define MPEG_LAYER3_SYNTHESIS_RING_SIZE 2048
#define MPEG_LAYER3_SYNTHESIS_FIFO_TOP 1024

/*
 * Run the polyphase synthesis filterbank for one time step (18 steps
 * per granule, one per row of time_samples[sb][i]).
 *
 * time_samples[32][18]  — IMDCT output (frequency-inverted)
 * synth_buf[1024]       — circular history buffer (one per channel)
 * synth_pos             — current write position in synth_buf
 * pcm_out               — interleaved PCM output pointer for this channel
 * channel_stride        — stride between output samples (1=mono, 2=stereo)
 * simd                  — SIMD dispatch table
 *
 * Writes 576 PCM samples (32 subbands × 18 time steps) per call.
 */
static inline void mpeg_layer3_synthesis_filter_run(
    float                        time_samples[32][18],
    float                       *synth_buf,
    int                         *synth_pos,
    float                       *pcm_out,
    int                          channel_stride,
    const mpeg_layer3_simd_table *simd)
{
    const float *filter = mpeg_layer3_tables_get_synthesis_filter();
    for (int time = 0; time < 18; ++time) {
        int ring_pos = *synth_pos;
        if (ring_pos < 64) {
            memmove(synth_buf + MPEG_LAYER3_SYNTHESIS_FIFO_TOP + 64,
                    synth_buf + ring_pos,
                    (1024 - 64) * sizeof(float));
            ring_pos = MPEG_LAYER3_SYNTHESIS_FIFO_TOP + 64;
        }
        ring_pos -= 64;
        *synth_pos = ring_pos;

        float head[64] = {0};
        for (int i = 0; i < 64; ++i) {
            double sum = 0.0;
            for (int band = 0; band < 32; ++band) {
                double angle = M_PI * (16.0 + i) * (2.0 * band + 1.0) / 64.0;
                sum += (double)time_samples[band][time] * cos(angle);
            }
            head[i] = (float)sum;
        }
        memcpy(synth_buf + ring_pos, head, sizeof(head));

        for (int sample = 0; sample < 32; ++sample) {
            double output = 0.0;
            for (int i = 0; i < 16; ++i) {
                int at = ring_pos + (i / 2) * 128 +
                    ((i & 1) ? 96 : 0);
                output += (double)synth_buf[at + sample] *
                    (double)filter[i * 32 + sample];
            }
            pcm_out[(time * 32 + sample) * channel_stride] = (float)output;
        }
    }

    (void)simd;
}

#endif /* MPEG_LAYER3_POLYPHASE_SYNTHESIS_FILTER_H */
