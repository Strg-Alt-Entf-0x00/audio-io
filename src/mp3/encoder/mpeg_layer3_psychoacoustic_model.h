// ============================================================
// Datei:    mpeg_layer3_psychoacoustic_model.h
// Zweck:    Praezisions-Psychoakustik-Modell (Long & Short + M/S):
//           1. 1024-Punkt Real-FFT (via 512-Punkt Komplex-FFT + LUTs)
//           2. Bandenergie + lokale Tonalitaet (Crest / SFM)
//           3. Schroeder-Bark-Spreading + Terhardt-ATH (Long & Short)
//           4. Exakte Parseval-Kalibrierung auf MDCT-Energiedomaene
//           5. Per-Window Short-Block Masking + Anti-Pre-Echo-Schutz
//           6. M/S Joint-Stereo Maskierungskopplung (keine Kanal-Leaks)
// Davor:    mpeg_layer3_transient_detector.h
// Danach:   mpeg_layer3_stereo_mode_selector.h
// ============================================================

#ifndef MPEG_LAYER3_PSYCHOACOUSTIC_MODEL_H
#define MPEG_LAYER3_PSYCHOACOUSTIC_MODEL_H

#include <math.h>
#include <stdint.h>
#include <string.h>
#include "../include/mpeg_layer3.h"
#include "../common/mpeg_layer3_scalefactor_bands.h"
#if defined(_WIN32)
#include <windows.h>
#endif

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#ifndef MPEG_LAYER3_PCM_BUFFER_SAMPLES
#define MPEG_LAYER3_PCM_BUFFER_SAMPLES 4096
#endif

/* ------------------------------------------------------------------ */
/* Absolute threshold of hearing (Terhardt ATH) & Zwicker Bark scale  */
/* ------------------------------------------------------------------ */

static inline float mpeg_layer3_ath_db(float f_hz) {
    float f = f_hz * 0.001f;   /* kHz */
    if (f < 0.02f) f = 0.02f;
    if (f > 22.0f) f = 22.0f;
    float f_core = (f <= 12.0f) ? f : 12.0f;
    float f2 = f_core * f_core;
    float t = 3.64f * powf(f_core, -0.8f)
            - 6.5f  * expf(-0.6f * (f_core - 3.3f) * (f_core - 3.3f))
            + 0.001f * f2 * f2;
    /* Terhardt's 0.001*f^4 diverges unphysically above 12 kHz (+130 dB at 19 kHz).
     * Follow ISO 226 young-adult HF threshold slope (+2.5 dB/kHz) above 12 kHz. */
    if (f > 12.0f) {
        t += 3.2f * (f - 12.0f);
    }
    return t;
}

static inline float mpeg_layer3_hz_to_bark(float f_hz) {
    float x = f_hz / 7500.0f;
    return 13.0f * atanf(0.00076f * f_hz) + 3.5f * atanf(x * x);
}

/* ------------------------------------------------------------------ */
/* Precomputed FFT, Hann window, ATH & Bark spreading tables          */
/* ------------------------------------------------------------------ */

typedef struct {
    float    hann[576];
    uint16_t bitrev512[512];
    float    tw_re[512];
    float    tw_im[512];
    float    unpack_re[257];
    float    unpack_im[257];
    float    ath_long[9][22];        /* calibrated ATH in MDCT energy domain */
    float    ath_short[9][13];       /* calibrated short-window ATH in MDCT domain */
    float    spread_long[9][22][22]; /* Bark spreading matrix (long SFBs) */
    float    spread_short[9][13][13];/* Bark spreading matrix (short SFBs) */
    float    inv_bark_span_short[9][13]; /* 1 / critical-band width for short SFBs */
    int      bin_start[9][22];       /* FFT bin bounds per long SFB */
    int      bin_end[9][22];
} mpeg_layer3_psy_tables;

static mpeg_layer3_psy_tables g_mpeg_layer3_psy_tables;
#if defined(_WIN32)
static volatile LONG g_mpeg_layer3_psy_init_state = 0;
#else
static volatile int  g_mpeg_layer3_psy_init_state = 0;
#endif

static inline void mpeg_layer3_psy_build_tables(void)
{
    mpeg_layer3_psy_tables *t = &g_mpeg_layer3_psy_tables;

    for (int i = 0; i < 576; ++i)
        t->hann[i] = (float)(0.5 - 0.5 * cos(2.0 * M_PI * (double)i / 576.0));

    for (int i = 0; i < 512; ++i) {
        unsigned int r = 0;
        unsigned int v = (unsigned int)i;
        for (int b = 0; b < 9; ++b) {
            r = (r << 1) | (v & 1u);
            v >>= 1;
        }
        t->bitrev512[i] = (uint16_t)r;
    }

    for (int half = 1; half < 512; half <<= 1) {
        double step = -M_PI / (double)half;
        for (int k = 0; k < half; ++k) {
            double ang = step * (double)k;
            t->tw_re[half + k] = (float)cos(ang);
            t->tw_im[half + k] = (float)sin(ang);
        }
    }

    for (int k = 0; k <= 256; ++k) {
        double ang = -2.0 * M_PI * (double)k / 1024.0;
        t->unpack_re[k] = (float)cos(ang);
        t->unpack_im[k] = (float)sin(ang);
    }

    static const int rates[9] = {
        44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000
    };

    for (int r = 0; r < 9; ++r) {
        double sr = (double)rates[r];

        /* ---- Long scalefactor bands (22) ---- */
        double bark_l[22];
        for (int sfb = 0; sfb < 22; ++sfb) {
            int s0 = mpeg_layer3_sfb_long[r][sfb];
            int s1 = mpeg_layer3_sfb_long[r][sfb + 1];
            int b0 = (s0 * 512) / 576;
            int b1 = (s1 * 512) / 576;
            if (b1 <= b0) b1 = b0 + 1;
            if (b1 > 512) b1 = 512;
            t->bin_start[r][sfb] = b0;
            t->bin_end[r][sfb]   = b1;

            double center_hz = ((double)(s0 + s1) * 0.25) * sr / 576.0;
            bark_l[sfb] = (double)mpeg_layer3_hz_to_bark((float)center_hz);

            /* MDCT Parseval calibration: 0 dBFS sine (~96 dB SPL) produces
             * total MDCT band energy scaling with band width. */
            double ath_db = (double)mpeg_layer3_ath_db((float)center_hz);
            double ath_lin = pow(10.0, (ath_db - 103.0) * 0.1) * (double)(s1 - s0);
            if (ath_lin < 1e-13) ath_lin = 1e-13;
            t->ath_long[r][sfb] = (float)ath_lin;
        }

        for (int i = 0; i < 22; ++i) {
            double row_sum = 0.0;
            for (int j = 0; j < 22; ++j) {
                double dz = bark_l[i] - bark_l[j];
                /* Schroeder asymmetric Bark spreading (ISO/Zwicker):
                 * upward masking (maskee > masker, dz > 0): -10 dB/Bark
                 * downward masking (maskee < masker, dz < 0): -25 dB/Bark */
                double sp_db = (dz >= 0.0) ? (-10.0 * dz) : (25.0 * dz);
                double w = (sp_db > -65.0) ? pow(10.0, sp_db * 0.1) : 0.0;
                t->spread_long[r][i][j] = (float)w;
                row_sum += w;
            }
            if (row_sum > 0.0) {
                float inv = (float)(1.0 / row_sum);
                for (int j = 0; j < 22; ++j)
                    t->spread_long[r][i][j] *= inv;
            }
        }

        /* ---- Short scalefactor bands (13) ---- */
        double bark_s[13];
        for (int sfb = 0; sfb < 13; ++sfb) {
            int s0 = mpeg_layer3_sfb_short[r][sfb];
            int s1 = mpeg_layer3_sfb_short[r][sfb + 1];
            double lo_hz = (double)s0 * 0.5 * sr / 192.0;
            double hi_hz = (double)s1 * 0.5 * sr / 192.0;
            double center_hz = 0.5 * (lo_hz + hi_hz);
            double b_lo = (double)mpeg_layer3_hz_to_bark((float)lo_hz);
            double b_hi = (double)mpeg_layer3_hz_to_bark((float)hi_hz);
            bark_s[sfb] = (double)mpeg_layer3_hz_to_bark((float)center_hz);

            /* Low short SFBs (sfb 0..4) pack 2.0-4.4 Bark into a single band,
             * whereas sfb 8..12 span ~1.0 Bark. Normalize per-critical-band
             * masking energy by Bark span so broadband noise (applause) never
             * overestimates low/mid-band masking by +4 to +6 dB! */
            double span = b_hi - b_lo;
            if (span < 1.0) span = 1.0;
            if (span > 4.5) span = 4.5;
            t->inv_bark_span_short[r][sfb] = (float)(1.0 / span);

            double ath_db = (double)mpeg_layer3_ath_db((float)center_hz);
            double ath_lin = pow(10.0, (ath_db - 103.0) * 0.1) * (double)(s1 - s0);
            if (ath_lin < 1e-13) ath_lin = 1e-13;
            t->ath_short[r][sfb] = (float)ath_lin;
        }

        for (int i = 0; i < 13; ++i) {
            double row_sum = 0.0;
            for (int j = 0; j < 13; ++j) {
                double dz = bark_s[i] - bark_s[j];
                double sp_db = (dz >= 0.0) ? (-10.0 * dz) : (25.0 * dz);
                double w = (sp_db > -65.0) ? pow(10.0, sp_db * 0.1) : 0.0;
                t->spread_short[r][i][j] = (float)w;
                row_sum += w;
            }
            if (row_sum > 0.0) {
                float inv = (float)(1.0 / row_sum);
                for (int j = 0; j < 13; ++j)
                    t->spread_short[r][i][j] *= inv;
            }
        }
    }
}

static inline void mpeg_layer3_psy_ensure_init(void)
{
#if defined(_WIN32)
    if (InterlockedCompareExchange(&g_mpeg_layer3_psy_init_state, 0, 0) == 2)
        return;
    if (InterlockedCompareExchange(&g_mpeg_layer3_psy_init_state, 1, 0) == 0) {
        mpeg_layer3_psy_build_tables();
        InterlockedExchange(&g_mpeg_layer3_psy_init_state, 2);
    } else {
        while (InterlockedCompareExchange(&g_mpeg_layer3_psy_init_state, 0, 0) != 2) {}
    }
#else
    if (__atomic_load_n(&g_mpeg_layer3_psy_init_state, __ATOMIC_ACQUIRE) == 2)
        return;
    int expected = 0;
    if (__atomic_compare_exchange_n(&g_mpeg_layer3_psy_init_state, &expected, 1,
                                    0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        mpeg_layer3_psy_build_tables();
        __atomic_store_n(&g_mpeg_layer3_psy_init_state, 2, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&g_mpeg_layer3_psy_init_state, __ATOMIC_ACQUIRE) != 2) {}
    }
#endif
}

/* ------------------------------------------------------------------ */
/* Fast 1024-point Real FFT power spectrum via 512-point complex FFT  */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_psycho_power_spectrum(
    const float *pcm_buf,
    int          pcm_read_pos,
    float        power[512])
{
    const mpeg_layer3_psy_tables *t = &g_mpeg_layer3_psy_tables;
    float re[512];
    float im[512];

    const int mask = MPEG_LAYER3_PCM_BUFFER_SAMPLES - 1;
    int pos = pcm_read_pos & mask;
    for (int k = 0; k < 288; ++k) {
        int i0 = k * 2;
        float x0 = pcm_buf[pos] * t->hann[i0];
        pos = (pos + 1) & mask;
        float x1 = pcm_buf[pos] * t->hann[i0 + 1];
        pos = (pos + 1) & mask;
        int dst = t->bitrev512[k];
        re[dst] = x0;
        im[dst] = x1;
    }
    for (int k = 288; k < 512; ++k) {
        int dst = t->bitrev512[k];
        re[dst] = 0.0f;
        im[dst] = 0.0f;
    }

    for (int half = 1; half < 512; half <<= 1) {
        int step = half << 1;
        const float *wr_tbl = t->tw_re + half;
        const float *wi_tbl = t->tw_im + half;
        for (int start = 0; start < 512; start += step) {
            for (int k = 0; k < half; ++k) {
                int i0 = start + k;
                int i1 = i0 + half;
                float wr = wr_tbl[k];
                float wi = wi_tbl[k];
                float r1 = re[i1], m1 = im[i1];
                float tr = wr * r1 - wi * m1;
                float ti = wr * m1 + wi * r1;
                float r0 = re[i0], m0 = im[i0];
                re[i0] = r0 + tr;
                im[i0] = m0 + ti;
                re[i1] = r0 - tr;
                im[i1] = m0 - ti;
            }
        }
    }

    const float norm = 1.0f / (576.0f * 576.0f);
    float dc = re[0] + im[0];
    power[0] = dc * dc * norm;
    power[256] = (re[256] * re[256] + im[256] * im[256]) * norm;

    for (int k = 1; k < 256; ++k) {
        int nk = 512 - k;
        float r1 = re[k],  i1 = im[k];
        float r2 = re[nk], i2 = im[nk];

        float er = 0.5f * (r1 + r2);
        float ei = 0.5f * (i1 - i2);
        float or_ = 0.5f * (i1 + i2);
        float oi  = 0.5f * (r2 - r1);

        float wr = t->unpack_re[k];
        float wi = t->unpack_im[k];
        float tr = wr * or_ - wi * oi;
        float ti = wr * oi  + wi * or_;

        float xk_r = er + tr, xk_i = ei + ti;
        float xnk_r = er - tr, xnk_i = ti - ei;

        power[k]       = (xk_r  * xk_r  + xk_i  * xk_i)  * norm;
        power[512 - k] = (xnk_r * xnk_r + xnk_i * xnk_i) * norm;
    }
}

/* ------------------------------------------------------------------ */
/* Compute calibrated masking thresholds xmin[sfb] for one granule    */
/* Supports both long blocks (22 bands) and short blocks (13x3 bands) */
/* ------------------------------------------------------------------ */

static inline float mpeg_layer3_psy_fast_log2f(float x)
{
    uint32_t bits;
    memcpy(&bits, &x, sizeof(bits));
    float e = (float)((int)(bits >> 23) - 127);
    uint32_t mb = (bits & 0x007FFFFFu) | 0x3F800000u;
    float m;
    memcpy(&m, &mb, sizeof(m));
    float d = m - 1.0f;
    return e + d * (1.33333337f - 0.33333334f * d);
}

static inline void mpeg_layer3_psychoacoustic_compute_ex(
    const float            *pcm_buf,
    int                     pcm_read_pos,
    const float            *mdct_out,      /* 576 MDCT lines (L/R domain) */
    mpeg_layer3_block_type  block_type,
    int                     sample_rate,
    float                  *out_xmin)      /* 39 floats out */
{
    mpeg_layer3_psy_ensure_init();

    int sfb_idx = mpeg_layer3_sfb_index(sample_rate);
    if (sfb_idx < 0) sfb_idx = 0;

    const mpeg_layer3_psy_tables *t = &g_mpeg_layer3_psy_tables;

    if (block_type == MPEG_LAYER3_BLOCK_SHORT) {
        /* True per-window short-block masking directly in MDCT domain
         * (zero temporal smearing across the 3 sub-windows -> kills pre-echo!) */
        const uint16_t *sfb_s = mpeg_layer3_sfb_short[sfb_idx];
        float band_e[3][13];
        float band_ton[3][13];

        for (int sfb = 0; sfb < 13; ++sfb) {
            int bs = sfb_s[sfb];
            int bw = sfb_s[sfb + 1] - bs;
            for (int w = 0; w < 3; ++w) {
                float e = 0.0f;
                float peak = 0.0f;
                for (int k = 0; k < bw; ++k) {
                    int line = bs + k;
                    int sb = line / 6;
                    int in_sb = line % 6;
                    float v = mdct_out[sb * 18 + w * 6 + in_sb];
                    float p = v * v;
                    e += p;
                    if (p > peak) peak = p;
                }
                band_e[w][sfb] = e;
                float mean = e / (float)(bw > 0 ? bw : 1);
                float crest = (mean > 1e-18f) ? (peak / mean) : 1.0f;
                float alpha = (bw > 1) ? ((crest - 1.0f) / (float)(bw - 1)) : 0.7f;
                if (alpha < 0.0f) alpha = 0.0f;
                if (alpha > 1.0f) alpha = 1.0f;
                band_ton[w][sfb] = alpha;
            }
        }

        for (int w = 0; w < 3; ++w) {
            for (int sfb = 0; sfb < 13; ++sfb) {
                const float *sp = t->spread_short[sfb_idx][sfb];
                float spread_e = 0.0f;
                for (int j = 0; j < 13; ++j)
                    spread_e += sp[j] * band_e[w][j];

                /* Strict tonal/noise masking offset (~22 dB tonal, ~10 dB noise)
                 * normalized by each short SFB's critical-band (Bark) width so
                 * wide low/mid short bands (sfb 0..4, 2.0-4.4 Bark) never
                 * overestimate masking on dense broadband signals like applause. */
                float mask_ratio = 0.10f * (1.0f - band_ton[w][sfb]) +
                                   0.0063f * band_ton[w][sfb];
                float thresh = spread_e * mask_ratio * t->inv_bark_span_short[sfb_idx][sfb];

                /* Anti-pre-echo protection: if next sub-window is much louder,
                 * tighten this quiet sub-window's threshold by 2x so noise never
                 * leaks backward before the transient! */
                if (w < 2 && band_e[w + 1][sfb] > band_e[w][sfb] * 6.0f) {
                    thresh *= 0.5f;
                }

                float ath = t->ath_short[sfb_idx][sfb];
                if (thresh < ath) thresh = ath;
                if (thresh < 1e-12f) thresh = 1e-12f;
                out_xmin[sfb * 3 + w] = thresh;
            }
        }
        return;
    }

    /* ---- Long / Start / Stop block psychoacoustic model ---- */
    float power[512];
    mpeg_layer3_psycho_power_spectrum(pcm_buf, pcm_read_pos, power);

    const uint16_t *sfb_l = mpeg_layer3_sfb_long[sfb_idx];
    float fft_e[22];
    float mdct_e[22];
    float band_ton[22];
    double tot_fft = 0.0;
    double tot_mdct = 0.0;

    for (int sfb = 0; sfb < 22; ++sfb) {
        int b0 = t->bin_start[sfb_idx][sfb];
        int b1 = t->bin_end[sfb_idx][sfb];
        int n = b1 - b0;
        float fe = 0.0f;
        float peak = 0.0f;
        for (int b = b0; b < b1; ++b) {
            float p = power[b];
            fe += p;
            if (p > peak) peak = p;
        }
        fft_e[sfb] = fe;
        tot_fft += (double)fe;

        int s0 = sfb_l[sfb];
        int s1 = sfb_l[sfb + 1];
        float me = 0.0f;
        for (int i = s0; i < s1; ++i)
            me += mdct_out[i] * mdct_out[i];
        mdct_e[sfb] = me;
        tot_mdct += (double)me;

        float mean = fe / (float)(n > 0 ? n : 1);
        float alpha = 0.7f;
        if (n >= 4 && mean > 1e-18f) {
            /* Johnston Spectral Flatness Measure (SFM): accurately detects
             * multiple narrow tonal partials inside a single wide SFB
             * (bells, harpsichord, glockenspiel) while staying ~0 on noise. */
            float floor_p = mean * 1e-5f + 1e-22f;
            float sum_log2 = 0.0f;
            for (int b = b0; b < b1; ++b)
                sum_log2 += mpeg_layer3_psy_fast_log2f(power[b] + floor_p);
            float log2_gm = sum_log2 / (float)n;
            float log2_am = mpeg_layer3_psy_fast_log2f(mean + floor_p);
            float sfm_db = 3.0103f * (log2_gm - log2_am);
            /* Hann-windowed white noise has E[SFM] ~ -3.0 dB; tonal partials <= -25 dB */
            alpha = (sfm_db + 3.0f) * (-1.0f / 26.0f);
        } else if (n > 1) {
            float crest = (mean > 1e-18f) ? (peak / mean) : 1.0f;
            alpha = (crest - 1.0f) / (float)(n - 1);
        }
        if (alpha < 0.0f) alpha = 0.0f;
        if (alpha > 1.0f) alpha = 1.0f;
        band_ton[sfb] = alpha;
    }

    /* Exact Parseval energy calibration from FFT domain to MDCT domain */
    float cal = (tot_fft > 1e-14 && tot_mdct > 1e-14)
        ? (float)(tot_mdct / tot_fft) : 16.0f;

    /* Blend calibrated FFT energy and exact MDCT band energy so transients
     * misaligned with the Hann FFT window are still accurately masked! */
    float eff_e[22];
    for (int sfb = 0; sfb < 22; ++sfb) {
        float ce = fft_e[sfb] * cal;
        /* Conservative minimum-leaning blend prevents over-estimating masking */
        eff_e[sfb] = (ce < mdct_e[sfb]) ? (0.65f * ce + 0.35f * mdct_e[sfb])
                                        : (0.35f * ce + 0.65f * mdct_e[sfb]);
    }

    for (int sfb = 0; sfb < 22; ++sfb) {
        const float *sp = t->spread_long[sfb_idx][sfb];
        float spread_e = 0.0f;
        for (int j = 0; j < 22; ++j)
            spread_e += sp[j] * eff_e[j];

        /* ISO/PEAQ masking offset: ~24 dB tonal (0.004), ~10 dB noise (0.10) */
        float mask_ratio = 0.10f * (1.0f - band_ton[sfb]) +
                           0.004f * band_ton[sfb];
        float thresh = spread_e * mask_ratio;

        float ath = t->ath_long[sfb_idx][sfb];
        if (thresh < ath) thresh = ath;
        if (thresh < 1e-12f) thresh = 1e-12f;
        out_xmin[sfb] = thresh;
    }

    for (int i = 22; i < 39; ++i)
        out_xmin[i] = out_xmin[21];
}

/* Legacy wrapper retained for source compatibility */
static inline void mpeg_layer3_psychoacoustic_compute(
    const float *pcm_buf,
    int          pcm_read_pos,
    int          sample_rate,
    float       *prev_phase,
    float       *prev_amp,
    float       *out_xmin)
{
    float dummy_mdct[576];
    memset(dummy_mdct, 0, sizeof(dummy_mdct));
    mpeg_layer3_psychoacoustic_compute_ex(
        pcm_buf, pcm_read_pos, dummy_mdct, MPEG_LAYER3_BLOCK_LONG,
        sample_rate, out_xmin);
    (void)prev_phase;
    (void)prev_amp;
}

/* ------------------------------------------------------------------ */
/* M/S Joint-Stereo masking threshold coupling (prevents L/R unmask)  */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_psychoacoustic_couple_ms(
    float       *xmin_l_to_m,
    float       *xmin_r_to_s,
    const float *mdct_side,
    int          sample_rate,
    int          is_short)
{
    mpeg_layer3_psy_ensure_init();
    int sfb_idx = mpeg_layer3_sfb_index(sample_rate);
    if (sfb_idx < 0) sfb_idx = 0;
    const mpeg_layer3_psy_tables *t = &g_mpeg_layer3_psy_tables;

    if (!is_short) {
        const uint16_t *sfb_l = mpeg_layer3_sfb_long[sfb_idx];
        for (int b = 0; b < 22; ++b) {
            float xl = xmin_l_to_m[b];
            float xr = xmin_r_to_s[b];
            float x_min = (xl < xr) ? xl : xr;
            /* Uncorrelated M and S quantization noise adds 0.5*eM + 0.5*eS to L/R.
             * Setting Mid threshold to min(xL, xR) prevents L/R unmasking bleed. */
            xmin_l_to_m[b] = x_min;

            /* Side threshold with Binaural Masking Level Difference (BMLD, <= 12 dB):
             * quiet stereo room ambience is ~12 dB less masked by loud in-phase Mid.
             * Pure mono (mdct_side == 0) is skipped upstream and still costs 0 bits. */
            float x_side = x_min * 0.36f;
            if (mdct_side) {
                int s0 = sfb_l[b], s1 = sfb_l[b + 1];
                float e_s = 0.0f;
                for (int i = s0; i < s1; ++i) e_s += mdct_side[i] * mdct_side[i];
                float bmld = e_s * 0.025f;
                float floor_bmld = x_min * 0.03125f; /* cap BMLD at 15 dB */
                if (bmld < floor_bmld) bmld = floor_bmld;
                float ath = t->ath_long[sfb_idx][b];
                if (bmld < ath) bmld = ath;
                if (bmld < x_side) x_side = bmld;
            }
            if (x_side < 1e-12f) x_side = 1e-12f;
            xmin_r_to_s[b] = x_side;
        }
    } else {
        const uint16_t *sfb_s = mpeg_layer3_sfb_short[sfb_idx];
        for (int sfb = 0; sfb < 13; ++sfb) {
            int bs = sfb_s[sfb];
            int bw = sfb_s[sfb + 1] - bs;
            float ath = t->ath_short[sfb_idx][sfb];
            for (int w = 0; w < 3; ++w) {
                int b = sfb * 3 + w;
                float xl = xmin_l_to_m[b];
                float xr = xmin_r_to_s[b];
                float x_min = (xl < xr) ? xl : xr;
                xmin_l_to_m[b] = x_min;

                float x_side = x_min * 0.36f;
                if (mdct_side) {
                    float e_s = 0.0f;
                    for (int k = 0; k < bw; ++k) {
                        int line = bs + k;
                        int sb = line / 6;
                        int in_sb = line % 6;
                        float v = mdct_side[sb * 18 + w * 6 + in_sb];
                        e_s += v * v;
                    }
                    float bmld = e_s * 0.025f;
                    float floor_bmld = x_min * 0.03125f;
                    if (bmld < floor_bmld) bmld = floor_bmld;
                    if (bmld < ath) bmld = ath;
                    if (bmld < x_side) x_side = bmld;
                }
                if (x_side < 1e-12f) x_side = 1e-12f;
                xmin_r_to_s[b] = x_side;
            }
        }
    }
}

#endif /* MPEG_LAYER3_PSYCHOACOUSTIC_MODEL_H */
