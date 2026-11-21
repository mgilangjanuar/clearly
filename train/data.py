"""On-the-fly mixtures: target speaker + overlapping interferers + room + noise + mic coloration."""

import itertools
import json
import os
import queue
import threading
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np
import soundfile as sf
import torch
from scipy.signal import fftconvolve, lfilter, resample_poly

from feats import RATE, hpf_coeffs
from prep import DATA, pink

SEG = 4 * RATE
P_NO_TARGET = 0.3
P_INTERFERERS = (0.15, 0.6, 0.25)  # 0, 1, 2 interferers
ENROLL_FRAMES = (300, 3000)


def load48(path):
    x, sr = sf.read(path, dtype="float32")
    if sr == 16000:
        x = resample_poly(x, 3, 1).astype(np.float32)
    return x


def rms(x):
    return float(np.sqrt(np.mean(x**2) + 1e-12))


def active_rms(x, frame=4800):
    n = len(x) // frame
    if n == 0:
        return rms(x)
    e = np.sqrt(np.mean(x[: n * frame].reshape(n, frame) ** 2, 1) + 1e-12)
    top = e[e > e.max() * 0.1]
    return float(np.sqrt(np.mean(top**2))) if len(top) else rms(x)


def rir(rng):
    rt60 = rng.uniform(0.08, 0.6)
    n = int(rt60 * RATE)
    t = np.arange(n) / RATE
    h = rng.standard_normal(n).astype(np.float32) * np.exp(-6.9 * t / rt60).astype(np.float32)
    h *= 10 ** (-rng.uniform(3, 15) / 20) / (rms(h) * np.sqrt(n) + 1e-9)
    h[0] = 1.0
    return h


def shelf(x, rng):
    """Random mic coloration: low and high shelving within +-6 dB."""
    for hz, high in ((rng.uniform(150, 400), False), (rng.uniform(3000, 9000), True)):
        g = 10 ** (rng.uniform(-6, 6) / 40)
        w = 2 * np.pi * hz / RATE
        c, s = np.cos(w), np.sin(w) / np.sqrt(2)
        sq = 2 * np.sqrt(g) * s
        if high:
            b = [g * ((g + 1) + (g - 1) * c + sq), -2 * g * ((g - 1) + (g + 1) * c), g * ((g + 1) + (g - 1) * c - sq)]
            a = [(g + 1) - (g - 1) * c + sq, 2 * ((g - 1) - (g + 1) * c), (g + 1) - (g - 1) * c - sq]
        else:
            b = [g * ((g + 1) - (g - 1) * c + sq), 2 * g * ((g - 1) - (g + 1) * c), g * ((g + 1) - (g - 1) * c - sq)]
            a = [(g + 1) + (g - 1) * c + sq, -2 * ((g - 1) + (g + 1) * c), (g + 1) + (g - 1) * c - sq]
        x = lfilter(np.array(b) / a[0], np.array(a) / a[0], x)
    return x.astype(np.float32)


def synth_noise(n, rng):
    kind = rng.integers(4)
    if kind == 0:
        y = pink(n, rng)
    elif kind == 1:
        y = np.cumsum(rng.standard_normal(n)).astype(np.float32)
        y -= lfilter([1], [1, -0.999], y).astype(np.float32)
    elif kind == 2:
        t = np.arange(n) / RATE
        f = rng.choice([50.0, 60.0])
        y = sum(np.sin(2 * np.pi * f * h * t + rng.uniform(0, 6.28)) / h for h in range(1, 8)).astype(np.float32)
        y += 0.3 * pink(n, rng)
    else:
        y = 0.2 * pink(n, rng)
        for _ in range(rng.integers(5, 40)):
            i = rng.integers(0, n - 2400)
            y[i : i + 2400] += rng.standard_normal(2400).astype(np.float32) * np.exp(-np.arange(2400) / 200.0) * 3
    return y / (rms(y) + 1e-9)


class Mixer:
    def __init__(self, split, seed=0, seg=SEG):
        self.seg = seg
        prep = DATA / "prep"
        self.index = json.loads((prep / "index.json").read_text())[split]
        self.speakers = sorted(self.index)
        self.split = split
        self.prep = prep
        self.rng = np.random.default_rng(seed)
        self.pools = {}
        self.noises = None

    def pool(self, spk):
        if spk not in self.pools:
            self.pools[spk] = np.load(self.prep / f"enroll_{self.split}_{spk}.npy", mmap_mode="r")
        return self.pools[spk]

    def noise_bank(self):
        if self.noises is None:
            self.noises = [np.load(p, mmap_mode="r") for p in sorted((DATA / "demand").rglob("ch01.npy"))]
        return self.noises

    def segment(self, spk, n):
        if n > SEG:
            # Long segments: several sentences of the same speaker with short pauses between them.
            out, i = np.zeros(n, np.float32), int(self.rng.integers(0, RATE))
            while i < n:
                x = load48(self.rng.choice(self.index[spk]["target"]))[: n - i]
                out[i : i + len(x)] = x
                i += len(x) + int(self.rng.uniform(0.2, 1.5) * RATE)
            return out
        f = self.rng.choice(self.index[spk]["target"])
        x = load48(f)
        if len(x) >= n:
            i = self.rng.integers(0, len(x) - n + 1)
            return x[i : i + n]
        out = np.zeros(n, np.float32)
        i = self.rng.integers(0, n - len(x) + 1)
        out[i : i + len(x)] = x
        return out

    def turn(self, spk, n):
        """A voice that may talk for only part of the segment (turn-taking or full overlap)."""
        x = self.segment(spk, n)
        if n > SEG:
            # Several turns: the voice stops and starts again inside the segment.
            env = np.zeros(n, np.float32)
            for _ in range(int(self.rng.integers(1, 5))):
                a = int(self.rng.integers(0, n))
                env[a : a + int(self.rng.uniform(1, 8) * RATE)] = 1.0
            if self.rng.random() < 0.3:
                env[:] = 1.0
            k = np.hanning(4801).astype(np.float32)
            env = np.convolve(env, k / k.sum(), "same").astype(np.float32)
            return x * env
        if self.rng.random() < 0.4:
            a = self.rng.integers(0, n // 2)
            b = self.rng.integers(a + n // 4, n + 1)
            r = 2400
            env = np.zeros(n, np.float32)
            env[a:b] = 1.0
            up = np.linspace(0, 1, r, dtype=np.float32)
            env[a : a + r] = up[: len(env[a : a + r])]
            tail = env[max(a, b - r) : b]
            tail *= up[::-1][-len(tail) :] if len(tail) else tail
            x = x * env
        return x

    def enroll(self, spk):
        p = self.pool(spk)
        k = int(self.rng.integers(*ENROLL_FRAMES))
        if len(p) <= k:
            return p.astype(np.float32)
        i = self.rng.integers(0, len(p) - k + 1)
        return p[i : i + k].astype(np.float32)

    def sample(self):
        rng = self.rng
        spk = self.speakers[rng.integers(len(self.speakers))]
        others = [s for s in self.speakers if s != spk]
        has_target = rng.random() >= P_NO_TARGET
        target = self.turn(spk, self.seg) if has_target else np.zeros(self.seg, np.float32)
        target = fftconvolve(target, rir(rng))[:self.seg].astype(np.float32)
        ref = active_rms(target) if has_target else 10 ** (-30 / 20)
        if has_target:
            target *= 10 ** (rng.uniform(-35, -15) / 20) / ref
            ref = active_rms(target)
        n_int = rng.choice(3, p=P_INTERFERERS) if has_target else rng.choice([1, 2], p=[0.7, 0.3])
        interf = np.zeros(self.seg, np.float32)
        for _ in range(n_int):
            o = others[rng.integers(len(others))]
            y = fftconvolve(self.turn(o, self.seg), rir(rng))[:self.seg].astype(np.float32)
            sir = rng.uniform(-5, 10) if rng.random() < 0.75 else rng.uniform(10, 25)
            interf += y / (active_rms(y) + 1e-9) * ref * 10 ** (-sir / 20)
        bank = self.noise_bank()
        if bank and rng.random() < 0.6:
            nb = bank[rng.integers(len(bank))]
            i = rng.integers(0, len(nb) - self.seg)
            seg = np.array(nb[i : i + self.seg], np.float32)
            noise = seg / (rms(seg) + 1e-9)
        else:
            noise = synth_noise(self.seg, rng)
        noise = noise * ref * 10 ** (-rng.uniform(0, 35) / 20)
        g_mic = shelf(np.eye(1, 4096, 0, dtype=np.float32)[0], rng)
        parts = [fftconvolve(s, g_mic)[:self.seg].astype(np.float32) for s in (target, interf, noise)]
        peak = np.abs(parts[0] + parts[1] + parts[2]).max()
        if peak > 0.95:
            parts = [p * 0.95 / peak for p in parts]
        b, a = hpf_coeffs()
        parts = [lfilter(b, a, p).astype(np.float32) for p in parts]
        return {
            "target": parts[0],
            "interf": parts[1],
            "noise": parts[2],
            "enroll": self.enroll(spk),
            "has_target": float(has_target),
        }


class MixDataset(torch.utils.data.IterableDataset):
    def __init__(self, split, seed=0, length=None, seg=SEG):
        self.split, self.seed, self.length, self.seg = split, seed, length, seg

    def __iter__(self):
        info = torch.utils.data.get_worker_info()
        wid = info.id if info else 0
        m = Mixer(self.split, seed=self.seed * 1000 + wid + (os.getpid() if self.length is None else 0), seg=self.seg)
        n = 0
        while self.length is None or n < self.length:
            yield m.sample()
            n += 1


def collate(batch):
    k = max(len(b["enroll"]) for b in batch)
    enroll = np.zeros((len(batch), k, batch[0]["enroll"].shape[1]), np.float32)
    emask = np.zeros((len(batch), k), np.float32)
    for i, b in enumerate(batch):
        enroll[i, : len(b["enroll"])] = b["enroll"]
        emask[i, : len(b["enroll"])] = 1
    out = {key: torch.from_numpy(np.stack([b[key] for b in batch])) for key in ("target", "interf", "noise")}
    out["enroll"] = torch.from_numpy(enroll)
    out["emask"] = torch.from_numpy(emask)
    out["has_target"] = torch.tensor([b["has_target"] for b in batch])
    return out


class ThreadLoader:
    """Mixes in threads (numpy and scipy release the GIL). Worker processes thrash memory on macOS."""

    def __init__(self, split, batch, threads=8, seed=0, prefetch=3, seg=SEG):
        self.split, self.batch, self.seed, self.seg = split, batch, seed, seg
        self.pool = ThreadPoolExecutor(threads)
        self.local = threading.local()
        self.ids = itertools.count()
        self.q = queue.Queue(prefetch)
        threading.Thread(target=self._fill, daemon=True).start()

    def _sample(self):
        if not hasattr(self.local, "m"):
            self.local.m = Mixer(self.split, seed=self.seed * 1000 + next(self.ids), seg=self.seg)
        return self.local.m.sample()

    def _fill(self):
        while True:
            futs = [self.pool.submit(self._sample) for _ in range(self.batch)]
            self.q.put(collate([f.result() for f in futs]))

    def __iter__(self):
        while True:
            yield self.q.get()
