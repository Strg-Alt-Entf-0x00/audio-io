import argparse
import json
import subprocess
from pathlib import Path


def file_sha256(path):
    import hashlib
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()

    repository = Path(args.repository).resolve()
    output = Path(args.output).resolve()
    output.parent.mkdir(parents=True, exist_ok=True)

    found = []
    needles = (
        "Copyright", "SPDX-License-Identifier", "Licensed under",
        "GNU Library General Public License", "PolyForm",
    )
    suffixes = {".c", ".h", ".cpp", ".py", ".cmake", ".txt", ".md"}
    for path in repository.rglob("*"):
        if not path.is_file() or path.suffix.lower() not in suffixes:
            continue
        if ".git" in path.parts or "build" in path.parts or ".data" in path.parts:
            continue
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except Exception:
            continue
        matches = [needle for needle in needles if needle in text]
        if matches:
            found.append({
                "path": str(path.relative_to(repository)),
                "sha256": file_sha256(path),
                "markers": matches,
            })

    license_files = []
    for name in ("LICENSE", "NOTICE", "COPYING", "COPYRIGHT"):
        for path in repository.rglob(name):
            if path.is_file():
                license_files.append({
                    "path": str(path.relative_to(repository)),
                    "sha256": file_sha256(path),
                })

    report = {
        "status": "bounded-automated-inventory",
        "legal_determination": False,
        "license_files": license_files,
        "copyright_and_license_markers": found,
    }
    output.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps({
        "status": report["status"],
        "license_file_count": len(license_files),
        "marker_file_count": len(found),
        "output": str(output),
    }, indent=2))


if __name__ == "__main__":
    main()
