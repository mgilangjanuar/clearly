# Clearly

A virtual microphone for macOS that passes only your voice. Meeting apps see
**Clearly Microphone**. Behind it, Clearly listens to the real mic you pick. It
removes background noise, keyboard and other loud sounds, and every voice that
isn't an allowed enrolled speaker.

Everything is hand-written in C against Apple system frameworks. No third-party
code: the HAL driver, FFT, resampler, denoiser, pitch tracker, MFCC and GMM
speaker models are all from scratch. How it works:
[docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md). Design and roadmap: [PLAN.md](PLAN.md).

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

Pick the mic, turn the filter on or off, enroll and allow voices, tune it, open
it at login, and watch a live graph of what reaches the meeting. See
[docs/APP.md](docs/APP.md).

## Use

```sh
build/clearly web                        # http://localhost:3456: pick mic, enroll, test
build/clearly run                        # stream into "Clearly Microphone"
```

The same steps from the terminal:

```sh
build/clearly devices                    # list mics
build/clearly use "RØDE NT-USB Mini"     # pick the physical mic (id, uid or name)
build/clearly enroll --name me           # read the passage for ~60 s
build/clearly enroll --name me --add     # add another recording with a new text (repeat 2-4 times)
```

The web page also has a live test. It shows a match meter and whether your voice is passing,
and plays back raw vs processed audio, all without the meeting app. See
[docs/WEB.md](docs/WEB.md).

Then choose **Clearly Microphone** as the mic in Zoom, Meet, Teams or Slack. The
first `run` or `enroll` asks for microphone permission for your terminal app.

### Multiple voices

- Enroll anyone who may be heard: `clearly enroll --name partner`, or
  `clearly enroll --name tv --wav clip.wav`.
- `clearly allow me` passes only you. Every other enrolled voice becomes an
  explicit negative model.
- `clearly allow me,cohost` passes both of you.
- `clearly voices` lists profiles; `clearly forget <name>` deletes one.
- `clearly score clip.wav` shows how well a recording matches the allowed voices.

A voice that sounds close to yours is rejected reliably only once it is
enrolled. See [docs/VOICEPRINT.md](docs/VOICEPRINT.md).

### Tuning (`run` and `process`)

| flag | default | effect |
|---|---|---|
| `--strictness X` | 0 | raise to reject lookalike voices harder; lower if your own voice gets cut |
| `--hold X` | 2 | how far below your enrolled match your voice still passes; raise if you get cut in a noisy room |
| `--near DB` | 12 | voices this many dB below your speaking level count as background; raise if you get cut when leaning back, `0` turns it off |
| `--suppress DB` | 30 | stationary noise reduction depth |
| `--floor DB` | 45 | attenuation of sound that is not an allowed voice |
| `--lookahead MS` | 53 | how early your voice starts passing before detected speech |
| `--hangover MS` | 300 | how long it keeps passing after speech |
| `--no-speaker` | | open for any voice, no speaker check |
| `--no-gate` | | noise suppression only |
| `--no-extract` | | turn off voice extraction (on by default), see [docs/EXTRACT.md](docs/EXTRACT.md) |
| `--gain DB` | 0 | extra output gain on top of the leveler |
| `--no-level` | | keep your mic's own level; by default your voice reaches the meeting at about −20 dBFS |

`clearly process in.wav out.wav` runs the same chain offline.

## Layout

```
driver/   AudioServerPlugIn (C): "Clearly Microphone" + hidden "Clearly Feed"
dsp/      FFT, resampler, denoiser, voicing/F0, MFCC, GMM, voice profiles, processor
cli/      device handling, real-time engine, WAV IO, config, commands, web UI server
cli/web/  the web page (embedded into the binary at build time)
app/      menu bar app (Objective-C, AppKit) around the same engine
shared/   UIDs shared by driver and CLI
tests/    unit tests and the TTS end-to-end test
docs/     how it works, driver, voiceprint, voice extraction, web UI
train/    offline training for the voice extractor (Python, not shipped)
site/     static homepage (GitHub Pages)
packaging/homebrew/  Homebrew formula for the tap
```

State lives in `~/.clearly/`: `config`, plus `voices/*.vp`. Override the
location with `CLEARLY_HOME`.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md).

## License

[CC BY-NC-SA 4.0](LICENSE). Free for non-commercial use. Modified versions must be
shared under the same license. Commercial use needs a separate license from the
copyright holder.
