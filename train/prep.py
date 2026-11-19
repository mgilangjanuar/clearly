"""One-time prep: speaker index and enrollment pools (runtime-identical denoised spectra)."""

import json
import zlib
import os
import sys
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np
import soundfile as sf
from scipy.signal import resample_poly

import clearly_dsp as cd
from feats import FEAT_BINS, LOG_EPS, LOG_SCALE, LOG_SHIFT

DATA = Path(os.environ.get("CLEARLY_DATA", Path.home() / "clearly-data"))
SPLITS = {"train": "train-clean-100", "val": "dev-clean", "test": "test-clean"}
ENROLL_SECONDS = 90.0
NEAR_DB = 12.0


def load48(path):
    x, sr = sf.read(path, dtype="float32")
    assert sr == 16000, path
    return resample_poly(x, 3, 1).astype(np.float32)


def pink(n, rng):
    w = rng.standard_normal(n // 2 + 1) + 1j * rng.standard_normal(n // 2 + 1)
    f = np.arange(n // 2 + 1)
    w[1:] /= np.sqrt(f[1:])
    w[0] = 0
    y = np.fft.irfft(w, n).astype(np.float32)
    return y / (np.sqrt(np.mean(y**2)) + 1e-9)


def enroll_pool(args):
    spk, files, seed = args
    rng = np.random.default_rng(seed)
    parts, total = [], 0.0
    for f in files:
        x = load48(f)
        parts.append(x)
        total += len(x) / cd.RATE
        if total >= ENROLL_SECONDS:
            break
    x = np.concatenate(parts)
    x = x / (np.sqrt(np.mean(x**2)) + 1e-9) * 10 ** (rng.uniform(-30, -18) / 20)
    snr = rng.uniform(25, 40)
    x = x + pink(len(x), rng) * np.sqrt(np.mean(x**2)) * 10 ** (-snr / 20)
    _, clean, voiced, level = cd.analyze(x)
    v = voiced.astype(bool)
    if v.sum() == 0:
        return spk, None, len(parts)
    cut = np.median(level[v]) - NEAR_DB
    keep = v & (level >= cut)
    lf = ((np.log(clean[keep, :FEAT_BINS] + LOG_EPS) + LOG_SHIFT) * LOG_SCALE).astype(np.float16)
    return spk, lf, len(parts)


def main():
    out = DATA / "prep"
    out.mkdir(parents=True, exist_ok=True)
    index = {}
    jobs = []
    for split, folder in SPLITS.items():
        root = DATA / "LibriSpeech" / folder
        if not root.exists():
            print("missing", root, file=sys.stderr)
            continue
        speakers = {}
        for spk_dir in sorted(root.iterdir()):
            if spk_dir.is_dir():
                speakers[spk_dir.name] = sorted(str(p) for p in spk_dir.rglob("*.flac"))
        index[split] = {}
        for i, (spk, files) in enumerate(speakers.items()):
            rng = np.random.default_rng(zlib.crc32(f"{split}/{spk}".encode()))
            files = list(files)
            rng.shuffle(files)
            jobs.append((f"{split}/{spk}", files, i))
            index[split][spk] = files
    pools = {}
    with ProcessPoolExecutor(max_workers=8) as ex:
        for key, lf, used in ex.map(enroll_pool, jobs, chunksize=4):
            split, spk = key.split("/")
            files = index[split][spk]
            if lf is None or len(files) - used < 3:
                index[split].pop(spk)
                continue
            np.save(out / f"enroll_{split}_{spk}.npy", lf)
            index[split][spk] = {"enroll": files[:used], "target": files[used:]}
            pools[key] = len(lf)
            print(key, "frames", len(lf), "targets", len(files) - used, flush=True)
    (out / "index.json").write_text(json.dumps(index))
    print({s: len(v) for s, v in index.items()})


if __name__ == "__main__":
    main()
