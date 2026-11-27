#include <stdio.h>
#include <string.h>
#include "../../src/mp3/common/mpeg_layer3_bit_writer.h"
#include "../../src/mp3/common/mpeg_layer3_bit_reader.h"
#include "../../src/mp3/decoder/mpeg_layer3_side_info_parser.h"

static int failures;

static void check(int condition, const char *message) {
    if (!condition) {
        printf("FAIL: %s\n", message);
        ++failures;
    }
}

static void write_common(mpeg_layer3_bit_writer *writer, int mpeg2) {
    mpeg_layer3_bit_writer_write(writer, mpeg2 ? 0x5A : 0x12, mpeg2 ? 8 : 9);
    mpeg_layer3_bit_writer_write(writer, 0, mpeg2 ? 1 : 5);
    if (!mpeg2) {
        for (int i = 0; i < 4; ++i)
            mpeg_layer3_bit_writer_write(writer, i & 1, 1);
    }
    mpeg_layer3_bit_writer_write(writer, 0x345, 12);
    mpeg_layer3_bit_writer_write(writer, 37, 9);
    mpeg_layer3_bit_writer_write(writer, 201, 8);
    mpeg_layer3_bit_writer_write(writer, mpeg2 ? 401 : 7, mpeg2 ? 9 : 4);
    mpeg_layer3_bit_writer_write(writer, 0, 1);
    mpeg_layer3_bit_writer_write(writer, 3, 5);
    mpeg_layer3_bit_writer_write(writer, 4, 5);
    mpeg_layer3_bit_writer_write(writer, 5, 5);
    mpeg_layer3_bit_writer_write(writer, 6, 4);
    mpeg_layer3_bit_writer_write(writer, 2, 3);
    mpeg_layer3_bit_writer_write(writer, 1, 1);
    mpeg_layer3_bit_writer_write(writer, 0, 1);
    mpeg_layer3_bit_writer_write(writer, 1, 1);
}

static void test_mpeg1(void) {
    uint8_t data[32] = {0};
    mpeg_layer3_bit_writer writer;
    mpeg_layer3_bit_reader reader;
    mpeg_layer3_parsed_header header = {0};
    mpeg_layer3_parsed_side_info side = {0};
    mpeg_layer3_bit_writer_init(&writer, data, sizeof(data));
    write_common(&writer, 0);
    mpeg_layer3_bit_reader_init(&reader, data, sizeof(data));
    header.mpeg_version = MPEG_VERSION_1;
    header.n_channels = 1;
    mpeg_layer3_side_info_parse(&reader, &header, &side);
    check(side.main_data_begin == 0x12, "MPEG-1 main_data_begin");
    check(side.scfsi[0][1] == 1 && side.scfsi[0][3] == 1, "MPEG-1 scfsi");
    check(side.gr[0][0].part2_3_length == 0x345, "MPEG-1 part2_3_length");
    check(side.gr[0][0].global_gain == 201, "MPEG-1 global_gain");
    check(side.gr[0][0].preflag == 1 && side.gr[0][0].count1table_select == 1,
          "MPEG-1 trailing flags");
}

static void test_mpeg2(void) {
    uint8_t data[24] = {0};
    mpeg_layer3_bit_writer writer;
    mpeg_layer3_bit_reader reader;
    mpeg_layer3_parsed_header header = {0};
    mpeg_layer3_parsed_side_info side = {0};
    mpeg_layer3_bit_writer_init(&writer, data, sizeof(data));
    write_common(&writer, 1);
    mpeg_layer3_bit_reader_init(&reader, data, sizeof(data));
    header.mpeg_version = MPEG_VERSION_2;
    header.n_channels = 1;
    mpeg_layer3_side_info_parse(&reader, &header, &side);
    check(side.main_data_begin == 0x5A, "MPEG-2 main_data_begin");
    check(side.gr[0][0].scalefac_compress == 401, "MPEG-2 scalefac_compress");
    check(side.gr[0][0].part2_3_length == 0x345, "MPEG-2 part2_3_length");
    check(side.gr[0][0].preflag == 1 && side.gr[0][0].scalefac_scale == 0 &&
          side.gr[0][0].count1table_select == 1, "MPEG-2 trailing flags");
}

int main(void) {
    test_mpeg1();
    test_mpeg2();
    if (failures) return 1;
    puts("side-info vectors passed");
    return 0;
}
