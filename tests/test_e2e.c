// Builds meeting-like mixes from TTS clips, runs them through the processor (start level unknown)
// and checks what survives in each segment. Talker levels are relative to the near talker.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../cli/wav.h"
#include "../dsp/processor.h"

#define RATE PROC_RATE
#define NEAR_DBFS -26.0
#define PASS_DB -3.0
#define CUT_DB -25.0
#define CLAMP_DB -10.0

typedef struct {
    const char* label;
    int start, len;
    int kind;
    const char* xfail;
} seg_t;

enum { PASS, CUT, CLAMP };

typedef struct {
    float* x;
    int n;
} clip_t;

static unsigned rng = 99;
static float frand(void) {
    rng = rng * 1664525u + 1013904223u;
    return (float)((rng >> 8) & 0xFFFFFF) / 16777216.0f * 2.0f - 1.0f;
}

static double energy(const float* x, int n) {
    double s = 0;
    for (int i = 0; i < n; i++) s += (double)x[i] * x[i];
    return s;
}

static double kept_db(const float* y, const float* x, int n) {
    return 10 * log10((energy(y, n) + 1e-20) / (energy(x, n) + 1e-20));
}

static int cmp_double(const void* a, const void* b) {
    double x = *(const double*)a, y = *(const double*)b;
    return x < y ? -1 : x > y;
}

typedef struct {
    double* lv;
    int n, cap;
} levels_t;

static void collect(void* ctx, const proc_frame_t* f) {
    levels_t* l = ctx;
    if (f->voiced && l->n < l->cap) l->lv[l->n++] = f->level_db;
}

// Speaking level as the processor defines it: 80th percentile of the level of its voiced frames.
static double speaking_db(const float* x, int n) {
    proc_params_t pp;
    proc_params_default(&pp);
    processor_t* p = processor_create(&pp);
    levels_t l = {malloc(sizeof(double) * (size_t)(n / PROC_HOP + 64)), 0, n / PROC_HOP + 64};
    processor_set_frame_cb(p, collect, &l);
    int lead = RATE, len = lead + n + RATE;
    float* in = calloc((size_t)len, sizeof(float));
    float* out = malloc(sizeof(float) * (size_t)(len + PROC_N));
    memcpy(in + lead, x, sizeof(float) * (size_t)n);
    processor_process(p, in, len, out, len + PROC_N);
    qsort(l.lv, (size_t)l.n, sizeof(double), cmp_double);
    double q = l.n ? l.lv[(int)(0.8 * (l.n - 1) + 0.5)] : -200;
    processor_destroy(p);
    free(l.lv);
    free(in);
    free(out);
    return q;
}

// Loads a 48 kHz clip, trims silence at both ends and scales its speaking level to NEAR_DBFS.
static clip_t load_clip(const char* path) {
    clip_t c;
    double rate;
    char err[256];
    if (wav_read_mono(path, &c.x, &c.n, &rate, err, sizeof(err)) != 0) {
        fprintf(stderr, "%s\n", err);
        exit(1);
    }
    if (rate != RATE) {
        fprintf(stderr, "%s must be 48 kHz\n", path);
        exit(1);
    }
    int fr = RATE / 100, nf = c.n / fr, first = -1, last = -1;
    double peak = 0;
    for (int f = 0; f < nf; f++) peak = fmax(peak, energy(c.x + f * fr, fr));
    for (int f = 0; f < nf; f++) {
        if (energy(c.x + f * fr, fr) < peak * 1e-4) continue;
        if (first < 0) first = f;
        last = f;
    }
    c.n = (last - first + 1) * fr;
    memmove(c.x, c.x + first * fr, sizeof(float) * (size_t)c.n);
    double lvl = speaking_db(c.x, c.n);
    double g = pow(10.0, (NEAR_DBFS - lvl) / 20.0);
    for (int i = 0; i < c.n; i++) c.x[i] = (float)(c.x[i] * g);
    printf("  %-28s %.1f s, speaking level %.1f dBFS, scaled by %+.1f dB\n", strrchr(path, '/') ? strrchr(path, '/') + 1 : path,
           (double)c.n / RATE, lvl, NEAR_DBFS - lvl);
    return c;
}

typedef struct {
    float* x;
    int n, pos, nseg;
    seg_t segs[16];
} mix_t;

static void mix_init(mix_t* m, int cap) {
    memset(m, 0, sizeof(*m));
    m->x = calloc((size_t)cap, sizeof(float));
    m->n = cap;
    m->pos = 2 * RATE;
}

static void mix_add(mix_t* m, const char* label, const float* src, int len, double rel_db, int kind, double gap_s) {
    float g = (float)pow(10.0, rel_db / 20.0);
    for (int i = 0; i < len; i++) m->x[m->pos + i] += g * src[i];
    int trim = len > 4 * 2400 ? 2400 : 0;
    m->segs[m->nseg++] = (seg_t){label, m->pos + trim, len - 2 * trim, kind, NULL};
    m->pos += len + (int)(gap_s * RATE);
}

static void mix_noise(mix_t* m) {
    m->n = m->pos + RATE;
    for (int i = 0; i < m->n; i++) m->x[i] += 0.002f * frand();
}

static float* run(const float* x, int n, int* extracting) {
    proc_params_t pp;
    proc_params_default(&pp);
    pp.level = 0;
    processor_t* p = processor_create(&pp);
    if (extracting) *extracting = processor_extracting(p);
    int lat = processor_latency(p);
    int len = n + lat + 2 * PROC_N;
    float* in = calloc((size_t)len, sizeof(float));
    float* out = calloc((size_t)len + PROC_N, sizeof(float));
    memcpy(in, x, sizeof(float) * (size_t)n);
    int total = 0;
    for (int off = 0; off < len; off += 512) {
        int k = len - off < 512 ? len - off : 512;
        total += processor_process(p, in + off, k, out + total, len + PROC_N - total);
    }
    float* y = malloc(sizeof(float) * (size_t)n);
    memcpy(y, out + lat, sizeof(float) * (size_t)n);
    processor_destroy(p);
    free(in);
    free(out);
    return y;
}

static int run_case(const char* title, const mix_t* m, const char* out_path) {
    float* y = run(m->x, m->n, NULL);
    if (out_path) wav_write_mono16(out_path, y, m->n, RATE);
    printf("\n%s\n", title);
    printf("  %-40s %10s   %s\n", "segment", "kept", "verdict");
    int fails = 0;
    for (int i = 0; i < m->nseg; i++) {
        const seg_t* s = &m->segs[i];
        double kept = kept_db(y + s->start, m->x + s->start, s->len);
        int ok = s->kind == PASS ? kept >= PASS_DB : s->kind == CUT ? kept <= CUT_DB : kept <= CLAMP_DB;
        const char* want = s->kind == PASS ? "pass, -3 dB or better" : s->kind == CUT ? "cut by 25 dB or more" : "clamp by 10 dB or more";
        const char* verdict = ok ? (s->xfail ? "XPASS" : "ok   ") : (s->xfail ? "XFAIL" : "FAIL ");
        fails += !ok && !s->xfail;
        printf("  %-40s %7.1f dB   %s (%s)\n", s->label, kept, verdict, want);
        if (s->xfail) printf("  %-40s expected failure: %s\n", "", s->xfail);
    }
    free(y);
    return fails;
}

// Information only: the near mask on overlapped speech. It never fails the run.
static void run_extract(const clip_t* near, const clip_t* other, double rel_db, const char* out_path) {
    int n = near->n < other->n ? near->n : other->n, ext = 0;
    float g = (float)pow(10.0, rel_db / 20.0);
    float* o = malloc(sizeof(float) * (size_t)n);
    float* mix = malloc(sizeof(float) * (size_t)n);
    for (int i = 0; i < n; i++) o[i] = g * other->x[i], mix[i] = near->x[i] + o[i];
    float* ym = run(mix, n, &ext);
    if (!ext) {
        printf("  overlap, other talker %+.0f dB: skipped, mask off (weights are not version 3)\n", rel_db);
    } else {
        float* ya = run(near->x, n, NULL);
        float* yo = run(o, n, NULL);
        if (out_path) wav_write_mono16(out_path, ym, n, RATE);
        double err = 0;
        for (int i = 0; i < n; i++) err += (double)(ym[i] - near->x[i]) * (ym[i] - near->x[i]);
        printf("  overlap, other talker %+.0f dB: near alone %5.1f dB, other alone %6.1f dB, overlap SDR gain %+5.1f dB (info)\n",
               rel_db, kept_db(ya, near->x, n), kept_db(yo, o, n), 10 * log10(energy(o, n) / (err + 1e-20)));
        free(ya);
        free(yo);
    }
    free(o);
    free(mix);
    free(ym);
}

int main(int argc, char** argv) {
    if (argc < 7) {
        fprintf(stderr, "usage: test_e2e <near_a.wav> <near_b.wav> <cohost.wav> <stranger.wav> <stranger2.wav> <outdir>\n");
        return 2;
    }
    clip_t near_a = load_clip(argv[1]), near_b = load_clip(argv[2]), cohost = load_clip(argv[3]);
    clip_t stranger = load_clip(argv[4]), stranger2 = load_clip(argv[5]);
    const char* outdir = argv[6];
    char path[1024];

    int clicks = RATE;
    float* burst = calloc((size_t)clicks, sizeof(float));
    for (int k = 0; k < 8; k++)
        for (int i = 0; i < 600; i++) burst[k * 6000 + i] = 0.7f * frand() * expf(-i / 120.0f);
    int clap_n = RATE / 50;
    float* clap = malloc(sizeof(float) * (size_t)clap_n);
    for (int i = 0; i < clap_n; i++) clap[i] = 0.9f * frand() * expf(-i / 200.0f);

    mix_t a;
    mix_init(&a, 2 * near_a.n + 2 * near_b.n + stranger.n + stranger2.n + clicks + clap_n + 12 * RATE);
    mix_add(&a, "near talker alone", near_a.x, near_a.n, 0, PASS, 1.0);
    mix_add(&a, "stranger -14 dB after the near talker", stranger.x, stranger.n, -14, CUT, 1.0);
    a.segs[a.nseg - 1].xfail = "utterance onsets within near_db pass as near, then TRK_TAIL passes the next frames";
    mix_add(&a, "near talker again", near_b.x, near_b.n, 0, PASS, 0.15);
    mix_add(&a, "stranger -14 dB, 0.15 s after near", stranger2.x, stranger2.n, -14, CUT, 1.0);
    mix_add(&a, "near talker after the strangers", near_a.x, near_a.n, 0, PASS, 0.2);
    mix_add(&a, "loud clap between words", clap, clap_n, 0, CLAMP, 0.8);
    mix_add(&a, "keyboard / clatter", burst, clicks, 0, CLAMP, 1.0);
    mix_add(&a, "near talker leans back, -8 dB", near_b.x, near_b.n, -8, PASS, 1.0);
    mix_noise(&a);
    a.segs[a.nseg++] = (seg_t){"fan noise only (lead-in)", RATE, RATE / 2, CUT, NULL};
    snprintf(path, sizeof(path), "%s/mix_near.wav", outdir);
    wav_write_mono16(path, a.x, a.n, RATE);

    mix_t b;
    mix_init(&b, 2 * near_a.n + 2 * cohost.n + near_b.n + 8 * RATE);
    mix_add(&b, "near talker", near_a.x, near_a.n, 0, PASS, 0.5);
    mix_add(&b, "co-host, same level", cohost.x, cohost.n, 0, PASS, 0.5);
    mix_add(&b, "near talker again", near_b.x, near_b.n, 0, PASS, 0.5);
    mix_add(&b, "co-host again", cohost.x, cohost.n, 0, PASS, 1.0);
    mix_noise(&b);
    snprintf(path, sizeof(path), "%s/mix_cohost.wav", outdir);
    wav_write_mono16(path, b.x, b.n, RATE);

    int fails = 0;
    snprintf(path, sizeof(path), "%s/out_near.wav", outdir);
    fails += run_case("case 1: near talker, strangers 14 dB lower, noise bursts", &a, path);
    snprintf(path, sizeof(path), "%s/out_cohost.wav", outdir);
    fails += run_case("case 2: two near talkers at the same level", &b, path);

    printf("\ncase 3: near mask on overlapped speech (information only)\n");
    snprintf(path, sizeof(path), "%s/out_overlap.wav", outdir);
    run_extract(&near_a, &stranger, -6, path);

    printf("\n%s (%d failure%s); listen: %s/mix_*.wav vs out_*.wav\n", fails ? "FAILED" : "PASSED", fails,
           fails == 1 ? "" : "s", outdir);
    free(a.x);
    free(b.x);
    free(burst);
    free(clap);
    free(near_a.x);
    free(near_b.x);
    free(cohost.x);
    free(stranger.x);
    free(stranger2.x);
    return fails ? 1 : 0;
}
