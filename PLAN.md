# Clearly: author-only virtual microphone for macOS

## Goal

A virtual input device, **Clearly Microphone**, that meeting apps (Zoom, Meet, Teams,
Slack) select like any mic. It carries only the enrolled author's voice: loud noise,
background sounds and other people are removed before the meeting app hears them.
The user picks which real microphone feeds it, as Krisp does.

Constraint: everything is built from scratch in C. No BlackHole, libASPL, RNNoise,
WebRTC, Krisp SDK or ML runtime. Only Apple system frameworks (CoreAudio,
CoreFoundation) are linked.

## Architecture

```
 physical mic ──HAL IOProc──► clearly (CLI, user space)
 (RØDE, built-in, …)          │ channel pick → adaptive resampler → 48 kHz mono
                              │ DSP chain (see below)
                              │ SPSC ring + drift control
                              ▼
                       "Clearly Feed" (hidden output device) ──┐
                                                               │ shared ring inside
 ClearlyMic.driver  (AudioServerPlugIn loaded by coreaudiod)   │ the driver, one
                                                               │ host-time clock
 meeting app ◄── "Clearly Microphone" (visible input device) ◄─┘
```

- **Driver** (`driver/`): AudioServerPlugIn bundle in plain C. Publishes two devices
  that share one host-time clock and one ring buffer: a visible input-only
  *Clearly Microphone* and a hidden output-only *Clearly Feed*. The CLI writes to
  the feed; whatever is written appears on the mic. The mic reads silence when the
  CLI is not running. 48 kHz, mono, float32.
- **CLI** (`cli/`): picks the physical mic, runs the DSP in the input IOProc, and
  plays the result into Clearly Feed. It handles any input rate, channel count and
  clock drift. It also enrolls voices and processes WAV files offline.
- **DSP** (`dsp/`), all hand-written:
  1. 80 Hz high-pass biquad
  2. STFT (N=1024, hop 512, sqrt-Hann WOLA) with a radix-2 FFT
  3. Noise PSD by minimum statistics; decision-directed Wiener gain with a floor
     (`--suppress`). This removes stationary noise such as fans, hum and room tone.
  4. Voicing: normalised cross-correlation pitch strength on the denoised signal,
     band-limited and decimated
  5. Speaker check: 24 MFCC, 24 deltas and log-F0 per frame, scored against
     diagonal GMM voice profiles
  6. Gate: open only for voiced, author-matching frames, with lookahead and
     hangover. Floor `--floor` dB when closed. Everything that is not the author
     talking is gated: keyboard, claps, dogs, TV, other people.
  7. Loud-noise ceiling: unvoiced frames louder than the author's own speech level
     are clamped. This catches slams and clatter that land during speech.
  8. Peak limiter

## Voice profiles (multiple voices)

- `clearly enroll --name <who>` records about 30 s of reading. It can also take
  `--wav` to enroll from a file. It trains:
  - a user GMM (8 components) on that voice;
  - a synthetic impostor GMM (16 components) built from copies of the same speech
    with the vocal-tract length warped, the timbre shifted (low-order cepstra) and
    the pitch shifted. This approximates other speakers without shipping any
    external data, and keeps the channel identical.
  - a threshold calibrated on held-out speech vs the warped impostors.
- Profiles live in `~/.clearly/voices/<name>.vp`. You can enroll any number.
- `clearly allow <a,b>` chooses which profiles pass. Every other enrolled profile
  becomes an explicit negative model. Enroll a colleague, partner or TV voice and
  Clearly actively rejects it:
  `score = max_allowed[ LL(user) − max(LL(impostor), LL(other profiles)) − thr ]`

## CLI

```
clearly devices                 list mics (* default, > selected)
clearly use <id|uid|name>       choose the physical mic that feeds Clearly
clearly enroll --name me        enroll a voice (mic or --wav)
clearly voices | allow a,b | forget <name>
clearly run                     start streaming into Clearly Microphone
clearly process in.wav out.wav  same chain offline
clearly status                  driver, devices, profiles
clearly web                     local page on :3456 to pick the mic, enroll, allow, test
```

The web UI is a hand-written HTTP server inside the same binary, bound to
127.0.0.1. It records either through CoreAudio (same path as `run`) or through
the browser's raw mic stream. See `docs/WEB.md`.

## Latency budget (48 kHz)

| stage                          | ms   |
|--------------------------------|------|
| input device buffer            | ~10  |
| WOLA (one hop + priming)       | ~21  |
| gate lookahead (default 5 hops)| ~53  |
| ring target                    | ~16  |
| driver loopback                | ~10  |
| **total**                      | ~110 |

## Milestones (this turn)

1. Driver: plugin, two devices, two streams, shared clock and ring. Universal
   binary, ad-hoc signed. `make install` copies it to `/Library/Audio/Plug-Ins/HAL`.
2. DSP library and unit tests: FFT, resampler, WOLA reconstruction, denoiser, GMM.
3. CLI: devices, use, enroll, voices, allow, run, process, status.
4. End-to-end offline test. Enroll a `say` voice, then mix that voice with other
   `say` voices and noise. Assert that the author passes and everything else is
   attenuated.
5. Live test after you install the driver: `make install` (needs sudo).
6. Web UI for enrollment and live testing (`clearly web`).

## Known limits / next steps

- MFCC/GMM verification is far weaker than a neural speaker embedding such as
  ECAPA. It separates different voices well, but similar voices can leak through.
  Enrolling those voices as negatives helps. Next step: a small embedding network
  trained offline, with weights compiled into C arrays.
- Noise that overlaps the author's speech is reduced only when it is stationary
  or louder than the author.
- A voice that overlaps the author's speech: voice extraction (on by
  default, `--no-extract`) removes about 3 dB of it on unseen speakers. Lookalike voices are not
  separated yet. See `docs/EXTRACT.md`.
- Rate is fixed at 48 kHz on the virtual side. Inputs at other rates are resampled.
- The driver is ad-hoc signed. Distributing it needs Developer ID signing and
  notarization, plus a menu-bar app instead of the CLI.
