"""Speaker embedder + causal mask extractor. The layer shapes must match dsp/extract.c."""

import torch
import torch.nn as nn
import torch.nn.functional as Fn

from feats import FEAT_BINS

EMB = 128
HID = 192
IN_HID = 128
EMB_HID = 256


class Embedder(nn.Module):
    """Enrollment frames [B, T, FEAT_BINS] (log feats of denoised voiced frames) -> unit vector [B, EMB]."""

    def __init__(self):
        super().__init__()
        self.l1 = nn.Linear(FEAT_BINS, EMB_HID)
        self.l2 = nn.Linear(EMB_HID, EMB_HID)
        self.out = nn.Linear(2 * EMB_HID, EMB)

    def forward(self, x, mask=None):
        h = Fn.relu(self.l2(Fn.relu(self.l1(x))))
        if mask is None:
            mask = torch.ones(h.shape[:2], device=h.device)
        m = mask.unsqueeze(-1)
        n = m.sum(1).clamp_min(1.0)
        mean = (h * m).sum(1) / n
        var = ((h - mean.unsqueeze(1)) ** 2 * m).sum(1) / n
        e = self.out(torch.cat([mean, torch.sqrt(var + 1e-5)], -1))
        return Fn.normalize(e, dim=-1)


class Extractor(nn.Module):
    """Noisy log feats [B, T, FEAT_BINS] + embedding [B, EMB] -> mask [B, T, FEAT_BINS] in 0..1."""

    def __init__(self, delay=0):
        super().__init__()
        self.delay = delay
        self.inp = nn.Linear(FEAT_BINS, IN_HID)
        self.gru1 = nn.GRU(IN_HID + EMB, HID, batch_first=True)
        self.gru2 = nn.GRU(HID + EMB, HID, batch_first=True)
        self.out = nn.Linear(HID + IN_HID, FEAT_BINS)
        self.film0 = nn.Linear(EMB, 2 * IN_HID)
        self.film1 = nn.Linear(EMB, 2 * HID)

    def forward(self, x, e, state=None):
        T = x.shape[1]
        ee = e.unsqueeze(1).expand(-1, T, -1)
        g0, b0 = self.film0(e).unsqueeze(1).chunk(2, -1)
        g1, b1 = self.film1(e).unsqueeze(1).chunk(2, -1)
        h0 = torch.tanh(self.inp(x)) * (1 + g0) + b0
        s1, s2 = (None, None) if state is None else state
        h1, s1 = self.gru1(torch.cat([h0, ee], -1), s1)
        h1 = h1 * (1 + g1) + b1
        h2, s2 = self.gru2(torch.cat([h1, ee], -1), s2)
        # The skip carries the frame the mask is for, delay hops back.
        skip = Fn.pad(h0, (0, 0, self.delay, 0))[:, :T] if self.delay else h0
        m = torch.sigmoid(self.out(torch.cat([h2, skip], -1)))
        return m, (s1, s2)


class ExtractorL(nn.Module):
    """Larger extractor: CTX stacked input frames, wider GRUs, FiLM after every layer. Same inputs and output."""

    CTX = 3

    def __init__(self, hid=384, in_hid=256):
        super().__init__()
        self.inp = nn.Linear(FEAT_BINS * self.CTX, in_hid)
        self.gru1 = nn.GRU(in_hid + EMB, hid, batch_first=True)
        self.gru2 = nn.GRU(hid + EMB, hid, batch_first=True)
        self.out = nn.Linear(hid + in_hid, FEAT_BINS)
        self.film0 = nn.Linear(EMB, 2 * in_hid)
        self.film1 = nn.Linear(EMB, 2 * hid)
        self.film2 = nn.Linear(EMB, 2 * hid)

    def forward(self, x, e, state=None):
        T = x.shape[1]
        xp = Fn.pad(x, (0, 0, self.CTX - 1, 0))
        x = torch.cat([xp[:, i : i + T] for i in range(self.CTX)], -1)
        ee = e.unsqueeze(1).expand(-1, T, -1)
        g0, b0 = self.film0(e).unsqueeze(1).chunk(2, -1)
        g1, b1 = self.film1(e).unsqueeze(1).chunk(2, -1)
        g2, b2 = self.film2(e).unsqueeze(1).chunk(2, -1)
        h0 = torch.tanh(self.inp(x)) * (1 + g0) + b0
        s1, s2 = (None, None) if state is None else state
        h1, s1 = self.gru1(torch.cat([h0, ee], -1), s1)
        h1 = h1 * (1 + g1) + b1
        h2, s2 = self.gru2(torch.cat([h1, ee], -1), s2)
        h2 = h2 * (1 + g2) + b2
        m = torch.sigmoid(self.out(torch.cat([h2, h0], -1)))
        return m, (s1, s2)


class Net(nn.Module):
    def __init__(self, delay=0, arch="v3"):
        super().__init__()
        self.emb = Embedder()
        self.ext = ExtractorL() if arch == "large" else Extractor(delay)


def count(m):
    return sum(p.numel() for p in m.parameters())


if __name__ == "__main__":
    for a in ("v3", "large"):
        n = Net(arch=a)
        print(a, "embedder", count(n.emb), "extractor", count(n.ext), "total", count(n))
