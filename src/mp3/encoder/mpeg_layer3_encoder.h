// ============================================================
// Datei:    mpeg_layer3_encoder.h
// Zweck:    Public-API-Implementierung des Encoders. Hält den
//           gesamten Encoder-State und ruft alle Pipeline-Stufen
//           in der richtigen Reihenfolge auf:
//
//   1. polyphase_analysis_filter  → 32 Subband-Samples/Zeitschritt
//   2. transient_detector         → Block-Switch-Entscheidung
//   3. psychoacoustic_model       → xmin[sfb] (Maskierungsschwellen)
//   4. stereo_mode_selector       → LR/MS/Intensity-Entscheidung
//   5. mdct_forward               → MDCT-Koeffizienten
//   6. quantizer                  → ix[576] + Scalefactoren
//   7. huffman_encoder            → Bit-Strings + Regionsgrenzen
//   8. bit_reservoir_writer       → Reservoir-Buchhaltung
//   9. bitstream_writer           → Frame-Bytes
//
// Davor:    —  (Entry Point für den Nutzer)
// Danach:   alle Encoder-Stufen-Header
// ============================================================

#ifndef MPEG_LAYER3_ENCODER_H
#define MPEG_LAYER3_ENCODER_H

#include "../include/mpeg_layer3.h"

#include "../common/mpeg_layer3_bit_writer.h"
#include "../common/mpeg_layer3_frame_header_format.h"
#include "../common/mpeg_layer3_scalefactor_bands.h"
#include "../common/mpeg_layer3_window_functions.h"
#include "../common/mpeg_layer3_tables.h"
#include "../common/mpeg_layer3_simd_dispatch.h"

/* Internal constants are needed by the early pipeline headers. */
#define MPEG_LAYER3_PCM_BUFFER_SAMPLES  4096
#define MPEG_LAYER3_FRAME_BUFFER_BYTES  4096
#define MPEG_LAYER3_RESERVOIR_MAX_BYTES  511

#include "mpeg_layer3_polyphase_analysis_filter.h"
#include "mpeg_layer3_transient_detector.h"
#include "mpeg_layer3_psychoacoustic_model.h"
#include "mpeg_layer3_stereo_mode_selector.h"
#include "mpeg_layer3_mdct_forward.h"
#include "mpeg_layer3_quantizer.h"
#include "mpeg_layer3_huffman_encoder.h"
#include "mpeg_layer3_bit_reservoir_writer.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include <time.h>
#include <limits.h>
#if defined(_WIN32)
#include <windows.h>
#endif

/* ------------------------------------------------------------------ */
/* Internal constants                                                 */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* Encoder state struct                                               */
/* ------------------------------------------------------------------ */

struct mpeg_layer3_encoder {
    mpeg_layer3_encoder_config cfg;
    mpeg_layer3_simd_table     simd;
    float                      pow43_table[MPEG_LAYER3_MAX_QUANTIZED_VALUE + 1];

    /* ---- Input PCM ring buffer ---- */
    float   pcm_buf[2][MPEG_LAYER3_PCM_BUFFER_SAMPLES]; /* [ch][sample] */
    int     pcm_write;    /* next write position */
    int     pcm_read;     /* next read position  */
    int     pcm_avail;    /* samples available per channel */

    /* ---- Polyphase analysis state ---- */
    float   analysis_buf[2][512];  /* history per channel */
    int     analysis_offset[2];    /* circular write offset for the 512-sample analysis FIFO */

    /* ---- MDCT overlap-add state ---- */
    float   mdct_overlap[2][32][18];

    /* ---- Psychoacoustic model state ---- */
    float   psy_prev_pcm[2][1024];    /* previous PCM for FFT */
    float   psy_prev_phase[2][1024];  /* previous FFT phases   */
    float   psy_prev_amp[2][1024];    /* previous FFT amps     */

    /* ---- Transient detector state ---- */
    float   transient_prev_energy[2][8]; /* prior sub-window energies */
    int     transient_block_state[2];    /* previous granule block type */
    int     prev_late_transient;         /* 1 if prior granule had attack in late half */

    /* ---- Bit reservoir ---- */
    int     reservoir_bits;  /* bits currently in reservoir */
    int     res_avail_bytes;
    int     res_slot_count;
#define MPEG_LAYER3_RES_MAX_SLOTS 64
    struct {
        uint8_t *slot_ptr;
        int      slot_bytes;
    } res_slots[MPEG_LAYER3_RES_MAX_SLOTS];
    int     padding_remainder;
    int     padding_bitrate_kbps;
    int64_t abr_credit_bits;
    int     abr_target_remainder;
    int     abr_pending_target_remainder;
    int     abr_frame_budget_bits;
    int     abr_main_data_budget_bits;
    int     abr_padding_remainders[15];

    /* ---- VBR/ABR state ---- */
    long long total_frames;
    long long total_bytes;
    uint64_t total_input_samples;
    int      flush_complete;

    /* ---- Xing header support ---- */
    uint32_t xing_toc[100];     /* seek table */
    uint32_t xing_frame_count;
    uint64_t xing_byte_count;
    /* byte offset where the first frame starts in the output stream */
    size_t   xing_frame_offset;

    /* ---- Current-frame scratchpad ---- */
    float   subband[2][2][18][32]; /* [gr][ch][time][sb] */
    float   mdct_out[2][2][576]; /* [gr][ch][freq_line] */
    int     ix[2][2][576];       /* [gr][ch]: quantized */
    int     scalefac[2][2][57];  /* long bands + 12 short bands x 3 windows */
    float   xmin[2][2][39];      /* [gr][ch][sfb]: calibrated masking thresholds */
    mpeg_layer3_block_type block_type[2][2]; /* [gr][ch] */
    int     frame_ms_stereo;     /* 1 if current frame uses M/S stereo, 0 for L/R */

    /* ---- Frame output scratch ---- */
    uint8_t frame_buf[MPEG_LAYER3_FRAME_BUFFER_BYTES];

    /* Optional forensic trace, enabled with MPEG_LAYER3_TRACE=<csv path>. */
    FILE    *trace_file;
    uint64_t trace_frame;
};

static inline double mpeg_layer3_trace_now(void)
{
#if defined(_WIN32)
    LARGE_INTEGER counter;
    LARGE_INTEGER frequency;
    QueryPerformanceCounter(&counter);
    QueryPerformanceFrequency(&frequency);
    return (double)counter.QuadPart / (double)frequency.QuadPart;
#else
    return (double)clock() / (double)CLOCKS_PER_SEC;
#endif
}

/* This stage needs the complete encoder state, so include it after the struct. */
#include "mpeg_layer3_bitstream_writer.h"

/* ------------------------------------------------------------------ */
/* Helpers                                                            */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_enc_validate_config(
    const mpeg_layer3_encoder_config *cfg)
{
    if (!cfg) return MPEG_LAYER3_ERR_NULL_PTR;
    if (cfg->channels < 1 || cfg->channels > 2) return MPEG_LAYER3_ERR_CONFIG;
    if (mpeg_layer3_sfb_index(cfg->sample_rate) < 0) return MPEG_LAYER3_ERR_CONFIG;
    if ((cfg->channels == 1 &&
         cfg->channel_mode_hint != MPEG_LAYER3_CHANNEL_MONO) ||
        (cfg->channels == 2 &&
         (cfg->channel_mode_hint < MPEG_LAYER3_CHANNEL_STEREO ||
          cfg->channel_mode_hint > MPEG_LAYER3_CHANNEL_DUAL)))
        return MPEG_LAYER3_ERR_CONFIG;
    if (cfg->rate_mode != MPEG_LAYER3_RATE_MODE_CBR &&
        cfg->rate_mode != MPEG_LAYER3_RATE_MODE_ABR &&
        cfg->rate_mode != MPEG_LAYER3_RATE_MODE_VBR)
        return MPEG_LAYER3_ERR_CONFIG;
    if (cfg->rate_mode == MPEG_LAYER3_RATE_MODE_VBR &&
        (cfg->vbr_quality < 0 || cfg->vbr_quality > 9))
        return MPEG_LAYER3_ERR_CONFIG;
    if (cfg->enable_xing_header != 0 || cfg->enable_gapless_info != 0)
        return MPEG_LAYER3_ERR_CONFIG;
    const int bitrate_row = cfg->sample_rate >= 32000 ? 0 : 1;
    int bitrate_supported = 0;
    if (cfg->rate_mode == MPEG_LAYER3_RATE_MODE_ABR) {
        const int minimum_bitrate =
            mpeg_layer3_bitrate_table[bitrate_row][1];
        const int maximum_bitrate =
            mpeg_layer3_bitrate_table[bitrate_row][14];
        bitrate_supported = cfg->bitrate_kbps >= minimum_bitrate &&
            cfg->bitrate_kbps <= maximum_bitrate;
    } else {
        for (int i = 1; i < 15; ++i)
            if (mpeg_layer3_bitrate_table[bitrate_row][i] ==
                    cfg->bitrate_kbps)
                bitrate_supported = 1;
    }
    if (!bitrate_supported) return MPEG_LAYER3_ERR_CONFIG;
    return MPEG_LAYER3_OK;
}

/* ------------------------------------------------------------------ */
/* API implementations                                                */
/* ------------------------------------------------------------------ */

mpeg_layer3_encoder *mpeg_layer3_encoder_create(
    const mpeg_layer3_encoder_config *cfg)
{
    if (mpeg_layer3_enc_validate_config(cfg) != MPEG_LAYER3_OK)
        return NULL;

    mpeg_layer3_encoder *enc =
        (mpeg_layer3_encoder *)calloc(1, sizeof(mpeg_layer3_encoder));
    if (!enc) return NULL;

    enc->cfg = *cfg;
    mpeg_layer3_simd_table_init(&enc->simd, cfg->simd_override);
    for (int magnitude = 1;
         magnitude <= MPEG_LAYER3_MAX_QUANTIZED_VALUE;
         ++magnitude) {
        enc->pow43_table[magnitude] =
            powf((float)magnitude, 4.0f / 3.0f);
    }

#if defined(_MSC_VER)
    char *trace_path = NULL;
    size_t trace_path_length = 0;
    if (_dupenv_s(
            &trace_path, &trace_path_length, "MPEG_LAYER3_TRACE") != 0)
        trace_path = NULL;
#else
    const char *trace_path = getenv("MPEG_LAYER3_TRACE");
#endif
    if (trace_path && trace_path[0] != '\0') {
        int trace_opened = 0;
#if defined(_MSC_VER)
        trace_opened = fopen_s(&enc->trace_file, trace_path, "w") == 0;
#else
        enc->trace_file = fopen(trace_path, "w");
        trace_opened = enc->trace_file != NULL;
#endif
        if (trace_opened) {
            fprintf(enc->trace_file, "# trace_version=4,encoder=mpeg_layer3,sample_rate=%d,channels=%d,bitrate_kbps=%d\n",
                cfg->sample_rate, cfg->channels, cfg->bitrate_kbps);
            fprintf(enc->trace_file,
                "frame,granule,channel,block_type,global_gain,part2_3_length,"
                "scalefac_compress,scalefac_scale,preflag,big_values,table0,table1,table2,frame_bytes,analysis_seconds,"
                "quant_seconds,pack_seconds,subband_energy,mdct_energy,mdct_peak,quant_energy,psy_threshold_energy,"
                "nonzero,max_abs,mdct_peak_index,quant_peak_index,"
                "short_scalefac_nonzero,short_scalefac_max");
            for (int sfb = 0; sfb < 22; ++sfb)
                fprintf(enc->trace_file, ",mdct_energy_sfb_%02d", sfb);
            for (int sfb = 0; sfb < 22; ++sfb)
                fprintf(enc->trace_file, ",scalefac_sfb_%02d", sfb);
            for (int sfb = 0; sfb < 22; ++sfb)
                fprintf(enc->trace_file,
                    ",long_band_error_sfb_%02d,long_band_xmin_sfb_%02d",
                    sfb, sfb);
            fputc('\n', enc->trace_file);
        }
    }
#if defined(_MSC_VER)
    free(trace_path);
#endif
    return enc;
}

void mpeg_layer3_encoder_destroy(mpeg_layer3_encoder *enc) {
    if (enc && enc->trace_file)
        fclose(enc->trace_file);
    free(enc);
}

static inline void mpeg_layer3_encoder_trace_frame(
    mpeg_layer3_encoder *enc,
    const mpeg_layer3_frame_quant_result *quant,
    int n_gr,
    int n_ch,
    size_t frame_bytes,
    double analysis_seconds,
    double quant_seconds,
    double pack_seconds)
{
    if (!enc || !enc->trace_file || !quant) return;

    int sfb_idx = mpeg_layer3_sfb_index(enc->cfg.sample_rate);
    for (int gr = 0; gr < n_gr; ++gr) {
        for (int ch = 0; ch < n_ch; ++ch) {
            double mdct_energy = 0.0;
            double subband_energy = 0.0;
            double psy_threshold_energy = 0.0;
            double quant_energy = 0.0;
            int nonzero = 0;
            int max_abs = 0;
            int short_scalefac_nonzero = 0;
            int short_scalefac_max = 0;
            int mdct_peak_index = 0;
            int quant_peak_index = 0;
            float mdct_peak = 0.0f;
            int quant_peak = 0;
            for (int i = 0; i < 576; ++i) {
                float mdct = enc->mdct_out[gr][ch][i];
                int value = enc->ix[gr][ch][i];
                mdct_energy += (double)mdct * (double)mdct;
                if (fabsf(mdct) > mdct_peak) {
                    mdct_peak = fabsf(mdct);
                    mdct_peak_index = i;
                }
                quant_energy += (double)value * (double)value;
                if (value != 0) ++nonzero;
                if (abs(value) > max_abs) max_abs = abs(value);
                if (abs(value) > quant_peak) {
                    quant_peak = abs(value);
                    quant_peak_index = i;
                }
            }
            for (int time = 0; time < 18; ++time)
                for (int band = 0; band < 32; ++band) {
                    float sample = enc->subband[gr][ch][time][band];
                    subband_energy += (double)sample * (double)sample;
                }
            for (int sfb = 0; sfb < 21; ++sfb)
                psy_threshold_energy += enc->xmin[gr][ch][sfb];
            for (int i = 21; i < 57; ++i) {
                if (enc->scalefac[gr][ch][i] != 0) ++short_scalefac_nonzero;
                if (enc->scalefac[gr][ch][i] > short_scalefac_max)
                    short_scalefac_max = enc->scalefac[gr][ch][i];
            }

            fprintf(enc->trace_file,
                "%llu,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%zu,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%d,%d,%d,%d,%d,%d",
                (unsigned long long)enc->trace_frame, gr, ch,
                (int)enc->block_type[gr][ch],
                quant->global_gain[gr][ch],
                quant->part2_3_length[gr][ch],
                quant->scalefac_compress[gr][ch],
                quant->scalefac_scale[gr][ch],
                quant->preflag[gr][ch],
                quant->big_values[gr][ch],
                quant->table_select[gr][ch][0],
                quant->table_select[gr][ch][1],
                quant->table_select[gr][ch][2],
                frame_bytes,
                analysis_seconds,
                quant_seconds,
                pack_seconds,
                subband_energy, mdct_energy, (double)mdct_peak, quant_energy,
                psy_threshold_energy, nonzero, max_abs, mdct_peak_index,
                quant_peak_index,
                short_scalefac_nonzero, short_scalefac_max);
            for (int sfb = 0; sfb < 22; ++sfb) {
                int start = mpeg_layer3_sfb_long[sfb_idx][sfb];
                int end = mpeg_layer3_sfb_long[sfb_idx][sfb + 1];
                double band_energy = 0.0;
                for (int i = start; i < end; ++i) {
                    float value = enc->mdct_out[gr][ch][i];
                    band_energy += (double)value * (double)value;
                }
                fprintf(enc->trace_file, ",%.9g", band_energy);
            }
            for (int sfb = 0; sfb < 22; ++sfb)
                fprintf(enc->trace_file, ",%d", enc->scalefac[gr][ch][sfb]);
            if (enc->block_type[gr][ch] == MPEG_LAYER3_BLOCK_SHORT) {
                for (int sfb = 0; sfb < 22; ++sfb)
                    fputs(",,", enc->trace_file);
            } else {
                const double global_factor = pow(
                    2.0, ((double)quant->global_gain[gr][ch] - 210.0) / 4.0);
                const int scalefac_step =
                    quant->scalefac_scale[gr][ch] ? 2 : 1;
                for (int sfb = 0; sfb < 22; ++sfb) {
                    int start = mpeg_layer3_sfb_long[sfb_idx][sfb];
                    int end = mpeg_layer3_sfb_long[sfb_idx][sfb + 1];
                    int scalefac = enc->scalefac[gr][ch][sfb];
                    int pretab = sfb < 21 && quant->preflag[gr][ch]
                        ? mpeg_layer3_pretab[sfb]
                        : 0;
                    double factor = global_factor * pow(
                        2.0, -0.5 * (double)(scalefac_step *
                            (scalefac + pretab)));
                    double reconstruction_error = 0.0;
                    for (int i = start; i < end; ++i) {
                        int value = enc->ix[gr][ch][i];
                        double magnitude = (double)(value < 0 ? -value : value);
                        double reconstructed = magnitude == 0.0
                            ? 0.0
                            : (value < 0 ? -1.0 : 1.0) *
                                pow(magnitude, 4.0 / 3.0) * factor;
                        double difference =
                            (double)enc->mdct_out[gr][ch][i] - reconstructed;
                        reconstruction_error += difference * difference;
                    }
                    fprintf(enc->trace_file, ",%.9g,%.9g",
                        reconstruction_error,
                        (double)enc->xmin[gr][ch][sfb]);
                }
            }
            fputc('\n', enc->trace_file);
        }
    }
    fflush(enc->trace_file);
    ++enc->trace_frame;
}

/*
 * Internal: encode one complete MPEG frame worth of PCM (1152 samples for
 * MPEG-1, 576 samples for MPEG-2/2.5).
 * Returns bytes written into out, or (size_t)-1 on error.
 */
static inline size_t mpeg_layer3_enc_encode_frame(
    mpeg_layer3_encoder *enc,
    uint8_t             *out,
    size_t               out_cap)
{
    int n_ch = enc->cfg.channels;
    int n_gr = (enc->cfg.sample_rate >= 32000) ? 2 : 1;
    const int tracing = enc->trace_file != NULL;
    double analysis_start = tracing ? mpeg_layer3_trace_now() : 0.0;
    /* MPEG-1 = 2 granules (44.1/48/32 kHz), MPEG-2/2.5 = 1 granule */

    const int samples_per_frame = (enc->cfg.sample_rate >= 32000)
        ? MPEG_LAYER3_SAMPLES_PER_FRAME : MPEG_LAYER3_SAMPLES_PER_GRANULE;
    const int sfb_idx = mpeg_layer3_sfb_index(enc->cfg.sample_rate);

    /* ---- Per-granule analysis, block selection, MDCT (L/R), and psychoacoustics ---- */
    for (int gr = 0; gr < n_gr; ++gr) {
        const int gr_read = enc->pcm_read + gr * MPEG_LAYER3_SAMPLES_PER_GRANULE;

        for (int ch = 0; ch < n_ch; ++ch) {
            /* Analysis filterbank: 32 subband samples with hybrid inversion. */
            mpeg_layer3_analysis_filter_step(
                enc->pcm_buf[ch], gr_read,
                enc->analysis_buf[ch], &enc->analysis_offset[ch],
                &enc->subband[gr][ch][0][0], &enc->simd,
                MPEG_LAYER3_PCM_BUFFER_SAMPLES);
        }

        /* Share the block-switch decision across channels to keep stereo
         * granules aligned. Detect early (bit 0: 0..143), mid (bit 1: 144..359),
         * and late (bit 2: 360..575) attacks. */
        int trans_flags = 0;
        for (int ch = 0; ch < n_ch; ++ch) {
            trans_flags |= mpeg_layer3_transient_detect_flags(
                enc->pcm_buf[ch], gr_read, enc->transient_prev_energy[ch]);
        }
        int transient = (trans_flags != 0);
        /* Only pre-arm START from next granule if next granule has an EARLY
         * attack (samples 0..143) which reaches in36[24..29] of next gr!
         * Mid/late attacks in next gr land in gr+2, so next gr itself will
         * cleanly become START (win_start[30..35]=0) and gr+2 will be SHORT! */
        int next_early_transient = 0;
        if (gr + 1 < n_gr) {
            for (int ch = 0; ch < n_ch; ++ch) {
                if (mpeg_layer3_transient_peek_flags(
                        enc->pcm_buf[ch],
                        enc->pcm_read +
                            (gr + 1) * MPEG_LAYER3_SAMPLES_PER_GRANULE,
                        enc->transient_prev_energy[ch]) & 1)
                    next_early_transient = 1;
            }
        } else if (enc->pcm_avail >=
                   samples_per_frame + MPEG_LAYER3_SAMPLES_PER_GRANULE) {
            for (int ch = 0; ch < n_ch; ++ch) {
                if (mpeg_layer3_transient_peek_flags(
                        enc->pcm_buf[ch],
                        enc->pcm_read + samples_per_frame,
                        enc->transient_prev_energy[ch]) & 1)
                    next_early_transient = 1;
            }
        }
        /* Compute current granule subband energy (already polyphase-filtered) */
        double cur_sb_energy = 0.0;
        for (int ch = 0; ch < n_ch; ++ch) {
            const float *sb = &enc->subband[gr][ch][0][0];
            for (int k = 0; k < 18 * 32; ++k)
                cur_sb_energy += (double)sb[k] * (double)sb[k];
        }

        /* Because the 512-tap polyphase filterbank delays attacks by ~240
         * samples, a mid/late transient (w >= 2) in the previous granule
         * lands inside THIS granule's MDCT window (and late w >= 5 reaches
         * the following granule too). For early attacks (bit 0), only hold
         * SHORT into gr+1 when the delayed attack body actually continues
         * into this granule's subband energy (prevents spurious extra SHORT
         * blocks on isolated impulses followed by silence). */
        mpeg_layer3_block_type previous =
            (mpeg_layer3_block_type)enc->transient_block_state[0];
        int hold_short = 0;
        if (previous == MPEG_LAYER3_BLOCK_SHORT) {
            if (enc->prev_late_transient > 0) {
                hold_short = 1;
            } else if (enc->prev_late_transient < 0 && cur_sb_energy > 1e-4) {
                hold_short = 1;
            }
        }
        mpeg_layer3_block_type block_type =
            mpeg_layer3_transient_select_block_type(
                previous, transient || next_early_transient || hold_short);
        int next_hold = (enc->prev_late_transient > 0) ? (enc->prev_late_transient - 1) : 0;
        if (trans_flags & 4) {
            /* Late attack (360..575): needs SHORT in gr+1 AND gr+2 */
            if (next_hold < 2) next_hold = 2;
        } else if (trans_flags & 2) {
            /* Mid attack (144..359): needs SHORT in gr+1 */
            if (next_hold < 1) next_hold = 1;
        } else if ((trans_flags & 1) && next_hold == 0) {
            /* Early attack (0..143): conditionally hold SHORT in gr+1 if
             * significant delayed attack energy arrives in gr+1's subbands. */
            next_hold = -1;
        }
        enc->prev_late_transient = next_hold;
        for (int ch = 0; ch < n_ch; ++ch) {
            enc->block_type[gr][ch] = block_type;
            enc->transient_block_state[ch] = (int)block_type;
        }

        /* Compute Forward MDCT in L/R domain first (linear transform -> keeps
         * mdct_overlap artifact-free across per-frame M/S <-> L/R switches). */
        for (int ch = 0; ch < n_ch; ++ch) {
            mpeg_layer3_mdct_forward_compute(
                (const float (*)[32])enc->subband[gr][ch],
                enc->mdct_overlap[ch],
                enc->block_type[gr][ch],
                enc->mdct_out[gr][ch],
                &enc->simd);

            /* Psychoacoustic thresholds in L/R domain (both long & short). */
            mpeg_layer3_psychoacoustic_compute_ex(
                enc->pcm_buf[ch],
                gr_read,
                enc->mdct_out[gr][ch],
                enc->block_type[gr][ch],
                enc->cfg.sample_rate,
                enc->xmin[gr][ch]);
        }
    }

    /* ---- Dynamic Per-Frame M/S vs L/R Joint-Stereo Selection ---- */
    enc->frame_ms_stereo = 0;
    if (n_ch == 2 &&
        enc->cfg.channel_mode_hint == MPEG_LAYER3_CHANNEL_JOINT_STEREO) {
        static const float INV_SQRT2 = 0.70710678118654752440f;
        double cost_lr = 0.0;
        double cost_ms = 0.0;
        double tot_energy = 0.0;
        const uint16_t *sfb_l = mpeg_layer3_sfb_long[sfb_idx >= 0 ? sfb_idx : 0];

        for (int gr = 0; gr < n_gr; ++gr) {
            const float *xl = enc->mdct_out[gr][0];
            const float *xr = enc->mdct_out[gr][1];
            const float *tl = enc->xmin[gr][0];
            const float *tr = enc->xmin[gr][1];

            if (enc->block_type[gr][0] != MPEG_LAYER3_BLOCK_SHORT) {
                for (int sfb = 0; sfb < 21; ++sfb) {
                    int s0 = sfb_l[sfb];
                    int s1 = sfb_l[sfb + 1];
                    float el = 0.0f, er = 0.0f, em = 0.0f, es = 0.0f;
                    for (int i = s0; i < s1; ++i) {
                        float l = xl[i], r = xr[i];
                        float m = (l + r) * INV_SQRT2;
                        float s = (l - r) * INV_SQRT2;
                        el += l * l; er += r * r;
                        em += m * m; es += s * s;
                    }
                    tot_energy += (double)(el + er);
                    float inv_tl = 1.0f / tl[sfb];
                    float inv_tr = 1.0f / tr[sfb];
                    float inv_tmin = (tl[sfb] < tr[sfb]) ? inv_tl : inv_tr;
                    double bw = (double)(s1 - s0);
                    cost_lr += bw * (double)(mpeg_layer3_fast_log2f(1.0f + el * inv_tl) +
                                             mpeg_layer3_fast_log2f(1.0f + er * inv_tr));
                    cost_ms += bw * (double)(mpeg_layer3_fast_log2f(1.0f + em * inv_tmin) +
                                             mpeg_layer3_fast_log2f(1.0f + es * inv_tmin));
                }
            } else {
                const uint16_t *sfb_s = mpeg_layer3_sfb_short[sfb_idx >= 0 ? sfb_idx : 0];
                for (int sfb = 0; sfb < 12; ++sfb) {
                    int bs = sfb_s[sfb];
                    int bw = sfb_s[sfb + 1] - bs;
                    for (int w = 0; w < 3; ++w) {
                        float el = 0.0f, er = 0.0f, em = 0.0f, es = 0.0f;
                        for (int k = 0; k < bw; ++k) {
                            int line = bs + k;
                            int idx = (line / 6) * 18 + w * 6 + (line % 6);
                            float l = xl[idx], r = xr[idx];
                            float m = (l + r) * INV_SQRT2;
                            float s = (l - r) * INV_SQRT2;
                            el += l * l; er += r * r;
                            em += m * m; es += s * s;
                        }
                        tot_energy += (double)(el + er);
                        int b_idx = sfb * 3 + w;
                        float t_l = tl[b_idx] > 1e-12f ? tl[b_idx] : 1e-12f;
                        float t_r = tr[b_idx] > 1e-12f ? tr[b_idx] : 1e-12f;
                        float inv_tl = 1.0f / t_l;
                        float inv_tr = 1.0f / t_r;
                        float inv_tmin = (t_l < t_r) ? inv_tl : inv_tr;
                        cost_lr += (double)bw * (double)(mpeg_layer3_fast_log2f(1.0f + el * inv_tl) +
                                                         mpeg_layer3_fast_log2f(1.0f + er * inv_tr));
                        cost_ms += (double)bw * (double)(mpeg_layer3_fast_log2f(1.0f + em * inv_tmin) +
                                                         mpeg_layer3_fast_log2f(1.0f + es * inv_tmin));
                    }
                }
            }
        }

        /* Default to M/S on silence or whenever M/S perceptual cost <= L/R cost */
        int use_ms = (tot_energy < 1e-10) || (cost_ms <= cost_lr * 1.005);
        enc->frame_ms_stereo = use_ms;

        if (use_ms) {
            for (int gr = 0; gr < n_gr; ++gr) {
                float *ml = enc->mdct_out[gr][0];
                float *mr = enc->mdct_out[gr][1];
                for (int i = 0; i < 576; ++i) {
                    float l = ml[i], r = mr[i];
                    ml[i] = (l + r) * INV_SQRT2;
                    mr[i] = (l - r) * INV_SQRT2;
                }
                mpeg_layer3_psychoacoustic_couple_ms(
                    enc->xmin[gr][0], enc->xmin[gr][1],
                    mr, enc->cfg.sample_rate,
                    enc->block_type[gr][0] == MPEG_LAYER3_BLOCK_SHORT);
            }
        }
    }

    double analysis_seconds =
        tracing ? (mpeg_layer3_trace_now() - analysis_start) : 0.0;
    /* ---- Step 6: Quantization (both granules) ---- */
    double quant_start = tracing ? mpeg_layer3_trace_now() : 0.0;
    if (enc->cfg.rate_mode == MPEG_LAYER3_RATE_MODE_ABR &&
        !mpeg_layer3_abr_prepare_frame(enc)) {
        return (size_t)-1;
    }
    mpeg_layer3_frame_quant_result quant;
    mpeg_layer3_quantize_frame(
        (const float (*)[2][576])enc->mdct_out,
        (const float (*)[2][39])enc->xmin,
        (const mpeg_layer3_block_type (*)[2])enc->block_type,
        n_gr, n_ch, enc->cfg.sample_rate,
        enc->cfg.bitrate_kbps, enc->reservoir_bits,
        enc->abr_main_data_budget_bits, enc->cfg.enable_crc,
        enc->cfg.rate_mode, enc->cfg.vbr_quality,
        enc->pow43_table,
        &enc->simd,
        (int (*)[2][576])enc->ix,
        (int (*)[2][57])enc->scalefac,
        &quant);
    double quant_seconds =
        tracing ? (mpeg_layer3_trace_now() - quant_start) : 0.0;

    /* ---- Step 7-9: Huffman + reservoir + bitstream ---- */
    double pack_start = tracing ? mpeg_layer3_trace_now() : 0.0;
    size_t written = mpeg_layer3_bitstream_pack(
        enc, out, out_cap, &quant, n_gr, n_ch);
    if (written == (size_t)-1)
        return (size_t)-1;
    double pack_seconds =
        tracing ? (mpeg_layer3_trace_now() - pack_start) : 0.0;

    if (tracing) {
        mpeg_layer3_encoder_trace_frame(
            enc, &quant, n_gr, n_ch, written,
            analysis_seconds, quant_seconds, pack_seconds);
    }

    /* Advance PCM read pointer */
    enc->pcm_read = (enc->pcm_read + samples_per_frame)
                    % MPEG_LAYER3_PCM_BUFFER_SAMPLES;
    enc->pcm_avail -= samples_per_frame;
    ++enc->total_frames;
    enc->total_bytes += (long long)written;

    return written;
}

/* ------------------------------------------------------------------ */
/* Public encode function                                             */
/* ------------------------------------------------------------------ */

size_t mpeg_layer3_encoder_encode(
    mpeg_layer3_encoder *enc,
    const float         *pcm,
    size_t               n_samples,
    uint8_t             *out,
    size_t               out_cap)
{
    if (!enc || !pcm || !out || enc->flush_complete)
        return (size_t)-1;
    if (enc->total_input_samples >
            UINT64_MAX - MPEG_LAYER3_ENCODER_OUTPUT_DELAY_SAMPLES ||
        n_samples > UINT64_MAX - MPEG_LAYER3_ENCODER_OUTPUT_DELAY_SAMPLES -
            enc->total_input_samples)
        return (size_t)-1;

    int     n_ch     = enc->cfg.channels;
    int     samples_per_frame = (enc->cfg.sample_rate >= 32000)
        ? MPEG_LAYER3_SAMPLES_PER_FRAME : MPEG_LAYER3_SAMPLES_PER_GRANULE;
    int     lookahead_avail = samples_per_frame + MPEG_LAYER3_SAMPLES_PER_GRANULE;
    size_t  written  = 0;
    size_t  in_pos   = 0;

    /* Reset transient reservoir pointers at each encode() output buffer boundary */
    enc->res_slot_count  = 0;
    enc->res_avail_bytes = 0;
    enc->reservoir_bits  = 0;

    /* Buffer incoming PCM; keep 1 granule of lookahead while more samples exist
     * in this call so cross-frame transients arm START blocks on time. */
    while (in_pos < n_samples) {
        int w = enc->pcm_write;
        enc->pcm_buf[0][w] = pcm[in_pos * n_ch];
        if (n_ch == 2)
            enc->pcm_buf[1][w] = pcm[in_pos * n_ch + 1];
        else
            enc->pcm_buf[1][w] = enc->pcm_buf[0][w];

        enc->pcm_write = (w + 1) % MPEG_LAYER3_PCM_BUFFER_SAMPLES;
        ++enc->pcm_avail;
        ++in_pos;
        ++enc->total_input_samples;

        if (enc->pcm_avail >= lookahead_avail) {
            if (written + MPEG_LAYER3_FRAME_BUFFER_BYTES > out_cap)
                return (size_t)-1;
            size_t w2 = mpeg_layer3_enc_encode_frame(
                enc, out + written, out_cap - written);
            if (w2 == (size_t)-1) return (size_t)-1;
            written += w2;
        }
    }

    /* Drain any complete frame remaining at the end of this encode() call */
    while (enc->pcm_avail >= samples_per_frame) {
        if (written + MPEG_LAYER3_FRAME_BUFFER_BYTES > out_cap)
            return (size_t)-1;
        size_t w2 = mpeg_layer3_enc_encode_frame(
            enc, out + written, out_cap - written);
        if (w2 == (size_t)-1) return (size_t)-1;
        written += w2;
    }
    return written;
}

size_t mpeg_layer3_encoder_encode_int16(
    mpeg_layer3_encoder *enc,
    const int16_t       *pcm,
    size_t               n_samples,
    uint8_t             *out,
    size_t               out_cap)
{
    if (!enc || !pcm || !out) return (size_t)-1;

    float tmp[2304];
    int n_ch = enc->cfg.channels;
    size_t max_samples = sizeof(tmp) / (sizeof(tmp[0]) * (size_t)n_ch);
    size_t written = 0;
    size_t input_pos = 0;

    while (input_pos < n_samples) {
        size_t chunk = n_samples - input_pos;
        if (chunk > max_samples) chunk = max_samples;

        size_t values = chunk * (size_t)n_ch;
        for (size_t i = 0; i < values; ++i)
            tmp[i] = (float)pcm[input_pos * (size_t)n_ch + i] / 32768.0f;

        size_t bytes = mpeg_layer3_encoder_encode(
            enc, tmp, chunk, out + written, out_cap - written);
        if (bytes == (size_t)-1) return (size_t)-1;
        written += bytes;
        input_pos += chunk;
    }

    return written;
}

size_t mpeg_layer3_encoder_flush(
    mpeg_layer3_encoder *enc,
    uint8_t             *out,
    size_t               out_cap)
{
    if (!enc || !out) return (size_t)-1;
    if (enc->flush_complete) return 0;
    if (enc->total_input_samples == 0) {
        enc->flush_complete = 1;
        return 0;
    }

    /* Preserve all input samples after the measured MP3 output delay. */
    size_t written = 0;
    int samples_per_frame = (enc->cfg.sample_rate >= 32000)
        ? MPEG_LAYER3_SAMPLES_PER_FRAME : MPEG_LAYER3_SAMPLES_PER_GRANULE;
    const uint64_t samples_to_cover =
        enc->total_input_samples + MPEG_LAYER3_ENCODER_OUTPUT_DELAY_SAMPLES;
    const uint64_t required_frames =
        samples_to_cover / (uint64_t)samples_per_frame +
        (samples_to_cover % (uint64_t)samples_per_frame != 0);
    if (required_frames > (uint64_t)LLONG_MAX ||
        required_frames < (uint64_t)enc->total_frames)
        return (size_t)-1;

    const uint64_t frames_to_write =
        required_frames - (uint64_t)enc->total_frames;
    if (frames_to_write == 0) {
        enc->flush_complete = 1;
        return 0;
    }

    const int bitrate_row = enc->cfg.sample_rate >= 32000 ? 0 : 1;
    const int maximum_bitrate =
        enc->cfg.rate_mode == MPEG_LAYER3_RATE_MODE_ABR
            ? mpeg_layer3_bitrate_table[bitrate_row][14]
            : enc->cfg.bitrate_kbps;
    const int frame_coefficient =
        enc->cfg.sample_rate >= 32000 ? 144 : 72;
    const size_t maximum_frame_bytes =
        (size_t)(frame_coefficient * maximum_bitrate * 1000 /
                 enc->cfg.sample_rate + 1);
    if (frames_to_write > (uint64_t)(out_cap / maximum_frame_bytes))
        return (size_t)-1;

    /* Reset transient reservoir pointers for the flush() output buffer */
    enc->res_slot_count  = 0;
    enc->res_avail_bytes = 0;
    enc->reservoir_bits  = 0;

    while ((uint64_t)enc->total_frames < required_frames) {
        while (enc->pcm_avail < samples_per_frame) {
            enc->pcm_buf[0][enc->pcm_write] = 0.0f;
            enc->pcm_buf[1][enc->pcm_write] = 0.0f;
            enc->pcm_write =
                (enc->pcm_write + 1) % MPEG_LAYER3_PCM_BUFFER_SAMPLES;
            ++enc->pcm_avail;
        }
        size_t w = mpeg_layer3_enc_encode_frame(enc, out, out_cap);
        if (w == (size_t)-1)
            return (size_t)-1;
        written += w;
        out += w;
        out_cap -= w;
    }

    enc->flush_complete = 1;
    return written;
}

#endif /* MPEG_LAYER3_ENCODER_H */
