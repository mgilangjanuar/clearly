"""Builds NearMask weights from an old embedding-conditioned `large` checkpoint at a fixed embedding e (zero).

With e fixed, FiLM becomes scale = 1 + gamma(e), shift = beta(e), and the GRU embedding inputs become a bias.
"""

import argparse
from pathlib import Path

import torch
import torch.nn as nn
import torch.nn.functional as Fn

from feats import FEAT_BINS
from model import NearMask

EMB = 128


def convert(old, e):
    new = NearMask()
    ih, h = new.inp.out_features, new.gru1.hidden_size
    sd = {"inp.weight": old["ext.inp.weight"], "inp.bias": old["ext.inp.bias"],
          "out.weight": old["ext.out.weight"], "out.bias": old["ext.out.bias"]}
    for i in range(3):
        film = old[f"ext.film{i}.weight"] @ e + old[f"ext.film{i}.bias"]
        g, b = film.chunk(2)
        sd[f"a{i}.scale"], sd[f"a{i}.shift"] = 1 + g, b
    for name, n_in in (("gru1", ih), ("gru2", h)):
        w = old[f"ext.{name}.weight_ih_l0"]
        sd[f"{name}.weight_ih_l0"] = w[:, :n_in]
        sd[f"{name}.bias_ih_l0"] = old[f"ext.{name}.bias_ih_l0"] + w[:, n_in:] @ e
        sd[f"{name}.weight_hh_l0"] = old[f"ext.{name}.weight_hh_l0"]
        sd[f"{name}.bias_hh_l0"] = old[f"ext.{name}.bias_hh_l0"]
    new.load_state_dict({k: v.clone().float() for k, v in sd.items()})
    return new


def old_forward(old, x, e):
    """The removed embedding-conditioned forward pass, from its state dict, for the equality check."""
    ih, h = old["ext.inp.weight"].shape[0], old["ext.gru1.weight_hh_l0"].shape[1]
    grus = []
    for name, n_in in (("gru1", ih), ("gru2", h)):
        g = nn.GRU(n_in + EMB, h, batch_first=True)
        g.load_state_dict({k: old[f"ext.{name}.{k}"] for k in g.state_dict()})
        grus.append(g)
    T = x.shape[1]
    xp = Fn.pad(x, (0, 0, NearMask.CTX - 1, 0))
    x = torch.cat([xp[:, i : i + T] for i in range(NearMask.CTX)], -1)
    ee = e.expand(x.shape[0], T, -1)
    film = [(Fn.linear(e, old[f"ext.film{i}.weight"], old[f"ext.film{i}.bias"])).chunk(2, -1) for i in range(3)]
    h0 = torch.tanh(Fn.linear(x, old["ext.inp.weight"], old["ext.inp.bias"])) * (1 + film[0][0]) + film[0][1]
    h1, _ = grus[0](torch.cat([h0, ee], -1))
    h1 = h1 * (1 + film[1][0]) + film[1][1]
    h2, _ = grus[1](torch.cat([h1, ee], -1))
    h2 = h2 * (1 + film[2][0]) + film[2][1]
    return torch.sigmoid(Fn.linear(torch.cat([h2, h0], -1), old["ext.out.weight"], old["ext.out.bias"]))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("ckpt", help="old checkpoint with arch 'large'")
    ap.add_argument("--out", default="runs/near0.pt")
    args = ap.parse_args()
    ck = torch.load(args.ckpt, map_location="cpu")
    if ck.get("arch") != "large":
        raise SystemExit(f"expected arch 'large', got {ck.get('arch')!r}")
    old = {k: v.float() for k, v in ck["net"].items()}
    e = torch.zeros(EMB)
    net = convert(old, e).eval()
    x = torch.randn(4, 200, FEAT_BINS, generator=torch.Generator().manual_seed(0)) * 2
    with torch.no_grad():
        diff = (net(x)[0] - old_forward(old, x, e.view(1, 1, -1))).abs().max().item()
    print(f"max abs mask difference old vs new: {diff:.3e}")
    if diff >= 1e-5:
        raise SystemExit("conversion check failed")
    Path(args.out).parent.mkdir(parents=True, exist_ok=True)
    torch.save({"net": net.state_dict(), "arch": "near", "step": 0}, args.out)
    print("wrote", args.out)


if __name__ == "__main__":
    main()
