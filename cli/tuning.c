#include "tuning.h"

#include <math.h>

const tuning_def_t kTunings[TUNING_COUNT] = {
    {"near", "Background distance", "Voices this much quieter than the nearest voice count as background. 0 turns it off.", "--near", "dB", 0, 30, 1, 0, 0},
    {"suppress", "Noise suppression", "How much steady noise (fans, hum, room tone) is removed.", "--suppress", "dB", 0, 45, 1, 0, 0},
    {"floor", "Muted level", "How quiet everything that is not the nearest voice becomes.", "--floor", "dB", 10, 80, 1, 0, 0},
    {"lookahead", "Lookahead", "How early the voice starts to pass before Clearly hears speech. Raise if first syllables get cut.", "--lookahead", "ms", 0, 85, 1, 0, 0},
    {"hangover", "Hangover", "How long the voice keeps passing after it stops.", "--hangover", "ms", 0, 1000, 10, 0, 0},
    {"voicing", "Speech detection", "Lower catches soft speech. Higher ignores hums and buzz.", "--voicing", "", 0.2f, 0.9f, 0.01f, 2, 0},
    {"gain", "Output gain", "Extra loudness for the processed voice.", "--gain", "dB", -12, 12, 1, 0, 1},
};

static preset_def_t kPresets[PRESET_COUNT] = {
    {"Quiet room", "Home office or a closed room. The default.", {0}},
    {"Office", "Coworkers nearby. Quieter voices count as background sooner.",
     {9.0f, 30.0f, 50.0f, 53.0f, 250.0f, 0.5f, 0.0f}},
    {"Noisy", "Café, open space or a loud fan. Cuts steady noise deeper.",
     {9.0f, 40.0f, 50.0f, 53.0f, 250.0f, 0.55f, 0.0f}},
    {"Outdoor", "Wind and traffic. Deepest noise cut, ignores hums, and opens a little earlier for your first word.",
     {12.0f, 45.0f, 50.0f, 64.0f, 250.0f, 0.6f, 0.0f}},
};

void tuning_defaults(float v[TUNING_COUNT]) {
    proc_params_t p;
    proc_params_default(&p);
    float d[TUNING_COUNT] = {p.near_db, p.suppress_db, p.floor_db,
                             roundf(p.lookahead_hops * (float)PROC_HOP / PROC_RATE * 1000.0f), p.hangover_ms,
                             p.voicing_min, p.gain_db};
    for (int i = 0; i < TUNING_COUNT; i++) v[i] = d[i];
}

const preset_def_t* tuning_preset(int i) {
    if (i < 0 || i >= PRESET_COUNT) return NULL;
    tuning_defaults(kPresets[0].values);
    return &kPresets[i];
}

void tuning_apply(const float v[TUNING_COUNT], proc_params_t* p) {
    p->near_db = v[0];
    p->suppress_db = v[1];
    p->floor_db = v[2];
    p->lookahead_hops = (int)lroundf(v[3] / 1000.0f * PROC_RATE / PROC_HOP);
    p->hangover_ms = v[4];
    p->voicing_min = v[5];
    p->gain_db = v[6];
}
