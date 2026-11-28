// ============================================================
// Datei:    mpeg_layer3_bitstream_writer.h
// Zweck:    Finales Bit-Packing: Frame-Header + optionales CRC +
//           Side-Info + Main-Data. Koordiniert Reservoir-Buchhaltung
//           und Huffman-Encoding zu einem vollständigen Frame.
// Davor:    mpeg_layer3_bit_reservoir_writer.h
// Danach:   — (letzte Stufe des Encoders, gibt Frame-Bytes zurück)
// ============================================================

#ifndef MPEG_LAYER3_BITSTREAM_WRITER_H
#define MPEG_LAYER3_BITSTREAM_WRITER_H

#include <string.h>
#include "../common/mpeg_layer3_bit_writer.h"
#include "../common/mpeg_layer3_frame_header_format.h"
#include "mpeg_layer3_quantizer.h"
#include "mpeg_layer3_huffman_encoder.h"
#include "mpeg_layer3_bit_reservoir_writer.h"

/* forward declaration — struct is defined in encoder.h */
struct mpeg_layer3_encoder;

/* ------------------------------------------------------------------ */
/* CRC-16 (polynomial 0x8005, as used in MPEG audio)                 */
/* ------------------------------------------------------------------ */

static inline uint16_t mpeg_layer3_crc16(
    const uint8_t *data, size_t len, uint16_t init)
{
    uint16_t crc = init;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint16_t)(data[i] << 8);
        for (int b = 0; b < 8; ++b)
            crc = (crc & 0x8000u) ? (uint16_t)((crc << 1) ^ 0x8005u)
                                  : (uint16_t)(crc << 1);
    }
    return crc;
}

/* ------------------------------------------------------------------ */
/* Write 4-byte frame header                                          */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_write_frame_header(
    mpeg_layer3_bit_writer              *w,
    struct mpeg_layer3_encoder          *enc,
    int                                  main_data_begin,
    int                                  padding)
{
    int sample_rate = enc->cfg.sample_rate;
    int bitrate     = enc->cfg.bitrate_kbps;

    /* Find table indices */
    int sr_idx  = -1, br_row = -1;
    int ver_id  = MPEG_VERSION_1;

    /* Version from sample rate */
    if (sample_rate >= 32000)      { ver_id = MPEG_VERSION_1;  br_row = 0; }
    else if (sample_rate >= 16000) { ver_id = MPEG_VERSION_2;  br_row = 1; }
    else                           { ver_id = MPEG_VERSION_25; br_row = 1; }

    for (int i = 0; i < 4; ++i)
        if (mpeg_layer3_samplerate_table[ver_id][i] == sample_rate) { sr_idx = i; break; }

    int br_idx = 0;
    for (int i = 1; i < 15; ++i)
        if (mpeg_layer3_bitrate_table[br_row][i] == bitrate) { br_idx = i; break; }

    int ch_mode = (enc->cfg.channels == 1) ? MPEG_LAYER3_HDR_CH_MONO
                : (enc->cfg.channel_mode_hint == MPEG_LAYER3_CHANNEL_JOINT_STEREO)
                    ? MPEG_LAYER3_HDR_CH_JOINT_STEREO
                    : MPEG_LAYER3_HDR_CH_STEREO;
    int mode_extension = (ch_mode == MPEG_LAYER3_HDR_CH_JOINT_STEREO) ? 2 : 0;

    uint32_t h = mpeg_layer3_frame_header_build(
        ver_id, br_idx, sr_idx < 0 ? 0 : sr_idx,
        padding, ch_mode, mode_extension,
        enc->cfg.enable_crc);

    mpeg_layer3_bit_writer_write(w, (h >> 24) & 0xFF, 8);
    mpeg_layer3_bit_writer_write(w, (h >> 16) & 0xFF, 8);
    mpeg_layer3_bit_writer_write(w, (h >>  8) & 0xFF, 8);
    mpeg_layer3_bit_writer_write(w,  h        & 0xFF, 8);

    (void)main_data_begin;
}

/* ------------------------------------------------------------------ */
/* Write MPEG-1 side information (32 or 17 bytes)                    */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_write_side_info_mpeg1(
    mpeg_layer3_bit_writer             *w,
    int                                 main_data_begin,
    int                                 n_channels,
    const mpeg_layer3_frame_quant_result *q)
{
    mpeg_layer3_bit_writer_write(w, (uint32_t)main_data_begin, 9);
    /* private bits */
    mpeg_layer3_bit_writer_write(w, 0, (n_channels == 1) ? 5 : 3);
    /* scfsi (4 bands × n_channels): all 0 for simplicity */
    for (int ch = 0; ch < n_channels; ++ch)
        mpeg_layer3_bit_writer_write(w, 0, 4);

    for (int gr = 0; gr < 2; ++gr) {
        for (int ch = 0; ch < n_channels; ++ch) {
            mpeg_layer3_bit_writer_write(w, (uint32_t)q->part2_3_length[gr][ch], 12);
            mpeg_layer3_bit_writer_write(w, (uint32_t)q->big_values[gr][ch],      9);
            mpeg_layer3_bit_writer_write(w, (uint32_t)q->global_gain[gr][ch],     8);
            mpeg_layer3_bit_writer_write(w, (uint32_t)q->scalefac_compress[gr][ch], 4);
            mpeg_layer3_bit_writer_write(w, (uint32_t)q->window_switching[gr][ch], 1);

            if (q->window_switching[gr][ch]) {
                mpeg_layer3_bit_writer_write(w, (uint32_t)q->block_type[gr][ch],   2);
                mpeg_layer3_bit_writer_write(w, (uint32_t)q->mixed_block[gr][ch],  1);
                for (int r = 0; r < 2; ++r)
                    mpeg_layer3_bit_writer_write(w, (uint32_t)q->table_select[gr][ch][r], 5);
                for (int s = 0; s < 3; ++s)
                    mpeg_layer3_bit_writer_write(w, (uint32_t)q->subblock_gain[gr][ch][s], 3);
            } else {
                for (int r = 0; r < 3; ++r)
                    mpeg_layer3_bit_writer_write(w, (uint32_t)q->table_select[gr][ch][r], 5);
                mpeg_layer3_bit_writer_write(w, (uint32_t)q->region0_count[gr][ch], 4);
                mpeg_layer3_bit_writer_write(w, (uint32_t)q->region1_count[gr][ch], 3);
            }

            mpeg_layer3_bit_writer_write(w, (uint32_t)q->preflag[gr][ch],           1);
            mpeg_layer3_bit_writer_write(w, (uint32_t)q->scalefac_scale[gr][ch],    1);
            mpeg_layer3_bit_writer_write(w, (uint32_t)q->count1table_select[gr][ch],1);
        }
    }
}

static inline void mpeg_layer3_write_side_info_mpeg2(
    mpeg_layer3_bit_writer             *w,
    int                                 main_data_begin,
    int                                 n_channels,
    const mpeg_layer3_frame_quant_result *q)
{
    mpeg_layer3_bit_writer_write(w, (uint32_t)main_data_begin, 8);
    mpeg_layer3_bit_writer_write(w, 0, (n_channels == 1) ? 1 : 2);

    for (int ch = 0; ch < n_channels; ++ch) {
        mpeg_layer3_bit_writer_write(w, (uint32_t)q->part2_3_length[0][ch], 12);
        mpeg_layer3_bit_writer_write(w, (uint32_t)q->big_values[0][ch], 9);
        mpeg_layer3_bit_writer_write(w, (uint32_t)q->global_gain[0][ch], 8);
        mpeg_layer3_bit_writer_write(w, (uint32_t)q->scalefac_compress[0][ch], 9);
        mpeg_layer3_bit_writer_write(w, (uint32_t)q->window_switching[0][ch], 1);

        if (q->window_switching[0][ch]) {
            mpeg_layer3_bit_writer_write(w, (uint32_t)q->block_type[0][ch], 2);
            mpeg_layer3_bit_writer_write(w, (uint32_t)q->mixed_block[0][ch], 1);
            for (int r = 0; r < 2; ++r)
                mpeg_layer3_bit_writer_write(w, (uint32_t)q->table_select[0][ch][r], 5);
            for (int s = 0; s < 3; ++s)
                mpeg_layer3_bit_writer_write(w, (uint32_t)q->subblock_gain[0][ch][s], 3);
        } else {
            for (int r = 0; r < 3; ++r)
                mpeg_layer3_bit_writer_write(w, (uint32_t)q->table_select[0][ch][r], 5);
            mpeg_layer3_bit_writer_write(w, (uint32_t)q->region0_count[0][ch], 4);
            mpeg_layer3_bit_writer_write(w, (uint32_t)q->region1_count[0][ch], 3);
        }

        mpeg_layer3_bit_writer_write(w, (uint32_t)q->scalefac_scale[0][ch], 1);
        mpeg_layer3_bit_writer_write(w, (uint32_t)q->count1table_select[0][ch], 1);
    }
}

static inline void mpeg_layer3_write_scalefactors_mpeg2_long(
    mpeg_layer3_bit_writer *w,
    int compress,
    const int *scalefac)
{
    int slen[4] = {0, 0, 0, 0};
    int offset = 0;
    if (!mpeg_layer3_mpeg2_scalefac_layout(compress, slen, &offset))
        return;

    int band = 0;
    for (int group = 0; group < 4 && band < 21; ++group) {
        int count = mpeg_layer3_mpeg2_scf_partitions_encoder[0][offset + group];
        if (count > 21 - band) count = 21 - band;
        for (int i = 0; i < count; ++i) {
            if (slen[group] > 0)
                mpeg_layer3_bit_writer_write(
                    w, (uint32_t)scalefac[band], slen[group]);
            ++band;
        }
    }
}

static inline void mpeg_layer3_write_scalefactors_mpeg2_short(
    mpeg_layer3_bit_writer *w,
    int compress,
    const int *scalefac,
    int mixed_block)
{
    int slen[4] = {0, 0, 0, 0};
    int offset = 0;
    if (!mpeg_layer3_mpeg2_scalefac_layout(compress, slen, &offset))
        return;

    int partition = mixed_block ? 1 : 2;
    const uint8_t *counts = mpeg_layer3_mpeg2_scf_partitions_encoder[partition];
    int index = mixed_block ? 6 : 21;
    int count = mixed_block ? 30 : 36;
    for (int group = 0; group < 4 && count > 0; ++group) {
        int take = counts[offset + group];
        if (take > count) take = count;
        for (int i = 0; i < take; ++i) {
            if (slen[group] > 0)
                mpeg_layer3_bit_writer_write(
                    w, (uint32_t)scalefac[index], slen[group]);
            ++index;
        }
        count -= take;
    }
}

static inline void mpeg_layer3_write_scalefactors_mpeg1_long(
    mpeg_layer3_bit_writer *w,
    int compress,
    const int *scalefac)
{
    int slen1 = mpeg_layer3_slen_mpeg1_encoder[compress][0];
    int slen2 = mpeg_layer3_slen_mpeg1_encoder[compress][1];
    for (int sfb = 0; sfb < 21; ++sfb) {
        int bits = (sfb < 11) ? slen1 : slen2;
        if (bits > 0)
            mpeg_layer3_bit_writer_write(w, (uint32_t)scalefac[sfb], bits);
    }
}

static inline void mpeg_layer3_write_scalefactors_mpeg1_short(
    mpeg_layer3_bit_writer *w,
    int compress,
    const int *scalefac,
    int mixed_block)
{
    int slen1 = mpeg_layer3_slen_mpeg1_encoder[compress][0];
    int slen2 = mpeg_layer3_slen_mpeg1_encoder[compress][1];
    int sfb_start = mixed_block ? 8 : 0;

    for (int sfb = 0; sfb < sfb_start; ++sfb) {
        int bits = (sfb < 11) ? slen1 : slen2;
        if (bits > 0)
            mpeg_layer3_bit_writer_write(w, (uint32_t)scalefac[sfb], bits);
    }

    for (int sfb = sfb_start; sfb < 12; ++sfb) {
        int bits = (sfb < 6) ? slen1 : slen2;
        if (bits == 0) continue;
        for (int win = 0; win < 3; ++win)
            mpeg_layer3_bit_writer_write(w, (uint32_t)scalefac[21 + sfb * 3 + win], bits);
    }
}

/* ------------------------------------------------------------------ */
/* Pack one complete frame into `out`                                 */
/* ------------------------------------------------------------------ */

static inline size_t mpeg_layer3_bitstream_pack(
    struct mpeg_layer3_encoder         *enc,
    uint8_t                            *out,
    size_t                              out_cap,
    mpeg_layer3_frame_quant_result       *q,
    int                                 n_gr,
    int                                 n_ch)
{
    /* Determine frame size */
    int sample_rate = enc->cfg.sample_rate;
    int bitrate     = enc->cfg.bitrate_kbps;
    int coefficient = (sample_rate < 32000) ? 72 : 144;
    int frame_size = 417;
    int padding = 0;
    if (bitrate > 0 && sample_rate > 0) {
        int numerator = coefficient * bitrate * 1000;
        frame_size = numerator / sample_rate;
        enc->padding_remainder += numerator % sample_rate;
        if (enc->padding_remainder >= sample_rate) {
            enc->padding_remainder -= sample_rate;
            padding = 1;
            ++frame_size;
        }
    }

    if ((size_t)frame_size > out_cap) return (size_t)-1;

    /* Zero output frame */
    memset(out, 0, (size_t)frame_size);

    /* Reservoir accounting */
    int mpeg2 = sample_rate < 32000;
    int side_size = mpeg2
        ? ((n_ch == 1) ? MPEG_LAYER3_SIDE_INFO_SIZE_MPEG2_MONO
                       : MPEG_LAYER3_SIDE_INFO_SIZE_MPEG2_STEREO)
        : ((n_ch == 1) ? MPEG_LAYER3_SIDE_INFO_SIZE_MPEG1_MONO
                       : MPEG_LAYER3_SIDE_INFO_SIZE_MPEG1_STEREO);
    int frame_cap  = mpeg_layer3_reservoir_frame_bit_capacity(
                        frame_size, side_size, enc->cfg.enable_crc);

    /* Derive part2_3_length from the exact writer path. This keeps the
     * side-info field and the subsequent Huffman payload synchronized even
     * when the analytical bit estimator and table encoder differ. */
    for (int gr = 0; gr < n_gr; ++gr) {
        for (int ch = 0; ch < n_ch; ++ch) {
            uint8_t scratch[1024] = {0};
            mpeg_layer3_bit_writer scratch_writer;
            mpeg_layer3_bit_writer_init(&scratch_writer, scratch, sizeof(scratch));
            if (mpeg2 && q->window_switching[gr][ch] &&
                    q->block_type[gr][ch] == MPEG_LAYER3_BLOCK_SHORT)
                mpeg_layer3_write_scalefactors_mpeg2_short(
                    &scratch_writer, q->scalefac_compress[gr][ch],
                    enc->scalefac[gr][ch], q->mixed_block[gr][ch]);
            else if (mpeg2)
                mpeg_layer3_write_scalefactors_mpeg2_long(
                    &scratch_writer, q->scalefac_compress[gr][ch],
                    enc->scalefac[gr][ch]);
            else if (!mpeg2 &&
                     q->block_type[gr][ch] != MPEG_LAYER3_BLOCK_SHORT)
                mpeg_layer3_write_scalefactors_mpeg1_long(
                    &scratch_writer, q->scalefac_compress[gr][ch],
                    enc->scalefac[gr][ch]);
            else if (!mpeg2 &&
                     q->block_type[gr][ch] == MPEG_LAYER3_BLOCK_SHORT)
                mpeg_layer3_write_scalefactors_mpeg1_short(
                    &scratch_writer, q->scalefac_compress[gr][ch],
                    enc->scalefac[gr][ch], q->mixed_block[gr][ch]);
            mpeg_layer3_huffman_encode_granule(
                &scratch_writer,
                enc->ix[gr][ch],
                q->big_values[gr][ch],
                q->table_select[gr][ch],
                q->region0_count[gr][ch],
                q->region1_count[gr][ch],
                q->count1table_select[gr][ch]);
            if (scratch_writer.overflow) {
                fprintf(stderr,
                    "granule payload sizing overflow gr=%d ch=%d scratch_bytes=%zu "
                    "gain=%d big_values=%d table=%d window_switching=%d "
                    "block_type=%d part2_3_length=%d\n",
                    gr, ch, sizeof(scratch), q->global_gain[gr][ch],
                    q->big_values[gr][ch], q->table_select[gr][ch][0],
                    q->window_switching[gr][ch], q->block_type[gr][ch],
                    q->part2_3_length[gr][ch]);
                return (size_t)-1;
            }
            q->part2_3_length[gr][ch] =
                (int)mpeg_layer3_bit_writer_pos(&scratch_writer);
        }
    }

    int bits_used = 0;
    for (int gr = 0; gr < n_gr; ++gr)
        for (int ch = 0; ch < n_ch; ++ch)
            bits_used += q->part2_3_length[gr][ch];

    /* Reservoir borrowing is disabled until main-data history is packed
     * across frames; emitting a nonzero main_data_begin without that queue
     * creates structurally valid but corrupt audio. */
    if (bits_used > frame_cap) {
        fprintf(stderr,
            "frame payload exceeds capacity: used=%d capacity=%d rate=%dkbps frame=%d\n",
            bits_used, frame_cap, bitrate, frame_size);
        for (int gr = 0; gr < n_gr; ++gr) {
            for (int ch = 0; ch < n_ch; ++ch) {
                fprintf(stderr,
                    "  granule=%d channel=%d part2_3=%d global_gain=%d "
                    "scalefac_compress=%d big_values=%d\n",
                    gr, ch, q->part2_3_length[gr][ch],
                    q->global_gain[gr][ch], q->scalefac_compress[gr][ch],
                    q->big_values[gr][ch]);
            }
        }
        return (size_t)-1;
    }
    int main_data_begin = 0;
    enc->reservoir_bits = 0;

    /* Write frame header */
    mpeg_layer3_bit_writer bw;
    mpeg_layer3_bit_writer_init(&bw, out, (size_t)frame_size);
    mpeg_layer3_write_frame_header(&bw, enc, main_data_begin, padding);

    /* Optional CRC (placeholder) */
    if (enc->cfg.enable_crc)
        mpeg_layer3_bit_writer_write(&bw, 0xFFFF, 16);

    /* Side info */
    if (mpeg2)
        mpeg_layer3_write_side_info_mpeg2(&bw, main_data_begin, n_ch, q);
    else
        mpeg_layer3_write_side_info_mpeg1(&bw, main_data_begin, n_ch, q);

    /* Main data: scalefactors + Huffman per granule/channel */
    for (int gr = 0; gr < n_gr; ++gr) {
        for (int ch = 0; ch < n_ch; ++ch) {
            size_t granule_start = mpeg_layer3_bit_writer_pos(&bw);
            if (mpeg2 && q->window_switching[gr][ch] &&
                    q->block_type[gr][ch] == MPEG_LAYER3_BLOCK_SHORT)
                mpeg_layer3_write_scalefactors_mpeg2_short(
                    &bw, q->scalefac_compress[gr][ch],
                    enc->scalefac[gr][ch], q->mixed_block[gr][ch]);
            else if (mpeg2)
                mpeg_layer3_write_scalefactors_mpeg2_long(
                    &bw, q->scalefac_compress[gr][ch],
                    enc->scalefac[gr][ch]);
            else if (!mpeg2 &&
                     q->block_type[gr][ch] != MPEG_LAYER3_BLOCK_SHORT)
                mpeg_layer3_write_scalefactors_mpeg1_long(
                    &bw, q->scalefac_compress[gr][ch],
                    enc->scalefac[gr][ch]);
            else if (!mpeg2 &&
                     q->block_type[gr][ch] == MPEG_LAYER3_BLOCK_SHORT)
                mpeg_layer3_write_scalefactors_mpeg1_short(
                    &bw, q->scalefac_compress[gr][ch],
                    enc->scalefac[gr][ch], q->mixed_block[gr][ch]);
            mpeg_layer3_huffman_encode_granule(
                &bw,
                enc->ix[gr][ch],
                q->big_values[gr][ch],
                q->table_select[gr][ch],
                q->region0_count[gr][ch],
                q->region1_count[gr][ch],
                q->count1table_select[gr][ch]);
            size_t granule_bits = mpeg_layer3_bit_writer_pos(&bw) - granule_start;
            if ((int)granule_bits != q->part2_3_length[gr][ch]) {
                fprintf(stderr,
                    "part2_3 length mismatch gr=%d ch=%d expected=%d actual=%zu big_values=%d\n",
                    gr, ch, q->part2_3_length[gr][ch], granule_bits,
                    q->big_values[gr][ch]);
                return (size_t)-1;
            }
        }
    }

    if (bw.overflow || mpeg_layer3_bit_writer_pos(&bw) >
        (size_t)frame_size * 8u) {
        fprintf(stderr,
            "packed frame overflow written_bits=%zu frame_bits=%d\n",
            mpeg_layer3_bit_writer_pos(&bw), frame_size * 8);
        return (size_t)-1;
    }

    return (size_t)frame_size;
}

#endif /* MPEG_LAYER3_BITSTREAM_WRITER_H */
