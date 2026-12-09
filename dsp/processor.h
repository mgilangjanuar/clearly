#ifndef CLEARLY_PROCESSOR_H
#define CLEARLY_PROCESSOR_H

#include <stdatomic.h>


#define PROC_RATE 48000
#define PROC_N 1024
#define PROC_HOP 512
#define PROC_BINS (PROC_N / 2 + 1)
#define PROC_MAX_LOOKAHEAD 8

typedef struct {
    float suppress_db;
    float floor_db;
    float hangover_ms;
    int lookahead_hops;
    float voicing_min;
    float snr_min_db;
    float near_db;
    // Speaking level of the nearest talker from an earlier session, NAN when unknown.
    float start_level_db;
    float gain_db;
    float ceiling_margin_db;
    float level_target_db;
    float hpf_hz;
    int gate;
    int ceiling;
    int limiter;
    int level;
    int extract;
} proc_params_t;

typedef struct {
    _Atomic float in_db;
    _Atomic float out_db;
    _Atomic float snr_db;
    _Atomic float voicing;
    _Atomic float near;
    _Atomic float primary_db;
    _Atomic int voiced;
    _Atomic int far;
    _Atomic int gate_open;
    _Atomic long frames;
} proc_stats_t;

typedef struct {
    const float* power;
    int bins;
    int voiced;
    float snr_db;
    float voicing;
    float level_db;
    float f0;
    const float* noisy;
} proc_frame_t;

typedef void (*proc_frame_cb)(void* ctx, const proc_frame_t* frame);
typedef struct processor processor_t;

void proc_params_default(proc_params_t* p);
processor_t* processor_create(const proc_params_t* p);
void processor_destroy(processor_t* p);
void processor_set_frame_cb(processor_t* p, proc_frame_cb cb, void* ctx);
// Real-time safe. Returns samples written to out (at most n + PROC_HOP).
int processor_process(processor_t* p, const float* in, int n, float* out, int max_out);
int processor_latency(const processor_t* p);
int processor_extracting(const processor_t* p);
// Tracked speaking level of the nearest talker in dBFS; NAN until speech was heard.
// Not for use while another thread processes; read stats.primary_db there.
float processor_primary_db(const processor_t* p);
proc_stats_t* processor_stats(processor_t* p);

#endif
