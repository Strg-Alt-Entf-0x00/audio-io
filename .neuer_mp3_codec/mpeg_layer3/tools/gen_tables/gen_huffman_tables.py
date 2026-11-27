#!/usr/bin/env python3
"""Generate MPEG Layer III Huffman lookup tables from CC0 Annex-B tree data.

The input contains interoperability data only. The traversal and output layout
are independently implemented for this project.
"""

import argparse
import re
from pathlib import Path

TABLE_MAX = [0, 1, 2, 2, 0, 3, 3, 5, 5, 5, 7, 7, 7, 15, 0, 15,
             15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15]
TABLE_INDEX = [0, 32, 64, 98, 0, 132, 180, 218, 292, 364, 426, 538,
               648, 746, 0, 1126, 1460, 1460, 1460, 1460, 1460, 1460,
               1460, 1460, 1842, 1842, 1842, 1842, 1842, 1842, 1842, 1842]
LINBITS = [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
           1, 2, 3, 4, 6, 8, 10, 13, 4, 5, 6, 7, 8, 9, 11, 13]


def read_array(text, name):
    match = re.search(r"static const [^;]+\b" + re.escape(name) + r"\[\][^=]*=\s*\{(.*?)\};",
                      text, re.S)
    if not match:
        raise ValueError(f"array {name} not found")
    return [int(value) for value in re.findall(r"-?\d+", match.group(1))]


def walk(tree, bits, bit_count):
    cache = bits << (32 - bit_count)
    width = 5
    leaf = tree[cache >> (32 - width)]
    consumed = 0
    if leaf >= 0:
        return leaf, leaf >> 8
    cache = (cache << width) & 0xFFFFFFFF
    consumed = width
    while leaf < 0:
        width = leaf & 7
        if width == 0:
            return None
        index = (cache >> (32 - width)) - (leaf >> 3)
        if index < 0 or index >= len(tree):
            return None
        leaf = tree[index]
        if leaf < 0:
            cache = (cache << width) & 0xFFFFFFFF
            consumed += width
            if consumed > 31:
                return None
    return leaf, consumed + (leaf >> 8)


def build_pair_table(tree, maximum):
    result = [[None] * (maximum + 1) for _ in range(maximum + 1)]
    for bit_count in range(1, 20):
        for bits in range(1 << bit_count):
            decoded = walk(tree, bits, bit_count)
            if decoded is None:
                continue
            leaf, consumed = decoded
            if consumed != bit_count:
                continue
            x = (leaf >> 4) & 15
            y = leaf & 15
            if x <= maximum and y <= maximum and result[x][y] is None:
                result[x][y] = (bits, bit_count)
    if any(item is None for row in result for item in row):
        raise ValueError(f"incomplete Huffman table with maximum {maximum}")
    return result


def build_count1(data, offset):
    tree = data[offset:]
    result = [None] * 16
    for bit_count in range(1, 11):
        for bits in range(1 << bit_count):
            cache = bits << (32 - bit_count)
            leaf = tree[cache >> 28]
            if not (leaf & 8):
                extra = leaf & 3
                shifted = (cache << 4) & 0xFFFFFFFF
                index = (leaf >> 3) + (shifted >> (32 - extra))
                if index >= len(tree):
                    continue
                leaf = tree[index]
            consumed = leaf & 7
            if consumed != bit_count:
                continue
            index = ((leaf >> 7) & 1) * 8 + ((leaf >> 6) & 1) * 4 + ((leaf >> 5) & 1) * 2 + ((leaf >> 4) & 1)
            if result[index] is None:
                result[index] = (bits, consumed)
    if any(item is None for item in result):
        raise ValueError("incomplete count1 table")
    return result


def emit_table(name, table):
    maximum = len(table) - 1
    codes = ", ".join(str(item[0]) for row in table for item in row)
    lengths = ", ".join(str(item[1]) for row in table for item in row)
    return (f"static const uint16_t mpeg_layer3_huff_codes_{name}[{len(table) * len(table)}] = {{ {codes} }};\n"
            f"static const uint8_t mpeg_layer3_huff_lens_{name}[{len(table) * len(table)}] = {{ {lengths} }};\n")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    source = args.input.read_text(encoding="utf-8")
    tree_data = read_array(source, "tabs")
    tab32 = read_array(source, "tab32")
    tab33 = read_array(source, "tab33")

    output = [
        "// Generated from CC0 MPEG Annex-B tree data by gen_huffman_tables.py.",
        "#ifndef MPEG_LAYER3_HUFFMAN_TABLES_GENERATED_H",
        "#define MPEG_LAYER3_HUFFMAN_TABLES_GENERATED_H",
        "#include <stdint.h>",
        "typedef struct { const uint16_t *codes; const uint8_t *lengths; int count; int linbits; } mpeg_layer3_huffman_table;",
        "#define MPEG_LAYER3_HUFFMAN_TABLE_COUNT 34",
    ]
    tables = []
    for index, maximum in enumerate(TABLE_MAX):
        if index in (0, 4, 14):
            tables.append(None)
            continue
        tree = tree_data[TABLE_INDEX[index]:TABLE_INDEX[index] + 1460]
        table = build_pair_table(tree, maximum)
        output.append(emit_table(str(index), table))
        tables.append(table)

    count1_offset = 0
    output.append("static const uint16_t mpeg_layer3_huff_codes_32[16] = { " + ", ".join(str(item[0]) for item in build_count1(tab32, count1_offset)) + " };")
    output.append("static const uint8_t mpeg_layer3_huff_lens_32[16] = { " + ", ".join(str(item[1]) for item in build_count1(tab32, count1_offset)) + " };")
    output.append("static const uint16_t mpeg_layer3_huff_codes_33[16] = { " + ", ".join(str(item[0]) for item in build_count1(tab33, count1_offset)) + " };")
    output.append("static const uint8_t mpeg_layer3_huff_lens_33[16] = { " + ", ".join(str(item[1]) for item in build_count1(tab33, count1_offset)) + " };")
    output.append("static const mpeg_layer3_huffman_table mpeg_layer3_huffman_tables[MPEG_LAYER3_HUFFMAN_TABLE_COUNT] = {")
    for index, maximum in enumerate(TABLE_MAX):
        if index in (0, 4, 14):
            output.append(f"    {{ 0, 0, 0, {LINBITS[index]} }},")
        elif index < 32:
            count = (maximum + 1) * (maximum + 1)
            output.append(f"    {{ mpeg_layer3_huff_codes_{index}, mpeg_layer3_huff_lens_{index}, {count}, {LINBITS[index]} }},")
        else:
            output.append(f"    {{ mpeg_layer3_huff_codes_{index}, mpeg_layer3_huff_lens_{index}, 16, 0 }},")
    output.append("    { mpeg_layer3_huff_codes_32, mpeg_layer3_huff_lens_32, 16, 0 },")
    output.append("    { mpeg_layer3_huff_codes_33, mpeg_layer3_huff_lens_33, 16, 0 },")
    output.extend(["};", "#endif"])
    args.output.write_text("\n".join(output) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
