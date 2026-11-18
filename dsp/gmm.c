#include "gmm.h"

#include <float.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static unsigned lcg(unsigned* s) {
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}

static void gmm_alloc(gmm_t* g, int k, int d) {
    g->k = k;
    g->d = d;
    g->w = calloc((size_t)k, sizeof(float));
    g->mu = calloc((size_t)(k * d), sizeof(float));
    g->var = calloc((size_t)(k * d), sizeof(float));
    g->lconst = calloc((size_t)k, sizeof(float));
}

static void gmm_update_consts(gmm_t* g) {
    for (int c = 0; c < g->k; c++) {
        double s = 0;
        for (int j = 0; j < g->d; j++) s += log(g->var[c * g->d + j]);
        g->lconst[c] = (float)(log(g->w[c] > 1e-12f ? g->w[c] : 1e-12f) - 0.5 * (g->d * log(2.0 * M_PI) + s));
    }
}

static float comp_ll(const gmm_t* g, int c, const float* x) {
    const float* mu = g->mu + c * g->d;
    const float* var = g->var + c * g->d;
    float q = 0;
    for (int j = 0; j < g->d; j++) {
        float diff = x[j] - mu[j];
        q += diff * diff / var[j];
    }
    return g->lconst[c] - 0.5f * q;
}

float gmm_loglik(const gmm_t* g, const float* x) {
    float best = -FLT_MAX;
    float lls[64];
    int k = g->k > 64 ? 64 : g->k;
    for (int c = 0; c < k; c++) {
        lls[c] = comp_ll(g, c, x);
        if (lls[c] > best) best = lls[c];
    }
    double s = 0;
    for (int c = 0; c < k; c++) s += exp(lls[c] - best);
    return best + (float)log(s);
}

float gmm_avg_loglik(const gmm_t* g, const float* x, int n) {
    double s = 0;
    for (int i = 0; i < n; i++) s += gmm_loglik(g, x + (size_t)i * g->d);
    return n ? (float)(s / n) : 0.0f;
}

static float sqdist(const float* a, const float* b, int d) {
    float s = 0;
    for (int j = 0; j < d; j++) {
        float t = a[j] - b[j];
        s += t * t;
    }
    return s;
}

int gmm_train(gmm_t* g, const float* x, int n, int d, int k, int iters, unsigned seed) {
    if (n < k * 4 || k > 64) return -1;
    gmm_alloc(g, k, d);
    float* gvar = calloc((size_t)d, sizeof(float));
    float* gmean = calloc((size_t)d, sizeof(float));
    for (int i = 0; i < n; i++)
        for (int j = 0; j < d; j++) gmean[j] += x[(size_t)i * d + j] / n;
    for (int i = 0; i < n; i++)
        for (int j = 0; j < d; j++) {
            float t = x[(size_t)i * d + j] - gmean[j];
            gvar[j] += t * t / n;
        }

    float* dist = malloc(sizeof(float) * (size_t)n);
    unsigned s = seed ? seed : 1;
    memcpy(g->mu, x + (size_t)(lcg(&s) % (unsigned)n) * d, sizeof(float) * (size_t)d);
    for (int c = 1; c < k; c++) {
        double total = 0;
        for (int i = 0; i < n; i++) {
            float best = FLT_MAX;
            for (int p = 0; p < c; p++) {
                float t = sqdist(x + (size_t)i * d, g->mu + p * d, d);
                if (t < best) best = t;
            }
            dist[i] = best;
            total += best;
        }
        double r = (double)(lcg(&s) % 1000000u) / 1000000.0 * total;
        int pick = n - 1;
        for (int i = 0; i < n; i++) {
            r -= dist[i];
            if (r <= 0) { pick = i; break; }
        }
        memcpy(g->mu + c * d, x + (size_t)pick * d, sizeof(float) * (size_t)d);
    }

    int* assign = malloc(sizeof(int) * (size_t)n);
    int* cnt = calloc((size_t)k, sizeof(int));
    for (int it = 0; it < 8; it++) {
        for (int i = 0; i < n; i++) {
            float best = FLT_MAX;
            int bc = 0;
            for (int c = 0; c < k; c++) {
                float t = sqdist(x + (size_t)i * d, g->mu + c * d, d);
                if (t < best) { best = t; bc = c; }
            }
            assign[i] = bc;
        }
        memset(g->mu, 0, sizeof(float) * (size_t)(k * d));
        memset(cnt, 0, sizeof(int) * (size_t)k);
        for (int i = 0; i < n; i++) {
            cnt[assign[i]]++;
            for (int j = 0; j < d; j++) g->mu[assign[i] * d + j] += x[(size_t)i * d + j];
        }
        for (int c = 0; c < k; c++) {
            if (cnt[c] == 0) {
                memcpy(g->mu + c * d, x + (size_t)(lcg(&s) % (unsigned)n) * d, sizeof(float) * (size_t)d);
                continue;
            }
            for (int j = 0; j < d; j++) g->mu[c * d + j] /= cnt[c];
        }
    }
    for (int c = 0; c < k; c++) {
        g->w[c] = 1.0f / k;
        for (int j = 0; j < d; j++) g->var[c * d + j] = gvar[j];
    }
    gmm_update_consts(g);

    float* resp = malloc(sizeof(float) * (size_t)n * k);
    double* nk = calloc((size_t)k, sizeof(double));
    double* sx = calloc((size_t)(k * d), sizeof(double));
    double* sxx = calloc((size_t)(k * d), sizeof(double));
    for (int it = 0; it < iters; it++) {
        memset(nk, 0, sizeof(double) * (size_t)k);
        memset(sx, 0, sizeof(double) * (size_t)(k * d));
        memset(sxx, 0, sizeof(double) * (size_t)(k * d));
        for (int i = 0; i < n; i++) {
            const float* xi = x + (size_t)i * d;
            float* r = resp + (size_t)i * k;
            float best = -FLT_MAX;
            for (int c = 0; c < k; c++) {
                r[c] = comp_ll(g, c, xi);
                if (r[c] > best) best = r[c];
            }
            double sum = 0;
            for (int c = 0; c < k; c++) {
                r[c] = expf(r[c] - best);
                sum += r[c];
            }
            for (int c = 0; c < k; c++) {
                float rc = (float)(r[c] / sum);
                nk[c] += rc;
                for (int j = 0; j < d; j++) {
                    sx[c * d + j] += rc * xi[j];
                    sxx[c * d + j] += rc * xi[j] * xi[j];
                }
            }
        }
        for (int c = 0; c < k; c++) {
            double nc = nk[c] > 1e-6 ? nk[c] : 1e-6;
            g->w[c] = (float)(nc / n);
            for (int j = 0; j < d; j++) {
                double m = sx[c * d + j] / nc;
                double v = sxx[c * d + j] / nc - m * m;
                double floor_v = 0.01 * gvar[j] + 1e-6;
                g->mu[c * d + j] = (float)m;
                g->var[c * d + j] = (float)(v > floor_v ? v : floor_v);
            }
        }
        gmm_update_consts(g);
    }
    free(resp); free(nk); free(sx); free(sxx);
    free(assign); free(cnt); free(dist); free(gvar); free(gmean);
    return 0;
}

void gmm_free(gmm_t* g) {
    free(g->w); free(g->mu); free(g->var); free(g->lconst);
    memset(g, 0, sizeof(*g));
}

int gmm_write(const gmm_t* g, FILE* f) {
    int32_t hdr[2] = {g->k, g->d};
    if (fwrite(hdr, sizeof(hdr), 1, f) != 1) return -1;
    size_t kd = (size_t)(g->k * g->d);
    if (fwrite(g->w, sizeof(float), (size_t)g->k, f) != (size_t)g->k) return -1;
    if (fwrite(g->mu, sizeof(float), kd, f) != kd) return -1;
    if (fwrite(g->var, sizeof(float), kd, f) != kd) return -1;
    return 0;
}

int gmm_read(gmm_t* g, FILE* f) {
    int32_t hdr[2];
    if (fread(hdr, sizeof(hdr), 1, f) != 1) return -1;
    if (hdr[0] <= 0 || hdr[0] > 64 || hdr[1] <= 0 || hdr[1] > 256) return -1;
    gmm_alloc(g, hdr[0], hdr[1]);
    size_t kd = (size_t)(g->k * g->d);
    if (fread(g->w, sizeof(float), (size_t)g->k, f) != (size_t)g->k) return -1;
    if (fread(g->mu, sizeof(float), kd, f) != kd) return -1;
    if (fread(g->var, sizeof(float), kd, f) != kd) return -1;
    gmm_update_consts(g);
    return 0;
}
