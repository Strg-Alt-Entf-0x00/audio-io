#!/usr/bin/env python3
"""Prepare deterministic, loudness-matched ABX listening trials."""
import argparse
import json
import random
import shutil
import subprocess
import wave
from pathlib import Path

import numpy as np


def decode(decoder, source, target):
    if decoder:
        subprocess.run([str(decoder), str(source), str(target)], check=True)
    else:
        ffmpeg = shutil.which("ffmpeg")
        if not ffmpeg:
            raise SystemExit("no decoder available: provide --decoder or install ffmpeg")
        subprocess.run([ffmpeg, "-hide_banner", "-loglevel", "error", "-y",
                        "-i", str(source), "-ar", "16000", "-ac", "1", str(target)],
                       check=True)


def normalize_pair(reference, candidate):
    def read(path):
        with wave.open(str(path), "rb") as stream:
            params = stream.getparams()
            raw = stream.readframes(stream.getnframes())
        values = np.frombuffer(raw, dtype="<i2").astype(np.float64) / 32768.0
        return params, values

    ref_params, ref = read(reference)
    cand_params, cand = read(candidate)
    if ref_params.nchannels != cand_params.nchannels or ref_params.framerate != cand_params.framerate:
        raise SystemExit("ABX WAV formats do not match")
    ref_rms = float(np.sqrt(np.mean(ref * ref)))
    cand_rms = float(np.sqrt(np.mean(cand * cand)))
    if cand_rms > 1.0e-12:
        cand *= ref_rms / cand_rms
    peak = max(float(np.max(np.abs(ref))), float(np.max(np.abs(cand))), 1.0e-12)
    if peak > 0.95:
        ref *= 0.95 / peak
        cand *= 0.95 / peak

    def write(path, params, values):
        pcm = np.clip(np.rint(values * 32768.0), -32768, 32767).astype("<i2")
        with wave.open(str(path), "wb") as stream:
            stream.setparams(params)
            stream.writeframes(pcm.tobytes())

    write(reference, ref_params, ref)
    write(candidate, cand_params, cand)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("reference", type=Path)
    parser.add_argument("candidate", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--decoder", type=Path)
    parser.add_argument("--seed", type=int, default=20260908)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    reference_wav = args.output / "reference.wav"
    candidate_wav = args.output / "candidate.wav"
    decode(args.decoder, args.reference, reference_wav)
    decode(args.decoder, args.candidate, candidate_wav)
    normalize_pair(reference_wav, candidate_wav)
    rng = random.Random(args.seed)
    labels = ["reference", "candidate"]
    rng.shuffle(labels)
    manifest = {
        "seed": args.seed,
        "reference_mp3": str(args.reference),
        "candidate_mp3": str(args.candidate),
        "reference_wav": str(reference_wav),
        "candidate_wav": str(candidate_wav),
        "trial": {"A": labels[0], "B": labels[1], "X": "A-or-B"},
        "instructions": "Lautheit angleichen, A/B/X mehrfach zufaellig wiederholen und Trefferquote notieren.",
    }
    (args.output / "manifest.json").write_text(
        json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(json.dumps(manifest, indent=2, ensure_ascii=False))


if __name__ == "__main__":
    main()
