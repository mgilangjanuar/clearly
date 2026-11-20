# How Clearly works

## The path of one block of audio

```
RØDE (or any mic)
   │  CoreAudio IOProc in the `clearly` process, every ~10 ms
   ▼
pick channel → resample to 48 kHz (also absorbs clock drift)
   ▼
clean-up: 80 Hz high-pass → FFT → remove steady noise (fan, hum, room tone)
   ▼
(--extract) keep only allowed voices per frequency bin, see EXTRACT.md
   ▼
is it speech?  pitch strength ≥ 0.6, SNR ≥ 5 dB, 3 frames in a row; a word's
               opening consonant ("ch", "s", "t") opens it early: 3 frames of
               energy 12 dB over the noise but not louder than your voice,
               up to 160 ms before the vowel
   ▼
is it close to the mic?  within 12 dB of your speaking level, else background
   ▼
is it an allowed voice?  voiceprint score vs every enrolled profile
   ▼
pass level: follows how sure Clearly is that this utterance is an allowed
      voice (smoothly, no on/off switch); 53 ms early, 300 ms hangover;
      not an allowed voice = −45 dB. Loud non-speech is clamped below your level.
   ▼
leveler: brings your voice to about −20 dBFS (−6 to +24 dB), from your
      tracked speaking level. A virtual mic has no input volume for the
      meeting app's auto gain to raise.
   ▼
limiter → ring buffer → "Clearly Feed" (hidden device)
   ▼
driver loops it back → "Clearly Microphone" → Zoom / Meet / Teams
```

Added delay is about 110 ms. Details: [DRIVER.md](DRIVER.md) for the device and
loopback, [VOICEPRINT.md](VOICEPRINT.md) for the speaker model.

## What a voice profile is

Enrolling records about 60 s of you reading. Only the frames that are clearly
voiced speech are kept (usually 25 to 30 s). From them Clearly trains:

1. a model of your voice: the spectral shape and pitch of your speech;
2. a model of "voices like yours but not you", made by digitally warping your own
   recording (longer or shorter vocal tract, different timbre, shifted pitch);
3. a threshold, calibrated on the last quarter of each recording, that separates
   the two.

Record the same name more than once to make the profile stronger. Each new
recording gets a different text (calm, excited, technical, casual), and the
profile is retrained on all recordings together. Vary your volume and energy
between them, the way you actually talk in meetings.

At runtime each 10 ms of speech is scored. The score is: how much better your model
explains it than the warped impostors **and** every other enrolled voice. Scores
are averaged over the utterance, and the pass level rises smoothly as that average
climbs past `--strictness − --hold` (default −2).

Enrolling other people (a partner, a colleague, the TV) gives Clearly a real
example of each voice to reject. Use this for anyone who sounds close to you.

## Profile quality

After enrolling, Clearly reports the separation error (EER): how often your held-out
speech and the warped impostors get confused.

| EER | meaning |
|---|---|
| < 5 % | excellent |
| 5 to 10 % | good |
| 10 to 15 % | fair; works, expect a few dropped syllables |
| > 15 % | weak; re-enroll closer to the mic, in a quieter room, for longer |

Enroll with the same mic, room and distance you use in meetings. The model
partly learns the mic, so a profile recorded on the laptop mic works worse on
the RØDE.

## Two ways to enroll

- **CLI**: `clearly enroll --name me` starts over; `clearly enroll --name me --add`
  adds a recording with the next text.
- **Web page**: `clearly web` opens <http://localhost:3456>. Pick the mic,
  enroll, allow or reject voices, and test live with a match meter. You can
  replay "your mic" against "what the meeting would hear". See [WEB.md](WEB.md).

Both produce the same `~/.clearly/voices/<name>.vp` file, with its recordings in
`<name>.rec/`. `clearly run` picks up
changes the next time it starts.
