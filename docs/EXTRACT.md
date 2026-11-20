# Voice extraction

The speaker gate decides *if* a hop is yours. When someone else talks at the
same time as you, the gate is open for you, so their voice passes too. Voice
extraction removes that voice inside your speech.

## How it works

```
noisy spectrum (0 to 8 kHz, 171 bins) ──► extractor ──► gain per bin (0..1)
                                             ▲
your voice embedding (128 numbers) ──────────┘
```

- **Embedding.** When Clearly loads your voice, a small network reads every
  voiced frame of your enrollment recordings (`~/.clearly/voices/<name>.rec/`)
  and makes a 128-number summary of how you sound. You don't need to enroll
  again.
- **Extractor.** Every 10.7 ms hop, a causal recurrent network (2 GRU layers,
  conditioned on the embedding) reads the noisy spectrum. It gives a gain for each
  frequency bin below 8 kHz: near 1 where your voice dominates, near 0 where
  another voice or noise dominates. Above 8 kHz, Clearly scales the denoiser
  gain by the mean gain of 5 to 8 kHz.
- **Level.** The network was trained on voices at −35 to −15 dBFS. Clearly
  scales its input to your voice at about −20 dBFS, so a quiet mic still gets a
  full mask.
- **Floor and release.** The raw mask sometimes drops your own voice for 30 to
  300 ms in the middle of a word. Clearly keeps each bin's gain at −10 dB or
  more, and lets it fall over about 80 ms. A real call replay had 7 such dropouts
  before and none after.
- **Several allowed voices.** Each one gets its own mask, and Clearly keeps the
  largest gain of all of them.
- The speaker gate still runs after extraction, on the extracted voice.

Added latency: none (the network is causal). CPU: about 0.1 ms per hop on an
M-series Mac.

## Use

On by default whenever an allowed voice has enrollment recordings. Turn it off
with `--no-extract`, the menu bar app (Settings, "Remove other voices that talk
over you") or the web page's live test, for example if your quiet speech gets cut.

```sh
clearly run                  # extraction on
clearly run --no-extract     # extraction off
```

## Measured

Raw network, before the floor and release. On LibriSpeech test speakers that training never saw (one target, 0 to 2 other
voices, noise, room):

| | kept |
|---|---|
| your voice | −2.3 dB |
| another voice, overlapping yours | −5.2 dB |
| another voice, talking alone | −11 dB |

So inside your speech, other voices drop about 3 dB below you. A perfect
per-bin mask reaches about 10 dB on the same data, so there is room to improve
with more training. In `make e2e`, with the floor and release, extraction lowers an unenrolled
male TTS voice talking alone by 10.6 dB, and overlap SDR improves 2.3 dB. The
speaker gate removes a voice talking alone. A lookalike female TTS voice
is not separated.

## Training

The weights in `dsp/extract_weights.bin` are trained offline with the code in
[`train/`](../train/README.md), on LibriSpeech (CC BY 4.0) speech and DEMAND
(CC BY-SA 3.0) noise. The runtime is plain C: the weights are compiled into the
binary, and `make test` checks that the C output matches PyTorch.

## Limits

- It separates voices by how they sound. Two voices that sound very alike
  separate less well.
- Your consonants ("s", "t", "f") carry little of your voice identity. Some
  background noise at the same time can stay.
- It was trained on read speech at 16 kHz. Quality depends on how close your
  mic and room are to the training conditions.
