#include "extract.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "extract_weights.h"

#define F EXTRACT_BINS
#define E EXTRACT_EMB
#define EH 256
#define IH_MAX 256
#define H_MAX 384
#define CTX_MAX 3
#define LOG_EPS 1e-6f
#define LOG_SHIFT 5.0f
#define LOG_SCALE 0.2f
#define WEIGHTS_MAGIC 0x57584C43u

typedef struct {
    const float *w, *b;
    int out, in;
} dense_t;

typedef struct {
    const float *wi, *wh, *bi, *bh;
    int in, h;
} gru_t;

typedef struct {
    float h1[H_MAX], h2[H_MAX];
    float ein1[3 * H_MAX], ein2[3 * H_MAX];
    float g0[IH_MAX], b0[IH_MAX], g1[H_MAX], b1[H_MAX], g2[H_MAX], b2[H_MAX];
} spk_state_t;

// Version 1 weights: 1 input frame, IH 128, H 192. Version 2 adds ctx, ih, h and FiLM after the second GRU.
struct extractor {
    float* blob;
    int ctx, ih, h, film2_on;
    dense_t e1, e2, eo, inp, out, film0, film1, film2;
    gru_t g1, g2;
    int n;
    spk_state_t spk[EXTRACT_MAX_SPK];
    float x[CTX_MAX * F], h0[IH_MAX], hs[IH_MAX], h1f[H_MAX], h2f[H_MAX], gi[3 * H_MAX], gh[3 * H_MAX];
    float cat[H_MAX + IH_MAX], m[F], film[2 * H_MAX];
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

static void dense(const dense_t* d, const float* in, float* out) {
    memcpy(out, d->b, sizeof(float) * (size_t)d->out);
    matvec(d->w, d->out, d->in, d->in, in, out);
}

static float sigm(float v) { return 1.0f / (1.0f + expf(-v)); }

// ein: the embedding's constant share of W_i * input, precomputed per speaker.
static void gru_step(const gru_t* g, const float* in, int in_n, const float* ein, float* h, float* gi, float* gh) {
    const int H = g->h;
    for (int i = 0; i < 3 * H; i++) gi[i] = g->bi[i] + ein[i];
    matvec(g->wi, 3 * H, in_n, g->in, in, gi);
    memcpy(gh, g->bh, sizeof(float) * 3 * H);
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
    if (rd32(&r) != WEIGHTS_MAGIC) return NULL;
    uint32_t ver = rd32(&r);
    int ctx = 1, ih = 128, h = 192, f2 = 0;
    if (ver == 2u) {
        ctx = (int)rd32(&r), ih = (int)rd32(&r), h = (int)rd32(&r), f2 = (int)rd32(&r);
    } else if (ver != 1u) {
        return NULL;
    }
    if (ctx < 1 || ctx > CTX_MAX || ih < 1 || ih > IH_MAX || h < 1 || h > H_MAX) return NULL;
    extractor_t* x = calloc(1, sizeof(*x));
    if (!x) return NULL;
    x->ctx = ctx, x->ih = ih, x->h = h, x->film2_on = f2;
    x->blob = malloc(extract_weights_bin_len * 2);
    if (!x->blob) {
        free(x);
        return NULL;
    }
    r.dst = x->blob;
    int ok = take_dense(&r, &x->e1, EH, F) && take_dense(&r, &x->e2, EH, EH) && take_dense(&r, &x->eo, E, 2 * EH) &&
             take_dense(&r, &x->inp, ih, ctx * F) && take_gru(&r, &x->g1, ih + E, h) && take_gru(&r, &x->g2, h + E, h) &&
             take_dense(&r, &x->out, F, h + ih) && take_dense(&r, &x->film0, 2 * ih, E) &&
             take_dense(&r, &x->film1, 2 * h, E) && (!f2 || take_dense(&r, &x->film2, 2 * h, E));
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

static void log_feat(const float* power, float* out) {
    for (int k = 0; k < F; k++) out[k] = (logf(power[k] + LOG_EPS) + LOG_SHIFT) * LOG_SCALE;
}

int extract_embed(const extractor_t* x, const float* power, int frames, int stride, float* emb) {
    if (frames <= 0) return -1;
    double sum[EH] = {0}, sq[EH] = {0};
    float f[F], a[EH], b[EH];
    for (int t = 0; t < frames; t++) {
        log_feat(power + (size_t)t * stride, f);
        dense(&x->e1, f, a);
        for (int i = 0; i < EH; i++) a[i] = a[i] > 0 ? a[i] : 0;
        dense(&x->e2, a, b);
        for (int i = 0; i < EH; i++) {
            float v = b[i] > 0 ? b[i] : 0;
            sum[i] += v;
            sq[i] += (double)v * v;
        }
    }
    float pooled[2 * EH];
    for (int i = 0; i < EH; i++) {
        double mean = sum[i] / frames, var = sq[i] / frames - mean * mean;
        pooled[i] = (float)mean;
        pooled[EH + i] = (float)sqrt((var > 0 ? var : 0) + 1e-5);
    }
    dense(&x->eo, pooled, emb);
    double n = 0;
    for (int i = 0; i < E; i++) n += (double)emb[i] * emb[i];
    float s = (float)(1.0 / (sqrt(n) > 1e-12 ? sqrt(n) : 1e-12));
    for (int i = 0; i < E; i++) emb[i] *= s;
    return 0;
}

void extract_set_speakers(extractor_t* x, const float* embs, int n) {
    const int IH = x->ih, H = x->h;
    if (n > EXTRACT_MAX_SPK) n = EXTRACT_MAX_SPK;
    x->n = n < 0 ? 0 : n;
    memset(x->x, 0, sizeof(x->x));
    for (int s = 0; s < x->n; s++) {
        spk_state_t* st = &x->spk[s];
        memset(st, 0, sizeof(*st));
        const float* e = embs + (size_t)s * E;
        matvec(x->g1.wi + IH, 3 * H, E, x->g1.in, e, st->ein1);
        matvec(x->g2.wi + H, 3 * H, E, x->g2.in, e, st->ein2);
        dense(&x->film0, e, x->film);
        memcpy(st->g0, x->film, sizeof(float) * IH);
        memcpy(st->b0, x->film + IH, sizeof(float) * IH);
        dense(&x->film1, e, x->film);
        memcpy(st->g1, x->film, sizeof(float) * H);
        memcpy(st->b1, x->film + H, sizeof(float) * H);
        if (x->film2_on) {
            dense(&x->film2, e, x->film);
            memcpy(st->g2, x->film, sizeof(float) * H);
            memcpy(st->b2, x->film + H, sizeof(float) * H);
        }
    }
}

int extract_speakers(const extractor_t* x) { return x ? x->n : 0; }

void extract_step(extractor_t* x, const float* power, float* mask) {
    const int IH = x->ih, H = x->h, C = x->ctx;
    // Input frames oldest first: [t - C + 1, ..., t].
    memmove(x->x, x->x + F, sizeof(float) * (size_t)(C - 1) * F);
    log_feat(power, x->x + (size_t)(C - 1) * F);
    dense(&x->inp, x->x, x->h0);
    for (int i = 0; i < IH; i++) x->h0[i] = tanhf(x->h0[i]);
    for (int k = 0; k < F; k++) mask[k] = 0.0f;
    for (int s = 0; s < x->n; s++) {
        spk_state_t* st = &x->spk[s];
        for (int i = 0; i < IH; i++) x->hs[i] = x->h0[i] * (1.0f + st->g0[i]) + st->b0[i];
        gru_step(&x->g1, x->hs, IH, st->ein1, st->h1, x->gi, x->gh);
        for (int i = 0; i < H; i++) x->h1f[i] = st->h1[i] * (1.0f + st->g1[i]) + st->b1[i];
        gru_step(&x->g2, x->h1f, H, st->ein2, st->h2, x->gi, x->gh);
        if (x->film2_on)
            for (int i = 0; i < H; i++) x->h2f[i] = st->h2[i] * (1.0f + st->g2[i]) + st->b2[i];
        memcpy(x->cat, x->film2_on ? x->h2f : st->h2, sizeof(float) * H);
        memcpy(x->cat + H, x->hs, sizeof(float) * IH);
        dense(&x->out, x->cat, x->m);
        for (int k = 0; k < F; k++) {
            float v = sigm(x->m[k]);
            if (v > mask[k]) mask[k] = v;
        }
    }
    if (x->n == 0)
        for (int k = 0; k < F; k++) mask[k] = 1.0f;
}
