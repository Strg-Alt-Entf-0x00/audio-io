/*
 * test_frame_header.c
 * Unit tests for frame header parsing and building.
 */

#include <stdio.h>
#include <string.h>
#include <assert.h>
#include "../../src/mp3/common/mpeg_layer3_frame_header_format.h"
#include "../../src/mp3/decoder/mpeg_layer3_frame_header_parser.h"

static int tests_run = 0, tests_failed = 0;

#define ASSERT(cond, msg) do { \
    ++tests_run; \
    if (!(cond)) { printf("FAIL: %s (line %d)\n", msg, __LINE__); ++tests_failed; } \
    else           printf("ok:   %s\n", msg); \
} while(0)

static void test_samplerate_table(void) {
    ASSERT(mpeg_layer3_samplerate_table[MPEG_VERSION_1][0] == 44100, "SR: MPEG-1 idx0 = 44100");
    ASSERT(mpeg_layer3_samplerate_table[MPEG_VERSION_1][1] == 48000, "SR: MPEG-1 idx1 = 48000");
    ASSERT(mpeg_layer3_samplerate_table[MPEG_VERSION_1][2] == 32000, "SR: MPEG-1 idx2 = 32000");
    ASSERT(mpeg_layer3_samplerate_table[MPEG_VERSION_2][0] == 22050, "SR: MPEG-2 idx0 = 22050");
    ASSERT(mpeg_layer3_samplerate_table[MPEG_VERSION_25][2] == 8000, "SR: MPEG-2.5 idx2 = 8000");
}

static void test_bitrate_table(void) {
    ASSERT(mpeg_layer3_bitrate_table[0][1]  ==  32, "BR: MPEG-1 idx1 = 32 kbps");
    ASSERT(mpeg_layer3_bitrate_table[0][9]  == 128, "BR: MPEG-1 idx9 = 128 kbps");
    ASSERT(mpeg_layer3_bitrate_table[0][14] == 320, "BR: MPEG-1 idx14 = 320 kbps");
    ASSERT(mpeg_layer3_bitrate_table[1][9]  ==  80, "BR: MPEG-2 idx9 = 80 kbps");
}

static void test_header_build_and_parse(void) {
    /* Build a valid MPEG-1, 128 kbps, 44100 Hz, stereo frame header */
    uint32_t h = mpeg_layer3_frame_header_build(
        MPEG_VERSION_1, 9 /*128kbps*/, 0 /*44100*/, 0 /*no padding*/,
        MPEG_LAYER3_HDR_CH_STEREO, 0, 0 /*no CRC*/);

    uint8_t buf[4];
    buf[0] = (uint8_t)((h >> 24) & 0xFF);
    buf[1] = (uint8_t)((h >> 16) & 0xFF);
    buf[2] = (uint8_t)((h >>  8) & 0xFF);
    buf[3] = (uint8_t)( h        & 0xFF);

    /* Verify sync word */
    ASSERT((buf[0] == 0xFF) && ((buf[1] & 0xE0) == 0xE0), "HDR: sync word present");

    mpeg_layer3_parsed_header p;
    int rc = mpeg_layer3_frame_header_parse(buf, 4, &p);
    ASSERT(rc == MPEG_LAYER3_OK,            "HDR parse: OK");
    ASSERT(p.mpeg_version == MPEG_VERSION_1,"HDR parse: MPEG-1");
    ASSERT(p.sample_rate  == 44100,         "HDR parse: 44100 Hz");
    ASSERT(p.bitrate_kbps == 128,           "HDR parse: 128 kbps");
    ASSERT(p.n_channels   == 2,             "HDR parse: 2 channels");
    ASSERT(p.crc_protected == 0,            "HDR parse: no CRC");
    ASSERT(p.frame_size > 400,              "HDR parse: frame_size > 400 bytes");

    uint32_t ms_header = mpeg_layer3_frame_header_build(
        MPEG_VERSION_2, 9 /*80kbps*/, 2 /*16000*/, 0,
        MPEG_LAYER3_HDR_CH_JOINT_STEREO, 2 /*MS stereo*/, 0);
    uint8_t ms_buf[4] = {
        (uint8_t)((ms_header >> 24) & 0xFF),
        (uint8_t)((ms_header >> 16) & 0xFF),
        (uint8_t)((ms_header >> 8) & 0xFF),
        (uint8_t)(ms_header & 0xFF)
    };
    mpeg_layer3_parsed_header ms_parsed;
    ASSERT(mpeg_layer3_frame_header_parse(ms_buf, 4, &ms_parsed) == MPEG_LAYER3_OK,
           "HDR MS parse: OK");
    ASSERT(ms_parsed.ms_stereo == 1 && ms_parsed.intensity_stereo == 0,
           "HDR MS parse: MS enabled only");
}

static void test_sync_find(void) {
    /* Garbage bytes before a valid MPEG-1 Layer III sync */
    uint8_t stream[] = { 0x00, 0x11, 0x22, 0xFF, 0xFB, 0x90, 0x00 };
    size_t offset = 0;
    int rc = mpeg_layer3_frame_header_find_sync(stream, sizeof(stream), &offset);
    ASSERT(rc == MPEG_LAYER3_OK,  "sync: found");
    ASSERT(offset == 3,           "sync: offset = 3 (after 3 garbage bytes)");
}

static void test_corrupt_rejection(void) {
    /* version_id = 01 (reserved) — should be rejected */
    uint8_t bad[] = { 0xFF, 0xEA, 0x90, 0x00 };  /* version bits = 01 */
    mpeg_layer3_parsed_header p;
    ASSERT(mpeg_layer3_frame_header_parse(bad, 4, &p) != MPEG_LAYER3_OK,
           "HDR: reserved version rejected");
}

int main(void) {
    printf("=== test_frame_header ===\n");
    test_samplerate_table();
    test_bitrate_table();
    test_header_build_and_parse();
    test_sync_find();
    test_corrupt_rejection();

    printf("\n%d/%d tests passed.\n", tests_run - tests_failed, tests_run);
    return tests_failed > 0 ? 1 : 0;
}
