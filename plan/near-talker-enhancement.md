# Near-talker enhancement: replace the enrolled voice with the voice nearest the mic

Status: implemented: phases 1 and 4. Phase 3 (the mask network) was built, then
removed with its training code: its weights were not trained and it lowered the
near voice. Phase 0 real recordings and phase 2 are not done. The as-built rule
is in `docs/HOW_IT_WORKS.md`. Date: 2026-12-09.

## 1. Summary

Today Clearly passes only an enrolled voice. Listeners report that this voice is
often unclear. This plan removes enrollment and the speaker check. Clearly then
keeps the talker nearest the input device and lowers everything else: noise,
loud non-speech sounds and voices further from the mic.

The work has five phases. Phase 1 ships a rule-based near-talker mode with no
new model. Phase 3 retrains the mask network to separate near speech from far
speech. Each phase has an exit test, so the work can stop after any phase.

Recommendation in one line: use the level difference as the main cue, add
reverberation cues second, and pass the sound when the two cues do not agree.

## 2. Why change

### 2.1 What the current design does

Reference: the versions of `docs/HOW_IT_WORKS.md`, `docs/VOICEPRINT.md` and
`docs/EXTRACT.md` before phase 4. Phase 4 deleted `docs/VOICEPRINT.md`.

1. Wiener denoiser removes steady noise.
2. A speech detector finds voiced frames.
3. A near/far rule marks voices more than `--near` dB (12) below the tracked
   speaking level as background.
4. A GMM speaker score decides if the voice is an allowed enrolled voice.
5. A neural mask, conditioned on a 128-number embedding of the enrolled voice,
   removes other voices inside the user's speech.
6. Gate, leveler, limiter.

### 2.2 Where it fails

| failure | evidence in the repository |
|---|---|
| The user's own voice is cut | `docs/EXTRACT.md`: 2.0% and 3.2% of speech is cut by more than 6 dB on two real 60 s calls, after the last fixes. The raw mask keeps the target at −2.7 dB. |
| The profile depends on the mic and the room | `docs/HOW_IT_WORKS.md`: a profile recorded on the laptop mic works worse on another mic. |
| Lookalike voices pass | `docs/VOICEPRINT.md`: an unenrolled lookalike passes 78% of voiced frames. |
| Consonants carry little identity | `docs/EXTRACT.md`, limits section. |
| Setup cost | 60 s of reading, 2 to 4 recordings for a good profile, one more profile for each voice to reject. |
| Model engine is on hold | `docs/MODEL_ENGINE.md`: a voice that talks alone stays at −13 dB, more capacity and lookahead did not help. |

The common cause: a decision on voice identity is wrong on a share of frames,
and each wrong frame removes a part of a word. Listeners hear that as an
unclear voice. Distance cues do not depend on who talks, on the words, or on
the mic that was used a week ago.

### 2.3 What the new design gives up

Read this before the work starts. These are product changes, not defects.

- A person at the same distance from the mic as the user passes. This includes
  a second person at the same desk.
- A TV or speaker that is louder at the mic than the user passes.
- Clearly cannot keep one known person and reject a nearer one.
- The site tagline "Only your voice reaches the meeting" is no longer exact.

## 3. Research

### 3.1 Cues that one microphone gives for distance

| cue | physics | strength | cost |
|---|---|---|---|
| Level | The direct sound falls 6 dB for each doubling of distance. A talker at 0.3 m against one at 2.4 m: 18 dB. | Strong when the user is close to the mic. Weak for a laptop mic at 0.6 m against a colleague at 1.5 m (about 8 dB). | Already computed (`level_db`). |
| Direct-to-reverberant ratio (DRR) | The direct sound falls with distance. The reverberant field is about constant in the room. Past the critical distance the level stops falling, and only DRR still changes. | Does not depend on how loud each person talks. Hard to estimate blind on one channel. | New features or a trained network. |
| Decay after a word ends | Near speech drops fast to the noise floor. Far speech has a tail at the room decay rate, at a level close to the speech itself. | Candidate. Not yet measured in this project. | Cheap: band energy in the hops after a voiced run ends. |
| Envelope modulation depth | Reverberation fills the gaps between syllables. | Candidate. Not yet measured. | Cheap. |
| High-frequency share | Far and off-axis speech loses high frequencies. | Weak. It depends on the talker and the mic. | Cheap. |

Critical distance for an omnidirectional source: `d_c ≈ 0.057 · sqrt(V / RT60)`
(V in m³, RT60 in s). A 50 m³ room with RT60 = 0.5 s gives about 0.57 m. A user
on a headset or a desk mic at 10 to 30 cm is inside it. A colleague 2 m away is
outside it. So both cues separate these two cases. A user on a laptop mic at
60 cm is near the critical distance, so the margin is small there.

### 3.2 Published work

| source | what it shows | what it means for this plan |
|---|---|---|
| Patterson, Wilson, Wisdom, Hershey, "Distance-Based Sound Separation", Interspeech 2022 | A network separates near from far sounds on one channel, with a fixed threshold distance. Training data comes from a room simulator. With 1 near and 4 far talkers, SI-SNR improves 4.4 dB (near) and 6.8 dB (far). | The idea works on one channel. The gain is moderate. Only the abstract was read for this plan. |
| Shi, Yen, Nakadai, "Distance Based Single-Channel Target Speech Extraction", arXiv 2412.20144 | 1.25 M parameters, BLSTM (not causal). SDR improvement: 8.8 dB in one room with one mic position, 3.4 dB across 50,000 simulated rooms, 3.7 dB on real impulse responses (BUT ReverbDB). The paper names DRR as the main cue and calls distance "an ambiguous cue". | Generalization across rooms is the hard part. A causal network will get less. Train on many rooms and add real impulse responses. |
| "Single-Channel Target Speech Extraction Utilizing Distance and Room Clues", arXiv 2505.14433 | Adds room size and RT60 as inputs to improve generalization across rooms. | Room knowledge helps. The GRU state can learn the room during a call. Use long training clips (16 s) from one room. |
| ICASSP 2023 Deep Noise Suppression Challenge, arXiv 2303.11510 | The task: keep the primary talker, suppress neighbouring talkers. The organizers state that DRR and SNR make this possible without enrollment for headsets. Almost all entries were personalized. The paper has no table that compares the two kinds. | The task definition matches this plan. No public number shows how close a model without enrollment gets. The measurement must be done here. |
| Krisp background voice cancellation (third-party pages: LiveKit docs, one review) | No enrollment. Tuned for near-field mics. A review gives about 30 cm as a guide and says the main voice can be suppressed past it. A separate model that removes only noise exists for far-field devices. | A shipped product uses the same approach and has the same limit. Not confirmed on the vendor's own pages. |
| Apple Voice Isolation | The user sets the mic mode in Control Center. No API sets it. `AUSoundIsolation` is a public Audio Unit. | Using it breaks the rule "all DSP is hand-written". Use it only as a listening benchmark. |

Links are in section 12.

### 3.3 What the repository already has

- `dsp/processor.c` has a path without the speaker check (`use_speaker == 0`):
  a frame passes when it is voiced and near. `--no-speaker` selects it today.
- The near rule compares `level_db` with `author_db`. `author_db` starts from
  the profile (`speakers_level_db`, or −30 dBFS with no profile) and moves
  0.05 dB for each hop. Without a profile this start value is a guess, and the
  tracker follows any voiced near frame. This is the main gap for phase 1.
- The mask network runs in plain C (`dsp/extract.c`), about 1.3 ms for each
  10.7 ms hop on an M4. The training code mixes target, interferers, room and
  noise on the fly (`train/data.py`).
- `train/data.py` `rir()` makes the same kind of impulse response for the target
  and for the interferers: decaying noise with a direct tap. The target and the
  interferers get the same DRR range, so the network cannot learn distance from
  this data. Interferer level is −5 to +25 dB SIR, so some interferers are
  louder than the target.

## 4. Target behaviour

Priority order. A lower item must not break a higher item.

1. Never damage the near voice. When unsure, pass.
2. Remove noise and loud non-speech sounds (unchanged).
3. Remove a far voice that talks alone.
4. Lower a far voice that talks over the near voice.

Definitions:

- **Primary level**: the speaking level of the nearest talker at the mic, in
  dBFS, tracked during the session.
- **Near frame**: a speech frame within `--near` dB of the primary level, or a
  frame that the distance cues mark as near.
- **Far frame**: a speech frame that is not near.

Two people at one mic, at about the same distance, both pass. No setting is
needed for a co-host.

## 5. Design

### 5.1 Pipeline

```
mic → 80 Hz high-pass → STFT → Wiener denoiser            (unchanged)
   → near mask (phase 3): gain per bin, keeps near speech  (replaces the embedding-conditioned mask)
   → speech detector + word-onset rule                     (unchanged)
   → primary level tracker                                 (new, replaces the profile level)
   → near/far decision: level gap, then distance cues      (replaces the speaker score)
   → pass level with lookahead and hangover                (same smoothing)
   → loud-noise ceiling → leveler → limiter                (unchanged, driven by the primary level)
```

Added delay stays at about 110 ms.

### 5.2 Primary level tracker

As built. Replaces `author_db` and the profile `level_db`. Times assume the
10.7 ms hop (93.75 hops in each second).

- Input: `level_db` of each voiced frame (3 voiced frames in a row, as before).
  Only near frames feed the tracker. A frame inside an open far or tail
  utterance (5.3) does not feed it.
- Quantile tracker, not a histogram: each near voiced frame moves the level up
  by `0.8 · s` when the frame is louder, or down by `0.2 · s` when it is
  quieter, with `s` = 0.08 dB. The level settles where 80% of near voiced
  frames are below it (`LEVEL_QUANTILE`).
- Rise limit: 0.064 dB for each voiced frame, about 6 dB for each second of
  voiced speech. For the first 150 tracked frames (about 1.6 s), `s` is 4 times
  larger, so the level settles quickly. The level falls at about 1.5 dB for
  each second (6 dB in the first 1.6 s).
- Start with no saved level: all speech passes for 94 voiced frames (about
  1 s). The level is then the 80th percentile of those frames.
- Start with a saved level (`~/.clearly/config`, `level.<uid>=`): the level is
  used at once. 10 near voiced frames confirm it. If 280 voiced frames (about
  3 s) come with no confirmation, the level is set again to the 80th percentile
  of the last 94 voiced frames (about 1 s).
- Fall on far speech: a far frame never lowers the level directly. After 1875
  far voiced frames (20 s) with no near voiced frame, the level falls 1 dB for
  each second of far speech. This recovers when the user moves back from the
  mic.
- The leveler reference follows the level at most 1 dB for each hop.
- Save: `level_save()` writes the level for the device. The config keeps the
  last 8 devices.

Known weak case: a far colleague talks first in a new session on a new mic.
That voice passes until the user speaks. The saved level removes this case
after the first session.

### 5.3 Near/far decision

As built. For each voiced frame:

```
gap = primary_level − level_db
```

- The rule runs only when `--near` is more than 0 and the level is confirmed or
  saved.
- A far-utterance tracker, not an utterance mean. It has three states: none,
  tail and far.
  - None, and `gap > near_db`: if a near voiced frame came in the last 2 hops,
    the frame starts a tail utterance (a word that trails off) with a smoothed
    gap of 0. Otherwise it starts a far utterance with a smoothed gap of
    `near_db + 4` dB.
  - Tail, and `gap ≤ near_db`: back to none.
  - In tail or far: `smoothed += 0.15 · (gap − smoothed)`. A smoothed gap above
    `near_db` makes the utterance far. When the smoothed gap closes, far goes
    back to none, and tail stays tail.
  - The tracker goes back to none after 30 hops (about 320 ms) with no voiced
    frame.
- Pass level of a far frame: `1 / (1 + exp((smoothed − near_db) / 2))`, a smooth
  curve 2 dB wide. It is always under 0.5. Other speech frames pass at 1.
- Hold: the far pass level stays for 280 hops (about 3 s) after the last voiced
  frame, so the next far word does not leak at its first consonant. A word
  onset at near level resets it to 1. A near voiced word also clears the
  lookahead, so its start is not lowered.
- Four far frames in a row with a pass level under 0.5 end the hangover.
- `proc_stats_t.near` is the far pass level on far frames and 1 on other speech.
  The floor and the guard of the mask (5.4) follow it.
- Phase 2 (not done) adds a distance score from the cues in 3.1. The frame is far
  only when the level gap says far and the distance score does not say near.
  When the two do not agree, the frame passes.

### 5.4 Near mask network

Phase 3. The network and the C runtime stay close to `ExtractorL`.

- Inputs: log spectrum of the last 3 hops, 171 bins (0 to 8 kHz). No embedding,
  no FiLM layers. The `Embedder` is removed.
- Output: gain for each bin, as today.
- The processor scales the input so the primary level is at −20 dBFS (this
  exists: `voice_level_gain`). A far voice then reaches the network at a lower
  level, so the network can use level and reverberation together.
- Training target: the near talker with only the direct sound and the first
  50 ms of the room response. The late tail is not in the target.

Training data changes in `train/data.py`:

| item | now | new |
|---|---|---|
| Room | decaying noise, same DRR range for all voices | image-source simulation for each clip: room 3×3×2.4 m to 10×8×3.5 m, RT60 0.15 to 0.8 s, one mic position, all voices in the same room |
| Target distance | none | 0.05 to 0.7 m |
| Interferer distance | none | 1.0 to 6 m |
| Interferer level | −5 to +25 dB SIR, random | from the simulated distance and a talker loudness offset of ±6 dB. 10% of clips: force 0 to 6 dB SIR, so the network must use reverberation |
| Clips with no near talker | 30% | 30%, target is silence |
| Two near talkers | none | 5%, both are the target |
| Real impulse responses | none | 20% of clips, from a real set (see 9, question 4) |
| Clip length | 4 s, then 16 s fine-tune | the same schedule. Long clips let the GRU learn the room and the level |
| Loss | compressed magnitude, `ASYM = 1.0` | raise `ASYM` to 2 to 4, so a cut of the near voice costs more than a leak |

Processor changes around the mask:

- The floor (`EXTRACT_FLOOR`) and the guard (`EXTRACT_KEEP`) follow `near`, not
  the speaker match.
- `EXTRACT_MAX_SPK` and the mask for each allowed voice are removed. One mask
  runs, so CPU for two allowed voices falls by half.

### 5.5 What is removed

| area | removed |
|---|---|
| DSP | `dsp/gmm.*`, `dsp/voiceprint.*`, MFCC in `dsp/features.*` (keep the pitch tracker), `belief` and `far_conf` logic, `extract_embed`, `extract_set_speakers` |
| CLI | `enroll`, `voices`, `allow`, `forget`, `score`, `--voice`, `--strictness`, `--hold`, `--no-speaker` |
| Web | "Voices" and "Enroll a voice" sections, `/api/allow`, `/api/forget`, `mode=enroll` |
| App | Voices menu, `app/enroll.*`, the voice match row of the graph |
| Tuning | `strictness`, `hold` (`TUNING_COUNT` 9 → 7). The presets lose these two values |
| Training | `Embedder`, `pretrain_emb.py`, the enrollment pools in `prep.py` |
| Data on disk | `~/.clearly/voices/` is not read. Add one command or menu item that deletes it. Do not delete it without the user's action |

Privacy gain: Clearly stores no voice recordings and no voice model.

## 6. Phases and action items

Effort is an estimate for one developer who knows the code base.

### Phase 0: measurement set and baseline (2 days)

Without this, no later phase can be judged.

- [ ] Record the real test set. Each clip: 60 s, 48 kHz mono, raw mic.
  - Mics: a headset, a USB desk mic, the laptop built-in mic.
  - Rooms: a small room and an open office or a hard-walled meeting room.
  - Near talker at the normal position for that mic.
  - Scenes: (a) near talker alone, (b) far talker alone at 1.5 m and at 3 m,
    (c) the two talk in turns, (d) the two talk at the same time, (e) near
    talker with TV or speaker audio, (f) near talker who leans back 30 cm in
    the middle of the clip, (g) near talker who talks softly.
  - Record near and far talkers in separate takes with the same mic position
    too, so a mix with known parts can be made.
- [ ] Store the clips outside git. Write the path and the scene list in
      `tests/README.md`.
- [x] Add `clearly eval`. As built: `clearly eval <near.wav> <far.wav> [--gap DB]`
      mixes one near and one far recording, not a directory of clips.
- [ ] Run the current build (enrolled, default settings) and `--no-speaker`.
      Save both tables as the baseline.
- [ ] Measure the level gap between near and far talkers for each mic and room.
      This number decides how far phase 1 alone can go.

Exit: baseline table in the repository, level gaps known.

### Phase 1: near-talker mode without a new model (3 to 4 days)

- [x] `dsp/processor.c`: add the primary level tracker (5.2) and the level-gap
      decision (5.3). As built: no mode switch, because phase 4 removed the
      enrolled mode.
- [x] ~~Mask in `MODE_NEAR`: off.~~ Not needed: the phase 3 mask has no embedding.
- [x] Leveler and ceiling read the primary level.
- [x] `cli/config.*`: save and load the level for each input device.
- [x] ~~`cli/main.c`: `--mode near|enrolled`.~~ Not needed: near is the only mode.
- [x] `proc_stats_t`: add `near` (0 to 1) and `primary_db`. Web test page and
      app graph show them in place of the match meter.
- [ ] `tests/test_dsp.c`: tracker tests. Names state the rule, for example
      `test_far_burst_does_not_raise_primary_level`,
      `test_primary_level_recovers_after_lean_back`.
- [ ] `tests/test_e2e.c`: near-mode cases with no profile: author alone passes,
      a stranger at −14 dB is cut, a stranger at −14 dB after the author is cut
      within 100 ms, author at −8 dB (lean back) passes.
- [ ] Run `clearly eval` and compare with the baseline.

Exit: on the real set, near mode cuts less near speech than the enrolled
baseline and meets targets 1 to 4 of section 7 on the headset and the desk mic.

### Phase 2: distance cues (3 to 5 days)

Do this phase only if phase 0 shows level gaps under 12 dB on a mic that must
be supported, or phase 1 fails target 4.

- [ ] Offline first (Python on the phase 0 clips): compute for each utterance
      the decay in the 100 ms after it ends, the envelope modulation depth at
      4 to 16 Hz, and the 4 to 8 kHz share. Plot near against far for each mic
      and room.
- [ ] Keep only the cues that separate near from far in all rooms. If none
      does, close this phase and write the result in this file.
- [ ] Implement the kept cues in `dsp/features.c`. Combine them into one
      distance score with fixed weights from the offline fit.
- [ ] Apply the rule of 5.3: far needs both signals.

Exit: far-alone attenuation improves on the clips with a level gap under 12 dB,
and target 1 does not get worse.

### Phase 3: near mask network (8 to 10 days, plus training time)

Each full training run took about 7 hours on an M4 for the current network.

- [ ] Fast test of the data idea, with no C change: add the new room simulation
      and level rules to `train/data.py`, feed a zero embedding, fine-tune the
      shipped weights for 4000 steps. Compare the four validation numbers with
      the current network on the new validation set.
- [ ] Add validation numbers for each level gap (0 to 6, 6 to 12, over 12 dB)
      and for each RT60 range. One mean number hides the weak cases.
- [x] If the fast test gains: add `--arch near` (no embedding, no FiLM), train
      from scratch on 4 s clips, then fine-tune on 16 s clips. The trained
      weights are not measured yet.
- [x] `train/export.py`, `dsp/extract.c`, `dsp/extract.h`: new layer shapes, API
      `extract_create`, `extract_step`, `extract_destroy`.
- [ ] New golden file. The `make test` check of C against PyTorch stays.
- [x] `dsp/processor.c`: run the mask. Floor and guard follow `near`.
- [ ] Run `clearly eval`. Listen to every clip of scene (d) and scene (g).

Exit: targets 1 and 5 of section 7. If target 1 fails, ship phase 1 or 2
without the mask and keep the network as an option that is off by default.

### Phase 4: make near mode the default and remove enrollment (4 days)

Start only after the owner accepts section 2.3.

- [x] Default mode = near. Remove the items of 5.5 in this order: UI entry
      points, CLI commands, DSP code, training code. One commit for each.
- [x] `cli/tuning.c`: remove `strictness` and `hold`. Rename the `near` help
      text: "Voices this much quieter than the nearest voice count as
      background."
- [ ] Tune the four presets again on the real set (needs the phase 0 recordings).
- [x] App: remove the Voices menu and the enroll window. Add "Delete Saved
      Voice Data…" under Tools when `~/.clearly/voices` exists.
- [x] Web: remove the two sections and three API routes. Update `docs/WEB.md`.
- [x] Docs: rewrite `README.md`, `PLAN.md`, `docs/HOW_IT_WORKS.md`,
      `docs/EXTRACT.md`, `docs/APP.md`. Delete `docs/VOICEPRINT.md`. Add one
      line to `docs/MODEL_ENGINE.md` that the gate no longer uses a profile.
- [x] `site/index.html`: new copy. The owner approves the tagline.
- [ ] `tests/e2e.sh`: remove the enroll steps. Keep the TTS voices as near and
      far talkers.
- [x] `packaging/homebrew`: update the printed steps.

Exit: `make test e2e` passes, no file refers to enrollment, a fresh install
works with zero setup steps after the mic is picked.

## 7. Acceptance targets

Measured by `clearly eval` on the real set of phase 0.

| # | metric | target | current (from `docs/`) |
|---|---|---|---|
| 1 | Share of near speech frames cut by more than 6 dB | under 1% | 2.0% and 3.2% on two calls |
| 2 | Dropouts of 30 ms or more inside near speech, for each 60 s | 0 | 0 on one replay after the floor fix |
| 3 | Near voice level swing (10th to 90th percentile of 100 ms frames) against the raw mic | no more than +1 dB | 10.9 dB raw, 6.0 dB output on one call (the leveler narrows it) |
| 4 | Far voice that talks alone, level gap 12 dB or more | −35 dB or lower | −45 dB when the gate closes |
| 5 | Far voice that talks over the near voice | −6 dB or lower | −7.2 dB raw mask, about 3 dB after the floor and guard |
| 6 | Steady noise | −25 dB or lower | `--suppress 30` |
| 7 | Words lost in speech-to-text of the near talker, against the raw mic | no more words lost than the raw mic | not measured |
| 8 | Added delay | 110 ms or less | about 110 ms |
| 9 | CPU for each hop on an M-series Mac | 1.5 ms or less | about 1.3 ms for each allowed voice |

Targets 1, 2 and 7 decide. A build that fails one of them does not become the
default, whatever it does on targets 4 and 5.

## 8. Risks

| risk | effect | answer |
|---|---|---|
| Small level gap (laptop mic, far user, small room) | Far voices pass | Phase 2 cues, then the phase 3 mask. State the limit in the docs: best with a headset or a mic within 30 cm. |
| A far person is louder at the mic than the user | That person becomes the primary talker | The rise limit and the percentile delay it. A long loud far voice still wins. Documented limit. |
| The user leans back or talks softly | The user's voice is marked far | Utterance mean, smooth 2 dB curve, the recovery rule of 5.2, the pass-when-unsure rule of 5.3. Scenes (f) and (g) test this. |
| Simulated rooms do not match real rooms | The mask cuts the near voice or leaks | Real impulse responses in training, validation for each RT60 range, the floor and the guard stay. |
| The leveler raises a far voice | A far talker is loud in the meeting | Gain comes only from the primary level. A test covers it. |
| Removing enrollment loses users who need it | Users with a person at the same desk | Keep `MODE_ENROLLED` until phase 4. The owner decides in question 1. |
| Training time | About 7 hours for each run | The 4000-step fast test comes first. |

## 9. Open questions for the owner

1. Delete enrollment in phase 4 (recommended: yes, one code path), or keep it as
   a hidden option for a person at the same desk?
2. Which mics must work well? The answer sets the level-gap target. A laptop
   built-in mic is the hard case.
3. New product line for the site and the README. The current one promises
   "only your voice".
4. Which real impulse-response set may be used for training? OpenSLR 28 is
   listed as Apache 2.0 at 16 kHz. Sources for BUT ReverbDB name two different
   licences, so check its download page first. The project licence is
   CC BY-NC-SA 4.0, and the trained weights ship in the binary.
5. May the training code use a room simulator library (for example
   pyroomacoustics)? The "hand-written" rule covers the shipped C code. The
   training code already uses PyTorch and SciPy.

## 10. Not in this plan

- More than one input channel. The engine picks one channel today. A
  two-channel mic would give a direct distance cue (coherence between the
  channels). This is a possible later step for mics that have two capsules.
- Echo of the meeting's own speaker audio.
- The model engine of `docs/MODEL_ENGINE.md` stays on hold.

## 11. Files that change

| file | phase | change |
|---|---|---|
| `dsp/processor.c`, `dsp/processor.h` | 1, 3, 4 | mode, primary level tracker, near decision, mask guard |
| `dsp/features.c`, `dsp/features.h` | 2, 4 | distance cues in, MFCC out |
| `dsp/extract.c`, `dsp/extract.h`, `dsp/extract_weights.bin` | 3 | network without embedding |
| `dsp/gmm.*`, `dsp/voiceprint.*` | 4 | deleted |
| `cli/main.c`, `cli/common.*`, `cli/config.*`, `cli/tuning.*` | 1, 4 | `--mode`, `eval`, saved level, commands and tunings removed |
| `cli/web.c`, `cli/web/index.html` | 1, 4 | near meter, enroll and voices removed |
| `app/main.m`, `app/graph.m`, `app/settings.m`, `app/prefs.m`, `app/enroll.*` | 1, 4 | near row in the graph, Voices menu and enroll window removed |
| `train/data.py`, `train/model.py`, `train/train.py`, `train/export.py`, `train/prep.py`, `train/pretrain_emb.py` | 3, 4 | room simulation, `--arch near`, embedder removed |
| `tests/test_dsp.c`, `tests/test_e2e.c`, `tests/e2e.sh`, `tests/extract_golden.bin` | 1, 3, 4 | tracker tests, near cases, new golden file |
| `README.md`, `PLAN.md`, `docs/*.md`, `site/index.html`, `packaging/homebrew/*` | 4 | new behaviour |

## 12. Sources

- Distance-Based Sound Separation: <https://arxiv.org/abs/2207.00562>
- Distance Based Single-Channel Target Speech Extraction: <https://arxiv.org/html/2412.20144v1>
- Single-Channel Target Speech Extraction Utilizing Distance and Room Clues: <https://arxiv.org/abs/2505.14433>
- ICASSP 2023 Deep Noise Suppression Challenge: <https://arxiv.org/abs/2303.11510>
- Speaker Distance Estimation in Enclosures from Single-Channel Audio: <https://arxiv.org/abs/2403.17514>
- Background voice cancellation for near-field mics (third-party docs): <https://docs.livekit.io/transport/media/enhanced-noise-cancellation/>
- Review that gives the 30 cm guide: <https://apidog.com/blog/krisp-voice-isolation-review/>
- Apple forum answer on mic modes and `AUSoundIsolation`: <https://developer.apple.com/forums/thread/844448>
- OpenSLR 28, room impulse responses and noise: <https://openslr.org/28>
- BUT ReverbDB paper: <https://arxiv.org/abs/1811.06795>
