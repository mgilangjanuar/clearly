"""Trains the near-voice mask network on MPS."""

import argparse
import math
import time
from pathlib import Path

import numpy as np
import torch

from data import PARTS, MixDataset, ThreadLoader, collate
from feats import FEAT_BINS, log_feat, stft
from model import NearMask

COMP = 0.3
VAL_CLIPS = 256
VAL_SEED = 1
GAP_BUCKETS = (("gap 0-6 dB", 0, 6), ("gap 6-12 dB", 6, 12), ("gap >12 dB", 12, math.inf))
RT60_BUCKETS = (("rt60 <0.3 s", 0, 0.3), ("rt60 0.3-0.5 s", 0.3, 0.5), ("rt60 >0.5 s", 0.5, math.inf))


def forward(net, batch, dev):
    S, L, F, N = (stft(batch[k].to(dev))[..., :FEAT_BINS] for k in PARTS)
    Y = S + L + F + N
    m, _ = net(log_feat(Y.abs() ** 2))
    return m, S, F, N, Y


def loss_fn(m, S, Y, asym):
    est = (m * Y.abs() + 1e-8) ** COMP
    ref = (S.abs() + 1e-8) ** COMP
    d = est - ref
    return (d**2).mean() + asym * (torch.relu(-d) ** 2).mean()


@torch.no_grad()
def evaluate(net, batches, dev):
    """Energy kept for each clip: target, far voice in overlap, far voice alone, noise (numerator, denominator)."""
    net.eval()
    rows, gaps, rt60s = [], [], []
    for b in batches:
        m, S, F, N, _ = forward(net, b, dev)
        m2, s2, f2, n2 = m**2, S.abs() ** 2, F.abs() ** 2, N.abs() ** 2
        has = b["has_near"].to(dev).bool()
        fe = s2.sum(-1)
        ovl = ((fe > fe.amax(1, keepdim=True) * 1e-3) & has[:, None]).unsqueeze(-1)
        alone = (~has).float()[:, None, None]
        cols = [m2 * s2, s2, m2 * f2 * ovl, f2 * ovl, m2 * f2 * alone, f2 * alone, m2 * n2, n2]
        rows.append(torch.stack([c.sum((1, 2)) for c in cols], 1).cpu().double())
        gaps.append(b["gap_db"])
        rt60s.append(b["rt60"])
    net.train()
    return torch.cat(rows).numpy(), torch.cat(gaps).numpy(), torch.cat(rt60s).numpy()


def summary(rows, sel):
    s = rows[sel].sum(0)
    return [10 * math.log10((s[i] + 1e-20) / s[i + 1]) if s[i + 1] > 0 else float("nan") for i in (0, 2, 4, 6)]


def val_lines(step, rows, gaps, rt60s):
    def fmt(v, prec):
        return "n/a" if math.isnan(v) else f"{v:+.{prec}f} dB"

    def line(name, sel):
        t, o, a, n = summary(rows, sel)
        return (f"VAL step {step} {name} (n={int(sel.sum())}): target {fmt(t, 2)}, far voice in overlap {fmt(o, 1)}, "
                f"far voice alone {fmt(a, 1)}, noise {fmt(n, 1)}")

    out = [line("all", np.ones(len(rows), bool))]
    out += [line(name, (gaps >= lo) & (gaps < hi)) for name, lo, hi in GAP_BUCKETS]
    out += [line(name, (rt60s >= lo) & (rt60s < hi)) for name, lo, hi in RT60_BUCKETS]
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--init", default="", help="NearMask checkpoint to start from, with a fresh optimizer")
    ap.add_argument("--seg", type=float, default=4.0, help="training clip length in seconds")
    ap.add_argument("--steps", type=int, default=30000, help="0: validate --init only")
    ap.add_argument("--batch", type=int, default=16)
    ap.add_argument("--lr", type=float, default=1e-3)
    ap.add_argument("--asym", type=float, default=2.0, help="extra loss weight when the target is cut")
    ap.add_argument("--workers", type=int, default=8)
    ap.add_argument("--eval-every", type=int, default=1000)
    ap.add_argument("--out", default="runs/near")
    ap.add_argument("--resume", action="store_true")
    args = ap.parse_args()
    dev = torch.device("mps" if torch.backends.mps.is_available() else "cpu")
    net = NearMask().to(dev)
    if args.init:
        net.load_state_dict(torch.load(args.init, map_location=dev)["net"])
    val = list(torch.utils.data.DataLoader(MixDataset("val", seed=VAL_SEED, length=VAL_CLIPS), batch_size=16,
                                           collate_fn=collate, num_workers=0))
    if args.steps == 0:
        for s in val_lines(0, *evaluate(net, val, dev)):
            print(s, flush=True)
        return
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    opt = torch.optim.AdamW(net.parameters(), lr=args.lr, weight_decay=1e-4)
    sched = torch.optim.lr_scheduler.OneCycleLR(opt, args.lr, total_steps=args.steps, pct_start=0.03)
    step = 0
    if args.resume and (out / "last.pt").exists():
        ck = torch.load(out / "last.pt", map_location=dev)
        net.load_state_dict(ck["net"])
        opt.load_state_dict(ck["opt"])
        sched.load_state_dict(ck["sched"])
        step = ck["step"]
    dl = ThreadLoader("train", args.batch, threads=args.workers, seed=step + 7, seg=int(args.seg * 48000))
    t0, run, n_timed = time.time(), 0.0, 0
    for batch in dl:
        if step >= args.steps:
            break
        m, S, _, _, Y = forward(net, batch, dev)
        loss = loss_fn(m, S, Y, args.asym)
        opt.zero_grad()
        loss.backward()
        torch.nn.utils.clip_grad_norm_(net.parameters(), 3.0)
        opt.step()
        sched.step()
        step += 1
        n_timed += 1
        run = 0.98 * run + 0.02 * loss.item() if step > 1 else loss.item()
        if step % 100 == 0 or step == args.steps:
            print(f"step {step} loss {run:.4f} {(time.time() - t0) / n_timed:.2f}s/step", flush=True)
            t0, n_timed = time.time(), 0
        if step % args.eval_every == 0 or step == args.steps:
            rows, gaps, rt60s = evaluate(net, val, dev)
            for s in val_lines(step, rows, gaps, rt60s):
                print(s, flush=True)
            ck = {"net": net.state_dict(), "opt": opt.state_dict(), "sched": sched.state_dict(), "step": step,
                  "val": summary(rows, np.ones(len(rows), bool)), "arch": "near"}
            torch.save(ck, out / "last.pt")


if __name__ == "__main__":
    main()
