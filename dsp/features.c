#include "features.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "biquad.h"

#define DECIM 4
#define VWIN 384
#define VHIST 576

struct voicing {
    biquad_t lp1, lp2;
    int phase;
    float hist[VHIST];
    int lag_min, lag_max;
    double drate;
    float last;
    float f0;
};

voicing_t* voicing_create(double rate) {
    voicing_t* v = calloc(1, sizeof(*v));
    biquad_butter(&v->lp1, rate, 1200.0, 0);
    biquad_butter(&v->lp2, rate, 1200.0, 0);
    double drate = rate / DECIM;
    v->drate = drate;
    v->lag_min = (int)(drate / 400.0);
    v->lag_max = (int)(drate / 70.0);
    if (v->lag_max + VWIN > VHIST) v->lag_max = VHIST - VWIN;
    return v;
}

void voicing_destroy(voicing_t* v) { free(v); }

float voicing_f0(const voicing_t* v) { return v->f0; }

float voicing_push(voicing_t* v, const float* x, int n) {
    for (int i = 0; i < n; i++) {
        float y = biquad_run(&v->lp2, biquad_run(&v->lp1, x[i]));
        if (++v->phase == DECIM) {
            v->phase = 0;
            memmove(v->hist, v->hist + 1, sizeof(float) * (VHIST - 1));
            v->hist[VHIST - 1] = y;
        }
    }
    const float* s = v->hist + VHIST - VWIN - v->lag_max;
    double e0 = 0;
    for (int i = 0; i < VWIN; i++) e0 += (double)s[i] * s[i];
    if (e0 < 1e-9) return v->last = 0.0f;
    double e1 = 0;
    for (int i = 0; i < VWIN; i++) e1 += (double)s[v->lag_min + i] * s[v->lag_min + i];
    float best = 0;
    int best_lag = 0;
    for (int lag = v->lag_min; lag <= v->lag_max; lag++) {
        if (lag > v->lag_min) {
            float out = s[lag - 1], in = s[lag - 1 + VWIN];
            e1 += (double)in * in - (double)out * out;
        }
        double num = 0;
        for (int i = 0; i < VWIN; i++) num += (double)s[i] * s[lag + i];
        if (e1 < 0.25 * e0 || e1 > 4.0 * e0) continue;
        double r = num / sqrt(e0 * e1);
        if (r > best) {
            best = (float)r;
            best_lag = lag;
        }
    }
    if (best_lag) v->f0 = (float)(v->drate / best_lag);
    return v->last = best > 1.0f ? 1.0f : best;
}
