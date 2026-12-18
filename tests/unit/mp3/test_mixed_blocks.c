#include "../../../src/mp3/decoder/mpeg_layer3_requantizer.h"
#include "../../../src/mp3/decoder/mpeg_layer3_scalefactor_decoder.h"
#include "../../../src/mp3/decoder/mpeg_layer3_short_block_reorder.h"
#include "../../../src/mp3/decoder/mpeg_layer3_huffman_decoder.h"
#include "../../../src/mp3/decoder/mpeg_layer3_antialias_reduction.h"
#include "../../../src/mp3/include/mpeg_layer3.h"

#include <stdio.h>
#include <string.h>
#include <math.h>

static int test_mixed_flag_does_not_limit_start_stop_antialias(void) {
    for (int block_type = 1; block_type <= 3; block_type += 2) {
        mpeg_layer3_parsed_side_info side_info;
        float xr[576] = {0};

        memset(&side_info, 0, sizeof(side_info));
        side_info.gr[0][0].window_switching = 1;
        side_info.gr[0][0].block_type = block_type;
        side_info.gr[0][0].mixed_block = 1;
        xr[53] = 1.0f;

        mpeg_layer3_antialias_apply(&side_info, 0, 0, xr);
        if (fabsf(xr[53] - 1.0f) < 1e-6f ||
            fabsf(xr[54]) < 1e-6f)
            return 0;
    }

    return 1;
}

static int test_mpeg1_mixed_scalefactor_layout(void) {
    uint8_t bits[5] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    mpeg_layer3_bit_reader reader;
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int scalefac[57] = {0};
    int previous_scalefac[57] = {0};
    int intensity_pos_invalid[57] = {0};

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    header.mpeg_version = MPEG_VERSION_1;
    side_info.n_granules = 2;
    side_info.gr[0][0].window_switching = 1;
    side_info.gr[0][0].block_type = 2;
    side_info.gr[0][0].mixed_block = 1;
    side_info.gr[0][0].scalefac_compress = 5;
    mpeg_layer3_bit_reader_init(&reader, bits, sizeof(bits));

    mpeg_layer3_scalefactor_decode(
        &reader, &side_info, &header, 0, 0, scalefac, previous_scalefac,
        intensity_pos_invalid);

    if (mpeg_layer3_bit_reader_pos(&reader) != 35)
        return 0;
    for (int sfb = 0; sfb < 8; ++sfb)
        if (scalefac[sfb] != 1) return 0;
    for (int sfb = 0; sfb < 3; ++sfb)
        for (int window = 0; window < 3; ++window)
            if (scalefac[21 + sfb * 3 + window] != 0) return 0;
    for (int sfb = 3; sfb < 12; ++sfb)
        for (int window = 0; window < 3; ++window)
            if (scalefac[21 + sfb * 3 + window] != 1) return 0;
    return 1;
}

static int test_mpeg1_mixed_requantize_and_reorder(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int ix[576] = {0};
    int scalefac[57] = {0};
    float xr[576] = {0};
    float before_reorder[576];

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 2;
    side_info.gr[0][0].window_switching = 1;
    side_info.gr[0][0].block_type = 2;
    side_info.gr[0][0].mixed_block = 1;
    side_info.gr[0][0].global_gain = 210;
    header.sample_rate = 44100;

    ix[0] = 1;
    ix[36] = 1;
    ix[40] = 2;
    ix[44] = 3;
    mpeg_layer3_requantize(
        &side_info, 0, 0, ix, scalefac, &header, xr);

    if (xr[0] == 0.0f || xr[36] == 0.0f ||
        xr[40] == 0.0f || xr[44] == 0.0f)
        return 0;

    memcpy(before_reorder, xr, sizeof(xr));
    mpeg_layer3_short_block_reorder(
        &side_info, 0, 0, &header, xr);
    for (int i = 0; i < 36; ++i)
        if (xr[i] != before_reorder[i]) return 0;

    for (int window = 0; window < 3; ++window) {
        int source = 36 + window * 4;
        int destination = 36 + window * 6;
        if (xr[destination] != before_reorder[source]) return 0;
    }

    return 1;
}

static int test_mpeg1_short_highest_band_requantize_and_reorder(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int ix[576] = {0};
    int scalefac[57] = {0};
    float xr[576] = {0};
    float before_reorder[576];

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 2;
    side_info.gr[0][0].window_switching = 1;
    side_info.gr[0][0].block_type = 2;
    side_info.gr[0][0].global_gain = 210;
    header.mpeg_version = MPEG_VERSION_1;
    header.sample_rate = 48000;

    ix[378] = 1;
    ix[444] = 2;
    ix[510] = 3;
    mpeg_layer3_requantize(
        &side_info, 0, 0, ix, scalefac, &header, xr);
    if (xr[378] == 0.0f || xr[444] == 0.0f || xr[510] == 0.0f)
        return 0;

    memcpy(before_reorder, xr, sizeof(xr));
    mpeg_layer3_short_block_reorder(
        &side_info, 0, 0, &header, xr);
    return xr[378] == before_reorder[378] &&
           xr[384] == before_reorder[444] &&
           xr[390] == before_reorder[510];
}

static int test_lsf_mixed_scalefactor_layout(void) {
    uint8_t bits[4] = {0xFF, 0xFF, 0xFF, 0xFF};
    mpeg_layer3_bit_reader reader;
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int scalefac[57] = {0};
    int previous_scalefac[57] = {0};
    int intensity_pos_invalid[57] = {0};

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 1;
    side_info.gr[0][0].window_switching = 1;
    side_info.gr[0][0].block_type = 2;
    side_info.gr[0][0].mixed_block = 1;
    side_info.gr[0][0].scalefac_compress = 401;
    header.mpeg_version = MPEG_VERSION_2;
    header.n_channels = 1;
    mpeg_layer3_bit_reader_init(&reader, bits, sizeof(bits));

    mpeg_layer3_scalefactor_decode(
        &reader, &side_info, &header, 0, 0, scalefac,
        previous_scalefac, intensity_pos_invalid);

    return mpeg_layer3_bit_reader_pos(&reader) == 12 &&
           scalefac[0] == 0 && scalefac[5] == 0 &&
           scalefac[21 + 6 * 3] == 1 &&
           scalefac[21 + 9 * 3 + 1] == 1 &&
           scalefac[21 + 9 * 3 + 2] == 1;
}

static int test_lsf_intensity_scalefactor_invalid_marker(void) {
    uint8_t bits[4] = {0x40, 0x00, 0x00, 0x00};
    mpeg_layer3_bit_reader reader;
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int scalefac[57] = {0};
    int previous_scalefac[57] = {0};
    int intensity_pos_invalid[57] = {0};

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 1;
    side_info.gr[0][1].scalefac_compress = 144;
    header.mpeg_version = MPEG_VERSION_2;
    header.n_channels = 2;
    header.intensity_stereo = 1;
    mpeg_layer3_bit_reader_init(&reader, bits, sizeof(bits));

    mpeg_layer3_scalefactor_decode(
        &reader, &side_info, &header, 0, 1, scalefac,
        previous_scalefac, intensity_pos_invalid);
    if (mpeg_layer3_bit_reader_pos(&reader) != 14 ||
        scalefac[0] != 1 || intensity_pos_invalid[0])
        return 0;

    bits[0] = 0xC0;
    memset(scalefac, 0, sizeof(scalefac));
    memset(intensity_pos_invalid, 0, sizeof(intensity_pos_invalid));
    mpeg_layer3_bit_reader_init(&reader, bits, sizeof(bits));
    mpeg_layer3_scalefactor_decode(
        &reader, &side_info, &header, 0, 1, scalefac,
        previous_scalefac, intensity_pos_invalid);
    return scalefac[0] == 3 && intensity_pos_invalid[0];
}

static int test_lsf_scalefactor_class(
    int compress, int intensity_channel, size_t expected_bits,
    int expected_index, int expected_value, int expected_invalid)
{
    uint8_t bits[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    mpeg_layer3_bit_reader reader;
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int scalefac[57] = {0};
    int previous_scalefac[57] = {0};
    int intensity_pos_invalid[57] = {0};
    int channel = intensity_channel ? 1 : 0;

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 1;
    side_info.gr[0][channel].scalefac_compress = compress;
    header.mpeg_version = MPEG_VERSION_2;
    header.n_channels = intensity_channel ? 2 : 1;
    header.intensity_stereo = intensity_channel;
    mpeg_layer3_bit_reader_init(&reader, bits, sizeof(bits));
    mpeg_layer3_scalefactor_decode(
        &reader, &side_info, &header, 0, channel, scalefac,
        previous_scalefac, intensity_pos_invalid);

    return mpeg_layer3_bit_reader_pos(&reader) == expected_bits &&
        scalefac[expected_index] == expected_value &&
        intensity_pos_invalid[expected_index] == expected_invalid;
}

static int test_lsf_scalefactor_classes(void) {
    return test_lsf_scalefactor_class(4, 0, 5, 11, 1, 0) &&
        test_lsf_scalefactor_class(501, 0, 10, 11, 1, 0) &&
        test_lsf_scalefactor_class(362, 1, 6, 12, 1, 1) &&
        test_lsf_scalefactor_class(490, 1, 8, 8, 1, 1);
}

static int test_lsf_mixed_requantize_and_reorder(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int ix[576] = {0};
    int scalefac[57] = {0};
    float xr[576] = {0};
    float before_reorder[576];

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 1;
    side_info.gr[0][0].window_switching = 1;
    side_info.gr[0][0].block_type = 2;
    side_info.gr[0][0].mixed_block = 1;
    side_info.gr[0][0].global_gain = 210;
    header.sample_rate = 22050;

    ix[0] = 1;
    ix[36] = 1;
    ix[42] = 2;
    ix[96] = 3;
    mpeg_layer3_requantize(
        &side_info, 0, 0, ix, scalefac, &header, xr);
    if (xr[0] == 0.0f || xr[36] == 0.0f ||
        xr[42] == 0.0f || xr[96] == 0.0f)
        return 0;

    memcpy(before_reorder, xr, sizeof(xr));
    mpeg_layer3_short_block_reorder(
        &side_info, 0, 0, &header, xr);
    for (int i = 0; i < 36; ++i)
        if (xr[i] != before_reorder[i]) return 0;
    return xr[92] == before_reorder[96];
}

static int test_lsf_8khz_mixed_band_geometry(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int ix[576] = {0};
    int scalefac[57] = {0};
    float xr[576] = {0};
    float before_reorder[576];

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 1;
    side_info.gr[0][0].window_switching = 1;
    side_info.gr[0][0].block_type = 2;
    side_info.gr[0][0].mixed_block = 1;
    side_info.gr[0][0].global_gain = 210;
    header.sample_rate = 8000;

    ix[71] = 4;
    ix[72] = 1;
    ix[84] = 2;
    ix[96] = 3;
    mpeg_layer3_requantize(
        &side_info, 0, 0, ix, scalefac, &header, xr);
    if (xr[71] == 0.0f || xr[72] == 0.0f ||
        xr[84] == 0.0f || xr[96] == 0.0f)
        return 0;

    memcpy(before_reorder, xr, sizeof(xr));
    mpeg_layer3_short_block_reorder(
        &side_info, 0, 0, &header, xr);
    for (int i = 0; i < 72; ++i)
        if (xr[i] != before_reorder[i]) return 0;

    return xr[72] == before_reorder[72] &&
           xr[78] == before_reorder[84] &&
           xr[84] == before_reorder[96];
}

static void set_msb_bit(uint8_t *data, size_t position) {
    data[position / 8] |= (uint8_t)(1u << (7 - position % 8));
}

static void set_msb_value(
    uint8_t *data, size_t position, unsigned value, int width)
{
    for (int i = 0; i < width; ++i) {
        if ((value >> (width - i - 1)) & 1u)
            set_msb_bit(data, position + (size_t)i);
    }
}

static int test_lsf_intensity_preflag(void) {
    uint8_t side_data[17] = {0};
    mpeg_layer3_bit_reader reader;
    mpeg_layer3_parsed_header header;
    mpeg_layer3_parsed_side_info side_info;

    memset(&header, 0, sizeof(header));
    header.mpeg_version = MPEG_VERSION_2;
    header.n_channels = 2;
    header.intensity_stereo = 1;
    set_msb_value(side_data, 102, 500, 9);
    mpeg_layer3_bit_reader_init(&reader, side_data, sizeof(side_data));
    mpeg_layer3_side_info_parse(&reader, &header, &side_info);
    if (side_info.gr[0][1].scalefac_compress != 500 ||
        side_info.gr[0][1].preflag != 0)
        return 0;

    header.intensity_stereo = 0;
    mpeg_layer3_bit_reader_init(&reader, side_data, sizeof(side_data));
    mpeg_layer3_side_info_parse(&reader, &header, &side_info);
    return side_info.gr[0][1].preflag == 1;
}

static void append_msb_value(
    uint8_t *data, size_t *position, unsigned value, int width)
{
    set_msb_value(data, *position, value, width);
    *position += (size_t)width;
}

static void append_mixed_granule(
    uint8_t *side_data, size_t *position, int lsf,
    unsigned part23_length, unsigned scalefac_compress)
{
    append_msb_value(side_data, position, part23_length, 12);
    append_msb_value(side_data, position, 0, 9);
    append_msb_value(side_data, position, 210, 8);
    append_msb_value(side_data, position, scalefac_compress, lsf ? 9 : 4);
    append_msb_value(side_data, position, 1, 1);
    append_msb_value(side_data, position, 2, 2);
    append_msb_value(side_data, position, 1, 1);
    append_msb_value(side_data, position, 0, 5);
    append_msb_value(side_data, position, 0, 5);
    for (int window = 0; window < 3; ++window)
        append_msb_value(side_data, position, 0, 3);
    if (!lsf)
        append_msb_value(side_data, position, 0, 1);
    append_msb_value(side_data, position, 0, 1);
    append_msb_value(side_data, position, 0, 1);
}

static int decode_zero_spectrum_mixed_frame(
    const uint8_t *frame, size_t frame_size,
    int expected_rate, int expected_channels, int expected_samples)
{
    mpeg_layer3_decoder *decoder = mpeg_layer3_decoder_create();
    float pcm[2304];
    size_t consumed = 0;
    int channels = 0;
    int sample_rate = 0;
    int samples;
    int valid = 1;

    if (!decoder) return 0;
    for (size_t i = 0; i < sizeof(pcm) / sizeof(pcm[0]); ++i)
        pcm[i] = 1.0f;
    samples = mpeg_layer3_decoder_decode(
        decoder, frame, frame_size, &consumed, pcm, &channels, &sample_rate);
    if (samples != expected_samples || consumed != frame_size ||
        channels != expected_channels || sample_rate != expected_rate) {
        valid = 0;
    } else {
        for (int i = 0; i < samples * channels; ++i) {
            if (pcm[i] != 0.0f) {
                valid = 0;
                break;
            }
        }
    }
    mpeg_layer3_decoder_destroy(decoder);
    return valid;
}

static int decode_nonzero_mixed_frame(
    const uint8_t *frame, size_t frame_size,
    int expected_rate, int expected_channels, int expected_samples)
{
    mpeg_layer3_decoder *decoder = mpeg_layer3_decoder_create();
    float pcm[2304];
    int channel_has_signal[2] = {0, 0};
    size_t consumed = 0;
    int channels = 0;
    int sample_rate = 0;
    int samples;
    int valid = 1;

    if (!decoder) return 0;
    samples = mpeg_layer3_decoder_decode(
        decoder, frame, frame_size, &consumed, pcm, &channels, &sample_rate);
    if (samples != expected_samples || consumed != frame_size ||
        channels != expected_channels || sample_rate != expected_rate) {
        valid = 0;
    } else {
        for (int i = 0; i < samples * channels; ++i) {
            if (!isfinite(pcm[i])) {
                valid = 0;
                break;
            }
            if (pcm[i] != 0.0f)
                channel_has_signal[i % channels] = 1;
        }
        for (int channel = 0; channel < channels; ++channel)
            if (!channel_has_signal[channel]) valid = 0;
        /* This active LSF fixture has negative left-channel reference polarity. */
        int polarity_check_passed = 0;
        for (int sample = 0; sample < samples; ++sample) {
            float left_sample = pcm[sample * channels];
            if (fabsf(left_sample) > 0.01f) {
                polarity_check_passed = left_sample < 0.0f;
                break;
            }
        }
        if (!polarity_check_passed) valid = 0;
    }
    mpeg_layer3_decoder_destroy(decoder);
    return valid;
}

static void append_lsf_active_mixed_granule(
    uint8_t *side_data, size_t *position,
    unsigned part23_length, unsigned big_values,
    unsigned scalefac_compress, unsigned table_select0)
{
    append_msb_value(side_data, position, part23_length, 12);
    append_msb_value(side_data, position, big_values, 9);
    append_msb_value(side_data, position, 210, 8);
    append_msb_value(side_data, position, scalefac_compress, 9);
    append_msb_value(side_data, position, 1, 1);
    append_msb_value(side_data, position, 2, 2);
    append_msb_value(side_data, position, 1, 1);
    append_msb_value(side_data, position, table_select0, 5);
    append_msb_value(side_data, position, 0, 5);
    for (int window = 0; window < 3; ++window)
        append_msb_value(side_data, position, 0, 3);
    append_msb_value(side_data, position, 0, 1);
    append_msb_value(side_data, position, 0, 1);
}

static int test_mixed_frame_end_to_end(void) {
    uint8_t mpeg1_frame[144] = {0};
    uint8_t lsf_stereo_frame[104] = {0};
    uint8_t mpeg25_8khz_frame[144] = {0};
    uint8_t lsf_active_stereo_frame[104] = {0};
    size_t position;

    mpeg1_frame[0] = 0xFF;
    mpeg1_frame[1] = 0xFB;
    mpeg1_frame[2] = 0x18;
    mpeg1_frame[3] = 0xC0;
    position = 0;
    append_msb_value(mpeg1_frame + 4, &position, 0, 9 + 5 + 4);
    for (int granule = 0; granule < 2; ++granule)
        append_mixed_granule(mpeg1_frame + 4, &position, 0, 0, 0);
    if (position != 136 ||
        !decode_zero_spectrum_mixed_frame(
            mpeg1_frame, sizeof(mpeg1_frame), 32000, 1, 1152))
        return 0;

    lsf_stereo_frame[0] = 0xFF;
    lsf_stereo_frame[1] = 0xF3;
    lsf_stereo_frame[2] = 0x40;
    lsf_stereo_frame[3] = 0x50;
    position = 0;
    append_msb_value(lsf_stereo_frame + 4, &position, 0, 8 + 2);
    append_mixed_granule(lsf_stereo_frame + 4, &position, 1, 0, 0);
    append_mixed_granule(lsf_stereo_frame + 4, &position, 1, 12, 144);
    if (position != 136 ||
        !decode_zero_spectrum_mixed_frame(
            lsf_stereo_frame, sizeof(lsf_stereo_frame), 22050, 2, 576))
        return 0;

    mpeg25_8khz_frame[0] = 0xFF;
    mpeg25_8khz_frame[1] = 0xE3;
    mpeg25_8khz_frame[2] = 0x28;
    mpeg25_8khz_frame[3] = 0xC0;
    position = 0;
    append_msb_value(mpeg25_8khz_frame + 4, &position, 0, 8 + 1);
    append_mixed_granule(mpeg25_8khz_frame + 4, &position, 1, 0, 0);
    if (position != 72 ||
        !decode_zero_spectrum_mixed_frame(
            mpeg25_8khz_frame, sizeof(mpeg25_8khz_frame), 8000, 1, 576))
        return 0;

    lsf_active_stereo_frame[0] = 0xFF;
    lsf_active_stereo_frame[1] = 0xF3;
    lsf_active_stereo_frame[2] = 0x40;
    lsf_active_stereo_frame[3] = 0x50;
    position = 0;
    append_msb_value(lsf_active_stereo_frame + 4, &position, 0, 8 + 2);
    append_lsf_active_mixed_granule(
        lsf_active_stereo_frame + 4, &position, 4, 1, 0, 1);
    append_lsf_active_mixed_granule(
        lsf_active_stereo_frame + 4, &position, 12, 0, 144, 0);
    lsf_active_stereo_frame[21] = 0x20;
    return position == 136 &&
        decode_nonzero_mixed_frame(
            lsf_active_stereo_frame, sizeof(lsf_active_stereo_frame),
            22050, 2, 576);
}

static int test_switched_block_region_counts(void) {
    uint8_t side_data[32] = {0};
    mpeg_layer3_bit_reader reader;
    mpeg_layer3_parsed_header header;
    mpeg_layer3_parsed_side_info side_info;
    const size_t window_switch_bit = 53;

    memset(&header, 0, sizeof(header));
    header.mpeg_version = MPEG_VERSION_1;
    header.n_channels = 2;
    set_msb_bit(side_data, window_switch_bit);
    set_msb_bit(side_data, window_switch_bit + 1);
    set_msb_bit(side_data, window_switch_bit + 3);
    mpeg_layer3_bit_reader_init(&reader, side_data, sizeof(side_data));
    mpeg_layer3_side_info_parse(&reader, &header, &side_info);
    if (side_info.gr[0][0].region0_count != 7 ||
        side_info.gr[0][0].region1_count != 36)
        return 0;

    memset(side_data, 0, sizeof(side_data));
    set_msb_bit(side_data, window_switch_bit);
    set_msb_bit(side_data, window_switch_bit + 1);
    mpeg_layer3_bit_reader_init(&reader, side_data, sizeof(side_data));
    mpeg_layer3_side_info_parse(&reader, &header, &side_info);
    return side_info.gr[0][0].region0_count == 8 &&
           side_info.gr[0][0].region1_count == 36;
}

static int test_switched_huffman_region_boundary(
    int mixed_block, int big_values, int region0_end,
    int n_granules, int sample_rate)
{
    uint8_t coded_bits[128] = {0};
    mpeg_layer3_bit_reader reader;
    mpeg_layer3_parsed_header header;
    mpeg_layer3_parsed_side_info side_info;
    int ix[576];

    memset(&header, 0, sizeof(header));
    memset(&side_info, 0, sizeof(side_info));
    header.sample_rate = sample_rate;
    side_info.n_granules = n_granules;
    side_info.gr[0][0].window_switching = 1;
    side_info.gr[0][0].block_type = 2;
    side_info.gr[0][0].mixed_block = mixed_block;
    side_info.gr[0][0].region0_count = mixed_block ? 7 : 8;
    side_info.gr[0][0].region1_count = 36;
    side_info.gr[0][0].big_values = big_values;
    side_info.gr[0][0].table_select[0] = 0;
    side_info.gr[0][0].table_select[1] = 1;
    mpeg_layer3_bit_reader_init(&reader, coded_bits, sizeof(coded_bits));

    int coded_pairs_after_boundary =
        big_values - region0_end / 2;
    size_t bit_limit = (size_t)coded_pairs_after_boundary * 5;
    mpeg_layer3_huffman_decode(
        &reader, &side_info, &header, 0, 0, ix, bit_limit);

    for (int i = 0; i < region0_end; ++i)
        if (ix[i] != 0) return 0;
    for (int i = region0_end; i < big_values * 2; ++i)
        if (ix[i] != 1) return 0;
    return 1;
}

static int test_lsf_last_band_geometry_and_processing(void) {
    static const int lsf_long_penultimate[6] = {
        522, 540, 522, 522, 522, 574
    };
    static const int lsf_short_penultimate[6] = {
        174, 180, 174, 174, 174, 166
    };
    for (int i = 0; i < 6; ++i) {
        int sfb_index = i + 3;
        if (mpeg_layer3_sfb_long[sfb_index][21] !=
                lsf_long_penultimate[i] ||
            mpeg_layer3_sfb_long[sfb_index][22] != 576 ||
            mpeg_layer3_sfb_short[sfb_index][12] !=
                lsf_short_penultimate[i] ||
            mpeg_layer3_sfb_short[sfb_index][13] != 192)
            return 0;
    }
    if (mpeg_layer3_sfb_long[4][12] != 114 ||
        mpeg_layer3_sfb_long[4][13] != 136 ||
        mpeg_layer3_sfb_long[4][20] != 464)
        return 0;

    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int ix[576] = {0};
    int scalefac[57] = {0};
    float xr[576] = {0};
    float before_reorder[576];

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 1;
    side_info.gr[0][0].global_gain = 210;
    header.sample_rate = 24000;
    ix[550] = 1;
    mpeg_layer3_requantize(
        &side_info, 0, 0, ix, scalefac, &header, xr);
    if (fabsf(xr[550] - 1.0f) > 1e-6f)
        return 0;

    memset(&side_info, 0, sizeof(side_info));
    memset(ix, 0, sizeof(ix));
    memset(xr, 0, sizeof(xr));
    side_info.n_granules = 1;
    side_info.gr[0][0].window_switching = 1;
    side_info.gr[0][0].block_type = 2;
    side_info.gr[0][0].global_gain = 210;
    header.sample_rate = 24000;
    scalefac[21 + 11 * 3] = 1;
    ix[546] = 1;
    mpeg_layer3_requantize(
        &side_info, 0, 0, ix, scalefac, &header, xr);
    if (fabsf(xr[546] - 1.0f) > 1e-6f)
        return 0;
    memcpy(before_reorder, xr, sizeof(xr));
    mpeg_layer3_short_block_reorder(
        &side_info, 0, 0, &header, xr);
    return fabsf(xr[558] - before_reorder[546]) <= 1e-6f;
}

int main(void) {
    if (!test_mixed_flag_does_not_limit_start_stop_antialias()) {
        fputs("MP3 switched-block antialias boundary regression failed.\n", stderr);
        return 1;
    }
    if (!test_mpeg1_mixed_scalefactor_layout()) {
        fputs("MP3 MPEG-1 mixed scalefactor regression failed.\n", stderr);
        return 1;
    }
    if (!test_mpeg1_mixed_requantize_and_reorder()) {
        fputs("MP3 MPEG-1 mixed spectral-layout regression failed.\n", stderr);
        return 1;
    }
    if (!test_mpeg1_short_highest_band_requantize_and_reorder()) {
        fputs("MP3 MPEG-1 highest short-band regression failed.\n", stderr);
        return 1;
    }
    if (!test_lsf_mixed_scalefactor_layout()) {
        fputs("MP3 LSF mixed scalefactor-layout regression failed.\n", stderr);
        return 1;
    }
    if (!test_lsf_intensity_scalefactor_invalid_marker()) {
        fputs("MP3 LSF intensity-scalefactor regression failed.\n", stderr);
        return 1;
    }
    if (!test_lsf_scalefactor_classes()) {
        fputs("MP3 LSF scalefactor-class regression failed.\n", stderr);
        return 1;
    }
    if (!test_lsf_mixed_requantize_and_reorder()) {
        fputs("MP3 LSF mixed spectral-layout regression failed.\n", stderr);
        return 1;
    }
    if (!test_lsf_8khz_mixed_band_geometry()) {
        fputs("MP3 LSF 8 kHz mixed-band geometry regression failed.\n", stderr);
        return 1;
    }
    if (!test_switched_block_region_counts()) {
        fputs("MP3 switched-block side-info regression failed.\n", stderr);
        return 1;
    }
    if (!test_lsf_last_band_geometry_and_processing()) {
        fputs("MP3 LSF last-band geometry regression failed.\n", stderr);
        return 1;
    }
    if (!test_mixed_frame_end_to_end()) {
        fputs("MP3 mixed-frame end-to-end regression failed.\n", stderr);
        return 1;
    }
    if (!test_lsf_intensity_preflag()) {
        fputs("MP3 LSF intensity preflag regression failed.\n", stderr);
        return 1;
    }
    if (!test_switched_huffman_region_boundary(0, 120, 36, 2, 44100) ||
        !test_switched_huffman_region_boundary(0, 120, 36, 2, 48000) ||
        !test_switched_huffman_region_boundary(0, 120, 36, 2, 32000) ||
        !test_switched_huffman_region_boundary(0, 120, 36, 1, 22050) ||
        !test_switched_huffman_region_boundary(0, 120, 36, 1, 24000) ||
        !test_switched_huffman_region_boundary(0, 120, 36, 1, 16000) ||
        !test_switched_huffman_region_boundary(0, 120, 36, 1, 11025) ||
        !test_switched_huffman_region_boundary(0, 120, 36, 1, 12000) ||
        !test_switched_huffman_region_boundary(0, 120, 72, 1, 8000) ||
        !test_switched_huffman_region_boundary(1, 40, 36, 2, 44100) ||
        !test_switched_huffman_region_boundary(1, 40, 36, 1, 22050) ||
        !test_switched_huffman_region_boundary(1, 80, 72, 1, 8000)) {
        fputs("MP3 switched-block Huffman-region regression failed.\n", stderr);
        return 1;
    }
    puts("MP3 mixed-block processing passed.");
    return 0;
}
