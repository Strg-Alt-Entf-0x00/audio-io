#!/usr/bin/env python3
"""Compare two frame/granule/channel encoder traces and report first drift."""
import argparse
import csv
import math
from pathlib import Path


KEYS = ("frame", "granule", "channel")
DEFAULT_FIELDS = (
    "block_type",
    "subband_energy",
    "mdct_energy",
    "mdct_peak",
    "psy_threshold_energy",
    "global_gain",
    "scalefac_scale",
    "part2_3_length",
    "nonzero",
    "max_abs",
)


def read_trace(path):
    metadata = {}
    with Path(path).open(newline="", encoding="ascii") as stream:
        lines = []
        for line in stream:
            if line.startswith("#"):
                for item in line[1:].strip().split(","):
                    if "=" in item:
                        key, value = item.split("=", 1)
                        metadata[key.strip()] = value.strip()
            elif line.strip():
                lines.append(line)
    rows = list(csv.DictReader(lines))
    if not rows:
        raise SystemExit(f"{path}: trace contains no records")
    return metadata, rows


def number(value):
    try:
        return float(value)
    except ValueError:
        return value


def compare(left, right, fields, relative_tolerance, absolute_tolerance):
    right_by_key = {tuple(row.get(key, "") for key in KEYS): row for row in right}
    drifts = []
    missing = []
    for row in left:
        key = tuple(row.get(item, "") for item in KEYS)
        other = right_by_key.get(key)
        if other is None:
            missing.append(key)
            continue
        for field in fields:
            if field not in row or field not in other:
                continue
            a = number(row[field])
            b = number(other[field])
            if isinstance(a, str) or isinstance(b, str):
                if a != b:
                    drifts.append((key, field, a, b, 1.0))
                continue
            scale = max(abs(a), abs(b), 1.0)
            delta = abs(a - b)
            limit = max(absolute_tolerance, relative_tolerance * scale)
            if not math.isfinite(delta) or delta > limit:
                drifts.append((key, field, a, b, delta / scale))
    return drifts, missing


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("left", help="left/native trace CSV")
    parser.add_argument("right", help="right/reference trace CSV")
    parser.add_argument("--field", action="append", dest="fields")
    parser.add_argument("--relative-tolerance", type=float, default=0.05)
    parser.add_argument("--absolute-tolerance", type=float, default=1.0e-9)
    args = parser.parse_args()

    left_meta, left = read_trace(args.left)
    right_meta, right = read_trace(args.right)
    fields = tuple(args.fields or DEFAULT_FIELDS)
    drifts, missing = compare(
        left, right, fields, args.relative_tolerance, args.absolute_tolerance
    )

    print(f"left_records={len(left)} right_records={len(right)}")
    print(f"left_metadata={left_meta}")
    print(f"right_metadata={right_meta}")
    print(f"compared_fields={','.join(fields)}")
    print(f"missing_right_records={len(missing)}")
    print(f"drift_count={len(drifts)}")
    if drifts:
        key, field, left_value, right_value, normalized_delta = drifts[0]
        print(
            "first_drift="
            f"key={key},field={field},left={left_value},right={right_value},"
            f"normalized_delta={normalized_delta:.9g}"
        )
        for item in drifts[:10]:
            print(f"drift={item}")
        return 1
    print("status=match")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())