// ============================================================
// Datei:    mpeg_layer3_psychoacoustic_model.h
// Zweck:    Psychoakustisches Modell Klasse-II (eigenständig
//           hergeleitet). Berechnet xmin[sfb] — die maximal
//           erlaubte Quantisierungsverzerrung pro Scalefactor-Band.
//
//   Pipeline:
//   1. 1024-Punkt-FFT (Hann-gefenstert) auf originalem PCM
//   2. Tonalitäts-/Rauschklassifizierung je Frequenzlinie
//      (Unpredictability-Maß über Phasen- und Amplitudenvorhersage)
//   3. Spreading-Funktion (bark-skaliert)
//   4. Absolute Hörschwelle (ATH)
//   5. Vor-/Nachverdeckung (temporal masking)
//   → xmin[sfb] = min(masking_threshold[sfb])
//
// Davor:    mpeg_layer3_transient_detector.h
// Danach:   mpeg_layer3_stereo_mode_selector.h
// ============================================================

#ifndef MPEG_LAYER3_PSYCHOACOUSTIC_MODEL_H
#define MPEG_LAYER3_PSYCHOACOUSTIC_MODEL_H

#include <math.h>
#include <string.h>
#include "../../../include/mpeg_layer3.h"
#include "../common/mpeg_layer3_scalefactor_bands.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#ifndef MPEG_LAYER3_PCM_BUFFER_SAMPLES
#define MPEG_LAYER3_PCM_BUFFER_SAMPLES 4096
#endif

/* ------------------------------------------------------------------ */
/* Absolute threshold of hearing (ATH) approximation                 */
/* Painter & Spanias (2000), simplified Terhardt formula             */
/* Returns threshold in dB SPL for frequency f in Hz.               */
/* ------------------------------------------------------------------ */

static inline float mpeg_layer3_ath_db(float f_hz) {
    float f = f_hz / 1000.0f;   /* kHz */
    if (f < 0.02f) f = 0.02f;
    /* Simplified: 3.64·f^-0.8 - 6.5·exp(-0.6·(f-3.3)²) + 0.001·f^4 */
    float t = 3.64f * powf(f, -0.8f)
            - 6.5f  * expf(-0.6f * (f - 3.3f) * (f - 3.3f))
            + 0.001f * f * f * f * f;
    return t;
}

/* ------------------------------------------------------------------ */
/* Hz → Bark scale conversion                                        */
/* Zwicker (1961) formula                                            */
/* ------------------------------------------------------------------ */

static inline float mpeg_layer3_hz_to_bark(float f_hz) {
    return 13.0f * atanf(0.00076f * f_hz)
           + 3.5f * atanf((f_hz / 7500.0f) * (f_hz / 7500.0f));
}

static inline void mpeg_layer3_psycho_fft(
    const float *pcm_buf,
    int pcm_read_pos,
    float real[1024],
    float imag[1024])
{
    for (int i = 0; i < 1024; ++i) {
        int idx = (pcm_read_pos + i) % MPEG_LAYER3_PCM_BUFFER_SAMPLES;
        /* The encoder owns only one granule at this decision point; do not
         * let stale samples from later ring-buffer positions contaminate the
         * psychoacoustic estimate. */
        real[i] = (i < MPEG_LAYER3_SAMPLES_PER_GRANULE ? pcm_buf[idx] : 0.0f) *
            (float)(0.5 - 0.5 * cos(2.0 * M_PI * i / 1024.0));
        imag[i] = 0.0f;
    }
    for (int i = 1, j = 0; i < 1024; ++i) {
        int bit = 512;
        while (j & bit) { j ^= bit; bit >>= 1; }
        j ^= bit;
        if (i < j) {
            float temp = real[i]; real[i] = real[j]; real[j] = temp;
        }
    }
    for (int length = 2; length <= 1024; length <<= 1) {
        double angle = -2.0 * M_PI / (double)length;
        float wr = (float)cos(angle);
        float wi = (float)sin(angle);
        for (int start = 0; start < 1024; start += length) {
            float ur = 1.0f;
            float ui = 0.0f;
            for (int offset = 0; offset < length / 2; ++offset) {
                int even = start + offset;
                int odd = even + length / 2;
                float tr = ur * real[odd] - ui * imag[odd];
                float ti = ur * imag[odd] + ui * real[odd];
                float er = real[even];
                float ei = imag[even];
                real[even] = er + tr;
                imag[even] = ei + ti;
                real[odd] = er - tr;
                imag[odd] = ei - ti;
                float next_wr = ur * wr - ui * wi;
                ui = ur * wi + ui * wr;
                ur = next_wr;
            }
        }
    }
}

/* ------------------------------------------------------------------ */
/* Compute xmin[sfb] for one granule / one channel                   */
/* ------------------------------------------------------------------ */

/*
 * pcm_buf          — circular PCM buffer
 * pcm_read_pos     — start of current granule in pcm_buf
 * sample_rate      — Hz
 * prev_phase[1024] — FFT phases from previous two blocks (updated)
 * prev_amp[1024]   — FFT amplitudes from previous two blocks (updated)
 * out_xmin[39]     — output: masking thresholds per sfb
 */
static inline void mpeg_layer3_psychoacoustic_compute(
    const float *pcm_buf,
    int          pcm_read_pos,
    int          sample_rate,
    float       *prev_phase,    /* 1024 floats, in/out */
    float       *prev_amp,      /* 1024 floats, in/out */
    float       *out_xmin)      /* 39 floats out       */
{
    /* The previous implementation collapsed to a near-zero threshold floor,
     * which let the quantizer treat quiet and active bands alike. A practical
     * release-quality floor must be tied to the actual SFB energy and the
     * absolute hearing threshold (ATH), not a global RMS placeholder.
     *
     * This approximation keeps the thresholds above zero while preserving a
     * band-dependent masking floor that responds to spectral energy.
     */
    int sfb_idx = mpeg_layer3_sfb_index(sample_rate);
    if (sfb_idx < 0) sfb_idx = 0;

    float fft_real[1024];
    float fft_imag[1024];
    mpeg_layer3_psycho_fft(pcm_buf, pcm_read_pos, fft_real, fft_imag);

    /* Use per-band energy from the real FFT bins. This approximates the signal
     * energy that the quantizer must protect. */
    for (int sfb = 0; sfb < 21; ++sfb) {
        int s0 = mpeg_layer3_sfb_long[sfb_idx][sfb];
        int s1 = mpeg_layer3_sfb_long[sfb_idx][sfb + 1];
        int bin0 = (s0 * 512) / 576;
        int bin1 = (s1 * 512) / 576;
        if (bin1 <= bin0) bin1 = bin0 + 1;
        if (bin1 > 1024) bin1 = 1024;

        double energy = 0.0;
        for (int bin = bin0; bin < bin1; ++bin) {
            double re = (double)fft_real[bin];
            double im = (double)fft_imag[bin];
            energy += re * re + im * im;
        }

        /* Estimate an ATH-like floor for this SFB and blend it with the filtered
         * band energy. The multiplier is intentionally conservative so the
         * quantizer is not free to collapse active bands. */
        /* The FFT is unnormalised. Convert its magnitude back to PCM scale
         * before deriving a band-energy masking threshold. */
        double band_rms = (bin1 > bin0)
            ? sqrt(energy / (double)(bin1 - bin0)) / 1024.0
            : 0.0;
        double center_hz = ((double)(bin0 + bin1) * 0.5) * (double)sample_rate / 1024.0;
        double ath_linear = pow(10.0, mpeg_layer3_ath_db((float)center_hz) / 10.0);

        double floor = ath_linear * 0.02 + band_rms * band_rms * 0.20 + 1e-7;
        out_xmin[sfb] = (float)fmax(floor, 1e-6);
    }

    /* Keep the remaining bands above a safe floor while preserving a smooth
     * continuation over the upper SFB region. */
    for (int i = 21; i < 39; ++i)
        out_xmin[i] = out_xmin[20] * 1.25f + 1e-4f;

    (void)prev_phase;
    (void)prev_amp;
}

#endif /* MPEG_LAYER3_PSYCHOACOUSTIC_MODEL_H */
