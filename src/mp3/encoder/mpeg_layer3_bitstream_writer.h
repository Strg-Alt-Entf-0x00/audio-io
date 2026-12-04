// ============================================================
// Datei:    mpeg_layer3_bitstream_writer.h
// Zweck:    Finales Bit-Packing: Frame-Header + optionales CRC +
//           Side-Info + Main-Data (Single-Pass Packing + echtes
//           511-Byte ISO Bit-Reservoir fuer CBR).
// Davor:    mpeg_layer3_bit_reservoir_writer.h
// Danach:   — (letzte Stufe des Encoders, gibt Frame-Bytes zurück)
// ============================================================

#ifndef MPEG_LAYER3_BITSTREAM_WRITER_H
#define MPEG_LAYER3_BITSTREAM_WRITER_H

#include <string.h>
#include "../common/mpeg_layer3_bit_writer.h"
#include "../common/mpeg_layer3_frame_header_format.h"
#include "../common/mpeg_layer3_crc.h"
#include "mpeg_layer3_quantizer.h"
#include "mpeg_layer3_huffman_encoder.h"
#include "mpeg_layer3_bit_reservoir_writer.h"

/* forward declaration — struct is defined in encoder.h */
struct mpeg_layer3_encoder;

/* ------------------------------------------------------------------ */
/* Write 4-byte frame header                                          */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_write_frame_header(
    mpeg_layer3_bit_writer     *w,
    struct mpeg_layer3_encoder *enc,
    int                         bitrate_kbps,
    int                         main_data_begin,
    int                         padding)
{
    int sample_rate = enc->cfg.sample_rate;
    int bitrate     = bitrate_kbps;

    int sr_idx  = -1, br_row = -1;
    int ver_id  = MPEG_VERSION_1;

    if (sample_rate >= 32000)      { ver_id = MPEG_VERSION_1;  br_row = 0; }
    else if (sample_rate >= 16000) { ver_id = MPEG_VERSION_2;  br_row = 1; }
    else                           { ver_id = MPEG_VERSION_25; br_row = 1; }

    for (int i = 0; i < 4; ++i)
        if (mpeg_layer3_samplerate_table[ver_id][i] == sample_rate) { sr_idx = i; break; }

    int br_idx = 0;
    for (int i = 1; i < 15; ++i)
        if (mpeg_layer3_bitrate_table[br_row][i] == bitrate) { br_idx = i; break; }

    int ch_mode = MPEG_LAYER3_HDR_CH_MONO;
    if (enc->cfg.channels == 2) {
        if (enc->cfg.channel_mode_hint == MPEG_LAYER3_CHANNEL_JOINT_STEREO)
            ch_mode = MPEG_LAYER3_HDR_CH_JOINT_STEREO;
        else if (enc->cfg.channel_mode_hint == MPEG_LAYER3_CHANNEL_DUAL)
            ch_mode = MPEG_LAYER3_HDR_CH_DUAL;
        else
            ch_mode = MPEG_LAYER3_HDR_CH_STEREO;
    }
    int mode_extension =
        (ch_mode == MPEG_LAYER3_HDR_CH_JOINT_STEREO && enc->frame_ms_stereo) ? 2 : 0;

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
/* Write MPEG-1 / MPEG-2 side information                             */
/* ------------------------------------------------------------------ */

static inline void mpeg_layer3_write_side_info_mpeg1(
    mpeg_layer3_bit_writer               *w,
    int                                   main_data_begin,
    int                                   n_channels,
    const mpeg_layer3_frame_quant_result *q)
{
    mpeg_layer3_bit_writer_write(w, (uint32_t)main_data_begin, 9);
    mpeg_layer3_bit_writer_write(w, 0, (n_channels == 1) ? 5 : 3);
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
    mpeg_layer3_bit_writer               *w,
    int                                   main_data_begin,
    int                                   n_channels,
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

/* ------------------------------------------------------------------ */
/* Write scalefactors                                                 */
/* ------------------------------------------------------------------ */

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
            mpeg_layer3_bit_writer_write(
                w, (uint32_t)scalefac[21 + sfb * 3 + win], bits);
    }
}

/* ------------------------------------------------------------------ */
/* ABR budget helpers                                                 */
/* ------------------------------------------------------------------ */

static inline int mpeg_layer3_abr_candidate_frame(
    const struct mpeg_layer3_encoder *enc,
    int bitrate_index,
    int available_bits,
    int *frame_size,
    int *padding,
    int *next_padding_remainder)
{
    const int sample_rate = enc->cfg.sample_rate;
    const int bitrate_row = sample_rate >= 32000 ? 0 : 1;
    const int coefficient = sample_rate < 32000 ? 72 : 144;
    const int bitrate = mpeg_layer3_bitrate_table[bitrate_row][bitrate_index];
    const int numerator = coefficient * bitrate * 1000;
    const int base_size = numerator / sample_rate;
    int remainder = enc->abr_padding_remainders[bitrate_index] +
        numerator % sample_rate;
    const int wants_padding = remainder >= sample_rate;

    *padding = 0;
    *frame_size = base_size;
    if (wants_padding &&
        (int64_t)(base_size + 1) * 8 <= available_bits) {
        *padding = 1;
        *frame_size = base_size + 1;
        remainder -= sample_rate;
    } else if ((int64_t)base_size * 8 > available_bits) {
        return 0;
    }

    *next_padding_remainder = remainder;
    return 1;
}

static inline int mpeg_layer3_abr_prepare_frame(
    struct mpeg_layer3_encoder *enc)
{
    const int sample_rate = enc->cfg.sample_rate;
    const int coefficient = sample_rate < 32000 ? 72 : 144;
    const int64_t numerator =
        (int64_t)coefficient * enc->cfg.bitrate_kbps * 8000 +
        enc->abr_target_remainder;
    const int64_t target_bits = numerator / sample_rate;
    const int64_t available_bits = target_bits + enc->abr_credit_bits;
    if (available_bits < 0 || available_bits > 0x7fffffff)
        return 0;

    enc->abr_pending_target_remainder = (int)(numerator % sample_rate);
    enc->abr_frame_budget_bits = (int)available_bits;
    enc->abr_main_data_budget_bits = -1;

    const int side_size = sample_rate < 32000
        ? (enc->cfg.channels == 1
            ? MPEG_LAYER3_SIDE_INFO_SIZE_MPEG2_MONO
            : MPEG_LAYER3_SIDE_INFO_SIZE_MPEG2_STEREO)
        : (enc->cfg.channels == 1
            ? MPEG_LAYER3_SIDE_INFO_SIZE_MPEG1_MONO
            : MPEG_LAYER3_SIDE_INFO_SIZE_MPEG1_STEREO);
    for (int bitrate_index = 1; bitrate_index < 15; ++bitrate_index) {
        int candidate_size = 0;
        int candidate_padding = 0;
        int next_remainder = 0;
        if (!mpeg_layer3_abr_candidate_frame(
                enc, bitrate_index, enc->abr_frame_budget_bits,
                &candidate_size, &candidate_padding, &next_remainder))
            continue;
        const int capacity = mpeg_layer3_reservoir_frame_bit_capacity(
            candidate_size, side_size, enc->cfg.enable_crc);
        if (capacity > enc->abr_main_data_budget_bits)
            enc->abr_main_data_budget_bits = capacity;
        (void)candidate_padding;
        (void)next_remainder;
    }

    return enc->abr_main_data_budget_bits >= 0;
}

/* ------------------------------------------------------------------ */
/* Pack one complete frame into `out` (single-pass + CBR reservoir)   */
/* ------------------------------------------------------------------ */

static inline size_t mpeg_layer3_bitstream_pack(
    struct mpeg_layer3_encoder     *enc,
    uint8_t                        *out,
    size_t                          out_cap,
    mpeg_layer3_frame_quant_result *q,
    int                             n_gr,
    int                             n_ch)
{
    const int sample_rate = enc->cfg.sample_rate;
    int       bitrate     = enc->cfg.bitrate_kbps;
    const int mpeg2       = sample_rate < 32000;
    const int coefficient = mpeg2 ? 72 : 144;
    const int side_size   = mpeg2
        ? ((n_ch == 1) ? MPEG_LAYER3_SIDE_INFO_SIZE_MPEG2_MONO
                       : MPEG_LAYER3_SIDE_INFO_SIZE_MPEG2_STEREO)
        : ((n_ch == 1) ? MPEG_LAYER3_SIDE_INFO_SIZE_MPEG1_MONO
                       : MPEG_LAYER3_SIDE_INFO_SIZE_MPEG1_STEREO);
    const int header_side_bytes = 4 + (enc->cfg.enable_crc ? 2 : 0) + side_size;

    /* 1. Single-pass packing of all granules' main_data into contiguous main_buf */
    uint8_t main_buf[2048];
    mpeg_layer3_bit_writer main_w;
    mpeg_layer3_bit_writer_init(&main_w, main_buf, sizeof(main_buf));

    for (int gr = 0; gr < n_gr; ++gr) {
        for (int ch = 0; ch < n_ch; ++ch) {
            size_t g_start = mpeg_layer3_bit_writer_pos(&main_w);
            if (mpeg2 && q->window_switching[gr][ch] &&
                    q->block_type[gr][ch] == MPEG_LAYER3_BLOCK_SHORT)
                mpeg_layer3_write_scalefactors_mpeg2_short(
                    &main_w, q->scalefac_compress[gr][ch],
                    enc->scalefac[gr][ch], q->mixed_block[gr][ch]);
            else if (mpeg2)
                mpeg_layer3_write_scalefactors_mpeg2_long(
                    &main_w, q->scalefac_compress[gr][ch],
                    enc->scalefac[gr][ch]);
            else if (q->block_type[gr][ch] != MPEG_LAYER3_BLOCK_SHORT)
                mpeg_layer3_write_scalefactors_mpeg1_long(
                    &main_w, q->scalefac_compress[gr][ch],
                    enc->scalefac[gr][ch]);
            else
                mpeg_layer3_write_scalefactors_mpeg1_short(
                    &main_w, q->scalefac_compress[gr][ch],
                    enc->scalefac[gr][ch], q->mixed_block[gr][ch]);

            mpeg_layer3_huffman_encode_granule_ex(
                &main_w,
                enc->ix[gr][ch],
                sample_rate,
                q->window_switching[gr][ch],
                q->block_type[gr][ch],
                q->mixed_block[gr][ch],
                q->big_values[gr][ch],
                q->table_select[gr][ch],
                q->region0_count[gr][ch],
                q->region1_count[gr][ch],
                q->count1table_select[gr][ch]);

            if (main_w.overflow) return (size_t)-1;
            q->part2_3_length[gr][ch] =
                (int)(mpeg_layer3_bit_writer_pos(&main_w) - g_start);
        }
    }

    const int bits_used  = (int)mpeg_layer3_bit_writer_pos(&main_w);
    const int bytes_used = (bits_used + 7) >> 3;

    /* 2. Determine frame size, bitrate, and padding */
    int frame_size = 0;
    int padding    = 0;
    int abr_selected_index = -1;
    int abr_selected_padding_remainder = 0;

    if (enc->cfg.rate_mode == MPEG_LAYER3_RATE_MODE_CBR) {
        int numerator = coefficient * bitrate * 1000;
        frame_size = numerator / sample_rate;
        enc->padding_remainder += numerator % sample_rate;
        if (enc->padding_remainder >= sample_rate) {
            enc->padding_remainder -= sample_rate;
            padding = 1;
            ++frame_size;
        }
    } else if (enc->cfg.rate_mode == MPEG_LAYER3_RATE_MODE_VBR) {
        const int bitrate_row = mpeg2 ? 1 : 0;
        int selected = 0;
        int vbr_avail = 0;
        {
            int stored = 0;
            for (int i = 0; i < enc->res_slot_count; ++i)
                stored += enc->res_slots[i].slot_bytes;
            int lim = mpeg2 ? 255 : 511;
            vbr_avail = enc->res_avail_bytes;
            if (vbr_avail > lim) vbr_avail = lim;
            if (vbr_avail > stored) vbr_avail = stored;
        }
        /* For VBR frames that borrowed from reservoir on a transient, we only
         * need cand_slot_bytes >= max(target_slot, bytes_used - vbr_avail)! */
        int min_req_bits = bits_used;
        if (q->vbr_target_slot_bits > 0 && bits_used > q->vbr_target_slot_bits) {
            int after_res = bits_used - vbr_avail * 8;
            min_req_bits = (after_res > q->vbr_target_slot_bits)
                ? after_res : q->vbr_target_slot_bits;
        }
        for (int bi = 1; bi < 15; ++bi) {
            const int cand_br = mpeg_layer3_bitrate_table[bitrate_row][bi];
            if (cand_br > enc->cfg.bitrate_kbps) continue;

            const int numerator = coefficient * cand_br * 1000;
            int cand_rem = (enc->padding_bitrate_kbps == cand_br)
                ? enc->padding_remainder : 0;
            int cand_size = numerator / sample_rate;
            int cand_pad  = 0;
            cand_rem += numerator % sample_rate;
            if (cand_rem >= sample_rate) {
                cand_rem -= sample_rate;
                cand_pad = 1;
                ++cand_size;
            }
            const int cand_cap = mpeg_layer3_reservoir_frame_bit_capacity(
                cand_size, side_size, enc->cfg.enable_crc);
            if (min_req_bits <= cand_cap && bytes_used <= vbr_avail + (cand_size - header_side_bytes)) {
                bitrate    = cand_br;
                frame_size = cand_size;
                padding    = cand_pad;
                enc->padding_remainder = cand_rem;
                enc->padding_bitrate_kbps = cand_br;
                selected = 1;
                break;
            }
        }
        if (!selected) return (size_t)-1;
    } else if (enc->cfg.rate_mode == MPEG_LAYER3_RATE_MODE_ABR) {
        const int bitrate_row = mpeg2 ? 1 : 0;
        int selected = 0;
        for (int bi = 1; bi < 15; ++bi) {
            int cand_size = 0, cand_pad = 0, next_rem = 0;
            if (!mpeg_layer3_abr_candidate_frame(
                    enc, bi, enc->abr_frame_budget_bits,
                    &cand_size, &cand_pad, &next_rem))
                continue;
            const int cand_cap = mpeg_layer3_reservoir_frame_bit_capacity(
                cand_size, side_size, enc->cfg.enable_crc);
            if (bits_used > cand_cap) continue;
            bitrate    = mpeg_layer3_bitrate_table[bitrate_row][bi];
            frame_size = cand_size;
            padding    = cand_pad;
            abr_selected_index = bi;
            abr_selected_padding_remainder = next_rem;
            selected = 1;
            break;
        }
        if (!selected) return (size_t)-1;
    }

    if (frame_size <= header_side_bytes || (size_t)frame_size > out_cap)
        return (size_t)-1;

    const int slot_bytes = frame_size - header_side_bytes;

    /* 3. Compute main_data_begin & validate capacity */
    int main_data_begin = 0;
    const int max_mdb = mpeg2 ? 255 : 511;

    if (enc->cfg.rate_mode == MPEG_LAYER3_RATE_MODE_CBR ||
        enc->cfg.rate_mode == MPEG_LAYER3_RATE_MODE_VBR) {
        int stored_bytes = 0;
        for (int i = 0; i < enc->res_slot_count; ++i)
            stored_bytes += enc->res_slots[i].slot_bytes;
        int avail = enc->res_avail_bytes;
        if (avail > max_mdb) avail = max_mdb;
        if (avail > stored_bytes) avail = stored_bytes;

        if (bytes_used > avail + slot_bytes) {
            fprintf(stderr,
                "frame payload exceeds reservoir+slot: used=%dB avail=%dB slot=%dB rate=%dkbps\n",
                bytes_used, avail, slot_bytes, bitrate);
            return (size_t)-1;
        }
        main_data_begin = avail;
    } else {
        if (bytes_used > slot_bytes) {
            fprintf(stderr,
                "frame payload exceeds capacity: used=%d bits cap=%d bits rate=%dkbps\n",
                bits_used, slot_bytes * 8, bitrate);
            return (size_t)-1;
        }
        main_data_begin = 0;
        enc->res_avail_bytes = 0;
        enc->reservoir_bits  = 0;
    }

    /* 4. Write frame header, optional CRC placeholder, and side info */
    memset(out, 0, (size_t)frame_size);
    mpeg_layer3_bit_writer bw;
    mpeg_layer3_bit_writer_init(&bw, out, (size_t)header_side_bytes);
    mpeg_layer3_write_frame_header(&bw, enc, bitrate, main_data_begin, padding);
    if (enc->cfg.enable_crc)
        mpeg_layer3_bit_writer_write(&bw, 0xFFFF, 16);
    if (mpeg2)
        mpeg_layer3_write_side_info_mpeg2(&bw, main_data_begin, n_ch, q);
    else
        mpeg_layer3_write_side_info_mpeg1(&bw, main_data_begin, n_ch, q);
    if (bw.overflow) return (size_t)-1;

    if (enc->cfg.enable_crc) {
        uint16_t crc = mpeg_layer3_crc16(out + 2, 2, 0xFFFFu);
        crc = mpeg_layer3_crc16(out + 6, (size_t)side_size, crc);
        out[4] = (uint8_t)(crc >> 8);
        out[5] = (uint8_t)crc;
    }

    /* 5. Place main_buf into previous reservoir tail + current frame's slot */
    uint8_t *cur_slot_ptr = out + header_side_bytes;
    if (main_data_begin > 0) {
        int back = main_data_begin;
        int s_idx = enc->res_slot_count;
        int s_off = 0;
        while (back > 0 && s_idx > 0) {
            --s_idx;
            if (back <= enc->res_slots[s_idx].slot_bytes) {
                s_off = enc->res_slots[s_idx].slot_bytes - back;
                back = 0;
            } else {
                back -= enc->res_slots[s_idx].slot_bytes;
            }
        }
        int pos = 0;
        while (pos < bytes_used && s_idx < enc->res_slot_count) {
            int room = enc->res_slots[s_idx].slot_bytes - s_off;
            int take = bytes_used - pos;
            if (take > room) take = room;
            memcpy(enc->res_slots[s_idx].slot_ptr + s_off,
                   main_buf + pos, (size_t)take);
            pos += take;
            ++s_idx;
            s_off = 0;
        }
        if (pos < bytes_used) {
            memcpy(cur_slot_ptr, main_buf + pos, (size_t)(bytes_used - pos));
        }
    } else if (bytes_used > 0) {
        memcpy(cur_slot_ptr, main_buf, (size_t)bytes_used);
    }

    /* 6. Update CBR/VBR reservoir ring for subsequent frames in this encode() call */
    if (enc->cfg.rate_mode == MPEG_LAYER3_RATE_MODE_CBR ||
        enc->cfg.rate_mode == MPEG_LAYER3_RATE_MODE_VBR) {
        if (enc->res_slot_count >= MPEG_LAYER3_RES_MAX_SLOTS) {
            memmove(&enc->res_slots[0], &enc->res_slots[1],
                    (size_t)(MPEG_LAYER3_RES_MAX_SLOTS - 1) *
                    sizeof(enc->res_slots[0]));
            enc->res_slot_count = MPEG_LAYER3_RES_MAX_SLOTS - 1;
        }
        enc->res_slots[enc->res_slot_count].slot_ptr   = cur_slot_ptr;
        enc->res_slots[enc->res_slot_count].slot_bytes = slot_bytes;
        ++enc->res_slot_count;

        int next_avail = main_data_begin + slot_bytes - bytes_used;
        if (next_avail < 0) next_avail = 0;
        if (next_avail > max_mdb) next_avail = max_mdb;
        enc->res_avail_bytes = next_avail;
        enc->reservoir_bits  = next_avail * 8;
    }

    if (enc->cfg.rate_mode == MPEG_LAYER3_RATE_MODE_ABR) {
        enc->abr_padding_remainders[abr_selected_index] =
            abr_selected_padding_remainder;
        enc->abr_credit_bits =
            (int64_t)enc->abr_frame_budget_bits - (int64_t)frame_size * 8;
        enc->abr_target_remainder = enc->abr_pending_target_remainder;
        const int64_t max_credit =
            ((int64_t)coefficient * enc->cfg.bitrate_kbps * 8000 /
             sample_rate + 1) * 10;
        if (enc->abr_credit_bits > max_credit)
            enc->abr_credit_bits = max_credit;
    }

    return (size_t)frame_size;
}

#endif /* MPEG_LAYER3_BITSTREAM_WRITER_H */
