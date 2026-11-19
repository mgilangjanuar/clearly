#!/bin/sh
# Offline end-to-end check with macOS TTS voices standing in for people.
set -eu
cd "$(dirname "$0")/.."
OUT="${E2E_OUT:-build/e2e}"
export CLEARLY_HOME="$OUT/home"
rm -rf "$OUT"
mkdir -p "$OUT" "$CLEARLY_HOME"

ENROLL_TEXT="When the sunlight strikes raindrops in the air, they act as a prism and form a rainbow. The rainbow is a division of white light into many beautiful colors. These take the shape of a long round arch, with its path high above, and its two ends apparently beyond the horizon. There is, according to legend, a boiling pot of gold at one end. People look, but no one ever finds it. When a man looks for something beyond his reach, his friends say he is looking for the pot of gold at the end of the rainbow. Throughout the centuries people have explained the rainbow in various ways. Some have accepted it as a miracle without physical explanation. To the Hebrews it was a token that there would be no more universal floods. The Greeks used to imagine that it was a sign from the gods to foretell war or heavy rain. The Norsemen considered the rainbow as a bridge over which the gods passed from earth to their home in the sky. Others have tried to explain the phenomenon physically. Aristotle thought that the rainbow was caused by reflection of the sun's rays by the rain."
TEST_TEXT="Thanks everyone for joining. Let me walk you through the quarterly numbers, and then we can talk about the launch plan for next month."
COLLEAGUE_TEXT="Sorry to interrupt, but I think the second chart is using last year's data, could you double check that before we move on?"
STRANGER_TEXT="Hey, did anyone see where I left my keys? I was sure they were on the kitchen table this morning."
STRANGER2_TEXT="Can you turn the TV down a little? I'm trying to finish this phone call with the bank before they close."

tts() {
    say -v "$1" -o "$OUT/$2.aiff" "$3"
    afconvert -f WAVE -d LEI16@48000 -c 1 "$OUT/$2.aiff" "$OUT/$2.wav"
    rm -f "$OUT/$2.aiff"
}

tts Samantha author_enroll "$ENROLL_TEXT"
tts Samantha author_test "$TEST_TEXT"
# Karen sounds close to Samantha in MFCC/F0 space: the lookalike that must be enrolled as a negative.
tts Karen colleague_enroll "$ENROLL_TEXT"
tts Karen colleague_test "$COLLEAGUE_TEXT"
tts Daniel stranger_test "$STRANGER_TEXT"
tts Kathy stranger2_test "$STRANGER2_TEXT"

./build/clearly enroll --name author --wav "$OUT/author_enroll.wav"
./build/clearly enroll --name colleague --wav "$OUT/colleague_enroll.wav"
./build/clearly allow author

cc -O2 -std=c11 -Ibuild -o build/test_e2e tests/test_e2e.c cli/wav.c dsp/fft.c dsp/resampler.c dsp/features.c dsp/gmm.c \
    dsp/voiceprint.c dsp/processor.c dsp/extract.c cli/common.c cli/config.c cli/devices.c \
    -framework CoreAudio -framework CoreFoundation -lm
./build/test_e2e "$CLEARLY_HOME" "$OUT/author_test.wav" "$OUT/colleague_test.wav" "$OUT/stranger_test.wav" "$OUT/stranger2_test.wav" "$OUT"
