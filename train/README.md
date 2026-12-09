# Training the near-voice mask

Offline only. Nothing here ships in the app. Design: [docs/EXTRACT.md](../docs/EXTRACT.md) and
[plan/near-talker-enhancement.md](../plan/near-talker-enhancement.md), section 5.4.

The network (`NearMask` in `model.py`) keeps the speech of the talker nearest the mic and
removes far speech and noise. It has no speaker input.

## Data

Put it in `~/clearly-data` (or set `CLEARLY_DATA`):

- LibriSpeech `train-clean-100`, `dev-clean`, `test-clean` from
  <https://www.openslr.org/12> (CC BY 4.0), extracted to `LibriSpeech/`.
- DEMAND 48 kHz scenes from <https://zenodo.org/records/1227121> (CC BY-SA 3.0).
  Keep only `ch01.wav` of each scene, in `demand/<SCENE>/ch01.wav`.

No real impulse-response set is used. All rooms are simulated by `rooms.py`.

## Mixtures

Each clip is in one simulated room with one mic (`rooms.py`, `data.py`):

- Room 3×3×2.4 m to 10×8×3.5 m, RT60 0.15 to 0.8 s. Image sources give the direct sound and
  the first 80 ms of reflections. A decaying-noise tail at the room's diffuse energy follows.
  Amplitude falls as 1/distance.
- Near talkers 0.05 to 0.7 m from the mic, far talkers 1 to 6 m.
- Target: the near talker through the direct sound and the first 50 ms of its response. Its
  later reverberation is in the mixture only.
- Far talker level: from the simulated distance, plus a loudness offset of ±6 dB. In 10% of
  clips, the far talkers are set 0 to 6 dB below the near talker.
- 30% of clips have no near talker (the target is silence). 5% have two near talkers.
- Each clip is scaled so a near talker in that room is at −35 to −15 dBFS. Clips with no near
  talker use the same scale, so far voices arrive at their natural lower level.
- DEMAND or synthetic noise, random mic colouring, 80 Hz high-pass.

## Full run

```sh
make lib                      # build/libclearly_dsp.dylib for clearly_dsp.py
cd train
uv sync
uv run python prep.py         # speaker index; only for a new data folder
uv run python rooms.py --rooms 4000    # room bank in ~/clearly-data/prep, about 3 GB, 3 min
uv run python convert_v5.py <old v5 checkpoint> --out runs/near0.pt
OMP_NUM_THREADS=1 uv run python train.py --init runs/near0.pt --seg 4 --batch 32 \
    --steps 12000 --lr 5e-4 --out runs/near4      # about 2 hours
OMP_NUM_THREADS=1 uv run python train.py --init runs/near4/last.pt --seg 16 --batch 8 \
    --steps 3000 --lr 2e-4 --out runs/near16      # long clips: the state learns the room, about 1.7 hours
uv run python export.py runs/near16/last.pt   # dsp/extract_weights.bin + tests/extract_golden.bin
cd .. && make test e2e
```

`convert_v5.py` turns the old embedding-conditioned checkpoint into a `NearMask` at a zero
embedding and prints the largest mask difference between the two (it must be under 1e-5).

Times are for an M4: 0.58 s for each step on 4 s clips, 2.0 s on 16 s clips. Keep the Mac
awake: sleep stops training. `--resume` continues from `<out>/last.pt`. Mixing runs in
threads: worker processes ran out of memory on a 24 GB Mac.

To measure a checkpoint without training: `uv run python train.py --init <ckpt> --steps 0`.

## Validation

`train.py` prints validation lines every 1000 steps, on 256 fixed clips (same seed, same
room bank and speakers) so runs compare:

- **target**: how much of the near voice is kept (closer to 0 dB is better).
- **far voice in overlap**: how much far speech is left while the near talker talks (lower is
  better).
- **far voice alone**: the same in clips with no near talker.
- **noise**: how much noise is left.

The same four numbers follow for each level gap between the near and far talkers (0 to 6, 6
to 12, over 12 dB) and for each RT60 range (under 0.3, 0.3 to 0.5, over 0.5 s).
