# How Clearly works

Clearly keeps the talker nearest the mic. It lowers everything else: steady
noise, loud non-speech sounds and voices that are further from the mic. It
needs no setup and stores no voice recordings.

## The path of one block of audio

```
RØDE (or any mic)
   │  CoreAudio IOProc in the `clearly` process, every ~10 ms
   ▼
pick channel → resample to 48 kHz (also absorbs clock drift)
   ▼
clean-up: 80 Hz high-pass → FFT (1024 points, hop 10.7 ms) → remove steady
          noise (fan, hum, room tone)
   ▼
near mask: a gain for each frequency bin that keeps near speech, see EXTRACT.md
   ▼
is it speech?  pitch strength ≥ 0.5, SNR ≥ 5 dB, 3 frames in a row. A word's
               opening consonant ("ch", "s", "t") opens early: 3 frames of
               energy 12 dB over the noise, not louder than the primary
               level, up to 160 ms before the vowel
   ▼
primary level: the speaking level of the nearest talker, tracked all the time
   ▼
near or far?   a voice more than 12 dB (--near) below the primary level is far
   ▼
pass level: 1 for near speech, a smooth value under 0.5 for far speech.
      Opens 53 ms early, holds 300 ms after speech. Everything that does not
      pass goes down by 45 dB (--floor). Loud non-speech is lowered to 3 dB
      below the primary level.
   ▼
leveler: brings the near voice to about −20 dBFS (−6 to +24 dB), from the
      primary level. A virtual mic has no input volume for the meeting app's
      auto gain to raise.
   ▼
limiter → ring buffer → "Clearly Feed" (hidden device)
   ▼
driver loops it back → "Clearly Microphone" → Zoom / Meet / Teams
```

Added delay is about 110 ms. [DRIVER.md](DRIVER.md) describes the device and
the loopback.

## The primary level

The primary level is the speaking level of the nearest talker at the mic, in
dBFS. Clearly measures the level of each voiced frame after noise removal.

- A quantile tracker holds the primary level near the 80th percentile of near
  voiced frames. A short shout or a laugh moves it only a little.
- Far frames never feed the tracker.
- The level rises at most about 6 dB for each second of voiced speech. In the
  first 1.6 s of tracked speech it moves 4 times faster, so it settles quickly.
- The level falls more slowly than it rises, about 1.5 dB for each second.

### Start of a session

- **No saved level.** All speech passes for about 1 s of voiced speech. Clearly
  then sets the primary level to the 80th percentile of that second.
- **Saved level.** Clearly uses the level from the last session on this input
  device at once. Near speech confirms it. If about 3 s of voiced speech come
  with no confirmation, Clearly sets the level again from the last second of
  speech.

With a saved level, a voice much quieter than last time can be held back for up
to about 3 s. After that, the level is set again from that voice.

### The saved level

Clearly saves the primary level for each input device in `~/.clearly/config`,
as `level.<device uid>=<dBFS>`. It keeps the levels of the last 8 devices. It
loads the level of the selected device at the next start. Two mics at different
distances keep two different levels.

## The near/far rule

For each voiced frame, the gap is the primary level minus the frame level.

1. A frame with a gap of more than `--near` dB (default 12) starts a quiet
   utterance. A quiet utterance can be a far voice or a soft word of the near
   talker.
   - If the loudest of its first frames has a gap of more than `--near` + 6 dB,
     it is a far utterance at once. The lookahead hides this short wait.
   - If not, it passes. It becomes a far utterance after about 0.5 s of quiet
     speech with no near speech between.
2. Exception: a quiet frame straight after near speech is usually a word that
   trails off. It does not start a far utterance at once. It becomes far only
   if it stays quiet.
3. During a far utterance, Clearly smooths the gap over the frames. The far
   utterance ends when the smoothed gap closes to `--near` dB or less. So one
   loud syllable does not make a far voice near.
4. A far frame gets a pass level from a smooth curve, 2 dB wide, of the
   smoothed gap. The pass level is always under 0.5. Four far frames in a row
   end the hangover, so a far voice right after you stop is cut within about
   40 ms.
5. Clearly holds a far verdict for about 3 s of silence. The next far word then
   does not leak at its first consonant. A near word clears the verdict at
   once.
6. While that verdict holds, the next utterance starts as far until its
   smoothed gap says near. A far utterance also closes its own lookahead, so
   its first sound does not pass.
7. After 20 s of far speech with no near speech, the primary level falls 1 dB
   for each second of far speech. This recovers when the talker moves back from
   the mic.

Two people at about the same distance from the mic both pass. A co-host at the
same mic needs no setting. `--near 0` turns the rule off: then all speech
passes, and only noise is removed.

## Limits

- The rule uses the level only. A voice 18 dB or more below the nearest voice
  is cut from its first sound. A voice 12 to 18 dB below passes for about its
  first 0.5 s of speech, then it is cut. A voice less than 12 dB below passes.
- Real speech changes level by many dB between words. In tests with one real
  voice as the far voice, a 20 dB gap gave a cut of 25 to 45 dB, and a 24 dB gap
  gave 45 dB. A 16 dB gap gave only 12 to 32 dB.
- A soft word of the near talker that starts 18 dB or more below their usual
  level is cut.
- A person at the same distance from the mic as you passes.
- A TV or a speaker that is louder at the mic than you passes.
- A laptop mic far from you gives only a small level gap between you and other
  people. Far voices can then pass.
- Results are best with a headset or a mic within 30 cm of your mouth.
- In the first session on a mic, a far voice that talks first passes until you
  speak.
- Clearly does not remove the echo of the meeting's own speaker audio.
