# Contributing to Clearly

Thanks for helping. Clearly is a macOS virtual microphone written in plain C and
Objective-C against Apple system frameworks only. Read
[docs/HOW_IT_WORKS.md](docs/HOW_IT_WORKS.md) and [PLAN.md](PLAN.md) before a large change.

## Ground rules

- **No third-party code.** No libraries, vendored sources, ML runtimes or copied
  snippets. Link only Apple system frameworks. This is the point of the project.
- **Real-time safety.** Nothing on the audio IOProc path may allocate, lock, log
  or call into Objective-C. Pre-allocate in setup.
- **Small changes.** One fix or feature per pull request, ideally under 400
  changed lines.
- **Comments default to none.** At most 3 lines at the top of a file or function,
  1 line inside, only for something the next reader would otherwise undo. Longer
  reasoning goes in `docs/<TOPIC>.md`.

## Set up

You need macOS 13+ and the Xcode Command Line Tools (`xcode-select --install`).

```sh
make            # driver + CLI into build/
make app        # build/Clearly.app
make test       # DSP unit tests
make e2e        # offline end-to-end test with macOS TTS voices
sudo make install   # install the driver (restarts coreaudiod: not during a call)
```

## Before you open a pull request

1. `make clean && make && make app` builds with no new warnings.
2. `make test` and `make e2e` pass.
3. For DSP changes, run `build/clearly process` on a few recordings and describe
   what changed by ear and in the `score` output. Don't commit personal
   recordings or voice profiles (`~/.clearly/voices/*.vp`).
4. For app or web UI changes, add before and after screenshots.
5. Update the matching file in `docs/` and the README when behaviour or flags
   change.

## Commits and pull requests

Branch off `main`, and write commits as:

```
<type>(<optional-scope>): <short summary>

fix(dsp): keep word onsets after a quiet stretch
```

Types: `feat`, `fix`, `chore`, `refactor`, `docs`, `test`, `perf`, `build`, `ci`.
Use the same format for the pull request title. Say how you tested it in the
description, and why if there are no tests.

## Reporting bugs

Open an issue with your macOS version, Mac model, the physical mic, the meeting
app, and the output of `clearly status`. A short WAV that reproduces the problem
helps most, but only share audio of people who agreed to it.

## License of contributions

Clearly is licensed under [CC BY-NC-SA 4.0](LICENSE): free for non-commercial
use, and every modified version must be shared under the same license.

By submitting a contribution you confirm that you wrote it, and you:

- license it under CC BY-NC-SA 4.0, and
- grant the copyright holder of Clearly a perpetual, worldwide, royalty-free right
  to use, modify and relicense your contribution, including under commercial
  terms.

The second grant keeps a single owner able to offer commercial licenses. If you
can't agree to it, open an issue to discuss before writing code.
