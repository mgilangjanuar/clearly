"""One-time prep: the speaker index (LibriSpeech files for each speaker and split)."""

import json
import os
import sys
from pathlib import Path

import numpy as np

DATA = Path(os.environ.get("CLEARLY_DATA", Path.home() / "clearly-data"))
SPLITS = {"train": "train-clean-100", "val": "dev-clean", "test": "test-clean"}


def pink(n, rng):
    w = rng.standard_normal(n // 2 + 1) + 1j * rng.standard_normal(n // 2 + 1)
    f = np.arange(n // 2 + 1)
    w[1:] /= np.sqrt(f[1:])
    w[0] = 0
    y = np.fft.irfft(w, n).astype(np.float32)
    return y / (np.sqrt(np.mean(y**2)) + 1e-9)


def speaker_files(entry):
    """Speech files of one speaker: a list, or a dict that splits them into `enroll` and `target` lists."""
    return entry["enroll"] + entry["target"] if isinstance(entry, dict) else entry


def main():
    out = DATA / "prep"
    out.mkdir(parents=True, exist_ok=True)
    index = {}
    for split, folder in SPLITS.items():
        root = DATA / "LibriSpeech" / folder
        if not root.exists():
            print("missing", root, file=sys.stderr)
            continue
        index[split] = {d.name: sorted(str(p) for p in d.rglob("*.flac")) for d in sorted(root.iterdir()) if d.is_dir()}
    (out / "index.json").write_text(json.dumps(index))
    print({s: len(v) for s, v in index.items()})


if __name__ == "__main__":
    main()
