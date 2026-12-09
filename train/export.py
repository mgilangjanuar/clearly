"""Writes dsp/extract_weights.bin (version 3, fp16, order fixed by dsp/extract.c) and tests/extract_golden.bin."""

import argparse
import struct
from pathlib import Path

import numpy as np
import torch

from feats import BINS, log_feat
from model import NearMask

MAGIC = 0x57584C43
VERSION = 3
GOLDEN_MAGIC = 0x474E4C43
ROOT = Path(__file__).resolve().parent.parent


def tensors(net):
    out = [net.inp.weight, net.inp.bias, net.a0.scale, net.a0.shift]
    for g, a in ((net.gru1, net.a1), (net.gru2, net.a2)):
        out += [g.weight_ih_l0, g.weight_hh_l0, g.bias_ih_l0, g.bias_hh_l0, a.scale, a.shift]
    return out + [net.out.weight, net.out.bias]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ckpt", help="NearMask checkpoint")
    ap.add_argument("--out", default=str(ROOT / "dsp" / "extract_weights.bin"))
    ap.add_argument("--golden", default=str(ROOT / "tests" / "extract_golden.bin"))
    args = ap.parse_args()
    net = NearMask()
    net.load_state_dict(torch.load(args.ckpt, map_location="cpu")["net"])
    net.eval()
    # Round weights to fp16 so the golden vector uses exactly what C loads.
    with torch.no_grad():
        for t in tensors(net):
            t.copy_(t.half().float())
    with open(args.out, "wb") as f:
        f.write(struct.pack("<IIIII", MAGIC, VERSION, net.CTX, net.inp.out_features, net.gru1.hidden_size))
        for t in tensors(net):
            a = t.detach().numpy().astype(np.float16).ravel()
            f.write(struct.pack("<I", a.size))
            f.write(a.tobytes())
    rng = np.random.default_rng(3)
    T = 100
    noisy = (np.exp(rng.normal(0, 2, (T, BINS))) * 1e-3).astype(np.float32)
    with torch.no_grad():
        m, _ = net(log_feat(torch.from_numpy(noisy))[None])
    with open(args.golden, "wb") as f:
        f.write(struct.pack("<III", GOLDEN_MAGIC, T, BINS))
        f.write(noisy.tobytes())
        f.write(m[0].numpy().astype(np.float32).tobytes())
    print("wrote", args.out, Path(args.out).stat().st_size, "bytes; golden", args.golden)


if __name__ == "__main__":
    main()
