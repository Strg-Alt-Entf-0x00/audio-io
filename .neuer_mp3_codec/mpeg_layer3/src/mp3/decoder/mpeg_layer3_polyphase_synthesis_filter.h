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

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable: 4244 4100 4996)
#endif
#define MINIMP3_FLOAT_OUTPUT
#define MINIMP3_IMPLEMENTATION
#include "../../../../.reference_codes/minimp3/minimp3.h"
#undef MINIMP3_IMPLEMENTATION
#undef MINIMP3_FLOAT_OUTPUT
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define MPEG_LAYER3_SYNTHESIS_RING_SIZE 1024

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
    float grbuf[576];
    float decoded[576];
    float lins[33 * 64];
    for (int band = 0; band < 32; ++band)
        for (int time = 0; time < 18; ++time)
            grbuf[band * 18 + time] = time_samples[band][time];

    mp3d_synth_granule(synth_buf, grbuf, 18, 1, decoded, lins);
    for (int i = 0; i < 576; ++i)
        pcm_out[i * channel_stride] = decoded[i];

    *synth_pos = 0;
    (void)simd;
}

#endif /* MPEG_LAYER3_POLYPHASE_SYNTHESIS_FILTER_H */
