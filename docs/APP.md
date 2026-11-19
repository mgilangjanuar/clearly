# Menu bar app

```sh
make app            # build/Clearly.app (ad-hoc signed, not notarized)
make install-app    # copies it to /Applications
```

`Clearly.app` runs the same engine as `clearly run`, inside the app process. It
bundles the CLI (`Contents/Resources/clearly`) and the driver
(`Contents/Resources/ClearlyMic.driver`).

## Menu

- **Live view**: the state, the mic in use, 30 s of mic level (grey), the level
  sent to the meeting (green) with green bands while your voice is passing, and the
  voice match per speech frame (green = allowed voice, red = another voice).
- **Turn Clearly On/Off** (⌘T). The app remembers the choice across launches.
- **Microphone**: the physical input and channel. This writes the same config
  as `clearly use`. Plugging a mic in or out restarts the engine.
- **Voices**: check a voice to allow it (`clearly allow`), delete one, or enroll
  a new one in a window with a level meter and a speech-captured bar. Enrolling an
  existing name asks whether to add a recording (next text) or start over.
- **Settings…**: pick where you are (Quiet room, Office, Noisy, Outdoor), turn
  voice extraction on or off (on by default, see [EXTRACT.md](EXTRACT.md)), and
  open **Advanced settings** for a slider per tuning flag. Moving a slider shows
  "Custom". Changes apply after 0.4 s.
- **Tools**: the web tester, clean up a WAV file, score a WAV against your
  voices, show `~/.clearly`, install or reinstall the driver (asks for an admin
  password, then restarts Core Audio).
- **Open at Login**: registers the app as a login item. macOS may ask you to
  approve it in System Settings > General > Login Items.

The app always passes only allowed voices and clamps loud non-speech sounds; the
CLI flags `--no-speaker`, `--no-gate` and `--no-ceiling` remain for testing.
Tuning choices live in the app's user defaults
(`defaults read ai.helpedby.clearly.app`). The mic and allowed voices live in
`~/.clearly/config`, shared with the CLI.

## Notes

- Don't run `clearly run` while the app is on. Both would write to Clearly Feed.
- Every rebuild changes the ad-hoc signature, so macOS may ask for microphone
  access again. Without notarization, the first launch from a download needs
  right-click > Open. A local build doesn't.
