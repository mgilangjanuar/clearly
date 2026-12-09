# Clearly

A virtual microphone for macOS that keeps the voice nearest the mic. Meeting
apps see **Clearly Microphone**. Behind it, Clearly listens to the real mic you
pick. It keeps the person who talks closest to that mic, and it lowers
everything else: background noise, keyboard and other loud sounds, and voices
further from the mic. There is no setup step, and Clearly stores no voice
recordings.

Everything is hand-written in C against Apple system frameworks. No third-party
code: the HAL driver, FFT, resampler, denoiser, pitch tracker and the neural
mask runtime are all from scratch. How it works:
[docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md). Design and roadmap: [PLAN.md](PLAN.md).

Clearly works best with a headset or a mic within 30 cm of your mouth. A person
at the same distance from the mic as you passes. See the limits in
[docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md#limits).

## Changed from earlier versions

Earlier versions passed only an enrolled voice. Now there is no enrollment:
Clearly keeps the voice nearest the mic. Clearly stores no voice recordings now.
Old versions kept voice data in `~/.clearly/voices`. Clearly does not read it.
Delete it with `clearly forget-voices`.

## Install with Homebrew

```sh
brew install mgilangjanuar/clearly/clearly
```

Then follow the printed steps to install the driver. See
[packaging/homebrew](packaging/homebrew/README.md).

## Build and install from source

```sh
make                 # driver bundle + CLI into build/
make test            # DSP unit tests
make e2e             # offline end-to-end test using macOS TTS voices
sudo make install    # copies the driver to /Library/Audio/Plug-Ins/HAL and restarts coreaudiod
```

Restarting `coreaudiod` drops audio in every app for a second. Don't run the
install during a call. Remove the driver with `sudo make uninstall`.

## Menu bar app

```sh
make app && open build/Clearly.app   # or: make install-app
```

Pick the mic, turn the filter on or off, tune it, open it at login, and watch a
live graph of what reaches the meeting. See [docs/APP.md](docs/APP.md).

## Use

```sh
build/clearly devices                    # list mics
build/clearly use "RØDE NT-USB Mini"     # pick the physical mic (id, uid or name)
build/clearly run                        # stream into "Clearly Microphone"
```

Then choose **Clearly Microphone** as the mic in Zoom, Meet, Teams or Slack. The
first `run` asks for microphone permission for your terminal app.

In the first session on a mic, all speech passes for about 1 s of speech. Then
Clearly knows your speaking level. It saves that level for each mic and uses it
at the next start.

`build/clearly web` opens <http://localhost:3456>. Pick the mic there and run a
live test. The test shows a near meter and whether your voice is passing, and
plays back raw against processed audio, all without the meeting app. See
[docs/WEB.md](docs/WEB.md).

### Other commands

| command | does |
|---|---|
| `clearly status` | driver, devices and the selected mic |
| `clearly process in.wav out.wav` | runs the same chain offline |
| `clearly eval near.wav far.wav [--gap DB]` | mixes a near and a far recording and measures the result |
| `clearly forget-voices [--yes]` | deletes `~/.clearly/voices`, left by old versions |

### Tuning (`run` and `process`)

| flag | default | effect |
|---|---|---|
| `--near DB` | 12 | voices this many dB quieter than the nearest voice count as background. Raise it if you get cut when you lean back. `0` turns it off |
| `--suppress DB` | 30 | how much steady noise (fans, hum, room tone) is removed |
| `--floor DB` | 45 | how much quieter everything that is not the nearest voice becomes |
| `--lookahead MS` | 53 | how early your voice starts to pass before Clearly detects speech |
| `--hangover MS` | 300 | how long your voice keeps passing after it stops |
| `--voicing X` | 0.5 | speech detection. Lower catches soft speech, higher ignores hums and buzz |
| `--gain DB` | 0 | extra output gain on top of the leveler |
| `--no-gate` | | noise suppression only, never hold back sound |
| `--no-ceiling` | | do not lower loud non-speech sounds |
| `--no-extract` | | turn off the near mask (on by default), see [docs/EXTRACT.md](docs/EXTRACT.md) |
| `--no-level` | | keep your mic's own level. By default your voice reaches the meeting at about −20 dBFS |

## Layout

```
driver/   AudioServerPlugIn (C): "Clearly Microphone" + hidden "Clearly Feed"
dsp/      FFT, resampler, denoiser, voicing/F0, near mask, processor
cli/      device handling, real-time engine, WAV IO, config, commands, web UI server
cli/web/  the web page (embedded into the binary at build time)
app/      menu bar app (Objective-C, AppKit) around the same engine
shared/   UIDs shared by driver and CLI
tests/    unit tests and the TTS end-to-end test
docs/     how it works, driver, voice extraction, web UI, menu bar app
train/    offline training for the near mask (Python, not shipped)
site/     static homepage (GitHub Pages)
packaging/homebrew/  Homebrew formula for the tap
```

State lives in `~/.clearly/config`: the selected mic and the speaking level for
each mic. Override the location with `CLEARLY_HOME`.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).

## License

[CC BY-NC-SA 4.0](LICENSE). Free for non-commercial use. Modified versions must be
shared under the same license. Commercial use needs a separate license from the
copyright holder.
