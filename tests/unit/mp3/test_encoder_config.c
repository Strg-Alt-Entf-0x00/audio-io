#include "../../../src/mp3/include/mpeg_layer3.h"
#include "../../../src/mp3/encoder/mpeg_layer3_polyphase_analysis_filter.h"
#include "../../../src/mp3/encoder/mpeg_layer3_stereo_mode_selector.h"
#include "../../../src/mp3/encoder/mpeg_layer3_transient_detector.h"
#include "../../../src/mp3/decoder/mpeg_layer3_side_info_parser.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int accepts_config(int sample_rate, int bitrate_kbps,
                          mpeg_layer3_rate_mode rate_mode) {
    mpeg_layer3_encoder_config config;
    memset(&config, 0, sizeof(config));
    config.sample_rate = sample_rate;
    config.channels = 1;
    config.rate_mode = rate_mode;
    config.bitrate_kbps = bitrate_kbps;
    config.channel_mode_hint = MPEG_LAYER3_CHANNEL_MONO;
    config.pcm_format = MPEG_LAYER3_PCM_FORMAT_FLOAT32;
    config.simd_override = 0;

    mpeg_layer3_encoder *encoder = mpeg_layer3_encoder_create(&config);
    if (!encoder) return 0;
    mpeg_layer3_encoder_destroy(encoder);
    return 1;
}

static int accepts_vbr_quality(int quality) {
    mpeg_layer3_encoder_config config;
    memset(&config, 0, sizeof(config));
    config.sample_rate = 44100;
    config.channels = 1;
    config.rate_mode = MPEG_LAYER3_RATE_MODE_VBR;
    config.bitrate_kbps = 320;
    config.vbr_quality = quality;
    config.channel_mode_hint = MPEG_LAYER3_CHANNEL_MONO;
    config.pcm_format = MPEG_LAYER3_PCM_FORMAT_FLOAT32;
    config.simd_override = 0;

    mpeg_layer3_encoder *encoder = mpeg_layer3_encoder_create(&config);
    if (!encoder) return 0;
    mpeg_layer3_encoder_destroy(encoder);
    return 1;
}

static int writes_channel_mode(mpeg_layer3_channel_mode mode,
                               int expected_mode, int expected_extension) {
    mpeg_layer3_encoder_config config;
    memset(&config, 0, sizeof(config));
    config.sample_rate = 44100;
    config.channels = mode == MPEG_LAYER3_CHANNEL_MONO ? 1 : 2;
    config.rate_mode = MPEG_LAYER3_RATE_MODE_CBR;
    config.bitrate_kbps = 128;
    config.channel_mode_hint = mode;
    config.pcm_format = MPEG_LAYER3_PCM_FORMAT_FLOAT32;
    config.simd_override = 0;

    mpeg_layer3_encoder *encoder = mpeg_layer3_encoder_create(&config);
    if (!encoder) return 0;
    float pcm[1152 * 2] = {0};
    uint8_t output[8192];
    const size_t bytes = mpeg_layer3_encoder_encode(
        encoder, pcm, 1152, output, sizeof(output));
    mpeg_layer3_encoder_destroy(encoder);
    if (bytes < 4) return 0;

    const int actual_mode = (output[3] >> 6) & 3;
    const int actual_extension = (output[3] >> 4) & 3;
    return actual_mode == expected_mode &&
        actual_extension == expected_extension;
}

static int joint_stereo_transform_matches_header(void) {
    mpeg_layer3_encoder_config config;
    memset(&config, 0, sizeof(config));
    config.channels = 2;
    config.channel_mode_hint = MPEG_LAYER3_CHANNEL_JOINT_STEREO;

    float left[32] = {0};
    float right[32] = {0};
    left[0] = 1.0f;
    right[0] = -1.0f;
    mpeg_layer3_stereo_mode_select(left, right, &config);

    return left[0] == 0.0f && right[0] > 1.4f && right[0] < 1.5f;
}

static int transient_blocks_follow_valid_transitions(
    int channels,
    int transient_sample)
{
    mpeg_layer3_encoder_config config;
    memset(&config, 0, sizeof(config));
    config.sample_rate = 44100;
    config.channels = channels;
    config.rate_mode = MPEG_LAYER3_RATE_MODE_CBR;
    config.bitrate_kbps = 128;
    config.channel_mode_hint = channels == 1
        ? MPEG_LAYER3_CHANNEL_MONO : MPEG_LAYER3_CHANNEL_JOINT_STEREO;
    config.pcm_format = MPEG_LAYER3_PCM_FORMAT_FLOAT32;
    config.simd_override = 0;

    mpeg_layer3_encoder *encoder = mpeg_layer3_encoder_create(&config);
    if (!encoder) return 0;

    float pcm[1152 * 2] = {0};
    uint8_t output[8192];
    pcm[transient_sample * channels] = 0.1f;
    size_t bytes = mpeg_layer3_encoder_encode(
        encoder, pcm, 1152, output, sizeof(output));
    mpeg_layer3_parsed_header header = {0};
    mpeg_layer3_parsed_side_info side_info = {0};
    mpeg_layer3_bit_reader reader;
    mpeg_layer3_decoder *decoder = mpeg_layer3_decoder_create();
    if (!decoder) {
        mpeg_layer3_encoder_destroy(encoder);
        return 0;
    }
    float decoded[2304];
    size_t consumed = 0;
    int decoded_channels = 0;
    int decoded_rate = 0;
    int first_frame_valid = bytes != (size_t)-1 &&
        mpeg_layer3_frame_header_parse(output, bytes, &header) ==
            MPEG_LAYER3_OK;
    if (first_frame_valid) {
        mpeg_layer3_bit_reader_init(
            &reader, output + 4 + (header.crc_protected ? 2 : 0),
            (size_t)header.side_info_size);
        mpeg_layer3_side_info_parse(&reader, &header, &side_info);
        first_frame_valid =
            side_info.gr[0][0].block_type == MPEG_LAYER3_BLOCK_START &&
            side_info.gr[1][0].block_type == MPEG_LAYER3_BLOCK_SHORT;
        for (int ch = 1; ch < channels && first_frame_valid; ++ch) {
            first_frame_valid =
                side_info.gr[0][ch].block_type ==
                    side_info.gr[0][0].block_type &&
                side_info.gr[1][ch].block_type ==
                    side_info.gr[1][0].block_type;
        }
    }
    if (first_frame_valid) {
        first_frame_valid = mpeg_layer3_decoder_decode(
            decoder, output, bytes, &consumed, decoded,
            &decoded_channels, &decoded_rate) == 1152 &&
            consumed == bytes && decoded_channels == channels &&
            decoded_rate == 44100;
    }
    if (!first_frame_valid) {
        mpeg_layer3_decoder_destroy(decoder);
        mpeg_layer3_encoder_destroy(encoder);
        return 0;
    }

    memset(pcm, 0, sizeof(pcm));
    bytes = mpeg_layer3_encoder_encode(
        encoder, pcm, 1152, output, sizeof(output));
    int second_frame_valid = bytes != (size_t)-1 &&
        mpeg_layer3_frame_header_parse(output, bytes, &header) ==
            MPEG_LAYER3_OK;
    if (second_frame_valid) {
        mpeg_layer3_bit_reader_init(
            &reader, output + 4 + (header.crc_protected ? 2 : 0),
            (size_t)header.side_info_size);
        mpeg_layer3_side_info_parse(&reader, &header, &side_info);
        second_frame_valid =
            side_info.gr[0][0].block_type == MPEG_LAYER3_BLOCK_STOP &&
            side_info.gr[1][0].block_type == MPEG_LAYER3_BLOCK_LONG;
        for (int ch = 1; ch < channels && second_frame_valid; ++ch) {
            second_frame_valid =
                side_info.gr[0][ch].block_type ==
                    side_info.gr[0][0].block_type &&
                side_info.gr[1][ch].block_type ==
                    side_info.gr[1][0].block_type;
        }
    }
    consumed = 0;
    if (second_frame_valid) {
        second_frame_valid = mpeg_layer3_decoder_decode(
            decoder, output, bytes, &consumed, decoded,
            &decoded_channels, &decoded_rate) == 1152 &&
            consumed == bytes && decoded_channels == channels &&
            decoded_rate == 44100;
    }
    mpeg_layer3_decoder_destroy(decoder);
    mpeg_layer3_encoder_destroy(encoder);
    return second_frame_valid;
}

static int transient_detector_distinguishes_tone_from_attack(void) {
    float pcm[MPEG_LAYER3_PCM_BUFFER_SAMPLES] = {0};
    float previous_energy[MPEG_LAYER3_TRANSIENT_SUB_WINDOWS] = {0};
    for (int i = 0; i < 1152; ++i)
        pcm[i] = 0.5f * sinf(
            2.0f * 3.14159265358979323846f * 440.0f * i / 32000.0f);

    if (mpeg_layer3_transient_detect(pcm, 0, previous_energy) !=
            MPEG_LAYER3_BLOCK_LONG ||
        mpeg_layer3_transient_detect(pcm, 576, previous_energy) !=
            MPEG_LAYER3_BLOCK_LONG)
        return 0;

    memset(pcm, 0, sizeof(pcm));
    memset(previous_energy, 0, sizeof(previous_energy));
    pcm[100] = 0.1f;
    return mpeg_layer3_transient_detect(pcm, 0, previous_energy) ==
        MPEG_LAYER3_BLOCK_SHORT;
}

int main(void) {
    static const int sample_rates[] = {
        44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000
    };

    for (size_t i = 0; i < sizeof(sample_rates) / sizeof(sample_rates[0]); ++i) {
        const int is_mpeg1 = sample_rates[i] >= 32000;
        const int minimum_bitrate = is_mpeg1 ? 32 : 8;
        const int maximum_bitrate = is_mpeg1 ? 320 : 160;
        if (!accepts_config(sample_rates[i], minimum_bitrate,
                            MPEG_LAYER3_RATE_MODE_CBR) ||
            !accepts_config(sample_rates[i], maximum_bitrate,
                            MPEG_LAYER3_RATE_MODE_CBR)) {
            fprintf(stderr, "Valid CBR boundary rejected at %d Hz\n",
                    sample_rates[i]);
            return 1;
        }

        const int invalid_bitrate = is_mpeg1 ? 33 : 9;
        if (accepts_config(sample_rates[i], invalid_bitrate,
                           MPEG_LAYER3_RATE_MODE_CBR)) {
            fprintf(stderr, "Invalid CBR bitrate accepted at %d Hz\n",
                    sample_rates[i]);
            return 1;
        }
    }

    if (!accepts_config(44100, 100, MPEG_LAYER3_RATE_MODE_ABR) ||
        !accepts_config(22050, 64, MPEG_LAYER3_RATE_MODE_ABR) ||
        accepts_config(44100, 31, MPEG_LAYER3_RATE_MODE_ABR) ||
        accepts_config(44100, 321, MPEG_LAYER3_RATE_MODE_ABR) ||
        accepts_config(8000, 7, MPEG_LAYER3_RATE_MODE_ABR) ||
        accepts_config(8000, 161, MPEG_LAYER3_RATE_MODE_ABR) ||
        !accepts_config(44100, 192, MPEG_LAYER3_RATE_MODE_VBR) ||
        !accepts_vbr_quality(0) || !accepts_vbr_quality(9) ||
        accepts_vbr_quality(-1) || accepts_vbr_quality(10) ||
        accepts_config(44100, 33, MPEG_LAYER3_RATE_MODE_CBR) ||
        accepts_config(12345, 128, MPEG_LAYER3_RATE_MODE_CBR)) {
        fputs("Unsupported MP3 encoder configuration was accepted\n", stderr);
        return 1;
    }

    if (!writes_channel_mode(MPEG_LAYER3_CHANNEL_MONO, 3, 0) ||
        !writes_channel_mode(MPEG_LAYER3_CHANNEL_STEREO, 0, 0) ||
        !writes_channel_mode(MPEG_LAYER3_CHANNEL_JOINT_STEREO, 1, 2) ||
        !writes_channel_mode(MPEG_LAYER3_CHANNEL_DUAL, 2, 0) ||
        !joint_stereo_transform_matches_header() ||
        !transient_blocks_follow_valid_transitions(1, 100) ||
        !transient_blocks_follow_valid_transitions(2, 100) ||
        !transient_blocks_follow_valid_transitions(1, 700) ||
        !transient_blocks_follow_valid_transitions(2, 700) ||
        !transient_detector_distinguishes_tone_from_attack()) {
        fputs("MP3 encoder configuration or block-switching mismatch\n", stderr);
        return 1;
    }

    puts("MP3 encoder configuration and transient-block checks passed.");
    return 0;
}
