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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--source-dir", required=True)
    parser.add_argument("--output-dir", required=True)
    parser.add_argument("--count", type=int, default=40)
    parser.add_argument("--seed", type=int, default=20261201)
    args = parser.parse_args()

    source_dir = Path(args.source_dir).resolve()
    output_dir = Path(args.output_dir).resolve()
    output_dir.mkdir(parents=True, exist_ok=True)

    flacs = sorted(source_dir.rglob("*.flac"))
    if len(flacs) < args.count:
        raise RuntimeError(
            "Requested {} FLAC files but found {}".format(args.count, len(flacs))
        )

    random.Random(args.seed).shuffle(flacs)
    rows = []
    for index, flac in enumerate(flacs[: args.count], start=1):
        wav = output_dir / "librispeech_{:03d}.wav".format(index)
        run([
            "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
            "-i", str(flac),
            "-ac", "1", "-ar", "16000", "-acodec", "pcm_s16le",
            str(wav),
        ])
        rows.append({
            "id": "librispeech_{}".format(index),
            "source_flac": str(flac),
            "source_sha256": sha256(flac),
            "derived_wav": str(wav),
            "derived_sha256": sha256(wav),
            "license": "CC BY 4.0",
            "license_url": "https://creativecommons.org/licenses/by/4.0/",
            "source_url": "https://www.openslr.org/12",
        })

    manifest = {
        "corpus": "LibriSpeech dev-clean",
        "license": "CC BY 4.0",
        "source_url": "https://www.openslr.org/12",
        "license_url": "https://creativecommons.org/licenses/by/4.0/",
        "count": len(rows),
        "seed": args.seed,
        "format": "16-kHz mono PCM16 WAV",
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
