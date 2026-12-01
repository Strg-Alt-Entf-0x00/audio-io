import argparse
import hashlib
import json
from pathlib import Path


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--archive", required=True)
    parser.add_argument("--name", required=True)
    parser.add_argument("--license-name", required=True)
    parser.add_argument("--source-url", required=True)
    parser.add_argument("--license-url", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--download-status", default="partial")
    args = parser.parse_args()

    archive = Path(args.archive).resolve()
    manifest = {
        "name": args.name,
        "license": args.license_name,
        "source_url": args.source_url,
        "license_url": args.license_url,
        "archive": str(archive),
        "archive_sha256": sha256(archive) if archive.is_file() else None,
        "archive_bytes": archive.stat().st_size if archive.is_file() else None,
        "extracted": str(archive.with_suffix("")) if archive.is_file() else None,
        "download_status": args.download_status,
    }
    output = Path(args.output).resolve()
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
