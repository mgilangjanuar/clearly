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
  sent to the meeting (green) with green bands while the near voice is passing,
  and near against far for each speech frame (green = near, red = far).
- **Turn Clearly On/Off** (⌘T). The app remembers the choice across launches.
- **Microphone**: the physical input and channel. This writes the same config
  as `clearly use`. Plugging a mic in or out restarts the engine.
- **Settings…**: pick where you are (Quiet room, Office, Noisy, Outdoor), turn
  voice extraction on or off (shown only when trained weights ship, see
  [EXTRACT.md](EXTRACT.md)), and
  open **Advanced settings** for a slider for each of the 7 tunings (background
  distance, noise suppression, muted level, lookahead, hangover, speech
  detection, output gain). Moving a slider shows "Custom". Changes apply after
  0.4 s.
- **Tools**: the web tester, clean up a WAV file, show `~/.clearly`, install or
  reinstall the driver (asks for an admin password, then restarts Core Audio).
  When voice data from an old version exists, Tools also shows **Delete Saved
  Voice Data…**. It deletes `~/.clearly/voices`, the same as
  `clearly forget-voices`.
- **Open at Login**: registers the app as a login item. macOS may ask you to
  approve it in System Settings > General > Login Items.

The app always keeps the near voice and lowers loud non-speech sounds. The CLI
flags `--no-gate` and `--no-ceiling` remain for testing. Tuning choices live in
the app's user defaults (`defaults read ai.helpedby.clearly.app`). The mic and
the speaking level for each mic live in `~/.clearly/config`, shared with the
CLI.

## Notes

- Don't run `clearly run` while the app is on. Both would write to Clearly Feed.
- Every rebuild changes the ad-hoc signature, so macOS may ask for microphone
  access again. Without notarization, the first launch from a download needs
  right-click > Open. A local build doesn't.
