#include "tuning.h"

#include <math.h>

const tuning_def_t kTunings[TUNING_COUNT] = {
    {"strictness", "Strictness", "How sure Clearly must be that it is you. Raise if lookalike voices get through. Lower if your own voice gets cut.", "--strictness", "", -3, 3, 0.1f, 1, 1},
    {"hold", "Match tolerance", "How much your voice may differ from your profile and still pass. Raise if your voice gets cut in noise.", "--hold", "", 0, 5, 0.1f, 1, 0},
    {"near", "Background distance", "Voices this much quieter than you count as background. 0 turns it off.", "--near", "dB", 0, 30, 1, 0, 0},
    {"suppress", "Noise suppression", "How much steady noise (fans, hum, room tone) is removed.", "--suppress", "dB", 0, 45, 1, 0, 0},
    {"floor", "Muted level", "How quiet everything that is not an allowed voice becomes.", "--floor", "dB", 10, 80, 1, 0, 0},
    {"lookahead", "Lookahead", "How early your voice starts to pass before Clearly hears speech. Raise if first syllables get cut.", "--lookahead", "ms", 0, 85, 1, 0, 0},
    {"hangover", "Hangover", "How long your voice keeps passing after you stop.", "--hangover", "ms", 0, 1000, 10, 0, 0},
    {"voicing", "Speech detection", "Lower catches soft speech. Higher ignores hums and buzz.", "--voicing", "", 0.2f, 0.9f, 0.01f, 2, 0},
    {"gain", "Output gain", "Extra loudness for your processed voice.", "--gain", "dB", -12, 12, 1, 0, 1},
};

static preset_def_t kPresets[PRESET_COUNT] = {
    {"Quiet room", "Home office or a closed room. The default.", {0}},
    {"Office", "Coworkers nearby. Nearby voices count as background sooner and lookalike voices are rejected harder.",
     {0.5f, 2.0f, 9.0f, 30.0f, 50.0f, 53.0f, 250.0f, 0.5f, 0.0f}},
    {"Noisy", "Café, open space or a loud fan. Cuts steady noise deeper and keeps your voice when it is masked by noise.",
     {0.0f, 3.0f, 9.0f, 40.0f, 50.0f, 53.0f, 250.0f, 0.55f, 0.0f}},
    {"Outdoor", "Wind and traffic. Deepest noise cut, ignores hums, and opens a little earlier for your first word.",
     {0.0f, 3.0f, 12.0f, 45.0f, 50.0f, 64.0f, 250.0f, 0.6f, 0.0f}},
};

void tuning_defaults(float v[TUNING_COUNT]) {
    proc_params_t p;
    proc_params_default(&p);
    float d[TUNING_COUNT] = {p.threshold_offset, p.hold, p.near_db, p.suppress_db, p.floor_db,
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
    p->threshold_offset = v[0];
    p->hold = v[1];
    p->near_db = v[2];
    p->suppress_db = v[3];
    p->floor_db = v[4];
    p->lookahead_hops = (int)lroundf(v[5] / 1000.0f * PROC_RATE / PROC_HOP);
    p->hangover_ms = v[6];
    p->voicing_min = v[7];
    p->gain_db = v[8];
}
