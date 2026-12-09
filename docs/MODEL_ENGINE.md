# Model engine: one network instead of the gate

Note: the pipeline no longer uses a voice profile. Clearly now keeps the voice
nearest the mic, see [HOW_IT_WORKS.md](HOW_IT_WORKS.md). The results in this
file come from the earlier network that was conditioned on a voice embedding of
an enrolled voice. They are kept as an experiment record.

Status: on hold. Steps 1 and 3 ran; neither gets close to the silence a model
engine needs, so the gate pipeline in [HOW_IT_WORKS.md](HOW_IT_WORKS.md) stays.
The larger network from step 3 was the extractor inside it until the near mask
of [EXTRACT.md](EXTRACT.md) replaced it.

## Goal

One network gets your voice embedding and the mic audio. It outputs only the
allowed voices: your voice when you talk, silence when you don't. No speech
detector, near/far rule, speaker score or gate.

Keep: the high-pass filter, the leveler, the limiter, enrollment and the virtual
mic. Remove: the voice gate, the speaker check, the near/far rule and the
ceiling.

## Why the current extractor cannot do this alone

| limit | effect |
|---|---|
| causal, no lookahead | at a word onset it cannot tell yet who talks |
| magnitude mask, 0 to 8 kHz | about 3 dB between you and an overlapping voice; an ideal mask gets about 10 dB |
| 2 GRU layers, 192 units | little capacity for lookalike voices |
| an interferer alone is lowered by about 11 dB | not silent enough without a gate |

## Design

1. **Lookahead.** The mask for hop `t` comes out at hop `t + D`. The network hears
   `D` hops past the frame it shapes. Target: 200 to 300 ms (`D` = 20 to 28).
   The added delay is `D` hops of 10.7 ms. Today Clearly adds about 110 ms.
2. **Complex mask, full band.** Predict a complex ratio mask (or a magnitude mask
   and a phase correction) on all 513 bins, so the network can separate voices
   that share a bin.
3. **Larger network.** A convolutional encoder over the spectrum and a 2 to 3 layer
   GRU or a small dual-path block. Budget: under 2 ms of CPU for each 10.7 ms hop
   on an M-series Mac, in hand-written C like `dsp/extract.c`.
4. **Silence when you are silent.** Train with a high share of clips without the
   target (TV, coworkers, a second speaker near the mic) and penalize every output
   there. Today 30% of the clips have no target.
5. **Enrollment unchanged.** The voice profiles give the embedding. A stronger
   speaker encoder (ECAPA-style) is optional.

## Step 1 result

Fine-tuned from the shipped model for 4000 steps each (validation, LibriSpeech
speakers not seen in training):

| lookahead | target kept | interferer in overlap | interferer alone | noise |
|---|---|---|---|---|
| none (control) | −2.62 dB | −6.7 dB | −15.2 dB | −8.2 dB |
| 107 ms | −2.62 dB | −6.3 dB | −15.1 dB | −8.0 dB |
| 213 ms | −2.75 dB | −6.3 dB | −15.7 dB | −7.9 dB |
| 213 ms, skip carries the delayed frame | −2.85 dB | −6.7 dB | −15.3 dB | −8.2 dB |

Lookahead gives no gain on this network, so step 2 was skipped.

## Step 3 result

An ideal magnitude mask on the same validation data keeps the target at −0.1 dB,
cuts an overlapping voice by 10.3 dB and silences a voice talking alone. So the
mask type is not the limit. A 3.4 times larger network (`train.py --arch large`,
3 input frames, 2 GRU layers of 384 units, FiLM after every layer, 20000 steps):

| | target kept | interferer in overlap | interferer alone | noise |
|---|---|---|---|---|
| shipped before (v3) | −2.66 dB | −6.6 dB | −14.9 dB | −8.1 dB |
| large (v4) | −2.38 dB | −6.6 dB | −13.4 dB | −8.1 dB |
| ideal magnitude mask | −0.14 dB | −10.3 dB | silent | −8.8 dB |

More capacity alone closes little of the gap. On real calls v4 keeps your own
voice much better, so it replaced v3 inside the gate pipeline. A model engine
without a gate needs a voice talking alone near silence, and v4 leaves it at
−13 dB. Next suspects: the speaker embedding (a small MLP over single frames, 90%
top-1 on validation speakers) and the training data (one LibriSpeech subset,
read speech only).

## Delay

Meeting apps already add 100 to 300 ms of network delay. ITU-T G.114 asks for
under 150 ms one way, and 400 ms at most. So the target is 200 to 300 ms of added
delay, not 500 ms. Measure the gain of each extra hop of lookahead before we
choose.

## Plan

| step | what | result |
|---|---|---|
| 1 | Fine-tune the current extractor with `D` = 0, 10 and 20 hops (`train.py --delay`) | how much lookahead alone gains |
| 2 | Add a spectral delay line in `dsp/processor.c` and run the D model behind `--engine model` | listen and measure on real clips |
| 3 | New network: complex mask, full band, larger | separation near the ideal mask |
| 4 | More data: more speakers, TV and meeting audio, lookalike pairs, target-absent clips | silence without a gate |
| 5 | Make the model engine the default only when it wins on the checks below | |

## Checks

Run every candidate on the same inputs:

- `train.py` validation: target kept, interferer in overlap, interferer alone, noise.
- `make e2e`: the TTS scenarios, with the gate off for the model engine.
- Real clips from the web tester (raw and processed, 60 s): dropouts of 30 ms or
  more, speech frames cut by more than 10 dB, and words lost in speech-to-text.

## Risks

- A model fails as leaks or lost syllables, not as a rule we can tune. Keep the
  gate engine as the fallback until the model engine wins on real clips.
- A voice close to yours stays hard to separate.
- Training takes hours on an M4 (about 0.5 to 1.5 s for each step), so each design
  change is slow to test.
