#include "../../../src/mp3/decoder/mpeg_layer3_stereo_reconstruction.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static int nearly_equal(float actual, float expected) {
    return fabsf(actual - expected) < 1e-5f;
}

static int test_mpeg1_long_intensity_and_ms(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int right_scalefac[57] = {0};
    float left[576] = {0};
    float right[576] = {0};

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 2;
    header.n_channels = 2;
    header.sample_rate = 44100;
    header.ms_stereo = 1;
    header.intensity_stereo = 1;

    left[0] = 1.0f;
    right[0] = 1.0f;
    left[4] = 2.0f;
    right_scalefac[1] = 3;

    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac, NULL, left, right);

    return nearly_equal(left[0], 1.41421356f) &&
           nearly_equal(right[0], 0.0f) &&
           nearly_equal(left[4], 1.0f) &&
           nearly_equal(right[4], 1.0f);
}

static int test_mpeg1_long_no_intensity_position(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int right_scalefac[57] = {0};
    float left[576] = {0};
    float right[576] = {0};

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 2;
    header.n_channels = 2;
    header.sample_rate = 44100;
    header.ms_stereo = 1;
    header.intensity_stereo = 1;

    left[0] = 1.0f;
    left[4] = 2.0f;
    right_scalefac[1] = 7;

    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac, NULL, left, right);

    if (!nearly_equal(left[4], 1.41421356f) ||
        !nearly_equal(right[4], 1.41421356f)) {
        return 0;
    }
    return 1;
}

static int test_mpeg1_ms_flag_does_not_enable_intensity(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int right_scalefac[57] = {0};
    float left[576] = {0};
    float right[576] = {0};

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 2;
    header.n_channels = 2;
    header.sample_rate = 44100;
    header.ms_stereo = 1;
    left[4] = 2.0f;

    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac, NULL, left, right);

    return nearly_equal(left[4], 1.41421356f) &&
           nearly_equal(right[4], 1.41421356f);
}

static int test_mpeg1_long_intensity_only_positions(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int right_scalefac[57] = {0};
    float left[576] = {0};
    float right[576] = {0};

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 2;
    header.n_channels = 2;
    header.sample_rate = 44100;
    header.intensity_stereo = 1;

    left[0] = 1.0f;
    right[0] = 1.0f;
    left[4] = 2.0f;
    right_scalefac[1] = 0;
    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac, NULL, left, right);
    if (!nearly_equal(left[4], 2.0f) || !nearly_equal(right[4], 0.0f))
        return 0;

    memset(left, 0, sizeof(left));
    memset(right, 0, sizeof(right));
    left[0] = 1.0f;
    right[0] = 1.0f;
    left[4] = 2.0f;
    right_scalefac[1] = 6;
    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac, NULL, left, right);
    return nearly_equal(left[4], 0.0f) &&
           nearly_equal(right[4], 2.0f);
}

static int test_mpeg1_short_intensity_per_window(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int right_scalefac[57] = {0};
    float left[576] = {0};
    float right[576] = {0};

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 2;
    header.n_channels = 2;
    header.sample_rate = 44100;
    header.ms_stereo = 1;
    header.intensity_stereo = 1;
    for (int channel = 0; channel < 2; ++channel) {
        side_info.gr[0][channel].window_switching = 1;
        side_info.gr[0][channel].block_type = 2;
    }

    for (int window = 0; window < 3; ++window) {
        int low_index = window * 6;
        int high_index = window * 6 + 4;
        left[low_index] = 1.0f;
        right[low_index] = 1.0f;
        left[high_index] = 2.0f;
        right_scalefac[21 + 3 + window] = 3;
    }

    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac, NULL, left, right);

    for (int window = 0; window < 3; ++window) {
        int low_index = window * 6;
        int high_index = window * 6 + 4;
        if (!nearly_equal(left[low_index], 1.41421356f) ||
            !nearly_equal(right[low_index], 0.0f) ||
            !nearly_equal(left[high_index], 1.0f) ||
            !nearly_equal(right[high_index], 1.0f))
            return 0;
    }
    return 1;
}

static int test_mpeg1_short_highest_band_ms(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int right_scalefac[57] = {0};
    float left[576] = {0};
    float right[576] = {0};

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 2;
    header.mpeg_version = MPEG_VERSION_1;
    header.n_channels = 2;
    header.sample_rate = 48000;
    header.ms_stereo = 1;
    header.intensity_stereo = 1;
    for (int channel = 0; channel < 2; ++channel) {
        side_info.gr[0][channel].window_switching = 1;
        side_info.gr[0][channel].block_type = 2;
    }
    left[378] = 2.0f;
    right[378] = 1.0f;

    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac, NULL, left, right);
    return nearly_equal(left[378], 2.12132034f) &&
           nearly_equal(right[378], 0.70710678f);
}

static int test_mpeg1_mixed_intensity_sections(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int right_scalefac[57] = {0};
    float left[576] = {0};
    float right[576] = {0};

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 2;
    header.n_channels = 2;
    header.sample_rate = 44100;
    header.intensity_stereo = 1;
    for (int channel = 0; channel < 2; ++channel) {
        side_info.gr[0][channel].window_switching = 1;
        side_info.gr[0][channel].block_type = 2;
        side_info.gr[0][channel].mixed_block = 1;
    }

    right[0] = 1.0f;
    left[4] = 2.0f;
    left[36] = 2.0f;
    right_scalefac[1] = 3;
    right_scalefac[30] = 3;

    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac, NULL, left, right);

    return nearly_equal(left[4], 1.0f) &&
           nearly_equal(right[4], 1.0f) &&
           nearly_equal(left[36], 1.0f) &&
           nearly_equal(right[36], 1.0f);
}

static int test_lsf_long_intensity_and_ms_fallback(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int right_scalefac[57] = {0};
    int intensity_pos_invalid[57] = {0};
    float left[576] = {0};
    float right[576] = {0};

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 1;
    header.mpeg_version = MPEG_VERSION_2;
    header.n_channels = 2;
    header.sample_rate = 22050;
    header.intensity_stereo = 1;

    right[0] = 1.0f;
    left[6] = 2.0f;
    right_scalefac[1] = 1;
    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac,
        intensity_pos_invalid, left, right);
    if (!nearly_equal(left[6], 1.68179283f) ||
        !nearly_equal(right[6], 2.0f))
        return 0;

    memset(left, 0, sizeof(left));
    memset(right, 0, sizeof(right));
    right[0] = 1.0f;
    left[6] = 2.0f;
    header.mpeg_version = MPEG_VERSION_25;
    header.sample_rate = 11025;
    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac,
        intensity_pos_invalid, left, right);
    if (!nearly_equal(left[6], 1.68179283f) ||
        !nearly_equal(right[6], 2.0f))
        return 0;

    memset(left, 0, sizeof(left));
    memset(right, 0, sizeof(right));
    right[0] = 1.0f;
    left[6] = 2.0f;
    right_scalefac[1] = 2;
    side_info.gr[0][1].scalefac_compress = 1;
    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac,
        intensity_pos_invalid, left, right);
    if (!nearly_equal(left[6], 2.0f) ||
        !nearly_equal(right[6], 1.41421356f))
        return 0;

    memset(left, 0, sizeof(left));
    memset(right, 0, sizeof(right));
    right[0] = 1.0f;
    left[6] = 2.0f;
    right_scalefac[1] = 1;
    side_info.gr[0][1].scalefac_compress = 0;
    header.ms_stereo = 1;
    intensity_pos_invalid[1] = 1;
    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac,
        intensity_pos_invalid, left, right);
    return nearly_equal(left[6], 1.41421356f) &&
           nearly_equal(right[6], 1.41421356f);
}

static int test_lsf_short_and_mixed_intensity(void) {
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;
    int right_scalefac[57] = {0};
    int intensity_pos_invalid[57] = {0};
    float left[576] = {0};
    float right[576] = {0};

    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.n_granules = 1;
    header.mpeg_version = MPEG_VERSION_2;
    header.n_channels = 2;
    header.sample_rate = 22050;
    header.intensity_stereo = 1;
    side_info.gr[0][0].block_type = 2;
    side_info.gr[0][1].block_type = 2;

    right[0] = 1.0f;
    left[36] = 2.0f;
    right_scalefac[30] = 2;
    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac,
        intensity_pos_invalid, left, right);
    if (!nearly_equal(left[36], 2.0f) ||
        !nearly_equal(right[36], 1.68179283f))
        return 0;

    memset(left, 0, sizeof(left));
    memset(right, 0, sizeof(right));
    side_info.gr[0][0].mixed_block = 1;
    side_info.gr[0][1].mixed_block = 1;
    right[0] = 1.0f;
    left[12] = 2.0f;
    left[36] = 2.0f;
    right_scalefac[2] = 1;
    right_scalefac[30] = 2;
    mpeg_layer3_stereo_reconstruct(
        &side_info, 0, &header, right_scalefac,
        intensity_pos_invalid, left, right);
    return nearly_equal(left[12], 1.68179283f) &&
           nearly_equal(right[12], 2.0f) &&
           nearly_equal(left[36], 2.0f) &&
           nearly_equal(right[36], 1.68179283f);
}

int main(void) {
    if (!test_mpeg1_long_intensity_and_ms()) {
        fputs("MP3 combined MS/IS regression failed.\n", stderr);
        return 1;
    }
    if (!test_mpeg1_long_no_intensity_position()) {
        fputs("MP3 no-intensity position regression failed.\n", stderr);
        return 1;
    }
    if (!test_mpeg1_ms_flag_does_not_enable_intensity()) {
        fputs("MP3 MS-only mode regression failed.\n", stderr);
        return 1;
    }
    if (!test_mpeg1_long_intensity_only_positions()) {
        fputs("MP3 intensity-only positions regression failed.\n", stderr);
        return 1;
    }
    if (!test_mpeg1_short_intensity_per_window()) {
        fputs("MP3 short-block intensity regression failed.\n", stderr);
        return 1;
    }
    if (!test_mpeg1_short_highest_band_ms()) {
        fputs("MP3 MPEG-1 highest short-band MS regression failed.\n", stderr);
        return 1;
    }
    if (!test_mpeg1_mixed_intensity_sections()) {
        fputs("MP3 mixed-block intensity regression failed.\n", stderr);
        return 1;
    }
    if (!test_lsf_long_intensity_and_ms_fallback()) {
        fputs("MP3 LSF long-block intensity regression failed.\n", stderr);
        return 1;
    }
    if (!test_lsf_short_and_mixed_intensity()) {
        fputs("MP3 LSF short/mixed intensity regression failed.\n", stderr);
        return 1;
    }
    puts("MP3 stereo reconstruction passed.");
    return 0;
}
