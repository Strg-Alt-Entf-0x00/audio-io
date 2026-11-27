#!/usr/bin/env python3
"""Detailed time/frequency diagnostics for codec development."""
import argparse
import json
import wave
from pathlib import Path
import numpy as np


def load(path):
    with wave.open(str(path), "rb") as stream:
        rate = stream.getframerate()
        channels = stream.getnchannels()
        samples = np.frombuffer(stream.readframes(stream.getnframes()), dtype="<i2").astype(np.float64) / 32768.0
    return samples.reshape(-1, channels).mean(axis=1), rate


def align(ref, cand, max_lag):
    ref0 = ref - ref.mean()
    cand0 = cand - cand.mean()
    limit = min(len(ref0), len(cand0), 262144)
    ref0, cand0 = ref0[:limit], cand0[:limit]
    best = (-np.inf, 0)
    for lag in range(-max_lag, max_lag + 1):
        if lag >= 0:
            a, b = ref0[lag:], cand0[:limit-lag]
        else:
            a, b = ref0[:limit+lag], cand0[-lag:]
        score = float(np.dot(a, b)) if len(a) else -np.inf
        if score > best[0]: best = score, lag
    lag = best[1]
    sr = max(0, lag); sc = max(0, -lag)
    count = min(len(ref)-sr, len(cand)-sc)
    return ref[sr:sr+count], cand[sc:sc+count], lag


def features(x, rate, frame=1024, hop=512):
    if len(x) < frame: return []
    window = np.hanning(frame)
    rows = []
    for start in range(0, len(x)-frame+1, hop):
        spectrum = np.abs(np.fft.rfft(x[start:start+frame] * window))
        power = spectrum * spectrum + 1e-20
        freq = np.fft.rfftfreq(frame, 1.0/rate)
        total = float(power.sum())
        centroid = float((freq * power).sum() / total) if total else 0.0
        flatness = float(np.exp(np.log(power).mean()) / power.mean())
        peak = int(np.argmax(power))
        rows.append({"time_s": start/rate, "rms": float(np.sqrt(np.mean(x[start:start+frame]**2))),
                     "peak_hz": float(freq[peak]), "centroid_hz": centroid,
                     "flatness": flatness, "band_energy": [float(power[a:b].sum()) for a,b in ((0,4),(4,8),(8,16),(16,32),(32,64),(64,128),(128,256),(256,len(power))) ]})
    return rows


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    ref, rate = load(args.reference); cand, cand_rate = load(args.candidate)
    if rate != cand_rate: raise SystemExit("sample-rate mismatch")
    ref, cand, lag = align(ref, cand, 48000)
    data = {"reference": str(args.reference), "candidate": str(args.candidate), "sample_rate": rate,
            "lag_samples": lag, "reference_frames": features(ref, rate),
            "candidate_frames": features(cand, rate)}
    args.output.write_text(json.dumps(data, indent=2) + "\n", encoding="utf-8")
    def summarize(rows):
        return {"frames": len(rows), "rms_mean": float(np.mean([r["rms"] for r in rows])),
                "peak_hz_median": float(np.median([r["peak_hz"] for r in rows])),
                "centroid_median": float(np.median([r["centroid_hz"] for r in rows])),
                "flatness_median": float(np.median([r["flatness"] for r in rows]))}
    print(json.dumps({"lag_samples": lag, "reference": summarize(data["reference_frames"]),
                      "candidate": summarize(data["candidate_frames"])}, indent=2))


if __name__ == "__main__":
    main()
