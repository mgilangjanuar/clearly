"""Room impulse response bank: shoebox image sources for the direct sound and early reflections, then a
decaying-noise tail at the room's diffuse energy. One mic for each room, near and far source positions.
Prep once with `uv run python rooms.py --rooms N`; training reads the bank from disk.
"""

import argparse
import json
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

import numpy as np
from scipy.signal import butter, lfilter

from feats import RATE
from prep import DATA

C = 343.0
DIMS = ((3.0, 3.0, 2.4), (10.0, 8.0, 3.5))
RT60 = (0.15, 0.8)
NEAR = (0.05, 0.7)
FAR = (1.0, 6.0)
N_NEAR, N_FAR = 6, 10
EARLY = 0.08
XFADE = 0.01
SINC_HALF = 16
HPF_HZ = 40.0
TAIL_BANDS = ((0.0, 500.0, 1.15), (500.0, 4000.0, 1.0), (4000.0, RATE / 2, 0.75))
VAL_SEED = 1_000_000


def bank_dir(split):
    return DATA / "prep" / ("rooms_train" if split == "train" else "rooms_val")


def place(rng, dims, mic, dist, elev, margin):
    for _ in range(500):
        d = rng.uniform(*dist)
        az, el = rng.uniform(0, 2 * np.pi), np.radians(rng.uniform(*elev))
        p = mic + d * np.array([np.cos(el) * np.cos(az), np.cos(el) * np.sin(az), np.sin(el)])
        if np.all(p > margin) and np.all(p < dims - margin):
            return p
        dist = (dist[0], max(dist[0], 0.97 * dist[1]))
    raise RuntimeError("no source position fits the room")


def image_sources(dims, src, mic, beta, t_max):
    """Shoebox images (Allen and Berkley). beta: [3, 2] wall reflection factors (axis, low/high wall)."""
    r_max = C * t_max
    pos, gain = [], []
    for a in range(3):
        L, n_max = dims[a], int(np.ceil(r_max / (2 * dims[a]))) + 1
        n = np.arange(-n_max, n_max + 1)
        p, g = [], []
        for q in (0, 1):
            p.append((1 - 2 * q) * src[a] + 2 * n * L - mic[a])
            g.append(beta[a, 0] ** np.abs(n - q) * beta[a, 1] ** np.abs(n))
        pos.append(np.concatenate(p))
        gain.append(np.concatenate(g))
    d = np.sqrt(pos[0][:, None, None] ** 2 + pos[1][None, :, None] ** 2 + pos[2][None, None, :] ** 2)
    g = gain[0][:, None, None] * gain[1][None, :, None] * gain[2][None, None, :]
    keep = d <= r_max
    return d[keep], g[keep]


def tail_noise(rng, n, rt60):
    w = np.fft.rfft(rng.standard_normal(n))
    f = np.fft.rfftfreq(n, 1 / RATE)
    t = np.arange(n) / RATE
    out = np.zeros(n)
    for lo, hi, k in TAIL_BANDS:
        band = np.fft.irfft(w * ((f >= lo) & (f < hi)), n)
        out += band * np.exp(-6.9 * t / (rt60 * k))
    return out


def rir(rng, dims, src, mic, beta, rt60):
    """Impulse response at amplitude 1/distance. Returns h and the sample of the direct sound."""
    d0 = float(np.linalg.norm(src - mic))
    t_dir, t_end = d0 / C, d0 / C + EARLY
    n = int(np.ceil((t_dir + rt60) * RATE))
    h = np.zeros(n + 2 * SINC_HALF)
    dist, g = image_sources(dims, src, mic, beta, t_end)
    tau = dist / C
    g = g / dist * np.clip((t_end - tau) / XFADE, 0.0, 1.0)
    pos = tau * RATE
    base = np.floor(pos).astype(int)
    k = np.arange(-SINC_HALF + 1, SINC_HALF + 1)
    x = k[None, :] - (pos - base)[:, None]
    taps = np.sinc(x) * (0.5 + 0.5 * np.cos(np.pi * x / SINC_HALF))
    np.add.at(h, (base[:, None] + k[None, :] + SINC_HALF), g[:, None] * taps)
    h = h[SINC_HALF : SINC_HALF + n]
    # Diffuse energy density 4*pi*c/V*exp(-13.8 t/RT60) per second gives the Sabine reverberant energy.
    t = np.arange(n) / RATE
    vol = float(np.prod(dims))
    ramp = np.clip((t - (t_end - XFADE)) / XFADE, 0.0, 1.0)
    h += tail_noise(rng, n, rt60) * np.sqrt(4 * np.pi * C / (vol * RATE)) * ramp
    # The rigid-wall image sum has a large DC gain that no real mic passes.
    b, a = butter(2, HPF_HZ, "highpass", fs=RATE)
    return lfilter(b, a, h).astype(np.float32), int(round(t_dir * RATE))


def room(seed):
    rng = np.random.default_rng(seed)
    dims = rng.uniform(*DIMS)
    rt60 = rng.uniform(*RT60)
    mic = np.array([rng.uniform(0.5, dims[0] - 0.5), rng.uniform(0.5, dims[1] - 0.5), rng.uniform(0.7, min(1.6, dims[2] - 0.4))])
    area = np.array([dims[1] * dims[2], dims[0] * dims[2], dims[0] * dims[1]])
    alpha = 1 - np.exp(-0.161 * np.prod(dims) / (2 * area.sum() * rt60))
    walls = rng.uniform(0.6, 1.4, (3, 2))
    walls /= (walls * area[:, None]).sum() / (2 * area.sum())
    beta = np.sqrt(1 - np.clip(alpha * walls, 0.01, 0.98))
    srcs = [place(rng, dims, mic, NEAR, (-40, 60), 0.1) for _ in range(N_NEAR)]
    srcs += [place(rng, dims, mic, FAR, (-15, 30), 0.3) for _ in range(N_FAR)]
    out = []
    for s in srcs:
        h, n_dir = rir(rng, dims, s, mic, beta, rt60)
        peak = float(np.abs(h).max())
        out.append(((h / peak).astype(np.float16), peak, float(np.linalg.norm(s - mic)), n_dir))
    return {"dims": dims.tolist(), "rt60": float(rt60), "mic": mic.tolist()}, out


def build(split, n_rooms, seed0, workers):
    out = bank_dir(split)
    out.mkdir(parents=True, exist_ok=True)
    rooms, meta = [], {"offset": [], "length": [], "scale": [], "dist": [], "n_dir": []}
    off = 0
    with open(out / "rir.f16", "wb") as f, ProcessPoolExecutor(workers) as ex:
        for i, (info, rirs) in enumerate(ex.map(room, range(seed0, seed0 + n_rooms), chunksize=4)):
            ids = []
            for h, peak, dist, n_dir in rirs:
                ids.append(len(meta["offset"]))
                meta["offset"].append(off)
                meta["length"].append(len(h))
                meta["scale"].append(peak)
                meta["dist"].append(dist)
                meta["n_dir"].append(n_dir)
                f.write(h.tobytes())
                off += len(h)
            info["near"], info["far"] = ids[:N_NEAR], ids[N_NEAR:]
            rooms.append(info)
            if (i + 1) % 200 == 0:
                print(split, i + 1, "rooms", flush=True)
    (out / "bank.json").write_text(json.dumps({"rooms": rooms, "rirs": meta}))
    print(split, n_rooms, "rooms,", f"{off * 2 / 1e9:.2f} GB", "in", out, flush=True)


class Rooms:
    def __init__(self, split):
        d = bank_dir(split)
        if not (d / "bank.json").exists():
            raise SystemExit(f"no room bank in {d}: run `uv run python rooms.py --rooms N` first")
        b = json.loads((d / "bank.json").read_text())
        self.rooms = b["rooms"]
        self.meta = {k: np.array(v) for k, v in b["rirs"].items()}
        self.data = np.memmap(d / "rir.f16", dtype=np.float16, mode="r")

    def __len__(self):
        return len(self.rooms)

    def rir(self, i):
        o, n = int(self.meta["offset"][i]), int(self.meta["length"][i])
        return self.data[o : o + n].astype(np.float32) * np.float32(self.meta["scale"][i]), int(self.meta["n_dir"][i])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--rooms", type=int, default=4000, help="training rooms")
    ap.add_argument("--val-rooms", type=int, default=200)
    ap.add_argument("--workers", type=int, default=8)
    args = ap.parse_args()
    build("val", args.val_rooms, VAL_SEED, args.workers)
    build("train", args.rooms, 0, args.workers)


if __name__ == "__main__":
    main()
