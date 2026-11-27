#!/usr/bin/env python3
"""Reproducible codec quality report with alignment and optional perceptual metrics."""
import argparse
import importlib.util
import json
import math
import shutil
import subprocess
import wave
from pathlib import Path

import numpy as np


def load_wav(path):
    with wave.open(str(path), "rb") as stream:
        channels = stream.getnchannels()
        rate = stream.getframerate()
        width = stream.getsampwidth()
        frames = stream.getnframes()
        raw = stream.readframes(frames)
    if width != 2:
        raise ValueError(f"{path}: expected 16-bit PCM WAV")
    data = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768.0
    return data.reshape(-1, channels), rate


def align(reference, candidate, max_lag):
    ref = reference.mean(axis=1)
    cand = candidate.mean(axis=1)
    limit = min(len(ref), len(cand), 262144)
    ref = ref[:limit] - ref[:limit].mean()
    cand = cand[:limit] - cand[:limit].mean()
    best_score = -np.inf
    best_lag = 0
    for lag in range(-max_lag, max_lag + 1):
        if lag >= 0:
            left, right = ref[lag:], cand[:len(ref) - lag]
        else:
            left, right = ref[:len(cand) + lag], cand[-lag:]
        if len(left) and len(right):
            score = float(np.dot(left, right))
            if score > best_score:
                best_score, best_lag = score, lag
    start_ref = max(0, best_lag)
    start_cand = max(0, -best_lag)
    count = min(len(reference) - start_ref, len(candidate) - start_cand)
    return (reference[start_ref:start_ref + count],
            candidate[start_cand:start_cand + count], best_lag)


def spectrum_mae(reference, candidate, frame_size=4096):
    count = min(len(reference), len(candidate))
    count = (count // frame_size) * frame_size
    if not count:
        return float("nan")
    window = np.hanning(frame_size)
    ref = reference[:count].mean(axis=1).reshape(-1, frame_size)
    cand = candidate[:count].mean(axis=1).reshape(-1, frame_size)
    ref_mag = np.abs(np.fft.rfft(ref * window, axis=1)) + 1e-12
    cand_mag = np.abs(np.fft.rfft(cand * window, axis=1)) + 1e-12
    return float(np.mean(np.abs(20.0 * np.log10(ref_mag) -
                              20.0 * np.log10(cand_mag))))


def loudness_normalize(reference, candidate):
    ref_rms = math.sqrt(float(np.mean(reference * reference)))
    cand_rms = math.sqrt(float(np.mean(candidate * candidate)))
    if cand_rms <= 1e-12:
        return candidate, 1.0
    scale = ref_rms / cand_rms
    return candidate * scale, scale


def optional_stoi(reference, candidate, rate):
    if importlib.util.find_spec("pystoi") is None:
        return None
    from pystoi import stoi
    ref = reference.mean(axis=1)
    cand = candidate.mean(axis=1)
    return float(stoi(ref, cand, rate, extended=False))


def optional_command(name):
    return shutil.which(name) is not None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("--max-lag", type=int, default=48000)
    parser.add_argument("--normalize-loudness", action="store_true")
    parser.add_argument("--json", type=Path)
    args = parser.parse_args()

    reference, ref_rate = load_wav(args.reference)
    candidate, cand_rate = load_wav(args.candidate)
    if ref_rate != cand_rate or reference.shape[1] != candidate.shape[1]:
        raise SystemExit("reference and candidate format mismatch")
    reference, candidate, lag = align(reference, candidate, args.max_lag)
    raw_candidate = candidate.copy()
    scale = 1.0
    if args.normalize_loudness:
        candidate, scale = loudness_normalize(reference, candidate)
    error = candidate - reference
    ref_energy = float(np.mean(reference * reference))
    error_energy = float(np.mean(error * error))
    peak = float(np.max(np.abs(candidate)))
    report = {
        "reference": str(args.reference),
        "candidate": str(args.candidate),
        "sample_rate": ref_rate,
        "channels": int(reference.shape[1]),
        "aligned_samples": int(len(reference)),
        "lag_samples": int(lag),
        "loudness_scale": scale,
        "reference_rms": math.sqrt(ref_energy),
        "candidate_rms_raw": math.sqrt(float(np.mean(raw_candidate * raw_candidate))),
        "candidate_rms": math.sqrt(float(np.mean(candidate * candidate))),
        "snr_db": 10.0 * math.log10(ref_energy / max(error_energy, 1e-30)),
        "correlation": float(np.corrcoef(reference.reshape(-1), candidate.reshape(-1))[0, 1]),
        "rms_error": math.sqrt(error_energy),
        "candidate_peak": peak,
        "clipping_fraction": float(np.mean(np.abs(candidate) >= 0.999)),
        "log_spectrum_mae_db": spectrum_mae(reference, candidate),
        "stoi": optional_stoi(reference, candidate, ref_rate),
        "external_tools": {
            "ffmpeg": optional_command("ffmpeg"),
            "mpg123": optional_command("mpg123"),
            "mpg321": optional_command("mpg321"),
            "vlc": optional_command("vlc"),
            "lame": optional_command("lame"),
            "pesq_python": importlib.util.find_spec("pesq") is not None,
            "visqol_python": importlib.util.find_spec("visqol") is not None,
        },
    }
    print(json.dumps(report, indent=2, sort_keys=True))
    if args.json:
        args.json.write_text(json.dumps(report, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
