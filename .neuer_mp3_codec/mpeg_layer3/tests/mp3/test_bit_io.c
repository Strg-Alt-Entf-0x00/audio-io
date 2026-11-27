/*
 * test_bit_io.c
 * Unit tests for mpeg_layer3_bit_reader and mpeg_layer3_bit_writer.
 * Milestone: common/ foundation (Section 9, Step 1 of spec).
 */

#include <stdio.h>
#include <string.h>
#include <assert.h>
#include "../../src/mp3/common/mpeg_layer3_bit_writer.h"
#include "../../src/mp3/common/mpeg_layer3_bit_reader.h"

static int tests_run = 0, tests_failed = 0;

#define ASSERT(cond, msg) do { \
    ++tests_run; \
    if (!(cond)) { printf("FAIL: %s (line %d)\n", msg, __LINE__); ++tests_failed; } \
    else           printf("ok:   %s\n", msg); \
} while(0)

static void test_write_read_roundtrip(void) {
    uint8_t buf[16];
    mpeg_layer3_bit_writer w;
    mpeg_layer3_bit_writer_init(&w, buf, sizeof(buf));

    mpeg_layer3_bit_writer_write(&w, 0b1010,   4);
    mpeg_layer3_bit_writer_write(&w, 0b110,    3);
    mpeg_layer3_bit_writer_write(&w, 0b1,      1);
    mpeg_layer3_bit_writer_write(&w, 0xABCD, 16);

    ASSERT(!w.overflow, "write: no overflow");
    ASSERT(mpeg_layer3_bit_writer_pos(&w) == 24, "write: position = 24 bits");

    mpeg_layer3_bit_reader r;
    mpeg_layer3_bit_reader_init(&r, buf, sizeof(buf));

    ASSERT(mpeg_layer3_bit_reader_read(&r, 4) == 0b1010,  "read: 4-bit value 0b1010");
    ASSERT(mpeg_layer3_bit_reader_read(&r, 3) == 0b110,   "read: 3-bit value 0b110");
    ASSERT(mpeg_layer3_bit_reader_read(&r, 1) == 1,        "read: 1-bit value 1");
    ASSERT(mpeg_layer3_bit_reader_read(&r, 16) == 0xABCD, "read: 16-bit value 0xABCD");
}

static void test_seek(void) {
    uint8_t buf[4] = { 0b10110100, 0b00110011, 0, 0 };
    mpeg_layer3_bit_reader r;
    mpeg_layer3_bit_reader_init(&r, buf, sizeof(buf));

    mpeg_layer3_bit_reader_read(&r, 4);  /* consume 4 bits */
    mpeg_layer3_bit_reader_seek(&r, 0);  /* reset to start */
    ASSERT(mpeg_layer3_bit_reader_read(&r, 8) == 0b10110100, "seek: reset and re-read byte 0");
}

static void test_skip(void) {
    uint8_t buf[2] = { 0xFF, 0b10101010 };
    mpeg_layer3_bit_reader r;
    mpeg_layer3_bit_reader_init(&r, buf, sizeof(buf));

    mpeg_layer3_bit_reader_skip(&r, 8);  /* skip first byte */
    ASSERT(mpeg_layer3_bit_reader_read(&r, 8) == 0b10101010, "skip: read second byte after skipping first");
}

static void test_bits_left(void) {
    uint8_t buf[3];
    mpeg_layer3_bit_reader r;
    mpeg_layer3_bit_reader_init(&r, buf, 3);
    ASSERT(mpeg_layer3_bit_reader_bits_left(&r) == 24, "bits_left: 3 bytes = 24 bits");
    mpeg_layer3_bit_reader_read(&r, 7);
    ASSERT(mpeg_layer3_bit_reader_bits_left(&r) == 17, "bits_left: after 7 bits read = 17");
}

static void test_overflow_guard(void) {
    uint8_t buf[1];
    mpeg_layer3_bit_writer w;
    mpeg_layer3_bit_writer_init(&w, buf, 1);
    mpeg_layer3_bit_writer_write(&w, 0xAB, 8);
    mpeg_layer3_bit_writer_write(&w, 0x01, 1);  /* one bit too many */
    ASSERT(w.overflow, "overflow: detected when writing past buffer end");
}

int main(void) {
    printf("=== test_bit_io ===\n");
    test_write_read_roundtrip();
    test_seek();
    test_skip();
    test_bits_left();
    test_overflow_guard();

    printf("\n%d/%d tests passed.\n", tests_run - tests_failed, tests_run);
    return tests_failed > 0 ? 1 : 0;
}
