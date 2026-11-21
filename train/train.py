"""Joint training of the embedder and the extractor on MPS."""

import argparse
import math
import time
from pathlib import Path

import torch

from data import MixDataset, ThreadLoader, collate
from feats import FEAT_BINS, log_feat, stft
from model import Net

COMP = 0.3
ASYM = 1.0


def spectra(batch, dev):
    t, i, n = (batch[k].to(dev) for k in ("target", "interf", "noise"))
    S, I, Nz = (stft(x)[..., :FEAT_BINS] for x in (t, i, n))
    return S, I, Nz


def forward(net, batch, dev, delay=0):
    S, I, Nz = spectra(batch, dev)
    Y = S + I + Nz
    p = Y.abs() ** 2
    e = net.emb(batch["enroll"].to(dev), batch["emask"].to(dev))
    m, _ = net.ext(log_feat(p), e)
    if delay:
        # The mask at hop t is for hop t - delay: the network hears `delay` hops past the frame it shapes.
        T = m.shape[1]
        m = m[:, delay:]
        S, I, Nz, Y = (x[:, : T - delay] for x in (S, I, Nz, Y))
    return m, S, I, Nz, Y


def loss_fn(m, S, Y):
    est = (m * Y.abs() + 1e-8) ** COMP
    ref = (S.abs() + 1e-8) ** COMP
    d = est - ref
    return (d**2).mean() + ASYM * (torch.relu(-d) ** 2).mean()


@torch.no_grad()
def evaluate(net, batches, dev, delay=0):
    net.eval()
    acc = {"tgt": [0.0, 0.0], "ovl": [0.0, 0.0], "only": [0.0, 0.0], "noise": [0.0, 0.0]}
    for b in batches:
        m, S, I, Nz, Y = forward(net, b, dev, delay)
        s2, i2, n2 = S.abs() ** 2, I.abs() ** 2, Nz.abs() ** 2
        m2 = m**2
        has = b["has_target"].to(dev).bool()
        fe = s2.sum(-1)
        active = fe > fe.amax(1, keepdim=True) * 1e-3
        acc["tgt"][0] += (m2 * s2)[has].sum().item()
        acc["tgt"][1] += s2[has].sum().item()
        ovl = (active & has[:, None]).unsqueeze(-1)
        acc["ovl"][0] += (m2 * i2 * ovl).sum().item()
        acc["ovl"][1] += (i2 * ovl).sum().item()
        acc["only"][0] += (m2 * i2)[~has].sum().item()
        acc["only"][1] += i2[~has].sum().item()
        acc["noise"][0] += (m2 * n2).sum().item()
        acc["noise"][1] += n2.sum().item()
    net.train()
    return {k: 10 * math.log10((a + 1e-20) / (c + 1e-20)) for k, (a, c) in acc.items()}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--steps", type=int, default=30000)
    ap.add_argument("--batch", type=int, default=16)
    ap.add_argument("--lr", type=float, default=1e-3)
    ap.add_argument("--workers", type=int, default=8)
    ap.add_argument("--out", default="runs/v1")
    ap.add_argument("--resume", action="store_true")
    ap.add_argument("--train-split", default="train")
    ap.add_argument("--emb-init", default="")
    ap.add_argument("--freeze-emb", type=int, default=0, help="steps to keep the embedder fixed")
    ap.add_argument("--eval-every", type=int, default=1000)
    ap.add_argument("--delay", type=int, default=0, help="lookahead hops: the mask lags the input by this much")
    ap.add_argument("--seg", type=float, default=4.0, help="training segment length in seconds")
    ap.add_argument("--val-seg", type=float, default=4.0)
    ap.add_argument("--arch", default="v3", choices=["v3", "large"])
    ap.add_argument("--skip-delay", action="store_true", help="feed the output layer the delayed frame, not the newest")
    ap.add_argument("--init", default="", help="start from this checkpoint's weights with a fresh optimizer")
    ap.add_argument("--val-split", default="val")
    args = ap.parse_args()
    dev = torch.device("mps" if torch.backends.mps.is_available() else "cpu")
    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    net = Net(args.delay if args.skip_delay else 0, args.arch).to(dev)
    if args.init:
        net.load_state_dict(torch.load(args.init, map_location=dev)["net"])
    if args.emb_init:
        net.emb.load_state_dict(torch.load(args.emb_init, map_location=dev))
    opt = torch.optim.AdamW(
        [{"params": net.ext.parameters()}, {"params": net.emb.parameters(), "lr": args.lr * 0.1}],
        lr=args.lr, weight_decay=1e-4,
    )
    sched = torch.optim.lr_scheduler.OneCycleLR(opt, [args.lr, args.lr * 0.1], total_steps=args.steps, pct_start=0.03)
    step = 0
    if args.resume and (out / "last.pt").exists():
        ck = torch.load(out / "last.pt", map_location=dev)
        net.load_state_dict(ck["net"])
        opt.load_state_dict(ck["opt"])
        sched.load_state_dict(ck["sched"])
        step = ck["step"]
    val = list(
        torch.utils.data.DataLoader(MixDataset(args.val_split, seed=1, length=192, seg=int(args.val_seg * 48000)), batch_size=16, collate_fn=collate, num_workers=0)
    )
    dl = ThreadLoader(args.train_split, args.batch, threads=args.workers, seed=step + 7, seg=int(args.seg * 48000))
    t0, run = time.time(), 0.0
    for batch in dl:
        if step >= args.steps:
            break
        net.emb.requires_grad_(step >= args.freeze_emb)
        m, S, I, Nz, Y = forward(net, batch, dev, args.delay)
        loss = loss_fn(m, S, Y)
        opt.zero_grad()
        loss.backward()
        torch.nn.utils.clip_grad_norm_(net.parameters(), 3.0)
        opt.step()
        sched.step()
        step += 1
        run = 0.98 * run + 0.02 * loss.item() if step > 1 else loss.item()
        if step % 100 == 0:
            print(f"step {step} loss {run:.4f} {(time.time() - t0) / 100:.2f}s/step", flush=True)
            t0 = time.time()
        if step % args.eval_every == 0 or step == args.steps:
            r = evaluate(net, val, dev, args.delay)
            print(
                f"VAL step {step}: target {r['tgt']:+.2f} dB, interferer in overlap {r['ovl']:+.1f} dB, "
                f"interferer alone {r['only']:+.1f} dB, noise {r['noise']:+.1f} dB",
                flush=True,
            )
            ck = {"net": net.state_dict(), "opt": opt.state_dict(), "sched": sched.state_dict(), "step": step, "val": r,
                  "delay": args.delay, "arch": args.arch}
            torch.save(ck, out / "last.pt")


if __name__ == "__main__":
    main()
