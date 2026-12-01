import argparse
import csv
import hashlib
import json
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np
import soundfile as sf
from pesq import pesq
from pystoi import stoi
from scipy import signal


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run(command, cwd=None):
    result = subprocess.run(
        command,
        cwd=cwd,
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
    return result.stdout


def decode_mp3(mp3_path, output_path):
    run([
        "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
        "-i", str(mp3_path),
        "-map", "0:a:0", "-acodec", "pcm_f32le",
        "-f", "f32le", str(output_path),
    ])


def read_f32(path):
    data = np.memmap(path, dtype="<f4", mode="r")
    return np.asarray(data, dtype=np.float64)


def read_wav(path):
    data, rate = sf.read(path, always_2d=True, dtype="float64")
    return data, rate


def best_alignment(reference, candidate, max_shift=5000):
    if candidate.size > reference.size:
        candidate = candidate[: reference.size]
    elif candidate.size < reference.size:
        return reference[: candidate.size], candidate, 0

    search_size = min(max_shift, candidate.size // 10)
    stride = max(1, candidate.size // 100000)
    ref_gross = reference[::stride]
    cand_gross = candidate[::stride]
    gross_search = min(search_size // stride + 1, cand_gross.size // 10)
    best_shift = 0
    best_score = -1.0
    reference_center = ref_gross - ref_gross.mean()
    candidate_center = cand_gross - cand_gross.mean()
    for gross_shift in range(-gross_search, gross_search + 1):
        shift = gross_shift * stride
        if shift < 0:
            ref = reference_center[-shift:]
            cand = candidate_center[: candidate.size + shift]
        elif shift > 0:
            ref = reference_center[:-shift]
            cand = candidate_center[shift:]
        else:
            ref = reference_center
            cand = candidate_center
        size = min(ref.size, cand.size)
        if size == 0:
            continue
        denominator = np.linalg.norm(ref[:size]) * np.linalg.norm(cand[:size])
        score = float(np.dot(ref[:size], cand[:size]) / denominator) if denominator else 0.0
        if score > best_score:
            best_score = score
            best_shift = shift

    if best_shift < 0:
        ref = reference[-best_shift:]
        cand = candidate[: candidate.size + best_shift]
    elif best_shift > 0:
        ref = reference[:-best_shift]
        cand = candidate[best_shift:]
    else:
        ref = reference
        cand = candidate
    size = min(ref.size, cand.size)
    return ref[:size], cand[:size], best_shift


def fitted_snr(reference, candidate):
    reference = np.asarray(reference)
    candidate = np.asarray(candidate)
    gain = np.dot(reference, candidate) / max(np.dot(reference, reference), 1e-12)
    error = candidate - gain * reference
    signal_power = np.dot(reference, reference)
    error_power = np.dot(error, error)
    return float(10.0 * np.log10(signal_power / max(error_power, 1e-12)))


def si_sdr(reference, candidate):
    reference = np.asarray(reference)
    candidate = np.asarray(candidate)
    reference = reference - reference.mean()
    candidate = candidate - candidate.mean()
    scale = np.dot(candidate, reference) / max(np.dot(reference, reference), 1e-12)
    estimated = scale * reference
    noise = candidate - estimated
    return float(10.0 * np.log10(
        np.dot(estimated, estimated) / max(np.dot(noise, noise), 1e-12)
    ))


def correlation(reference, candidate):
    reference = reference - reference.mean()
    candidate = candidate - candidate.mean()
    denominator = np.linalg.norm(reference) * np.linalg.norm(candidate)
    return float(np.dot(reference, candidate) / denominator) if denominator else 0.0


def resample_mono(data, source_rate, target_rate):
    if source_rate == target_rate:
        return np.asarray(data)
    return signal.resample_poly(
        np.asarray(data),
        target_rate,
        source_rate,
    )


def encode_audioio_q9(probe, wav, mp3):
    run([str(probe), str(wav), str(mp3)])


def encode_lame(wav, mp3, quality):
    run([
        "ffmpeg", "-hide_banner", "-loglevel", "error", "-y",
        "-i", str(wav),
        "-map", "0:a:0", "-map_metadata", "-1",
        "-codec:a", "libmp3lame", "-q:a", str(quality),
        "-write_xing", "0", "-id3v2_version", "0",
        str(mp3),
    ])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--input-dir", required=True)
    parser.add_argument("--output-dir", required=True)
    parser.add_argument("--audioio-probe", required=True)
    parser.add_argument("--qualities", default="5,9")
    args = parser.parse_args()

    input_dir = Path(args.input_dir).resolve()
    output_dir = Path(args.output_dir).resolve()
    output_dir.mkdir(parents=True, exist_ok=True)
    probe = Path(args.audioio_probe).resolve()

    rows = []
    wav_files = sorted(input_dir.rglob("*.wav"))
    for wav in wav_files:
        source, source_rate = read_wav(wav)
        for quality in (int(value) for value in args.qualities.split(",")):
            stem = "{}__q{}".format(wav.stem, quality)
            audioio_mp3 = output_dir / (stem + "__audioio.mp3")
            lame_mp3 = output_dir / (stem + "__lame.mp3")

            encode_lame(wav, lame_mp3, quality)
            if quality == 9:
                encode_audioio_q9(probe, wav, audioio_mp3)
            else:
                audioio_mp3 = output_dir / (stem + "__audioio.mp3")
                lame_mp3 = lame_mp3
                continue

            for encoder_name, mp3 in (
                ("audioio", audioio_mp3),
                ("libmp3lame", lame_mp3),
            ):
                decoded = output_dir / (
                    stem + "__" + encoder_name + "__decoded.f32le"
                )
                decode_mp3(mp3, decoded)
                raw = read_f32(decoded)

                channel_count = source.shape[1]
                candidate = raw.reshape(-1, channel_count)
                if encoder_name == "libmp3lame":
                    encoder_delay = 529 if source_rate < 32000 else 1105
                    if candidate.shape[0] > encoder_delay:
                        candidate = candidate[encoder_delay:]
                candidate_count = candidate.shape[0]
                reference = source[:candidate_count]

                correlations = []
                fitted_snrs = []
                si_sdrs = []
                for channel in range(channel_count):
                    ref, cand, _ = best_alignment(
                        reference[:, channel],
                        candidate[:, channel],
                    )
                    correlations.append(correlation(ref, cand))
                    fitted_snrs.append(fitted_snr(ref, cand))
                    si_sdrs.append(si_sdr(ref, cand))

                mono = reference.mean(axis=1)
                candidate_mono = candidate[: mono.size].mean(axis=1)
                ref, cand, _ = best_alignment(mono, candidate_mono)
                metric_limit = min(ref.size, source_rate * 30)
                if ref.size > metric_limit:
                    metric_start = (ref.size - metric_limit) // 2
                    ref = ref[metric_start:metric_start + metric_limit]
                    cand = cand[metric_start:metric_start + metric_limit]
                mono_16k = resample_mono(ref, source_rate, 16000)
                cand_16k = resample_mono(cand, source_rate, 16000)
                size = min(mono_16k.size, cand_16k.size)
                mono_16k = mono_16k[:size]
                cand_16k = cand_16k[:size]
                pesq_score = None
                stoi_score = None
                if source_rate in (8000, 16000, 22050, 32000, 44100, 48000):
                    try:
                        pesq_score = float(pesq(16000, mono_16k, cand_16k, "wb"))
                    except Exception:
                        try:
                            pesq_score = float(pesq(16000, mono_16k, cand_16k, "nb"))
                        except Exception:
                            pesq_score = None
                    try:
                        stoi_score = float(stoi(mono_16k, cand_16k, 16000, extended=False))
                    except Exception:
                        stoi_score = None

                rows.append({
                    "source": str(wav),
                    "source_sha256": sha256(wav),
                    "encoder": encoder_name,
                    "quality": quality,
                    "source_rate": source_rate,
                    "channels": channel_count,
                    "mp3": str(mp3),
                    "mp3_sha256": sha256(mp3),
                    "mp3_bytes": mp3.stat().st_size,
                    "correlation": float(np.mean(correlations)),
                    "fitted_snr_db": float(np.mean(fitted_snrs)),
                    "si_sdr_db": float(np.mean(si_sdrs)),
                    "pesq_wb": pesq_score,
                    "stoi": stoi_score,
                })

    csv_path = output_dir / "mp3_release_validation.csv"
    with open(csv_path, "w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=rows[0].keys() if rows else [])
        if rows:
            writer.writeheader()
            writer.writerows(rows)

    summary = {}
    for encoder in ("audioio", "libmp3lame"):
        for quality in sorted({int(row["quality"]) for row in rows}):
            subset = [
                row for row in rows
                if row["encoder"] == encoder and row["quality"] == quality
            ]
            if not subset:
                continue
            summary[f"{encoder}_q{quality}"] = {
                key: float(np.mean([row[key] for row in subset if row[key] is not None]))
                for key in ("correlation", "fitted_snr_db", "si_sdr_db", "pesq_wb", "stoi")
                if any(row[key] is not None for row in subset)
            }

    report = {
        "tool": "mp3_release_validation.py",
        "status": "objective-diagnostic-only",
        "row_count": len(rows),
        "summary": summary,
    }
    json_path = output_dir / "mp3_release_validation.json"
    json_path.write_text(json.dumps(report, indent=2), encoding="utf-8")
    print(json.dumps(report, indent=2))


if __name__ == "__main__":
    main()
