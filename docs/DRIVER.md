# Driver

`ClearlyMic.driver` is an AudioServerPlugIn. `coreaudiod` loads it from
`/Library/Audio/Plug-Ins/HAL`. The factory `Clearly_Create` is registered for
`kAudioServerPlugInTypeUUID` in `Info.plist`.

## Objects

| id | object | notes |
|---|---|---|
| 1 | plug-in | owns both devices; translates UIDs |
| 2 | Clearly Microphone | input-only, visible, can be the default input |
| 3 | mic stream | input, mono float32 @ 48 kHz, terminal type microphone |
| 4 | Clearly Feed | output-only, `IsHidden = 1`; found by UID `ai.helpedby.clearly.feed` |
| 5 | feed stream | output, same format |

Neither device has controls. The format and rate are fixed, so no
configuration changes happen.

## Clock and loopback

Both devices report the same clock domain. They also derive their zero
timestamps from one shared anchor (`gAnchor`, set when the first IO client
starts), so sample time *N* means the same instant on both. One ring of 16384
frames is indexed by `sampleTime % 16384`:

- the feed's `WriteMix` writes at `mOutputTime`, which is ahead of now;
- the mic's `ReadInput` reads at `mInputTime`, which is behind now, then zeroes
  what it read.

Writes always land ahead of reads, so the two never race. Zero-on-read makes the
mic fall silent within one cycle once the CLI stops feeding. The ring is also
cleared when the feed's last client stops. The added latency is about two IO
buffers.

`GetZeroTimeStamp` has no state:
`periods = floor((now - anchor) / ticksPerPeriod)`. It is safe to call from the
IO threads of both devices at once.

## Debugging

```sh
log stream --predicate 'process == "coreaudiod"' --level debug | grep -i clearly
system_profiler SPAudioDataType | grep -A4 Clearly
```

The bundle is ad-hoc signed (`codesign --sign -`). That is enough for a local
`coreaudiod`. Distribution needs Developer ID signing and notarization.
