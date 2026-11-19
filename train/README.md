# Training the voice extractor

Offline only. Nothing here ships in the app. Design: [docs/EXTRACT.md](../docs/EXTRACT.md).

## Data (about 8 GB)

Put it in `~/clearly-data` (or set `CLEARLY_DATA`):

- LibriSpeech `train-clean-100`, `dev-clean`, `test-clean` from
  <https://www.openslr.org/12> (CC BY 4.0), extracted to `LibriSpeech/`.
- DEMAND 48 kHz scenes from <https://zenodo.org/records/1227121> (CC BY-SA 3.0).
  Keep only `ch01.wav` of each scene, in `demand/<SCENE>/ch01.wav`.

## Steps

```sh
make lib                      # build/libclearly_dsp.dylib: training uses the runtime's own spectra
cd train
uv sync
uv run python prep.py         # speaker index + enrollment pools (runs the C denoiser)
uv run python pretrain_emb.py --steps 3000 --out runs/emb.pt   # speaker ID pretraining, CPU
OMP_NUM_THREADS=1 uv run python train.py --batch 32 --steps 14000 \
    --emb-init runs/emb.pt --freeze-emb 3000 --out runs/v3
uv run python export.py runs/v3/last.pt   # dsp/extract_weights.bin + tests/extract_golden.bin
cd .. && make test e2e
```

The shipped weights took about 2.5 hours on an M4 (0.5 s per step). Mixing runs in
threads: worker processes ran out of memory on a 24 GB Mac.

`train.py` prints a validation line every 1000 steps:

- **target**: how much of the enrolled voice is kept (closer to 0 dB is better).
- **interferer in overlap**: how much of the other voices is left while the
  target talks (lower is better).
- **interferer alone**: the same while only other voices talk.
- **noise**: how much noise is left.
