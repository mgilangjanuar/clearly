"""Pretrains the embedder on speaker identification (cosine softmax) over the enrollment pools."""

import argparse
import json

import numpy as np
import torch
import torch.nn.functional as Fn

from model import Embedder
from prep import DATA


def pools(split):
    idx = json.loads((DATA / "prep" / "index.json").read_text())[split]
    return [np.load(DATA / "prep" / f"enroll_{split}_{s}.npy").astype(np.float32) for s in sorted(idx)]


def crop(p, rng, lo=200, hi=1500):
    k = int(rng.integers(lo, hi))
    if len(p) <= k:
        return p
    i = rng.integers(0, len(p) - k + 1)
    return p[i : i + k]


def batchify(xs):
    k = max(len(x) for x in xs)
    out = np.zeros((len(xs), k, xs[0].shape[1]), np.float32)
    mask = np.zeros((len(xs), k), np.float32)
    for i, x in enumerate(xs):
        out[i, : len(x)] = x
        mask[i, : len(x)] = 1
    return torch.from_numpy(out), torch.from_numpy(mask)


@torch.no_grad()
def identify(emb, val, rng):
    """Top-1 identification among val speakers: half of each pool enrolls, the other half queries."""
    a, b = [], []
    for p in val:
        h = len(p) // 2
        a.append(crop(p[:h], rng, 600, 601))
        b.append(crop(p[h:], rng, 300, 301))
    ea, eb = emb(*batchify(a)), emb(*batchify(b))
    return (eb @ ea.T).argmax(1).eq(torch.arange(len(val))).float().mean().item()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--steps", type=int, default=3000)
    ap.add_argument("--out", default="runs/emb.pt")
    args = ap.parse_args()
    torch.set_num_threads(2)
    train, val = pools("train"), pools("val")
    rng = np.random.default_rng(0)
    emb = Embedder()
    w = torch.nn.Parameter(torch.randn(len(train), 128) * 0.01)
    opt = torch.optim.Adam(list(emb.parameters()) + [w], 1e-3)
    for step in range(1, args.steps + 1):
        spk = rng.integers(0, len(train), 64)
        x, m = batchify([crop(train[s], rng) for s in spk])
        e = emb(x, m)
        cos = e @ Fn.normalize(w, dim=-1).T
        y = torch.from_numpy(spk).long()
        cos = cos - 0.2 * Fn.one_hot(y, len(train))
        loss = Fn.cross_entropy(30 * cos, y)
        opt.zero_grad()
        loss.backward()
        opt.step()
        if step % 250 == 0:
            emb.eval()
            acc = identify(emb, val, np.random.default_rng(1))
            emb.train()
            print(f"emb step {step} loss {loss.item():.3f} val top-1 {acc:.2f}", flush=True)
    torch.save(emb.state_dict(), args.out)


if __name__ == "__main__":
    main()
