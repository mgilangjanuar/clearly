# Web UI

```sh
build/clearly web                 # http://localhost:3456, opens the browser
build/clearly web --port 4000 --no-open
```

If 3456 is busy, Clearly tries the next 19 ports. Pass `--port` to use exactly one
port. The server is part of the `clearly` binary: a small HTTP/1.1 loop in
`cli/web.c`. The page `cli/web/index.html` is embedded at build time with
`xxd -i`. Nothing is loaded from the internet.

## Page

- **Microphone**: the physical input and channel. This is the same setting as
  `clearly use`.
- **Test live**: runs the full chain with the same settings as the menu bar
  app: a place preset (Quiet room, Office, Noisy, Outdoor), voice extraction (shown only when trained weights ship)
  and the advanced sliders. They apply when you start a test, and the page
  remembers them in this browser. It shows a passage of about 60 s to read, a
  near meter, speech detection, whether your voice is passing and a timeline.
  After you stop, you can play back the last 60 s of raw mic and of the
  processed output. Nothing goes to Clearly Microphone from this page.

### Audio source

- **Clearly (selected mic)** is the default and recommended source. The
  `clearly` process captures through CoreAudio, exactly as in `clearly run`. The
  terminal app that started `clearly web` needs Microphone permission.
- **Browser mic** captures in the page through `getUserMedia`. Echo
  cancellation, noise suppression and AGC are turned off. A worklet streams raw
  float PCM to the server every 200 ms, and the server runs the same chain.
  Use it when the terminal has no mic permission. The browser's audio path differs
  slightly from CoreAudio's, so the levels can differ a little from `clearly run`.

## API

Every POST must carry `X-Clearly: 1`. Requests must have Host
`localhost:<port>` or `127.0.0.1:<port>`, plus a matching Origin if one is sent.
Other web pages therefore cannot drive the mic or delete data. The socket
binds to 127.0.0.1 only.

| method | path | params | does |
|---|---|---|---|
| GET | `/api/state` | | driver, devices, selected input, passage, `voices_data` (old voice data exists) |
| GET | `/api/tuning` | | tuning sliders, place presets, extraction default |
| POST | `/api/input` | `uid`, `channel` | choose the physical mic (empty `uid` = system default) |
| POST | `/api/voices/delete` | | delete `~/.clearly/voices`, left by old versions |
| POST | `/api/session/start` | `source=device\|browser`, `seconds`, `rate`, `label`, `extract=0\|1` and any tuning key (`near`, `suppress`, `floor`, `lookahead`, `hangover`, `voicing`, `gain`) | start a live test |
| POST | `/api/session/chunk` | body: float32 LE mono at `rate` | feed audio (browser source) |
| GET | `/api/session` | | live meters, speech detection, near, gate |
| POST | `/api/session/stop` | | stop and keep the clips |
| POST | `/api/session/cancel` | | discard |
| GET | `/api/clip` | `which=in\|out` | last test as WAV |

Only one session runs at a time. A session stops on its own after 15 s with no
polling, for example when the tab is closed.
