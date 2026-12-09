#!/bin/sh
# Offline end-to-end check with macOS TTS voices standing in for people. Needs no build/clearly.
set -eu
cd "$(dirname "$0")/.."
OUT="${E2E_OUT:-build/e2e}"
export CLEARLY_HOME="$OUT/home"
rm -rf "$OUT"
mkdir -p "$OUT" "$CLEARLY_HOME"

NEAR_A_TEXT="Thanks everyone for joining. Let me walk you through the quarterly numbers, and then we can talk about the launch plan for next month."
NEAR_B_TEXT="The second chart shows the same trend. Sales grew in every region, and the new pricing is working better than we expected."
COHOST_TEXT="Sorry to interrupt, but I think the second chart is using last year's data, could you double check that before we move on?"
STRANGER_TEXT="Hey, did anyone see where I left my keys? I was sure they were on the kitchen table this morning."
STRANGER2_TEXT="Can you turn the TV down a little? I'm trying to finish this phone call with the bank before they close."

tts() {
    say -v "$1" -o "$OUT/$2.aiff" "$3"
    afconvert -f WAVE -d LEI16@48000 -c 1 "$OUT/$2.aiff" "$OUT/$2.wav"
    rm -f "$OUT/$2.aiff"
}

tts Samantha near_a "$NEAR_A_TEXT"
tts Samantha near_b "$NEAR_B_TEXT"
tts Daniel cohost "$COHOST_TEXT"
tts Fred stranger "$STRANGER_TEXT"
tts Kathy stranger2 "$STRANGER2_TEXT"

make build/extract_weights.h >/dev/null
cc -O2 -std=c11 -Wall -Wextra -Wno-unused-parameter -Ibuild -o build/test_e2e tests/test_e2e.c cli/wav.c \
    dsp/fft.c dsp/resampler.c dsp/features.c dsp/processor.c dsp/extract.c -lm
./build/test_e2e "$OUT/near_a.wav" "$OUT/near_b.wav" "$OUT/cohost.wav" "$OUT/stranger.wav" "$OUT/stranger2.wav" "$OUT"
