#!/usr/bin/env python3
"""Summarize an MPEG Layer III encoder forensic CSV trace."""
import argparse
import csv
import math


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("trace")
    args = parser.parse_args()

    with open(args.trace, newline="", encoding="ascii") as stream:
        records = (line for line in stream if not line.startswith("#"))
        rows = list(csv.DictReader(records))

    if not rows:
        raise SystemExit("trace contains no records")

    energies = [float(row["mdct_energy"]) for row in rows]
    active = [row for row in rows if float(row["mdct_energy"]) > 1.0e-12]
    gains = [int(row["global_gain"]) for row in rows]
    bit_lengths = [int(row["part2_3_length"]) for row in rows]
    frame_bytes = [int(row["frame_bytes"]) for row in rows]
    analysis_time = [float(row["analysis_seconds"]) for row in rows]
    quant_time = [float(row["quant_seconds"]) for row in rows]
    pack_time = [float(row["pack_seconds"]) for row in rows]
    max_abs = max(int(row["max_abs"]) for row in rows)
    total_nonzero = sum(int(row["nonzero"]) for row in rows)
    total_values = len(rows) * 576
    print(f"records={len(rows)} frames={len({row['frame'] for row in rows})}")
    print(f"first_active_frame={active[0]['frame'] if active else 'none'}")
    print(f"mdct_energy_min={min(energies):.9g} mdct_energy_max={max(energies):.9g}")
    print(f"global_gain_min={min(gains)} global_gain_max={max(gains)}")
    print(f"part2_3_length_min={min(bit_lengths)} part2_3_length_max={max(bit_lengths)}")
    print(f"frame_bytes_min={min(frame_bytes)} frame_bytes_max={max(frame_bytes)}")
    print(f"analysis_seconds_total={sum(analysis_time):.9g}")
    print(f"quant_seconds_total={sum(quant_time):.9g}")
    print(f"pack_seconds_total={sum(pack_time):.9g}")
    print(f"quant_nonzero_fraction={total_nonzero / max(total_values, 1):.9g}")
    print(f"quant_max_abs={max_abs}")
    print(f"finite={all(math.isfinite(value) for value in energies)}")


if __name__ == "__main__":
    main()
