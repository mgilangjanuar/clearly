#ifndef CLEARLY_ENGINE_H
#define CLEARLY_ENGINE_H

#include <CoreAudio/CoreAudio.h>
#include <stdatomic.h>

#include "../dsp/processor.h"

// Called on the IO thread with the 48 kHz input and the processed output of each block.
typedef void (*engine_tap_fn)(void* ctx, const float* in, int n_in, const float* out, int n_out);

typedef struct {
    AudioObjectID in_dev;
    int channel;
    AudioObjectID out_dev;
    processor_t* proc;
    engine_tap_fn tap;
    void* tap_ctx;
} engine_cfg_t;

typedef struct {
    _Atomic long underruns;
    _Atomic long overruns;
    _Atomic float fill_ms;
    _Atomic float drift_ppm;
    _Atomic int device_changed;
} engine_stats_t;

typedef struct engine engine_t;

engine_t* engine_start(const engine_cfg_t* cfg, char* err, int errlen);
void engine_stop(engine_t* e);
engine_stats_t* engine_stats(engine_t* e);
double engine_input_rate(const engine_t* e);

#endif
