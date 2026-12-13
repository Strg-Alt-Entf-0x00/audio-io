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


def is_generated_or_private(path, repository):
    parts = path.relative_to(repository).parts
    generated_directories = {
        "CMakeFiles",
        "Testing",
        "build",
        "install",
        "out",
        "package",
    }
    return any(
        part.startswith(".")
        or part in generated_directories
        or part.startswith("build-")
        for part in parts
    )


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", required=True)
    parser.add_argument("--output", required=True)
    args = parser.parse_args()

    repository = Path(args.repository).resolve()
    if not repository.is_dir():
        parser.error("--repository must point to an existing directory")
    output = Path(args.output).resolve()
    output.parent.mkdir(parents=True, exist_ok=True)

    found = []
    read_errors = []
    needles = (
        "Copyright", "SPDX-License-Identifier", "Licensed under",
        "GNU Library General Public License", "PolyForm",
    )
    suffixes = {".c", ".h", ".cpp", ".py", ".cmake", ".txt", ".md"}
    for path in repository.rglob("*"):
        if not path.is_file() or path.suffix.lower() not in suffixes:
            continue
        if is_generated_or_private(path, repository):
            continue
        try:
            text = path.read_text(encoding="utf-8", errors="replace")
        except OSError as error:
            read_errors.append({
                "path": str(path.relative_to(repository)),
                "error": str(error),
            })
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
            if path.is_file() and not is_generated_or_private(path, repository):
                license_files.append({
                    "path": str(path.relative_to(repository)),
                    "sha256": file_sha256(path),
                })

    report = {
        "status": (
            "incomplete-bounded-automated-inventory"
            if read_errors
            else "bounded-automated-inventory"
        ),
        "legal_determination": False,
        "license_files": license_files,
        "copyright_and_license_markers": found,
        "read_errors": read_errors,
    }
    output.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps({
        "status": report["status"],
        "license_file_count": len(license_files),
        "marker_file_count": len(found),
        "read_error_count": len(read_errors),
        "output": str(output),
    }, indent=2))
    if read_errors:
        raise SystemExit("Some files could not be read; see read_errors in the report.")


if __name__ == "__main__":
    main()
