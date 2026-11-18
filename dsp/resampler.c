#include "resampler.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define HALF_TAPS 16
#define TAPS (2 * HALF_TAPS)
#define PHASES 256

struct resampler {
    float table[(PHASES + 1) * TAPS];
    float* buf;
    int cap;
    int count;
    double pos;
    double base_step;
    double step;
};

static double kernel(double u, double fc) {
    if (fabs(u) >= HALF_TAPS) return 0.0;
    double x = fc * u;
    double s = fabs(x) < 1e-9 ? 1.0 : sin(M_PI * x) / (M_PI * x);
    double w = 0.42 + 0.5 * cos(M_PI * u / HALF_TAPS) + 0.08 * cos(2.0 * M_PI * u / HALF_TAPS);
    return fc * s * w;
}

resampler_t* resampler_create(double in_rate, double out_rate, int max_in) {
    if (in_rate <= 0 || out_rate <= 0 || max_in <= 0) return NULL;
    resampler_t* r = calloc(1, sizeof(*r));
    r->base_step = in_rate / out_rate;
    r->step = r->base_step;
    double fc = (out_rate < in_rate ? out_rate / in_rate : 1.0) * 0.92;
    for (int p = 0; p <= PHASES; p++) {
        double frac = (double)p / PHASES;
        double sum = 0;
        for (int t = 0; t < TAPS; t++) {
            int j = t - HALF_TAPS + 1;
            double v = kernel(frac - j, fc);
            r->table[p * TAPS + t] = (float)v;
            sum += v;
        }
        for (int t = 0; t < TAPS; t++) r->table[p * TAPS + t] = (float)(r->table[p * TAPS + t] / sum);
    }
    r->cap = max_in + 2 * TAPS + 8;
    r->buf = calloc((size_t)r->cap, sizeof(float));
    r->count = HALF_TAPS;
    r->pos = HALF_TAPS;
    return r;
}

void resampler_destroy(resampler_t* r) {
    if (!r) return;
    free(r->buf);
    free(r);
}

void resampler_set_adjust(resampler_t* r, double adj) { r->step = r->base_step * adj; }

int resampler_max_out(const resampler_t* r, int n_in) { return (int)ceil((n_in + TAPS) / r->step) + 4; }

int resampler_process(resampler_t* r, const float* in, int n_in, float* out, int max_out) {
    int produced = 0;
    int offset = 0;
    while (offset < n_in) {
        int take = r->cap - r->count;
        if (take > n_in - offset) take = n_in - offset;
        memcpy(r->buf + r->count, in + offset, sizeof(float) * (size_t)take);
        r->count += take;
        offset += take;
        while (produced < max_out) {
            int i0 = (int)r->pos;
            if (i0 + HALF_TAPS >= r->count) break;
            double frac = r->pos - i0;
            double fp = frac * PHASES;
            int p = (int)fp;
            float a = (float)(fp - p);
            const float* t0 = r->table + p * TAPS;
            const float* t1 = t0 + TAPS;
            const float* x = r->buf + i0 - HALF_TAPS + 1;
            float acc = 0.0f;
            for (int t = 0; t < TAPS; t++) acc += x[t] * (t0[t] + a * (t1[t] - t0[t]));
            out[produced++] = acc;
            r->pos += r->step;
        }
        int drop = (int)r->pos - HALF_TAPS + 1;
        if (drop > 0) {
            if (drop > r->count) drop = r->count;
            memmove(r->buf, r->buf + drop, sizeof(float) * (size_t)(r->count - drop));
            r->count -= drop;
            r->pos -= drop;
        }
        if (produced >= max_out) break;
    }
    return produced;
}
