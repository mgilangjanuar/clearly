"""On-the-fly mixtures in one simulated room: near talkers (the target), far talkers, noise, mic colouring."""

import itertools
import json
import os
import queue
import threading
from concurrent.futures import ThreadPoolExecutor

import numpy as np
import soundfile as sf
import torch
from scipy.signal import fftconvolve, lfilter, resample_poly

from feats import RATE, hpf_coeffs
from prep import DATA, pink, speaker_files
from rooms import Rooms

SEG = 4 * RATE
EARLY = int(0.05 * RATE)
P_NO_NEAR = 0.3
P_TWO_NEAR = 0.05
P_FAR = (0.15, 0.6, 0.25)  # 0, 1, 2 far talkers with a near talker
P_FAR_ALONE = (0.7, 0.3)  # 1, 2 far talkers without one
P_FORCE_GAP = 0.1
NEAR_DBFS = (-35.0, -15.0)
LOUDNESS_DB = 6.0
FORCED_GAP_DB = (0.0, 6.0)
NOISE_DB = (0.0, 35.0)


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


def conv(x, h, n):
    return fftconvolve(x, h)[:n].astype(np.float32)


class Mixer:
    def __init__(self, split, seed=0, seg=SEG):
        self.seg = seg
        index = json.loads((DATA / "prep" / "index.json").read_text())[split]
        self.files = {s: speaker_files(e) for s, e in index.items()}
        self.speakers = sorted(self.files)
        self.rooms = Rooms(split)
        self.rng = np.random.default_rng(seed)
        self.noises = None

    def noise_bank(self):
        if self.noises is None:
            self.noises = [np.load(p, mmap_mode="r") for p in sorted((DATA / "demand").rglob("ch01.npy"))]
        return self.noises

    def segment(self, spk, n):
        files = self.files[spk]
        if n > SEG:
            # Long segments: several sentences of the same speaker with short pauses between them.
            out, i = np.zeros(n, np.float32), int(self.rng.integers(0, RATE))
            while i < n:
                x = load48(files[self.rng.integers(len(files))])[: n - i]
                out[i : i + len(x)] = x
                i += len(x) + int(self.rng.uniform(0.2, 1.5) * RATE)
            return out
        x = load48(files[self.rng.integers(len(files))])
        if len(x) >= n:
            i = self.rng.integers(0, len(x) - n + 1)
            return x[i : i + n]
        out = np.zeros(n, np.float32)
        i = self.rng.integers(0, n - len(x) + 1)
        out[i : i + len(x)] = x
        return out

    def turn(self, spk, n):
        """A voice that may talk for only part of the segment (turn-taking or full overlap). Unit active level."""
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
            x = x * np.convolve(env, k / k.sum(), "same").astype(np.float32)
        elif self.rng.random() < 0.4:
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
        x = lfilter(*hpf_coeffs(), x).astype(np.float32)
        return x / (active_rms(x) + 1e-9)

    def sample(self):
        rng, n = self.rng, self.seg
        bank = self.rooms
        r = bank.rooms[rng.integers(len(bank))]
        near_ids, far_ids = rng.permutation(r["near"]), rng.permutation(r["far"])
        u = rng.random()
        n_near = 0 if u < P_NO_NEAR else 2 if u < P_NO_NEAR + P_TWO_NEAR else 1
        n_far = rng.choice(3, p=P_FAR) if n_near else 1 + rng.choice(2, p=P_FAR_ALONE)
        spk = [self.speakers[i] for i in rng.choice(len(self.speakers), n_near + n_far, replace=False)]
        # Unit-level speech through h has an active level of about |h|; clips with no near talker use the same scale.
        h_ref, _ = bank.rir(near_ids[0])
        level = 10 ** (rng.uniform(*NEAR_DBFS) / 20)
        g = level / float(np.linalg.norm(h_ref))
        target, late = np.zeros(n, np.float32), np.zeros(n, np.float32)
        for k in range(n_near):
            h, n_dir = bank.rir(near_ids[k])
            s = self.turn(spk[k], n) * g * (10 ** (rng.uniform(-LOUDNESS_DB, LOUDNESS_DB) / 20) if k else 1.0)
            early = conv(s, h[: n_dir + EARLY], n)
            target += early
            late += conv(s, h, n) - early
        near_level = active_rms(target + late) if n_near else level
        far = np.zeros(n, np.float32)
        for k in range(n_far):
            h, _ = bank.rir(far_ids[k])
            far += conv(self.turn(spk[n_near + k], n), h, n) * g * 10 ** (rng.uniform(-LOUDNESS_DB, LOUDNESS_DB) / 20)
        gap = float("nan")
        if n_far:
            if rng.random() < P_FORCE_GAP:
                far *= near_level * 10 ** (-rng.uniform(*FORCED_GAP_DB) / 20) / (active_rms(far) + 1e-12)
            gap = 20 * np.log10(near_level / (active_rms(far) + 1e-12))
        bank_n = self.noise_bank()
        if bank_n and rng.random() < 0.6:
            nb = bank_n[rng.integers(len(bank_n))]
            i = rng.integers(0, len(nb) - n)
            seg = np.array(nb[i : i + n], np.float32)
            noise = seg / (rms(seg) + 1e-9)
        else:
            noise = synth_noise(n, rng)
        noise = noise * level * 10 ** (-rng.uniform(*NOISE_DB) / 20)
        g_mic = shelf(np.eye(1, 4096, 0, dtype=np.float32)[0], rng)
        parts = [conv(p, g_mic, n) for p in (target, late, far, noise)]
        peak = np.abs(sum(parts)).max()
        if peak > 0.95:
            parts = [p * 0.95 / peak for p in parts]
        b, a = hpf_coeffs()
        parts = [lfilter(b, a, p).astype(np.float32) for p in parts]
        return {
            "target": parts[0],
            "late": parts[1],
            "far": parts[2],
            "noise": parts[3],
            "has_near": float(n_near > 0),
            "gap_db": gap,
            "rt60": r["rt60"],
        }


PARTS = ("target", "late", "far", "noise")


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
    out = {k: torch.from_numpy(np.stack([b[k] for b in batch])) for k in PARTS}
    for k in ("has_near", "gap_db", "rt60"):
        out[k] = torch.tensor([b[k] for b in batch], dtype=torch.float32)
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
