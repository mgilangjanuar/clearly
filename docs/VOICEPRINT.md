# Voiceprint

## Features

Every 10.7 ms hop, on the denoised spectrum:

- 24 MFCC (c1 to c24, 56 mel bands from 100 Hz to 12 kHz). c0 is dropped, so
  loudness doesn't matter.
- 24 causal deltas: `(c[t] - c[t-2]) / 2`.
- `4·log2(F0)` from the pitch tracker (normalised cross-correlation at 12 kHz).

Only *voiced* frames are scored or trained on. A frame counts as voiced when
pitch strength is at least 0.6 and the 300 to 3500 Hz SNR is at least 5 dB, for
3 consecutive frames.

## Profile (`.vp`)

A profile can be trained from several recordings, each reading a different text
(5 texts, in turn). Every recording is kept in `~/.clearly/voices/<name>.rec/`
(voiced frames near the speaker's level of that recording, plus the two frames
before each for the deltas; about 6 MB per 30 s of speech). Adding a recording
retrains on all of them: 75 % of each recording's voiced frames for training,
its last 25 % for calibration.

- **user GMM**: 8 diagonal components trained on the speaker.
- **impostor GMM**: 16 components trained on a synthetic cohort. The cohort is
  the speaker's own frames, changed in three ways:
  - vocal-tract-length warp (0.86 to 1.15), applied to the spectrum before the
    mel filterbank;
  - long-term timbre shift: random offsets on c1 to c10 of 0.5 to 1.2 times the
    speaker's own std;
  - F0 shift of ±0.08 to 0.35 octaves.

  Every impostor comes from the same recording, mic and room, so the channel is
  identical. The model learns *voice* differences, not microphone differences.
- **threshold**: the lower of the equal-error point (held-out speaker vs
  held-out synthetic impostors) and the speaker's 10th percentile. The scores
  being compared are smoothed exactly as at runtime (EMA, α = 0.06).

## Runtime score

```
score(frame) = max over allowed voices a of
               LL_a.user − max( LL_a.impostor, max over non-allowed voices o of LL_o.user ) − thr_a
```

The processor keeps a *confidence*: the running
mean of the score over the current utterance (up to the last ~0.5 s of voiced
speech), each frame weighted by its SNR so noisy frames count less. The pass
level is a smooth curve of that confidence:

```
pass = 1 / (1 + exp((center − confidence) / 0.5)),   center = --strictness − --hold
```

With the defaults the center is −2: your voice usually scores 0 to +2, other
voices −4 to −10. Single frames that dip (a noisy syllable, a word that sounds
less like you) barely move the mean, so your voice is not chopped. Output gain is
`floor + (1 − floor) · pass` while speech is active, ramped per sample.

Pauses keep the confidence but shrink its weight to ~6 frames, so after a pause
the next speaker is judged within a few frames; after ~3 s of silence it drifts
back to neutral (50 %).

## Background voices (near field)

You sit close to the mic, so other people in the room arrive quieter. The
processor tracks your speaking level as a running median, starting from the
profile's `level_db`. A voiced frame more than `--near` dB (default 12) below it
is *far*:

- it never feeds your confidence, so a quieter voice can't drag down your next word;
- it is judged on its own recent frames (a fast score EMA), and passes only while
  that EMA stays 2 above the center. The EMA starts just below neutral, or at your
  confidence when the far frame directly follows your speech (a word trailing off);
- 4 far frames in a row that don't score as you end the hangover, so a quieter
  voice right after you stops is cut within ~40 ms;
- far frames that do score as you slowly lower the tracked level, so speaking
  further from the mic than when you enrolled recovers on its own.

Enrollment applies the same rule: voiced frames more than 12 dB below the
median are dropped before training. `level_db` is the median of the kept frames.

## Measured on macOS TTS voices (author = Samantha)

The share of voiced frames that would pass:

| voice | enrolled? | passes |
|---|---|---|
| Samantha (author) | allowed | 99 % |
| Daniel, Fred, Ralph, Albert, Rishi (male) | no | 0 to 1 % |
| Kathy (female) | no | 0 % |
| Tessa (female) | no | 19 % |
| Moira (female) | no | 47 % |
| Karen (female, near-identical to Samantha) | no | 78 % |
| Karen | as a negative | ~0 % (e2e: −46 dB) |

Takeaway: unknown voices of a different gender or timbre are rejected. A voice
close to yours needs enrolling as a negative, or a higher `--strictness`. The
upgrade path is a neural speaker embedding: train it offline, then compile its
weights into C arrays.
