#include "engine.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../dsp/resampler.h"
#include "../dsp/ring.h"
#include "devices.h"

#define CHUNK 4096
#define RING_CAP 32768
#define DRIFT_GAIN 2e-6
#define DRIFT_LIMIT 0.003

struct engine {
    engine_cfg_t cfg;
    double in_rate;
    resampler_t* rs;
    AudioDeviceIOProcID in_proc_id;
    AudioDeviceIOProcID out_proc_id;
    ring_t ring;
    float mono[CHUNK];
    float rs_out[CHUNK * 8];
    float proc_out[CHUNK * 8 + PROC_HOP];
    double fill_ema;
    double target;
    _Atomic int primed;
    engine_stats_t stats;
};

static void push_processed(engine_t* e, const float* x, int n) {
    int m = resampler_process(e->rs, x, n, e->rs_out, (int)(sizeof(e->rs_out) / sizeof(float)));
    int k = processor_process(e->cfg.proc, e->rs_out, m, e->proc_out, (int)(sizeof(e->proc_out) / sizeof(float)));
    if (e->cfg.tap) e->cfg.tap(e->cfg.tap_ctx, e->rs_out, m, e->proc_out, k);
    if (!e->cfg.out_dev || k == 0) return;
    size_t w = ring_write(&e->ring, e->proc_out, (size_t)k);
    if (w < (size_t)k) atomic_fetch_add(&e->stats.overruns, 1);
    double fill = (double)ring_count(&e->ring);
    e->fill_ema += 0.02 * (fill - e->fill_ema);
    double adj = 1.0 + DRIFT_GAIN * (e->fill_ema - e->target);
    if (adj < 1.0 - DRIFT_LIMIT) adj = 1.0 - DRIFT_LIMIT;
    if (adj > 1.0 + DRIFT_LIMIT) adj = 1.0 + DRIFT_LIMIT;
    resampler_set_adjust(e->rs, adj);
    atomic_store_explicit(&e->stats.fill_ms, (float)(e->fill_ema / PROC_RATE * 1000.0), memory_order_relaxed);
    atomic_store_explicit(&e->stats.drift_ppm, (float)((adj - 1.0) * 1e6), memory_order_relaxed);
}

static OSStatus in_proc(AudioObjectID dev, const AudioTimeStamp* now, const AudioBufferList* in, const AudioTimeStamp* in_time,
                        AudioBufferList* out, const AudioTimeStamp* out_time, void* ctx) {
    (void)dev; (void)now; (void)in_time; (void)out; (void)out_time;
    engine_t* e = ctx;
    if (!in || in->mNumberBuffers == 0) return noErr;
    UInt32 frames = 0;
    int total_ch = 0;
    for (UInt32 b = 0; b < in->mNumberBuffers; b++) total_ch += (int)in->mBuffers[b].mNumberChannels;
    if (in->mBuffers[0].mNumberChannels) frames = in->mBuffers[0].mDataByteSize / (sizeof(float) * in->mBuffers[0].mNumberChannels);
    int want = e->cfg.channel < total_ch ? e->cfg.channel : 0;
    for (UInt32 off = 0; off < frames; off += CHUNK) {
        UInt32 n = frames - off < CHUNK ? frames - off : CHUNK;
        if (want < 0) {
            memset(e->mono, 0, sizeof(float) * n);
            for (UInt32 b = 0; b < in->mNumberBuffers; b++) {
                const float* src = in->mBuffers[b].mData;
                UInt32 nch = in->mBuffers[b].mNumberChannels;
                if (!src) continue;
                for (UInt32 i = 0; i < n; i++)
                    for (UInt32 c = 0; c < nch; c++) e->mono[i] += src[(off + i) * nch + c];
            }
            float s = 1.0f / (float)(total_ch ? total_ch : 1);
            for (UInt32 i = 0; i < n; i++) e->mono[i] *= s;
        } else {
            int base = 0;
            for (UInt32 b = 0; b < in->mNumberBuffers; b++) {
                UInt32 nch = in->mBuffers[b].mNumberChannels;
                if (want < base + (int)nch) {
                    const float* src = in->mBuffers[b].mData;
                    UInt32 c = (UInt32)(want - base);
                    for (UInt32 i = 0; i < n; i++) e->mono[i] = src ? src[(off + i) * nch + c] : 0.0f;
                    break;
                }
                base += (int)nch;
            }
        }
        push_processed(e, e->mono, (int)n);
    }
    return noErr;
}

static OSStatus out_proc(AudioObjectID dev, const AudioTimeStamp* now, const AudioBufferList* in, const AudioTimeStamp* in_time,
                         AudioBufferList* out, const AudioTimeStamp* out_time, void* ctx) {
    (void)dev; (void)now; (void)in; (void)in_time; (void)out_time;
    engine_t* e = ctx;
    if (!out || out->mNumberBuffers == 0) return noErr;
    UInt32 nch = out->mBuffers[0].mNumberChannels ? out->mBuffers[0].mNumberChannels : 1;
    UInt32 frames = out->mBuffers[0].mDataByteSize / (sizeof(float) * nch);
    float tmp[4096];
    if (frames > 4096) frames = 4096;
    size_t have = ring_count(&e->ring);
    if (have > e->target + PROC_RATE / 10) ring_read(&e->ring, NULL, have - (size_t)e->target);
    if (!atomic_load(&e->primed)) {
        if (ring_count(&e->ring) >= (size_t)e->target) atomic_store(&e->primed, 1);
        else frames = 0;
    }
    size_t got = frames ? ring_read(&e->ring, tmp, frames) : 0;
    if (frames && got < frames) {
        atomic_fetch_add(&e->stats.underruns, 1);
        atomic_store(&e->primed, 0);
    }
    for (UInt32 b = 0; b < out->mNumberBuffers; b++) {
        float* dst = out->mBuffers[b].mData;
        UInt32 bch = out->mBuffers[b].mNumberChannels;
        UInt32 bframes = out->mBuffers[b].mDataByteSize / (sizeof(float) * (bch ? bch : 1));
        if (!dst) continue;
        for (UInt32 i = 0; i < bframes; i++) {
            float v = i < got ? tmp[i] : 0.0f;
            for (UInt32 c = 0; c < bch; c++) dst[i * bch + c] = v;
        }
    }
    return noErr;
}

static OSStatus on_change(AudioObjectID id, UInt32 n, const AudioObjectPropertyAddress* a, void* ctx) {
    (void)id; (void)n; (void)a;
    engine_t* e = ctx;
    atomic_store(&e->stats.device_changed, 1);
    return noErr;
}

static const AudioObjectPropertyAddress kWatch[] = {
    {kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
    {kAudioDevicePropertyDeviceIsAlive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain},
    {kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeInput, kAudioObjectPropertyElementMain},
};

engine_t* engine_start(const engine_cfg_t* cfg, char* err, int errlen) {
    if (devices_check_input_format(cfg->in_dev, err, errlen) != 0) return NULL;
    dev_info_t info;
    devices_info(cfg->in_dev, &info);
    if (info.in_ch == 0 || info.rate <= 0) {
        snprintf(err, (size_t)errlen, "%s has no usable input", info.name);
        return NULL;
    }
    engine_t* e = calloc(1, sizeof(*e));
    e->cfg = *cfg;
    e->in_rate = info.rate;
    e->rs = resampler_create(info.rate, PROC_RATE, CHUNK);
    if (cfg->out_dev) {
        ring_init(&e->ring, RING_CAP);
        e->target = PROC_HOP + devices_buffer_frames(cfg->out_dev, kAudioObjectPropertyScopeOutput) + 256;
        e->fill_ema = e->target;
    }
    OSStatus st = AudioDeviceCreateIOProcID(cfg->in_dev, in_proc, e, &e->in_proc_id);
    if (st != noErr) {
        snprintf(err, (size_t)errlen, "cannot open %s (OSStatus %d)", info.name, (int)st);
        engine_stop(e);
        return NULL;
    }
    if (cfg->out_dev) {
        st = AudioDeviceCreateIOProcID(cfg->out_dev, out_proc, e, &e->out_proc_id);
        if (st == noErr) st = AudioDeviceStart(cfg->out_dev, e->out_proc_id);
        if (st != noErr) {
            snprintf(err, (size_t)errlen, "cannot open Clearly Feed (OSStatus %d)", (int)st);
            engine_stop(e);
            return NULL;
        }
    }
    st = AudioDeviceStart(cfg->in_dev, e->in_proc_id);
    if (st != noErr) {
        snprintf(err, (size_t)errlen, "cannot start %s (OSStatus %d)", info.name, (int)st);
        engine_stop(e);
        return NULL;
    }
    for (size_t i = 0; i < sizeof(kWatch) / sizeof(kWatch[0]); i++)
        AudioObjectAddPropertyListener(cfg->in_dev, &kWatch[i], on_change, e);
    return e;
}

void engine_stop(engine_t* e) {
    if (!e) return;
    for (size_t i = 0; i < sizeof(kWatch) / sizeof(kWatch[0]); i++)
        AudioObjectRemovePropertyListener(e->cfg.in_dev, &kWatch[i], on_change, e);
    if (e->in_proc_id) {
        AudioDeviceStop(e->cfg.in_dev, e->in_proc_id);
        AudioDeviceDestroyIOProcID(e->cfg.in_dev, e->in_proc_id);
    }
    if (e->out_proc_id) {
        AudioDeviceStop(e->cfg.out_dev, e->out_proc_id);
        AudioDeviceDestroyIOProcID(e->cfg.out_dev, e->out_proc_id);
    }
    resampler_destroy(e->rs);
    ring_free(&e->ring);
    free(e);
}

engine_stats_t* engine_stats(engine_t* e) { return &e->stats; }
double engine_input_rate(const engine_t* e) { return e->in_rate; }
