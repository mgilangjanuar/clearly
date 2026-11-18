#include "fft.h"

#include <math.h>
#include <stdlib.h>

struct fft {
    int n;
    float* cos_t;
    float* sin_t;
    int* rev;
};

fft_t* fft_create(int n) {
    if (n < 2 || (n & (n - 1))) return NULL;
    fft_t* f = calloc(1, sizeof(*f));
    f->n = n;
    f->cos_t = malloc(sizeof(float) * (size_t)(n / 2));
    f->sin_t = malloc(sizeof(float) * (size_t)(n / 2));
    f->rev = malloc(sizeof(int) * (size_t)n);
    for (int k = 0; k < n / 2; k++) {
        f->cos_t[k] = (float)cos(2.0 * M_PI * k / n);
        f->sin_t[k] = (float)sin(2.0 * M_PI * k / n);
    }
    int bits = 0;
    while ((1 << bits) < n) bits++;
    for (int i = 0; i < n; i++) {
        int r = 0;
        for (int b = 0; b < bits; b++)
            if (i & (1 << b)) r |= 1 << (bits - 1 - b);
        f->rev[i] = r;
    }
    return f;
}

void fft_destroy(fft_t* f) {
    if (!f) return;
    free(f->cos_t);
    free(f->sin_t);
    free(f->rev);
    free(f);
}

int fft_size(const fft_t* f) { return f->n; }

static void transform(const fft_t* f, float* re, float* im, float sign) {
    int n = f->n;
    for (int i = 0; i < n; i++) {
        int j = f->rev[i];
        if (i < j) {
            float t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        int half = len >> 1;
        int step = n / len;
        for (int i = 0; i < n; i += len) {
            for (int k = 0; k < half; k++) {
                float wr = f->cos_t[k * step];
                float wi = sign * f->sin_t[k * step];
                int a = i + k, b = a + half;
                float tr = wr * re[b] - wi * im[b];
                float ti = wr * im[b] + wi * re[b];
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
            }
        }
    }
}

void fft_forward(const fft_t* f, float* re, float* im) { transform(f, re, im, -1.0f); }

void fft_inverse(const fft_t* f, float* re, float* im) {
    transform(f, re, im, 1.0f);
    float s = 1.0f / (float)f->n;
    for (int i = 0; i < f->n; i++) {
        re[i] *= s;
        im[i] *= s;
    }
}
