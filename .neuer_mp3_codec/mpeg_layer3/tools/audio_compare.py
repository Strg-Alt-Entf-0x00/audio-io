#!/usr/bin/env python3
"""Objective WAV comparison for codec validation.

Reports time-domain error, SNR, correlation, clipping, and log-spectrum error.
The files must have the same sample rate and channel count.
"""
import argparse
import wave
import numpy as np


def load_wav(path):
    with wave.open(path, "rb") as stream:
        channels = stream.getnchannels()
        rate = stream.getframerate()
        width = stream.getsampwidth()
        frames = stream.getnframes()
        raw = stream.readframes(frames)
    if width != 2:
        raise ValueError(f"{path}: expected 16-bit PCM WAV, got {width * 8}-bit")
    samples = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768.0
    return samples.reshape(-1, channels), rate


def find_lag(reference, candidate, max_lag):
    ref = reference.mean(axis=1)
    cand = candidate.mean(axis=1)
    limit = min(len(ref), len(cand), 262144)
    ref = ref[:limit]
    cand = cand[:limit]
    ref -= ref.mean()
    cand -= cand.mean()
    best = (-np.inf, 0)
    for lag in range(-max_lag, max_lag + 1):
        if lag >= 0:
            left = ref[lag:]
            right = cand[:len(left)]
        else:
            right = cand[-lag:]
            left = ref[:len(right)]
        if len(left) == 0:
            continue
        score = float(np.dot(left, right))
        if score > best[0]:
            best = (score, lag)
    return best[1]


def align(reference, candidate, lag):
    start_ref = max(0, lag)
    start_cand = max(0, -lag)
    count = min(len(reference) - start_ref, len(candidate) - start_cand)
    return reference[start_ref:start_ref + count], candidate[start_cand:start_cand + count]


def spectrum_error(reference, candidate, frame_size=4096):
    count = min(len(reference), len(candidate))
    count = (count // frame_size) * frame_size
    if count == 0:
        return float("nan")
    window = np.hanning(frame_size)
    ref = reference[:count].mean(axis=1).reshape(-1, frame_size)
    cand = candidate[:count].mean(axis=1).reshape(-1, frame_size)
    ref_mag = np.abs(np.fft.rfft(ref * window, axis=1)) + 1.0e-12
    cand_mag = np.abs(np.fft.rfft(cand * window, axis=1)) + 1.0e-12
    ref_log = 20.0 * np.log10(ref_mag)
    cand_log = 20.0 * np.log10(cand_mag)
    return float(np.mean(np.abs(ref_log - cand_log)))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("reference")
    parser.add_argument("candidate")
    parser.add_argument("--max-lag", type=int, default=48000)
    args = parser.parse_args()

    reference, ref_rate = load_wav(args.reference)
    candidate, cand_rate = load_wav(args.candidate)
    if ref_rate != cand_rate:
        raise SystemExit(f"sample-rate mismatch: {ref_rate} != {cand_rate}")
    if reference.shape[1] != candidate.shape[1]:
        raise SystemExit("channel-count mismatch")

    lag = find_lag(reference, candidate, min(args.max_lag, max(len(reference), len(candidate)) - 1))
    reference, candidate = align(reference, candidate, lag)
    error = candidate - reference
    ref_energy = float(np.mean(reference * reference))
    error_energy = float(np.mean(error * error))
    snr = 10.0 * np.log10(ref_energy / max(error_energy, 1.0e-30))
    correlation = float(np.corrcoef(reference.reshape(-1), candidate.reshape(-1))[0, 1])
    peak = float(np.max(np.abs(candidate)))
    clipping = float(np.mean(np.abs(candidate) >= 0.999))
    spectral = spectrum_error(reference, candidate)

    print(f"reference={args.reference}")
    print(f"candidate={args.candidate}")
    print(f"sample_rate={ref_rate} channels={reference.shape[1]} aligned_samples={len(reference)} lag={lag}")
    print(f"snr_db={snr:.3f} correlation={correlation:.6f} rms_error={np.sqrt(error_energy):.6f}")
    print(f"candidate_peak={peak:.6f} clipping_fraction={clipping:.6f} log_spectrum_mae_db={spectral:.3f}")

    if not np.isfinite(snr + correlation + peak + spectral):
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
