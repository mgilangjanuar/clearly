"""Writes dsp/extract_weights.bin (fp16, order fixed by dsp/extract.c) and a golden test vector."""

import argparse
import struct
from pathlib import Path

import numpy as np
import torch

from feats import BINS, log_feat
from model import Net

MAGIC = 0x57584C43
ROOT = Path(__file__).resolve().parent.parent


def tensors(net):
    e, x = net.emb, net.ext
    out = []
    for lin in (e.l1, e.l2, e.out, x.inp):
        out += [lin.weight, lin.bias]
    for g in (x.gru1, x.gru2):
        out += [g.weight_ih_l0, g.weight_hh_l0, g.bias_ih_l0, g.bias_hh_l0]
    out += [x.out.weight, x.out.bias]
    out += [x.film0.weight, x.film0.bias, x.film1.weight, x.film1.bias]
    if hasattr(x, "film2"):
        out += [x.film2.weight, x.film2.bias]
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ckpt")
    ap.add_argument("--out", default=str(ROOT / "dsp" / "extract_weights.bin"))
    ap.add_argument("--golden", default=str(ROOT / "tests" / "extract_golden.bin"))
    args = ap.parse_args()
    ck = torch.load(args.ckpt, map_location="cpu")
    arch = ck.get("arch", "v3")
    net = Net(arch=arch)
    net.load_state_dict(ck["net"])
    net.eval()
    # Round weights to fp16 so the golden vector uses exactly what C loads.
    with torch.no_grad():
        for t in tensors(net):
            t.copy_(t.half().float())
    with open(args.out, "wb") as f:
        if arch == "v3":
            f.write(struct.pack("<II", MAGIC, 1))
        else:
            x = net.ext
            f.write(struct.pack("<IIIIII", MAGIC, 2, x.CTX, x.inp.out_features, x.gru1.hidden_size, 1))
        for t in tensors(net):
            a = t.detach().numpy().astype(np.float16).ravel()
            f.write(struct.pack("<I", a.size))
            f.write(a.tobytes())
    rng = np.random.default_rng(3)
    T_ENR, T = 200, 50
    enroll = (np.exp(rng.normal(0, 2, (T_ENR, BINS))) * 1e-3).astype(np.float32)
    noisy = (np.exp(rng.normal(0, 2, (T, BINS))) * 1e-3).astype(np.float32)
    with torch.no_grad():
        e = net.emb(log_feat(torch.from_numpy(enroll))[None])
        m, _ = net.ext(log_feat(torch.from_numpy(noisy))[None], e)
    with open(args.golden, "wb") as f:
        f.write(struct.pack("<III", T_ENR, T, BINS))
        f.write(enroll.tobytes())
        f.write(noisy.tobytes())
        f.write(e[0].numpy().astype(np.float32).tobytes())
        f.write(m[0].numpy().astype(np.float32).tobytes())
    print("wrote", args.out, Path(args.out).stat().st_size, "bytes; golden", args.golden)


if __name__ == "__main__":
    main()
