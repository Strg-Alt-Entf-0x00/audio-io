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
#include <time.h>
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
    int     transient_short_state[2];    /* previous long/short mode */

    /* ---- Bit reservoir ---- */
    int     reservoir_bits;  /* bits currently in reservoir */
    int     padding_remainder;

    /* ---- VBR/ABR state ---- */
    long long total_frames;
    long long total_bytes;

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
    float   xmin[2][2][39];      /* [gr][ch][sfb]: masking thresholds */
    mpeg_layer3_block_type block_type[2][2]; /* [gr][ch] */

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
    if (cfg->enable_xing_header != 0 || cfg->enable_gapless_info != 0)
        return MPEG_LAYER3_ERR_CONFIG;
    if (cfg->rate_mode == MPEG_LAYER3_RATE_MODE_VBR) {
        if (cfg->vbr_quality < 0 || cfg->vbr_quality > 9)
            return MPEG_LAYER3_ERR_CONFIG;
    } else {
        if (cfg->bitrate_kbps <= 0) return MPEG_LAYER3_ERR_CONFIG;
    }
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

    const char *trace_path = getenv("MPEG_LAYER3_TRACE");
    if (trace_path && trace_path[0] != '\0') {
        if (fopen_s(&enc->trace_file, trace_path, "w") == 0) {
            fprintf(enc->trace_file, "# trace_version=3,encoder=mpeg_layer3,sample_rate=%d,channels=%d,bitrate_kbps=%d\n",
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
            fputc('\n', enc->trace_file);
        }
    }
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
                "%llu,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%zu,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%.9g,%d,%d,%d,%d,%d,%d,",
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
    double analysis_start = mpeg_layer3_trace_now();
    /* MPEG-1 = 2 granules (44.1/48/32 kHz), MPEG-2/2.5 = 1 granule */

    /* ---- Steps 1-5: per granule ---- */
    for (int gr = 0; gr < n_gr; ++gr) {
        for (int ch = 0; ch < n_ch; ++ch) {
            /* Step 1: Analysis filterbank → 32 subband samples with hybrid inversion. */
            mpeg_layer3_analysis_filter_step(
                enc->pcm_buf[ch], enc->pcm_read + gr * MPEG_LAYER3_SAMPLES_PER_GRANULE,
                enc->analysis_buf[ch], &enc->analysis_offset[ch],
                &enc->subband[gr][ch][0][0], &enc->simd,
                MPEG_LAYER3_PCM_BUFFER_SAMPLES);

            /* Step 2: Transient detection → block type.
             * The quantizer and MDCT must respect the transient decision; the
             * previous unconditional forcing to LONG caused poor attack handling
             * and distorted transient-heavy music. */
            /*
             * Release fallback: keep all MPEG-1 granules on the long-block
             * path. The experimental short/mixed-block reorder and mixed-block
             * side-info path has not passed independent external-decoder
             * validation on transients and broadband noise. Disabling it avoids
             * emitting a structurally valid but perceptually defective stream
             * until a per-band implementation is repeatably proven.
             */
            const char *force_short = getenv("MPEG_LAYER3_FORCE_SHORT");
            if (force_short && force_short[0] == '1') {
                enc->block_type[gr][ch] = enc->transient_short_state[ch]
                    ? MPEG_LAYER3_BLOCK_SHORT : MPEG_LAYER3_BLOCK_START;
                enc->transient_short_state[ch] = 1;
            } else {
                enc->block_type[gr][ch] = MPEG_LAYER3_BLOCK_LONG;
                enc->transient_short_state[ch] = 0;
            }

        }

        /* Step 4: Stereo mode selection (needs both channels) */
        if (n_ch == 2) {
            mpeg_layer3_stereo_mode_select_slices(
                enc->subband[gr][0], enc->subband[gr][1],
                &enc->cfg);
        }

        for (int ch = 0; ch < n_ch; ++ch) {
            /* Step 5: Forward MDCT */
            mpeg_layer3_mdct_forward_compute(
                enc->subband[gr][ch],
                enc->mdct_overlap[ch],
                enc->block_type[gr][ch],
                enc->mdct_out[gr][ch],
                &enc->simd);

            /* Step 6: Psychoacoustic thresholds for the quantizer. */
            mpeg_layer3_psychoacoustic_compute(
                enc->pcm_buf[ch],
                enc->pcm_read + gr * MPEG_LAYER3_SAMPLES_PER_GRANULE,
                enc->cfg.sample_rate,
                enc->psy_prev_phase[ch],
                enc->psy_prev_amp[ch],
                enc->xmin[gr][ch]);
        }
    }
    double analysis_seconds =
        mpeg_layer3_trace_now() - analysis_start;
    /* ---- Step 6: Quantization (both granules) ---- */
    double quant_start = mpeg_layer3_trace_now();
    mpeg_layer3_frame_quant_result quant;
    mpeg_layer3_quantize_frame(
        (const float (*)[2][576])enc->mdct_out,
        (const float (*)[2][39])enc->xmin,
        (const mpeg_layer3_block_type (*)[2])enc->block_type,
        n_gr, n_ch, enc->cfg.sample_rate,
        enc->cfg.bitrate_kbps, enc->reservoir_bits,
        enc->cfg.rate_mode, enc->cfg.vbr_quality,
        (int (*)[2][576])enc->ix,
        (int (*)[2][57])enc->scalefac,
        &quant);
    double quant_seconds =
        mpeg_layer3_trace_now() - quant_start;

    /* ---- Step 7-9: Huffman + reservoir + bitstream ---- */
    double pack_start = mpeg_layer3_trace_now();
    size_t written = mpeg_layer3_bitstream_pack(
        enc, out, out_cap, &quant, n_gr, n_ch);
    if (written == (size_t)-1)
        return (size_t)-1;
    double pack_seconds =
        mpeg_layer3_trace_now() - pack_start;

    mpeg_layer3_encoder_trace_frame(
        enc, &quant, n_gr, n_ch, written,
        analysis_seconds, quant_seconds, pack_seconds);

    /* Advance PCM read pointer */
    int samples_per_frame = (enc->cfg.sample_rate >= 32000)
        ? MPEG_LAYER3_SAMPLES_PER_FRAME : MPEG_LAYER3_SAMPLES_PER_GRANULE;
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
    if (!enc || !pcm || !out) return (size_t)-1;

    int     n_ch     = enc->cfg.channels;
    int     samples_per_frame = (enc->cfg.sample_rate >= 32000)
        ? MPEG_LAYER3_SAMPLES_PER_FRAME : MPEG_LAYER3_SAMPLES_PER_GRANULE;
    size_t  written  = 0;
    size_t  in_pos   = 0;

    /* Buffer incoming PCM */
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

        /* MPEG-1 frames hold 1152 samples; MPEG-2/2.5 hold 576. */
        if (enc->pcm_avail >= samples_per_frame) {
            if (written + MPEG_LAYER3_FRAME_BUFFER_BYTES > out_cap)
                return (size_t)-1;   /* MPEG_LAYER3_ERR_OVERFLOW */
            size_t w2 = mpeg_layer3_enc_encode_frame(
                enc, out + written, out_cap - written);
            if (w2 == (size_t)-1) return (size_t)-1;
            written += w2;
        }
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

    /* Pad with zeros to fill the last frame */
    size_t written = 0;
    int samples_per_frame = (enc->cfg.sample_rate >= 32000)
        ? MPEG_LAYER3_SAMPLES_PER_FRAME : MPEG_LAYER3_SAMPLES_PER_GRANULE;
    while (enc->pcm_avail > 0 &&
           enc->pcm_avail < samples_per_frame)
    {
        enc->pcm_buf[0][enc->pcm_write] = 0.0f;
        enc->pcm_buf[1][enc->pcm_write] = 0.0f;
        enc->pcm_write = (enc->pcm_write + 1) % MPEG_LAYER3_PCM_BUFFER_SAMPLES;
        ++enc->pcm_avail;
    }
    if (enc->pcm_avail >= samples_per_frame) {
        if (out_cap < MPEG_LAYER3_FRAME_BUFFER_BYTES)
            return (size_t)-1;
        size_t w = mpeg_layer3_enc_encode_frame(enc, out, out_cap);
        if (w == (size_t)-1)
            return (size_t)-1;
        written += w;
    }

    /* TODO: write Xing/Info header into first frame slot if enabled */

    return written;
}

#endif /* MPEG_LAYER3_ENCODER_H */
