/* Focused Huffman pair vectors for the currently generated pair tables. */
#include <stdio.h>
#include <string.h>
#include "../../src/mp3/common/mpeg_layer3_bit_reader.h"
#include "../../src/mp3/common/mpeg_layer3_bit_writer.h"
#include "../../src/mp3/common/mpeg_layer3_tables.h"
#include "../../src/mp3/decoder/mpeg_layer3_huffman_decoder.h"
#include "../../src/mp3/encoder/mpeg_layer3_huffman_encoder.h"

static int failures = 0;

static void expect_pair(const unsigned char *data, size_t length,
                        int table_index, int expected_x, int expected_y) {
    mpeg_layer3_bit_reader reader;
    const mpeg_layer3_huffman_table *table =
        mpeg_layer3_tables_get_huffman(table_index);
    int x = -1;
    int y = -1;
    mpeg_layer3_bit_reader_init(&reader, data, length);
    mpeg_layer3_huffman_decode_pair(&reader, table, &x, &y, length * 8u);
    if (x != expected_x || y != expected_y) {
        printf("FAIL: table %d decoded (%d,%d), expected (%d,%d)\n",
               table_index, x, y, expected_x, expected_y);
        ++failures;
    }
}

static void expect_quad(const unsigned char *data, size_t length,
                        int table_index, int expected_v, int expected_w,
                        int expected_x, int expected_y) {
    mpeg_layer3_bit_reader reader;
    const mpeg_layer3_huffman_table *table =
        mpeg_layer3_tables_get_count1(table_index - 32);
    int v = -1, w = -1, x = -1, y = -1;
    mpeg_layer3_bit_reader_init(&reader, data, length);
    mpeg_layer3_huffman_decode_quad(&reader, table, &v, &w, &x, &y,
                                    length * 8u);
    if (v != expected_v || w != expected_w || x != expected_x || y != expected_y) {
         printf("FAIL: count1 table %d decoded (%d,%d,%d,%d), expected (%d,%d,%d,%d)\n",
             table_index, v, w, x, y, expected_v, expected_w, expected_x, expected_y);
        ++failures;
    }
}

static void expect_symbol_roundtrip_table(int table_index) {
    const mpeg_layer3_huffman_table *table = mpeg_layer3_tables_get_huffman(table_index);
    if (!table || !table->codes || !table->lengths || table->count <= 0) {
        printf("FAIL: invalid table %d\n", table_index);
        ++failures;
        return;
    }

    int width = 1;
    while (width * width < table->count) ++width;
    if (width * width != table->count) {
        printf("FAIL: invalid square table %d\n", table_index);
        ++failures;
        return;
    }

    for (int symbol = 0; symbol < table->count; ++symbol) {
        uint8_t buf[8] = { 0 };
        mpeg_layer3_bit_writer writer;
        mpeg_layer3_bit_writer_init(&writer, buf, sizeof(buf));
        mpeg_layer3_bit_writer_write(&writer, table->codes[symbol],
                                     table->lengths[symbol]);

        mpeg_layer3_bit_reader reader;
        mpeg_layer3_bit_reader_init(&reader, buf, sizeof(buf));
        int x = -1;
        int y = -1;
        mpeg_layer3_huffman_decode_pair(&reader, table, &x, &y, sizeof(buf) * 8u);
        if (x != symbol / width || y != symbol % width) {
            printf("FAIL: table %d symbol %d decoded (%d,%d), expected (%d,%d)\n",
                   table_index, symbol, x, y,
                   symbol / width, symbol % width);
            ++failures;
            return;
        }
    }
}

static void expect_odd_last_value_stays_in_big_values(void) {
    int ix[576] = {0};
    int big_values = 0;
    int tables[3] = {0, 0, 0};
    int region0 = 0;
    int region1 = 0;
    int count1 = 0;

    ix[2] = 2;
    mpeg_layer3_huffman_count_bits(
        ix, 576, &big_values, tables, &region0, &region1, &count1);
    if (big_values < 2) {
        printf("FAIL: odd final coefficient was assigned to count1\n");
        ++failures;
    }
}

static void expect_escape_pair_sign_order(void) {
    int ix[576] = {0};
    int tables[3] = {31, 31, 31};
    uint8_t data[32] = {0};
    mpeg_layer3_bit_writer writer;
    mpeg_layer3_bit_reader reader;
    int x = 0;
    int y = 0;

    ix[0] = 20;
    ix[1] = -25;
    mpeg_layer3_bit_writer_init(&writer, data, sizeof(data));
    mpeg_layer3_huffman_encode_granule(
        &writer, ix, 1, tables, 0, 0, 0);
    mpeg_layer3_bit_reader_init(&reader, data, sizeof(data));
    mpeg_layer3_huffman_decode_pair(
        &reader, mpeg_layer3_tables_get_huffman(31), &x, &y,
        mpeg_layer3_bit_writer_pos(&writer));
    if (x != ix[0] || y != ix[1]) {
        printf("FAIL: escape pair decoded (%d,%d), expected (%d,%d)\n",
               x, y, ix[0], ix[1]);
        ++failures;
    }
}

static void expect_full_granule_roundtrip(void) {
    int source[576] = {0};
    int decoded[576] = {0};
    int tables[3] = {13, 13, 13};
    uint8_t data[2048] = {0};
    mpeg_layer3_bit_writer writer;
    mpeg_layer3_bit_reader reader;
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;

    for (int i = 0; i < 576; ++i)
        source[i] = (i % 9) - 4;
    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.gr[0][0].big_values = 288;
    side_info.gr[0][0].table_select[0] = 13;
    side_info.gr[0][0].table_select[1] = 13;
    side_info.gr[0][0].table_select[2] = 13;
    side_info.gr[0][0].region0_count = 10;
    side_info.gr[0][0].region1_count = 13;
    side_info.gr[0][0].window_switching = 0;
    side_info.gr[0][0].count1table_select = 0;
    header.sample_rate = 16000;

    mpeg_layer3_bit_writer_init(&writer, data, sizeof(data));
    mpeg_layer3_huffman_encode_granule(
        &writer, source, 288, tables, 10, 13, 0);
    mpeg_layer3_bit_reader_init(&reader, data, sizeof(data));
    mpeg_layer3_huffman_decode(
        &reader, &side_info, &header, 0, 0, decoded,
        mpeg_layer3_bit_writer_pos(&writer));
    for (int i = 0; i < 576; ++i) {
        if (decoded[i] != source[i]) {
            printf("FAIL: granule coefficient %d decoded %d, expected %d\n",
                   i, decoded[i], source[i]);
            ++failures;
            return;
        }
    }
}

static void expect_full_escape_granule_roundtrip(void) {
    int source[576] = {0};
    int decoded[576] = {0};
    int tables[3] = {31, 31, 31};
    uint8_t data[4096] = {0};
    mpeg_layer3_bit_writer writer;
    mpeg_layer3_bit_reader reader;
    mpeg_layer3_parsed_side_info side_info;
    mpeg_layer3_parsed_header header;

    for (int i = 0; i < 576; ++i)
        source[i] = (i & 1) ? -(16 + (i % 85)) : 16 + (i % 85);
    memset(&side_info, 0, sizeof(side_info));
    memset(&header, 0, sizeof(header));
    side_info.gr[0][0].big_values = 288;
    side_info.gr[0][0].table_select[0] = 31;
    side_info.gr[0][0].table_select[1] = 31;
    side_info.gr[0][0].table_select[2] = 31;
    side_info.gr[0][0].window_switching = 0;
    side_info.gr[0][0].region0_count = 10;
    side_info.gr[0][0].region1_count = 13;
    header.sample_rate = 16000;

    mpeg_layer3_bit_writer_init(&writer, data, sizeof(data));
    mpeg_layer3_huffman_encode_granule(
        &writer, source, 288, tables, 10, 13, 0);
    mpeg_layer3_bit_reader_init(&reader, data, sizeof(data));
    mpeg_layer3_huffman_decode(
        &reader, &side_info, &header, 0, 0, decoded,
        mpeg_layer3_bit_writer_pos(&writer));
    for (int i = 0; i < 576; ++i) {
        if (decoded[i] != source[i]) {
            printf("FAIL: escape granule coefficient %d decoded %d, expected %d\n",
                   i, decoded[i], source[i]);
            ++failures;
            return;
        }
    }
}

int main(void) {
    const unsigned char table1_zero[] = { 0x80 }; /* 1 */
    const unsigned char table1_y[] = { 0x40 };    /* 010 + sign 0 */
    const unsigned char table1_x[] = { 0x20 };     /* 001 + sign 0 */
    const unsigned char table2_corner[] = { 0x00 }; /* 000000 + signs 00 */

    expect_pair(table1_zero, sizeof(table1_zero), 1, 0, 0);
    expect_pair(table1_y, sizeof(table1_y), 1, 0, 1);
    expect_pair(table1_x, sizeof(table1_x), 1, 1, 0);
    expect_pair(table2_corner, sizeof(table2_corner), 2, 2, 2);

    expect_symbol_roundtrip_table(1);
    expect_symbol_roundtrip_table(2);
    expect_odd_last_value_stays_in_big_values();
    expect_escape_pair_sign_order();
    expect_full_granule_roundtrip();
    expect_full_escape_granule_roundtrip();

    {
        const unsigned char count1_zero[] = { 0xF0 }; /* 1111 */
        const unsigned char count1_one[] = { 0x00 }; /* 0000 + signs */
        expect_quad(count1_zero, sizeof(count1_zero), 33, 0, 0, 0, 0);
        expect_quad(count1_one, sizeof(count1_one), 33, 1, 1, 1, 1);
    }

    if (failures != 0) return 1;
    printf("Huffman pair vectors passed.\n");
    return 0;
}
