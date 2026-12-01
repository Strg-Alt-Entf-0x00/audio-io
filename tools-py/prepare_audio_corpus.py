import argparse
import hashlib
import json
import random
import subprocess
from pathlib import Path


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run(command):
    result = subprocess.run(
        command,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        check=False,
    )
    if result.returncode != 0:
        raise RuntimeError(
            "{} failed:\n{}".format(
                " ".join(str(part) for part in command),
                result.stderr.decode("utf-8", "replace"),
            )
        )


def choose_files(source_dir, patterns, count, seed):
    files = []
    for pattern in patterns:
        files.extend(source_dir.rglob(pattern))
    files = sorted(set(path.resolve() for path in files if path.is_file()))
    random.Random(seed).shuffle(files)
    if len(files) < count:
        raise RuntimeError(
            "Requested {} files but found {} for patterns {}".format(
                count, len(files), patterns
            )
        )
    return files[:count]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--source-dir", required=True)
    parser.add_argument("--output-dir", required=True)
    parser.add_argument("--category", required=True)
    parser.add_argument("--patterns", nargs="+", required=True)
    parser.add_argument("--count", type=int, default=40)
    parser.add_argument("--seed", type=int, default=20261201)
    parser.add_argument("--source-name", required=True)
    parser.add_argument("--license-name", required=True)
    parser.add_argument("--source-url", required=True)
    parser.add_argument("--license-url", required=True)
    parser.add_argument("--sample-rate", type=int, default=48000)
    parser.add_argument("--channels", type=int, choices=(1, 2), default=1)
    args = parser.parse_args()

    source_dir = Path(args.source_dir).resolve()
    output_dir = Path(args.output_dir).resolve()
    output_dir.mkdir(parents=True, exist_ok=True)

    selected = choose_files(
        source_dir,
        args.patterns,
        args.count,
        args.seed,
    )
    rows = []
    for index, source in enumerate(selected, start=1):
        wav = output_dir / "{}_{:03d}.wav".format(args.category, index)
        run([
            "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
            "-i", str(source),
            "-ac", str(args.channels),
            "-ar", str(args.sample_rate),
            "-acodec", "pcm_f32le",
            str(wav),
        ])
        rows.append({
            "id": "{}_{}".format(args.category, index),
            "source": str(source),
            "source_sha256": sha256(source),
            "derived_wav": str(wav),
            "derived_sha256": sha256(wav),
        })

    manifest = {
        "corpus": args.source_name,
        "category": args.category,
        "license": args.license_name,
        "source_url": args.source_url,
        "license_url": args.license_url,
        "count": len(rows),
        "seed": args.seed,
        "sample_rate": args.sample_rate,
        "channels": args.channels,
        "files": rows,
    }
    manifest_path = output_dir / "corpus_manifest.json"
    manifest_path.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(json.dumps({
        "status": "prepared",
        "count": len(rows),
        "output": str(output_dir),
        "manifest": str(manifest_path),
    }, indent=2))


if __name__ == "__main__":
    main()
