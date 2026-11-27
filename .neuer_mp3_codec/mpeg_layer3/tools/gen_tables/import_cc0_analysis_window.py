#!/usr/bin/env python3
"""Import the CC0 analysis window as a generated project coefficient table."""

import argparse
import re
from pathlib import Path


def values_from_source(path):
    text = path.read_text(encoding="utf-8")
    match = re.search(r"mp3enc_enwindow\[512\] = \{(.*?)\};", text, re.S)
    if not match:
        raise ValueError("mp3enc_enwindow not found")
    values = [float(value.rstrip("f")) for value in re.findall(
        r"[-+]?\d+\.\d+e[-+]?\d+f?", match.group(1))]
    if len(values) != 512:
        raise ValueError(f"expected 512 coefficients, got {len(values)}")
    return values


def replace_array(text, name, values):
    body = ",\n".join(
        "    " + ", ".join(f"{value:.10f}f" for value in values[i:i + 8])
        for i in range(0, len(values), 8)
    )
    pattern = rf"static const float {name}\[512\] = \{{.*?\}};"
    replacement = f"static const float {name}[512] = {{\n{body}\n}};"
    updated, count = re.subn(pattern, replacement, text, count=1, flags=re.S)
    if count != 1:
        raise ValueError(f"array {name} not found")
    return updated


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--input", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    values = values_from_source(args.input)
    text = args.output.read_text(encoding="utf-8")
    text = replace_array(text, "mpeg_layer3_analysis_filter_c", values)
    text = replace_array(text, "mpeg_layer3_synthesis_filter_d", list(reversed(values)))
    args.output.write_text(text, encoding="utf-8")


if __name__ == "__main__":
    main()
