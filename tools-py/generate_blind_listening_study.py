import argparse
import json
import secrets
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--corpus-dir", required=True)
    parser.add_argument("--output-dir", required=True)
    parser.add_argument("--encoder-a-label", default="Encoder A")
    parser.add_argument("--encoder-b-label", default="Encoder B")
    parser.add_argument("--pairs", type=int, default=40)
    args = parser.parse_args()

    corpus_dir = Path(args.corpus_dir).resolve()
    output_dir = Path(args.output_dir).resolve()
    output_dir.mkdir(parents=True, exist_ok=True)

    sources = sorted(
        path for path in corpus_dir.rglob("*.wav")
        if path.is_file()
    )
    if len(sources) < 8:
        raise RuntimeError("Blind study needs at least eight licensed WAV sources")

    rng = secrets.SystemRandom()
    selected = rng.sample(sources, k=min(args.pairs, len(sources)))
    trials = []
    for index, source in enumerate(selected, start=1):
        random_order = rng.sample(("A", "B"), k=2)
        trials.append({
            "trial": index,
            "source": str(source),
            "A": random_order[0],
            "B": random_order[1],
            "labels": {
                "A": args.encoder_a_label,
                "B": args.encoder_b_label,
            },
            "question": "Which sample has better overall audio quality?",
            "scale": "side-by-side forced choice",
        })

    manifest = {
        "status": "human-study-template",
        "method": "double-blind AB preference or ITU-R BS.1534-style MUSHRA",
        "participants": "To be selected by human owner",
        "trials": trials,
        "human_signoff_required": True,
        "prevents_automatic_release_claim": True,
    }
    output = output_dir / "blind_listening_study_manifest.json"
    output.write_text(json.dumps(manifest, indent=2), encoding="utf-8")
    print(json.dumps({
        "status": "generated",
        "trials": len(trials),
        "output": str(output),
    }, indent=2))


if __name__ == "__main__":
    main()
