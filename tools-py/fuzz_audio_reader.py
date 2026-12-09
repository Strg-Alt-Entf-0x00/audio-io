import argparse
import random
import shutil
import subprocess
import tempfile
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--cli", required=True)
    parser.add_argument("--iterations", type=int, default=2000)
    parser.add_argument("--seed", type=int, default=20261201)
    args = parser.parse_args()

    cli = Path(args.cli).resolve()
    if not cli.is_file():
        parser.error("--cli must point to an existing audio-io CLI executable")
    if args.iterations <= 0:
        parser.error("--iterations must be greater than zero")

    rng = random.Random(args.seed)
    crashes = []
    temp_dir = Path(tempfile.mkdtemp(prefix="audio-io-fuzz-"))
    suffixes = (".wav", ".mp3", ".flac", ".ogg")

    for index in range(args.iterations):
        suffix = suffixes[index % len(suffixes)]
        size = rng.randint(0, 8192)
        data = bytes(rng.randrange(256) for _ in range(size))
        if size > 12:
            data = b"RIFF" + data[4:] if suffix == ".wav" else data
            data = b"ID3" + data[3:] if suffix == ".mp3" else data
            data = b"fLaC" + data[4:] if suffix == ".flac" else data
        path = temp_dir / ("fuzz_{:05d}{}".format(index, suffix))
        path.write_bytes(data)
        try:
            result = subprocess.run(
                [str(cli), "convert", str(path),
                 str(path.with_suffix(path.suffix + ".out"))],
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=3,
                check=False,
            )
            # Windows reports structured exception codes (for example
            # 0xC0000005 for access violations) as positive process exit codes.
            if result.returncode < 0 or result.returncode >= 0xC0000000:
                crashes.append({
                    "index": index,
                    "suffix": suffix,
                    "bytes": size,
                    "exit_code": result.returncode,
                    "path": str(path),
                })
        except subprocess.TimeoutExpired:
            crashes.append({
                "index": index,
                "suffix": suffix,
                "bytes": size,
                "timeout": True,
                "path": str(path),
            })
        except Exception as error:
            crashes.append({
                "index": index,
                "suffix": suffix,
                "bytes": size,
                "exception": repr(error),
                "path": str(path),
            })

    print({
        "iterations": args.iterations,
        "seed": args.seed,
        "crashes_or_timeouts": len(crashes),
        "examples": crashes[:20],
        "repro_directory": str(temp_dir) if crashes else None,
    })
    if crashes:
        raise SystemExit(1)
    shutil.rmtree(temp_dir)


if __name__ == "__main__":
    main()
