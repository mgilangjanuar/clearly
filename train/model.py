"""Causal near-voice mask network. The layer shapes and order must match dsp/extract.c."""

import torch
import torch.nn as nn
import torch.nn.functional as Fn

from feats import FEAT_BINS


class Affine(nn.Module):
    def __init__(self, n):
        super().__init__()
        self.scale = nn.Parameter(torch.ones(n))
        self.shift = nn.Parameter(torch.zeros(n))

    def forward(self, x):
        return x * self.scale + self.shift


class NearMask(nn.Module):
    """Noisy log feats [B, T, FEAT_BINS] -> mask [B, T, FEAT_BINS] in 0..1 that keeps the speech nearest the mic."""

    CTX = 3

    def __init__(self, hid=384, in_hid=256):
        super().__init__()
        self.inp = nn.Linear(FEAT_BINS * self.CTX, in_hid)
        self.a0 = Affine(in_hid)
        self.gru1 = nn.GRU(in_hid, hid, batch_first=True)
        self.a1 = Affine(hid)
        self.gru2 = nn.GRU(hid, hid, batch_first=True)
        self.a2 = Affine(hid)
        self.out = nn.Linear(hid + in_hid, FEAT_BINS)

    def forward(self, x, state=None):
        T = x.shape[1]
        xp = Fn.pad(x, (0, 0, self.CTX - 1, 0))
        x = torch.cat([xp[:, i : i + T] for i in range(self.CTX)], -1)
        h0 = self.a0(torch.tanh(self.inp(x)))
        s1, s2 = (None, None) if state is None else state
        h1, s1 = self.gru1(h0, s1)
        h2, s2 = self.gru2(self.a1(h1), s2)
        m = torch.sigmoid(self.out(torch.cat([self.a2(h2), h0], -1)))
        return m, (s1, s2)


def count(m):
    return sum(p.numel() for p in m.parameters())


if __name__ == "__main__":
    print("NearMask parameters", count(NearMask()))
