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
- **Voices**: every profile. Click the tag to switch between allowed and
  rejected (this is the same as `clearly allow`). You can also delete a profile.
- **Enroll a voice**: shows a passage to read, a live level meter, and a
  "clear speech captured" bar. For an existing name, choose **Add recording**
  (the next of 5 texts; the profile is retrained on every recording) or **Start
  over**. After saving, **Record another text** adds the next one. Save becomes available at 8 s of speech; aim
  for 25 s. Recording stops and saves when the time runs out. The page then
  shows the profile quality.
- **Test live**: runs the full chain with the enrolled voices and the same
  settings as the menu bar app: a place preset (Quiet room, Office, Noisy,
  Outdoor), voice extraction and the advanced sliders. They apply when you start
  a test, and the page remembers them in this browser. It shows a passage of about 60 s to read, the match score, speech detection, whether your voice is passing and a
  timeline. After you stop, you can play back the last 60 s of raw mic and of the
  processed output. Nothing goes to Clearly Microphone from this page.

### Audio source

- **Clearly (selected mic)** is the default and recommended source. The
  `clearly` process captures through CoreAudio, exactly as in `clearly run`. The
  terminal app that started `clearly web` needs Microphone permission.
- **Browser mic** captures in the page through `getUserMedia`. Echo
  cancellation, noise suppression and AGC are turned off. A worklet streams raw
  float PCM to the server every 200 ms, and the server runs the same chain.
  Use it when the terminal has no mic permission. The browser's audio path differs
  slightly from CoreAudio's, so profiles recorded this way can score a bit lower
  in `clearly run`.

## API

Every POST must carry `X-Clearly: 1`. Requests must have Host
`localhost:<port>` or `127.0.0.1:<port>`, plus a matching Origin if one is sent.
Other web pages therefore cannot drive the mic or delete profiles. The socket
binds to 127.0.0.1 only.

| method | path | params | does |
|---|---|---|---|
| GET | `/api/state` | | driver, devices, selected input, voices, passage |
| GET | `/api/tuning` | | tuning sliders, place presets, extraction default |
| POST | `/api/input` | `uid`, `channel` | choose the physical mic (empty `uid` = system default) |
| POST | `/api/allow` | `names=a,b` | allowed voices (empty = default rule) |
| POST | `/api/forget` | `name` | delete a profile |
| POST | `/api/session/start` | `mode=enroll\|test`, `source=device\|browser`, `name`, `add=1`, `seconds`, `rate`, `label`, test only: `extract=0\|1` and any tuning key (`strictness`, `hold`, `near`, `suppress`, `floor`, `lookahead`, `hangover`, `voicing`, `gain`) | start recording |
| POST | `/api/session/chunk` | body: float32 LE mono at `rate` | feed audio (browser source) |
| GET | `/api/session` | | live meters, speech captured, match, gate |
| POST | `/api/session/stop` | | enroll: train and save, returns quality; test: keep clips |
| POST | `/api/session/cancel` | | discard |
| GET | `/api/clip` | `which=in\|out` | last test as WAV |

Only one session runs at a time. A session stops on its own after 15 s with no
polling, for example when the tab is closed.
