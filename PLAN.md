# Clearly: near-talker virtual microphone for macOS

## Goal

A virtual input device, **Clearly Microphone**, that meeting apps (Zoom, Meet, Teams,
Slack) select like any mic. It carries the voice of the person nearest the mic.
Steady noise, loud non-speech sounds and voices further from the mic are lowered
before the meeting app hears them. The user picks which real microphone feeds it,
as Krisp does. There is no setup step, and Clearly stores no voice recordings.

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
  clock drift. It also processes WAV files offline.
- **DSP** (`dsp/`), all hand-written:
  1. 80 Hz high-pass biquad
  2. STFT (N=1024, hop 512, sqrt-Hann WOLA) with a radix-2 FFT
  3. Noise PSD by minimum statistics; decision-directed Wiener gain with a floor
     (`--suppress`). This removes stationary noise such as fans, hum and room tone.
  4. Near mask: a causal recurrent network gives a gain for each bin below
     8 kHz. It keeps near speech and lowers far speech. `--extract` turns it
     on. It is off by default until the trained weights are measured. See `docs/EXTRACT.md`.
  5. Voicing: normalised cross-correlation pitch strength on the denoised signal,
     band-limited and decimated
  6. Primary level: a quantile tracker holds the speaking level of the nearest
     talker near the 80th percentile of near voiced frames. Clearly saves it for
     each input device in `~/.clearly/config`.
  7. Near/far rule: a voiced frame more than `--near` dB (12) below the primary
     level starts a far utterance. See `docs/HOW_IT_WORKS.md`.
  8. Gate: open for voiced near frames, with lookahead and hangover. Floor
     `--floor` dB when closed. Far speech gets a smooth pass level under 0.5.
  9. Loud-noise ceiling: unvoiced frames louder than the primary level are
     lowered. This catches slams and clatter that land during speech.
  10. Leveler to about −20 dBFS, from the primary level
  11. Peak limiter

## CLI

```
clearly devices                 list mics (* default, > selected)
clearly use <id|uid|name>       choose the physical mic that feeds Clearly
clearly run                     start streaming into Clearly Microphone
clearly process in.wav out.wav  same chain offline
clearly status                  driver, devices, selected mic
clearly web                     local page on :3456 to pick the mic and test
clearly eval near.wav far.wav [--gap DB]
                                mix a near and a far recording, measure the result
clearly forget-voices [--yes]   delete ~/.clearly/voices, left by old versions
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

## Milestones

1. Driver: plugin, two devices, two streams, shared clock and ring. Universal
   binary, ad-hoc signed. `make install` copies it to `/Library/Audio/Plug-Ins/HAL`.
2. DSP library and unit tests: FFT, resampler, WOLA reconstruction, denoiser,
   primary level tracker.
3. CLI: devices, use, run, process, status, eval.
4. End-to-end offline test. Mix a near `say` voice with quieter `say` voices and
   noise. Assert that the near voice passes and everything else is attenuated.
5. Live test after you install the driver: `make install` (needs sudo).
6. Web UI for mic selection and live testing (`clearly web`).

The near-talker change and its open phases are in
`plan/near-talker-enhancement.md`.

## Known limits / next steps

- A person at the same distance from the mic as the user passes.
- A TV or speaker that is louder at the mic than the user passes.
- A laptop mic far from the user gives a small level gap, so far voices can
  pass. Results are best with a headset or a mic within 30 cm.
- In the first session on a mic, a far voice that talks first passes until the
  user speaks.
- Noise that overlaps the near speech is reduced only when it is stationary or
  louder than the near voice.
- A far voice that overlaps the near speech: the near mask lowers it. Its
  numbers are not measured yet. See `docs/EXTRACT.md`.
- Next steps: a set of real recordings to measure each change, then distance
  cues from room sound (phase 2 of the near-talker plan).
- Rate is fixed at 48 kHz on the virtual side. Inputs at other rates are resampled.
- The driver is ad-hoc signed. Distributing it needs Developer ID signing and
  notarization.
