# Voice extraction (near mask)

The near/far rule in [HOW_IT_WORKS.md](HOW_IT_WORKS.md) decides *if* a hop
passes. When a far voice talks at the same time as the near voice, the gate is
open for the near voice, so the far voice passes too. The near mask lowers the
far voice inside near speech.

## How it works

```
noisy spectrum (0 to 8 kHz, 171 bins, last hops) ──► network ──► gain per bin (0..1)
```

- **Inputs.** Only the spectrum. The network has no voice embedding. It does
  not know who talks.
- **Network.** Every 10.7 ms hop, a causal recurrent network reads the log
  spectrum of the last hops: one input layer, 2 GRU layers, and an output layer
  that also sees the input layer. The weights file sets the sizes: up to 3 hops
  of input, up to 256 input units and up to 384 GRU units.
- **Output.** A gain for each frequency bin below 8 kHz: near 1 where near
  speech dominates, near 0 where far speech or noise dominates. Above 8 kHz,
  Clearly scales the denoiser gain by the mean gain of 5 to 8 kHz.
- **Level.** Clearly scales the input so the primary level is at about
  −20 dBFS (−6 to +24 dB of gain). A far voice then reaches the network at a
  lower level, so the network can use level and room sound together.
- **Floor and release.** The raw mask can drop the near voice for a few hops in
  the middle of a word. Clearly keeps each bin's gain at −10 dB or more, and
  lets the gain fall slowly. The floor follows the near decision. For near
  speech it is −10 dB. For far speech it gets lower with the far pass level, so
  a far voice gets the full mask.
- **Guard.** For 5 hops (about 53 ms) after a near voiced frame, the mask may
  shape the spectrum. It may not lower the whole frame by more than 4 dB. The
  guard also follows the near decision, so it does not protect a far voice.
- Speech detection and the near/far rule use the denoised signal, not the
  masked signal. The mask only shapes the output audio.

Added latency: none (the network is causal). One mask runs for each hop.
CPU: not measured yet.

If the weights are missing or do not match the layer shapes, Clearly runs
without the mask. The rest of the chain is the same.

## Use

Off by default until the trained weights are measured on real recordings. The
shipped weights are not trained: they lower the near voice by about 4 dB and cut
soft words. So the menu bar app and the web page do not offer the mask while
`EXTRACT_TRAINED` in `dsp/extract.h` is 0. For development, turn it on with
`--extract`.

```sh
clearly run                  # mask off
clearly run --extract        # mask on
```

## Training

The network is trained to keep near speech and to remove far speech. Each
training clip mixes a near talker, far talkers and noise in a simulated room.
The target is the near talker only. Clips with no near talker have silence as
the target. The room, distance and level ranges are in
[plan/near-talker-enhancement.md](../plan/near-talker-enhancement.md), section
5.4.

The training code is in [`train/`](../train/README.md). It uses LibriSpeech
(CC BY 4.0) speech and DEMAND (CC BY-SA 3.0) noise. The runtime is plain C: the
weights in `dsp/extract_weights.bin` are compiled into the binary, and
`make test` checks that the C output matches PyTorch.

## Measured

Not measured yet. The numbers for this network come after it is measured on
real recordings.

## Limits

- The network separates near from far by level and by room sound. Two voices
  at the same distance from the mic are both kept.
- A far voice that is louder at the mic than the near voice can be kept.
- The training rooms are simulated. A real room that differs much from them can
  give a weaker mask.
- It was trained on read speech at 16 kHz. Quality depends on how close your
  mic and room are to the training conditions.
