#include "../../../src/mp3/include/mpeg_layer3.h"

#include <stdio.h>
#include <string.h>

static uint16_t test_crc16(const uint8_t *data, size_t length, uint16_t crc) {
    for (size_t i = 0; i < length; ++i) {
        crc ^= (uint16_t)(data[i] << 8);
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x8000u)
                ? (uint16_t)((crc << 1) ^ 0x8005u)
                : (uint16_t)(crc << 1);
    }
    return crc;
}

static int test_crc_frame(int sample_rate, int channels) {
    const int mpeg1 = sample_rate >= 32000;
    const int samples_per_frame = mpeg1 ? 1152 : 576;
    mpeg_layer3_encoder_config config;
    memset(&config, 0, sizeof(config));
    config.sample_rate = sample_rate;
    config.channels = channels;
    config.rate_mode = MPEG_LAYER3_RATE_MODE_CBR;
    config.bitrate_kbps = mpeg1 ? 128 : 64;
    config.channel_mode_hint = channels == 1
        ? MPEG_LAYER3_CHANNEL_MONO : MPEG_LAYER3_CHANNEL_JOINT_STEREO;
    config.pcm_format = MPEG_LAYER3_PCM_FORMAT_FLOAT32;
    config.enable_crc = 1;
    config.simd_override = 0;

    mpeg_layer3_encoder *encoder = mpeg_layer3_encoder_create(&config);
    if (!encoder) return 0;

    float pcm[1152 * 2] = {0};
    uint8_t output[8192];
    const size_t bytes = mpeg_layer3_encoder_encode(
        encoder, pcm, (size_t)samples_per_frame, output, sizeof(output));
    mpeg_layer3_encoder_destroy(encoder);
    if (bytes < 6) return 0;

    if ((output[1] & 1u) != 0) {
        fputs("CRC-protected frame has protection bit set to 1\n", stderr);
        return 0;
    }

    const size_t side_info_size = mpeg1
        ? (channels == 1 ? 17u : 32u)
        : (channels == 1 ? 9u : 17u);
    if (bytes < 6 + side_info_size) return 0;

    uint16_t expected_crc = test_crc16(output + 2, 2, 0xFFFFu);
    expected_crc = test_crc16(
        output + 6, side_info_size, expected_crc);
    const uint16_t actual_crc =
        (uint16_t)(((uint16_t)output[4] << 8) | output[5]);
    if (actual_crc != expected_crc) {
        fprintf(stderr, "CRC mismatch for %d-channel frame: %04x != %04x\n",
                channels, actual_crc, expected_crc);
        return 0;
    }

    mpeg_layer3_decoder *decoder = mpeg_layer3_decoder_create();
    if (!decoder) return 0;
    float decoded[2304];
    size_t consumed = 0;
    int decoded_channels = 0;
    int decoded_rate = 0;
    const int decoded_frames = mpeg_layer3_decoder_decode(
        decoder, output, bytes, &consumed, decoded,
        &decoded_channels, &decoded_rate);
    mpeg_layer3_decoder_destroy(decoder);
    if (decoded_frames != samples_per_frame || decoded_channels != channels ||
        decoded_rate != sample_rate || consumed != bytes) {
        fputs("Valid CRC-protected frame did not decode correctly\n", stderr);
        return 0;
    }

    uint8_t corrupted[8192];
    memcpy(corrupted, output, bytes);
    corrupted[6] ^= 0x80u;
    decoder = mpeg_layer3_decoder_create();
    if (!decoder) return 0;
    consumed = 0;
    decoded_channels = 0;
    decoded_rate = 0;
    const int corrupt_result = mpeg_layer3_decoder_decode(
        decoder, corrupted, bytes, &consumed, decoded,
        &decoded_channels, &decoded_rate);
    mpeg_layer3_decoder_destroy(decoder);
    if (corrupt_result != MPEG_LAYER3_ERR_CORRUPT) {
        fputs("Corrupted CRC-protected frame was not rejected\n", stderr);
        return 0;
    }
    return 1;
}

int main(void) {
    static const int sample_rates[] = {
        44100, 48000, 32000, 22050, 24000, 16000, 11025, 12000, 8000
    };
    for (size_t rate = 0;
         rate < sizeof(sample_rates) / sizeof(sample_rates[0]); ++rate) {
        if (!test_crc_frame(sample_rates[rate], 1) ||
            !test_crc_frame(sample_rates[rate], 2)) {
            fprintf(stderr, "MP3 frame CRC regression at %d Hz.\n",
                    sample_rates[rate]);
            return 1;
        }
    }
    puts("MP3 frame CRC passed for all supported sample rates and channel counts.");
    return 0;
}
