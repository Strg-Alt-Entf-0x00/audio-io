// ============================================================
// Datei:    mpeg_layer3_decoder.h
// Zweck:    Public-API-Implementierung des Decoders. Hält den
//           gesamten Decoder-State und ruft alle Pipeline-Stufen
//           in der richtigen Reihenfolge auf:
//
//   1. frame_header_parser    → Header-Felder
//   2. side_info_parser       → Side-Info
//   3. bit_reservoir_reader   → main_data-Fenster
//   4. scalefactor_decoder    → Scalefactoren
//   5. huffman_decoder        → Quantisierte Koeffizienten
//   6. requantizer            → Floats xr[576]
//   7. short_block_reorder    → Reorder bei Short-Blöcken
//   8. stereo_reconstruction  → MS + Intensity
//   9. antialias_reduction    → Butterfly
//  10. mdct_inverse           → Zeitbereich
//  11. frequency_inversion    → Vorzeichenkorrektur
//  12. polyphase_synthesis_filter → PCM
//
// Davor:    —  (Entry Point für den Nutzer)
// Danach:   alle Decoder-Stufen-Header
// ============================================================

#ifndef MPEG_LAYER3_DECODER_H
#define MPEG_LAYER3_DECODER_H

#include "../include/mpeg_layer3.h"

#include "../common/mpeg_layer3_bit_reader.h"
#include "../common/mpeg_layer3_frame_header_format.h"
#include "../common/mpeg_layer3_crc.h"
#include "../common/mpeg_layer3_scalefactor_bands.h"
#include "../common/mpeg_layer3_window_functions.h"
#include "../common/mpeg_layer3_tables.h"
#include "../common/mpeg_layer3_simd_dispatch.h"

#include "mpeg_layer3_frame_header_parser.h"
#include "mpeg_layer3_side_info_parser.h"
#include "mpeg_layer3_scalefactor_decoder.h"
#include "mpeg_layer3_huffman_decoder.h"
#include "mpeg_layer3_requantizer.h"
#include "mpeg_layer3_short_block_reorder.h"
#include "mpeg_layer3_stereo_reconstruction.h"
#include "mpeg_layer3_antialias_reduction.h"
#include "mpeg_layer3_mdct_inverse.h"
#include "mpeg_layer3_frequency_inversion.h"
#include "mpeg_layer3_polyphase_synthesis_filter.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ------------------------------------------------------------------ */
/* Decoder state struct                                               */
/* ------------------------------------------------------------------ */

#define MPEG_LAYER3_RESERVOIR_SIZE 2048  /* history plus one full MPEG frame */
#define MPEG_LAYER3_SYNTH_BUF_SIZE 2048  /* synthesis filterbank ring  */

struct mpeg_layer3_decoder {
    /* SIMD dispatch table — selected once at create() */
    mpeg_layer3_simd_table simd;

    /* Bit reservoir (ISO 2.4.2.7): ring buffer for main_data */
    uint8_t reservoir[MPEG_LAYER3_RESERVOIR_SIZE];
    int     reservoir_head;   /* write position                 */
    int     reservoir_bytes;  /* valid bytes currently stored   */
    uint8_t main_data_window[MPEG_LAYER3_RESERVOIR_SIZE * 2];

    /* IMDCT overlap-add state: 32 subbands × 18 samples × 2 channels */
    float    overlap[2][32][18];
    uint32_t overlap_nonzero_mask[2];

    /* Polyphase synthesis filterbank state: 2 channels × 1024-sample ring */
    float synth_buf[2][MPEG_LAYER3_SYNTH_BUF_SIZE];
    int   synth_pos[2];

    /* Parsed frame header (updated per frame) */
    mpeg_layer3_parsed_header header;

    /* Parsed side info (updated per frame) */
    mpeg_layer3_parsed_side_info side_info;
    FILE    *trace_file;
    uint64_t trace_frame;
};

/* The reservoir stage accesses the complete decoder state. */
#include "mpeg_layer3_bit_reservoir_reader.h"

/* ------------------------------------------------------------------ */
/* API implementations                                                */
/* ------------------------------------------------------------------ */

mpeg_layer3_decoder *mpeg_layer3_decoder_create(void) {
    mpeg_layer3_decoder *dec =
        (mpeg_layer3_decoder *)calloc(1, sizeof(mpeg_layer3_decoder));
    if (!dec) return NULL;
    dec->synth_pos[0] = MPEG_LAYER3_SYNTHESIS_FIFO_TOP;
    dec->synth_pos[1] = MPEG_LAYER3_SYNTHESIS_FIFO_TOP;
    mpeg_layer3_simd_table_init(&dec->simd, -1);
#if defined(_MSC_VER)
    char *trace_path = NULL;
    size_t trace_path_length = 0;
    if (_dupenv_s(
            &trace_path, &trace_path_length, "MPEG_LAYER3_DECODER_TRACE") != 0)
        trace_path = NULL;
#else
    const char *trace_path = getenv("MPEG_LAYER3_DECODER_TRACE");
#endif
    if (trace_path && trace_path[0] != '\0') {
        int trace_opened = 0;
#if defined(_MSC_VER)
        trace_opened = fopen_s(&dec->trace_file, trace_path, "w") == 0;
#else
        dec->trace_file = fopen(trace_path, "w");
        trace_opened = dec->trace_file != NULL;
#endif
        if (trace_opened) {
            fprintf(dec->trace_file,
                "frame,granule,channel,global_gain,part2_3_length,big_values,"
                "scalefac_compress,scalefac_scale,block_type,nonzero,max_abs,"
                "quant_energy\n");
        }
    }
#if defined(_MSC_VER)
    free(trace_path);
#endif
    return dec;
}

void mpeg_layer3_decoder_reset(mpeg_layer3_decoder *dec) {
    if (!dec) return;
    dec->reservoir_head  = 0;
    dec->reservoir_bytes = 0;
    memset(dec->overlap,   0, sizeof(dec->overlap));
    dec->overlap_nonzero_mask[0] = 0u;
    dec->overlap_nonzero_mask[1] = 0u;
    memset(dec->synth_buf, 0, sizeof(dec->synth_buf));
    dec->synth_pos[0] = 1024;
    dec->synth_pos[1] = 1024;
}

void mpeg_layer3_decoder_destroy(mpeg_layer3_decoder *dec) {
    if (dec && dec->trace_file)
        fclose(dec->trace_file);
    free(dec);
}

/*
 * Main decode function — see mpeg_layer3.h for parameter documentation.
 * This is a thin dispatcher; the heavy lifting is in the pipeline headers.
 */
int mpeg_layer3_decoder_decode(
    mpeg_layer3_decoder *dec,
    const uint8_t       *data,
    size_t               len,
    size_t              *consumed,
    float               *pcm_out,
    int                 *out_channels,
    int                 *out_rate)
{
    if (!dec || !data || !consumed || !pcm_out || !out_channels || !out_rate)
        return MPEG_LAYER3_ERR_NULL_PTR;

    *consumed     = 0;
    *out_channels = 0;
    *out_rate     = 0;

    /* --- Step 1: Find sync word and parse frame header --- */
    size_t header_offset = 0;
    if (mpeg_layer3_frame_header_find_sync(data, len, &header_offset) != MPEG_LAYER3_OK)
        return MPEG_LAYER3_ERR_SYNC_LOST;

    if (header_offset + 4 > len) return 0;  /* need more data */

    if (mpeg_layer3_frame_header_parse(
            data + header_offset, len - header_offset,
            &dec->header) != MPEG_LAYER3_OK)
        return MPEG_LAYER3_ERR_CORRUPT;

    /* --- Step 2: Parse side information --- */
    size_t side_info_offset = header_offset + 4 + (dec->header.crc_protected ? 2 : 0);
    if (side_info_offset + (size_t)dec->header.side_info_size > len) return 0;
    if (dec->header.crc_protected) {
        const uint16_t expected_crc = (uint16_t)(
            ((uint16_t)data[header_offset + 4] << 8) |
            data[header_offset + 5]);
        uint16_t actual_crc = mpeg_layer3_crc16(
            data + header_offset + 2, 2, 0xFFFFu);
        actual_crc = mpeg_layer3_crc16(
            data + side_info_offset, (size_t)dec->header.side_info_size,
            actual_crc);
        if (actual_crc != expected_crc) return MPEG_LAYER3_ERR_CORRUPT;
    }

    mpeg_layer3_bit_reader side_reader;
    mpeg_layer3_bit_reader_init(&side_reader,
        data + side_info_offset, (size_t)dec->header.side_info_size);
    mpeg_layer3_side_info_parse(&side_reader, &dec->header, &dec->side_info);

    /* --- Steps 3-12: per-granule processing --- */
    int n_granules = (dec->header.mpeg_version == MPEG_VERSION_1) ? 2 : 1;
    int n_channels = dec->header.n_channels;
    int total_samples = 0;
    int scalefac_values[2][2][57] = {{{0}}};
    int intensity_pos_invalid[2][2][57] = {{{0}}};

    /* Main data is one continuous bitstream for the complete frame.  The
     * reservoir must therefore be filled and positioned once, before the
     * granule/channel loops consume it sequentially. */
    mpeg_layer3_bit_reader main_reader;
    mpeg_layer3_bit_reservoir_fill(dec, data, len, header_offset, 0,
                                   &main_reader);

    for (int gr = 0; gr < n_granules; ++gr) {
        float xr_ch[2][576];            /* frequency lines per channel */
        int   nonzero_end[2] = {0, 0};
        for (int ch = 0; ch < n_channels; ++ch) {
            int ix[576];                /* Huffman-decoded integers    */
            int *scalefac = scalefac_values[gr][ch];
            size_t part2_start = mpeg_layer3_bit_reader_pos(&main_reader);

            /* Step 4 */
            mpeg_layer3_scalefactor_decode(&main_reader,
                &dec->side_info, &dec->header, gr, ch, scalefac,
                scalefac_values[0][ch],
                intensity_pos_invalid[gr][ch]);

            /* Step 5 */
            nonzero_end[ch] = mpeg_layer3_huffman_decode_fast(&main_reader,
                &dec->side_info, &dec->header, gr, ch, ix,
                part2_start + (size_t)dec->side_info.gr[gr][ch].part2_3_length);
            size_t part2_3_end =
                part2_start + (size_t)dec->side_info.gr[gr][ch].part2_3_length;
            if (mpeg_layer3_bit_reader_pos(&main_reader) < part2_3_end)
                mpeg_layer3_bit_reader_seek(&main_reader, part2_3_end);

            if (dec->trace_file) {
                int nonzero = 0;
                int max_abs = 0;
                double quant_energy = 0.0;
                for (int i = 0; i < nonzero_end[ch]; ++i) {
                    if (ix[i] != 0) ++nonzero;
                    if (abs(ix[i]) > max_abs) max_abs = abs(ix[i]);
                    quant_energy += (double)ix[i] * (double)ix[i];
                }
                const mpeg_layer3_granule_side_info *g =
                    &dec->side_info.gr[gr][ch];
                fprintf(dec->trace_file, "%llu,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%.9g\n",
                    (unsigned long long)dec->trace_frame, gr, ch,
                    g->global_gain, g->part2_3_length, g->big_values,
                    g->scalefac_compress, g->scalefac_scale,
                    g->block_type, nonzero, max_abs, quant_energy);
            }

            /* Step 6 */
            mpeg_layer3_requantize_limit(&dec->side_info, gr, ch,
                ix, scalefac, &dec->header, xr_ch[ch], nonzero_end[ch]);
        }

        /* Steps 7-12 operate on both channels together */
        /* Step 7: Short-block reorder (if applicable) */
        for (int ch = 0; ch < n_channels; ++ch) {
            const mpeg_layer3_granule_side_info *g = &dec->side_info.gr[gr][ch];
            if (g->window_switching && g->block_type == 2) {
                mpeg_layer3_short_block_reorder(
                    &dec->side_info, gr, ch, &dec->header, xr_ch[ch]);
                nonzero_end[ch] = 576;
            }
        }

        /* Step 8: Stereo reconstruction (MS + Intensity) */
        if (n_channels == 2 &&
            (dec->header.ms_stereo || dec->header.intensity_stereo)) {
            int max_nz = nonzero_end[0] > nonzero_end[1] ? nonzero_end[0] : nonzero_end[1];
            if (dec->header.ms_stereo && !dec->header.intensity_stereo) {
                mpeg_layer3_ms_stereo_apply(xr_ch[0], xr_ch[1], 0, max_nz);
            } else {
                mpeg_layer3_stereo_reconstruct(
                    &dec->side_info, gr, &dec->header,
                    scalefac_values[gr][1],
                    intensity_pos_invalid[gr][1], xr_ch[0], xr_ch[1]);
            }
            nonzero_end[0] = max_nz;
            nonzero_end[1] = max_nz;
        }

        /* Steps 9-11: per-channel antialias, IMDCT, frequency inversion */
        float time_samples[2][32][18];
        int   active_sb[2] = {0, 0};
        for (int ch = 0; ch < n_channels; ++ch) {
            /* Step 9 */
            int xr_active_sb = mpeg_layer3_antialias_apply_limit(
                &dec->side_info, gr, ch, xr_ch[ch], nonzero_end[ch]);

            /* Step 10 */
            active_sb[ch] = mpeg_layer3_imdct_and_windowing_fast(
                &dec->side_info, gr, ch, xr_ch[ch], xr_active_sb,
                dec->overlap[ch], &dec->overlap_nonzero_mask[ch],
                time_samples[ch], &dec->simd);
            if (dec->trace_file) {
                for (int probe_sb = 0; probe_sb < 32; ++probe_sb)
                    for (int probe_i = 0; probe_i < 18; ++probe_i)
                        if (!isfinite(dec->overlap[ch][probe_sb][probe_i])) {
                            fprintf(stderr, "overlap write failure gr=%d ch=%d sb=%d i=%d block=%d\n",
                                    gr, ch, probe_sb, probe_i,
                                    dec->side_info.gr[gr][ch].block_type);
                            probe_sb = 32;
                            break;
                        }
            }
            /* Step 11 */
            mpeg_layer3_frequency_invert_limit(time_samples[ch], active_sb[ch]);
        }

        /* Step 12: Polyphase synthesis filterbank */
        if (n_channels == 2) {
            mpeg_layer3_synthesis_filter_run_stereo(
                time_samples[0], active_sb[0],
                time_samples[1], active_sb[1],
                dec->synth_buf[0], &dec->synth_pos[0],
                dec->synth_buf[1], &dec->synth_pos[1],
                pcm_out + (total_samples * 2),
                &dec->simd);
        } else {
            mpeg_layer3_synthesis_filter_run_active(
                time_samples[0], active_sb[0],
                dec->synth_buf[0], &dec->synth_pos[0],
                pcm_out + total_samples,
                1,
                &dec->simd);
        }
        total_samples += MPEG_LAYER3_SAMPLES_PER_GRANULE;
    }

    /* Frame fully consumed: header(4) + optional_crc(2) + side_info + main_data */
    *consumed     = header_offset + (size_t)dec->header.frame_size;
    *out_channels = n_channels;
    *out_rate     = dec->header.sample_rate;
    if (dec->trace_file) {
        fflush(dec->trace_file);
        ++dec->trace_frame;
    }
    return total_samples;
}

int mpeg_layer3_decoder_decode_int16(
    mpeg_layer3_decoder *dec,
    const uint8_t       *data,
    size_t               len,
    size_t              *consumed,
    int16_t             *pcm_out,
    int                 *out_channels,
    int                 *out_rate)
{
    /* Decode to a temporary float buffer then convert */
    float tmp[2304] = {0};  /* max 2 granules × 576 × 2 channels */
    int n = mpeg_layer3_decoder_decode(
        dec, data, len, consumed, tmp, out_channels, out_rate);
    if (n <= 0) return n;

    int total = n * (*out_channels);
    for (int i = 0; i < total; ++i) {
        float v = tmp[i] * 32767.0f;
        if      (v >  32767.0f) v =  32767.0f;
        else if (v < -32768.0f) v = -32768.0f;
        pcm_out[i] = (int16_t)v;
    }
    return n;
}

#endif /* MPEG_LAYER3_DECODER_H */
