#include "features.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "biquad.h"

#define MEL_BANDS 56
#define MEL_LO 100.0
#define MEL_HI 12000.0

struct mfcc {
    int bins;
    double bin_hz;
    float* fb;
    float* warped;
    float dct[FEAT_CEPS][MEL_BANDS];
};

static double hz_to_mel(double hz) { return 2595.0 * log10(1.0 + hz / 700.0); }
static double mel_to_hz(double mel) { return 700.0 * (pow(10.0, mel / 2595.0) - 1.0); }

mfcc_t* mfcc_create(int n_fft, double rate) {
    mfcc_t* m = calloc(1, sizeof(*m));
    m->bins = n_fft / 2 + 1;
    m->bin_hz = rate / n_fft;
    m->fb = calloc((size_t)(MEL_BANDS * m->bins), sizeof(float));
    m->warped = calloc((size_t)m->bins, sizeof(float));
    double lo = hz_to_mel(MEL_LO), hi = hz_to_mel(MEL_HI);
    double edges[MEL_BANDS + 2];
    for (int i = 0; i < MEL_BANDS + 2; i++) edges[i] = mel_to_hz(lo + (hi - lo) * i / (MEL_BANDS + 1));
    for (int b = 0; b < MEL_BANDS; b++) {
        double l = edges[b], c = edges[b + 1], r = edges[b + 2];
        double sum = 0;
        for (int k = 0; k < m->bins; k++) {
            double f = k * m->bin_hz;
            double w = 0;
            if (f > l && f <= c) w = (f - l) / (c - l);
            else if (f > c && f < r) w = (r - f) / (r - c);
            m->fb[b * m->bins + k] = (float)w;
            sum += w;
        }
        if (sum <= 0) {
            int k = (int)lround(c / m->bin_hz);
            if (k >= m->bins) k = m->bins - 1;
            m->fb[b * m->bins + k] = 1.0f;
        }
    }
    for (int i = 0; i < FEAT_CEPS; i++)
        for (int b = 0; b < MEL_BANDS; b++)
            m->dct[i][b] = (float)(sqrt(2.0 / MEL_BANDS) * cos(M_PI * (i + 1) * (b + 0.5) / MEL_BANDS));
    return m;
}

void mfcc_destroy(mfcc_t* m) {
    if (!m) return;
    free(m->fb);
    free(m->warped);
    free(m);
}

void mfcc_compute(mfcc_t* m, const float* power, float warp, float* ceps) {
    const float* p = power;
    if (warp != 1.0f) {
        for (int k = 0; k < m->bins; k++) {
            float src = k / warp;
            int i = (int)src;
            float a = src - i;
            if (i + 1 < m->bins) m->warped[k] = power[i] + a * (power[i + 1] - power[i]);
            else m->warped[k] = i < m->bins ? power[i] : 0.0f;
        }
        p = m->warped;
    }
    float logmel[MEL_BANDS];
    for (int b = 0; b < MEL_BANDS; b++) {
        const float* w = m->fb + b * m->bins;
        double e = 0;
        for (int k = 0; k < m->bins; k++) e += w[k] * p[k];
        logmel[b] = (float)log(e + 1e-12);
    }
    for (int i = 0; i < FEAT_CEPS; i++) {
        float acc = 0;
        for (int b = 0; b < MEL_BANDS; b++) acc += m->dct[i][b] * logmel[b];
        ceps[i] = acc;
    }
}

void feat_stack(const float* c_t, const float* c_t2, float f0, float* out) {
    for (int i = 0; i < FEAT_CEPS; i++) {
        out[i] = c_t[i];
        out[FEAT_CEPS + i] = 0.5f * (c_t[i] - c_t2[i]);
    }
    out[FEAT_F0] = 4.0f * log2f(f0 > 50.0f ? f0 : 50.0f);
}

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
