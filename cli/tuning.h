#ifndef CLEARLY_TUNING_H
#define CLEARLY_TUNING_H

#include "../dsp/processor.h"

// User-facing tuning knobs and place presets, shared by the app, the CLI and the web page.

#define TUNING_COUNT 7
#define PRESET_COUNT 4

typedef struct {
    const char* key;
    const char* label;
    const char* help;
    const char* flag;
    const char* unit;
    float min, max, step;
    int decimals, sign;
} tuning_def_t;

typedef struct {
    const char* name;
    const char* help;
    float values[TUNING_COUNT];
} preset_def_t;

extern const tuning_def_t kTunings[TUNING_COUNT];
// Preset 0 is the built-in default; its values come from proc_params_default.
const preset_def_t* tuning_preset(int i);
void tuning_defaults(float v[TUNING_COUNT]);
void tuning_apply(const float v[TUNING_COUNT], proc_params_t* p);

#endif
