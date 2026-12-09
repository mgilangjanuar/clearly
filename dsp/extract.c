#include "extract.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "extract_weights.h"

#define F EXTRACT_BINS
#define IH_MAX 256
#define H_MAX 384
#define CTX_MAX 3
#define LOG_EPS 1e-6f
#define LOG_SHIFT 5.0f
#define LOG_SCALE 0.2f
#define WEIGHTS_MAGIC 0x57584C43u
#define WEIGHTS_VERSION 3u

typedef struct {
    const float *w, *b;
    int out, in;
} dense_t;

typedef struct {
    const float *wi, *wh, *bi, *bh;
    int in, h;
} gru_t;

typedef struct {
    const float *s, *t;
} affine_t;

// Weights version 3: header ctx, ih, h; then inp, a0, gru1, a1, gru2, a2, out. Written by train/export.py.
struct extractor {
    float* blob;
    int ctx, ih, h;
    dense_t inp, out;
    affine_t a0, a1, a2;
    gru_t g1, g2;
    float h1[H_MAX], h2[H_MAX];
    float x[CTX_MAX * F], h0[IH_MAX], hf[H_MAX], gi[3 * H_MAX], gh[3 * H_MAX];
    float cat[H_MAX + IH_MAX], m[F];
};

// y += W[:, :cols] x, W row-major with row stride ld.
static void matvec(const float* w, int rows, int cols, int ld, const float* x, float* y) {
    for (int r = 0; r < rows; r++) {
        const float* wr = w + (size_t)r * ld;
        float acc = 0.0f;
        for (int c = 0; c < cols; c++) acc += wr[c] * x[c];
        y[r] += acc;
    }
}

static float half_to_float(uint16_t h) {
    uint32_t s = (uint32_t)(h & 0x8000) << 16, e = (h >> 10) & 0x1F, m = h & 0x3FF, f;
    if (e == 0) {
        if (m == 0) f = s;
        else {
            e = 127 - 15 + 1;
            while (!(m & 0x400)) m <<= 1, e--;
            f = s | (e << 23) | ((m & 0x3FF) << 13);
        }
    } else if (e == 31) f = s | 0x7F800000u | (m << 13);
    else f = s | ((e + 127 - 15) << 23) | (m << 13);
    float out;
    memcpy(&out, &f, sizeof(out));
    return out;
}

typedef struct {
    const unsigned char* p;
    size_t left;
    float* dst;
} reader_t;

static uint32_t rd32(reader_t* r) {
    if (r->left < 4) return 0;
    uint32_t v;
    memcpy(&v, r->p, 4);
    r->p += 4;
    r->left -= 4;
    return v;
}

static const float* take(reader_t* r, size_t n) {
    if (rd32(r) != n || r->left < n * 2) return NULL;
    float* out = r->dst;
    for (size_t i = 0; i < n; i++) {
        uint16_t h;
        memcpy(&h, r->p + 2 * i, 2);
        out[i] = half_to_float(h);
    }
    r->p += n * 2;
    r->left -= n * 2;
    r->dst += n;
    return out;
}

static int take_dense(reader_t* r, dense_t* d, int out, int in) {
    d->out = out;
    d->in = in;
    d->w = take(r, (size_t)out * in);
    d->b = take(r, (size_t)out);
    return d->w && d->b;
}

static int take_gru(reader_t* r, gru_t* g, int in, int h) {
    g->in = in;
    g->h = h;
    g->wi = take(r, (size_t)3 * h * in);
    g->wh = take(r, (size_t)3 * h * h);
    g->bi = take(r, (size_t)3 * h);
    g->bh = take(r, (size_t)3 * h);
    return g->wi && g->wh && g->bi && g->bh;
}

static int take_affine(reader_t* r, affine_t* a, int n) {
    a->s = take(r, (size_t)n);
    a->t = take(r, (size_t)n);
    return a->s && a->t;
}

static void dense(const dense_t* d, const float* in, float* out) {
    memcpy(out, d->b, sizeof(float) * (size_t)d->out);
    matvec(d->w, d->out, d->in, d->in, in, out);
}

static float sigm(float v) { return 1.0f / (1.0f + expf(-v)); }

static void gru_step(const gru_t* g, const float* in, float* h, float* gi, float* gh) {
    const int H = g->h;
    memcpy(gi, g->bi, sizeof(float) * 3 * (size_t)H);
    matvec(g->wi, 3 * H, g->in, g->in, in, gi);
    memcpy(gh, g->bh, sizeof(float) * 3 * (size_t)H);
    matvec(g->wh, 3 * H, H, H, h, gh);
    for (int i = 0; i < H; i++) {
        float r = sigm(gi[i] + gh[i]);
        float z = sigm(gi[H + i] + gh[H + i]);
        float n = tanhf(gi[2 * H + i] + r * gh[2 * H + i]);
        h[i] = (1.0f - z) * n + z * h[i];
    }
}

extractor_t* extract_create(void) {
    reader_t r = {extract_weights_bin, extract_weights_bin_len, NULL};
    if (rd32(&r) != WEIGHTS_MAGIC || rd32(&r) != WEIGHTS_VERSION) return NULL;
    int ctx = (int)rd32(&r), ih = (int)rd32(&r), h = (int)rd32(&r);
    if (ctx < 1 || ctx > CTX_MAX || ih < 1 || ih > IH_MAX || h < 1 || h > H_MAX) return NULL;
    extractor_t* x = calloc(1, sizeof(*x));
    if (!x) return NULL;
    x->ctx = ctx, x->ih = ih, x->h = h;
    x->blob = malloc(extract_weights_bin_len * 2);
    if (!x->blob) {
        free(x);
        return NULL;
    }
    r.dst = x->blob;
    int ok = take_dense(&r, &x->inp, ih, ctx * F) && take_affine(&r, &x->a0, ih) && take_gru(&r, &x->g1, ih, h) &&
             take_affine(&r, &x->a1, h) && take_gru(&r, &x->g2, h, h) && take_affine(&r, &x->a2, h) &&
             take_dense(&r, &x->out, F, h + ih) && r.left == 0;
    if (!ok) {
        extract_destroy(x);
        return NULL;
    }
    return x;
}

void extract_destroy(extractor_t* x) {
    if (!x) return;
    free(x->blob);
    free(x);
}

void extract_reset(extractor_t* x) {
    memset(x->h1, 0, sizeof(x->h1));
    memset(x->h2, 0, sizeof(x->h2));
    memset(x->x, 0, sizeof(x->x));
}

static void log_feat(const float* power, float* out) {
    for (int k = 0; k < F; k++) out[k] = (logf(power[k] + LOG_EPS) + LOG_SHIFT) * LOG_SCALE;
}

void extract_step(extractor_t* x, const float* power, float* mask) {
    const int IH = x->ih, H = x->h, C = x->ctx;
    // Input frames oldest first: [t - C + 1, ..., t].
    memmove(x->x, x->x + F, sizeof(float) * (size_t)(C - 1) * F);
    log_feat(power, x->x + (size_t)(C - 1) * F);
    dense(&x->inp, x->x, x->h0);
    for (int i = 0; i < IH; i++) x->h0[i] = tanhf(x->h0[i]) * x->a0.s[i] + x->a0.t[i];
    gru_step(&x->g1, x->h0, x->h1, x->gi, x->gh);
    for (int i = 0; i < H; i++) x->hf[i] = x->h1[i] * x->a1.s[i] + x->a1.t[i];
    gru_step(&x->g2, x->hf, x->h2, x->gi, x->gh);
    for (int i = 0; i < H; i++) x->cat[i] = x->h2[i] * x->a2.s[i] + x->a2.t[i];
    memcpy(x->cat + H, x->h0, sizeof(float) * (size_t)IH);
    dense(&x->out, x->cat, x->m);
    for (int k = 0; k < F; k++) mask[k] = sigm(x->m[k]);
}
