import argparse
import csv
import json
import random
from pathlib import Path


def bootstrap_mean(values, seed, repetitions=10000):
    random.seed(seed)
    means = []
    for _ in range(repetitions):
        sample = [random.choice(values) for _ in values]
        means.append(sum(sample) / len(sample))
    means.sort()
    return {
        "mean": sum(values) / len(values),
        "ci_low": means[int(0.025 * repetitions)],
        "ci_high": means[int(0.975 * repetitions)],
        "bootstrap_samples": repetitions,
    }


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--csv", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--seed", type=int, default=20261201)
    args = parser.parse_args()

    with open(args.csv, newline="", encoding="utf-8") as handle:
        rows = list(csv.DictReader(handle))

    report = {"seed": args.seed, "row_count": len(rows), "groups": {}}
    groups = {}
    for row in rows:
        key = "{}__q{}".format(row["encoder"], row["quality"])
        groups.setdefault(key, []).append(row)

    for key, group in groups.items():
        metrics = {}
        for metric in (
            "correlation",
            "fitted_snr_db",
            "si_sdr_db",
            "pesq_wb",
            "stoi",
            "mp3_bytes",
        ):
            values = []
            for row in group:
                value = row.get(metric)
                if value not in (None, ""):
                    values.append(float(value))
            if values:
                metrics[metric] = bootstrap_mean(
                    values,
                    args.seed + sum(ord(char) for char in key + metric),
                    1000,
                )
        report["groups"][key] = metrics

    output = Path(args.output).resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
