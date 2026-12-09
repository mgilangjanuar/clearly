#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../dsp/extract.h"
#include "../dsp/fft.h"
#include "../dsp/processor.h"
#include "../dsp/resampler.h"

#define RATE PROC_RATE
#define HOP PROC_HOP
#define GOLDEN_MAGIC 0x474E4C43u

static int failures = 0;
#define CHECK(cond, ...)                         \
    do {                                         \
        if (cond) {                              \
            printf("  ok    ");                  \
        } else {                                 \
            printf("  FAIL  ");                  \
            failures++;                          \
        }                                        \
        printf(__VA_ARGS__);                     \
        printf("\n");                            \
    } while (0)

static unsigned rng = 12345;
static float frand(void) {
    rng = rng * 1664525u + 1013904223u;
    return (float)((rng >> 8) & 0xFFFFFF) / 16777216.0f * 2.0f - 1.0f;
}
static float gauss(void) {
    float s = 0;
    for (int i = 0; i < 12; i++) s += frand() * 0.5f + 0.5f;
    return s - 6.0f;
}

static double rms(const float* x, int n) {
    double s = 0;
    for (int i = 0; i < n; i++) s += (double)x[i] * x[i];
    return sqrt(s / (n ? n : 1));
}

static void test_fft(void) {
    puts("fft");
    int n = 1024;
    fft_t* f = fft_create(n);
    float re[1024], im[1024], r0[1024];
    for (int i = 0; i < n; i++) {
        re[i] = r0[i] = frand();
        im[i] = 0;
    }
    fft_forward(f, re, im);
    fft_inverse(f, re, im);
    double err = 0;
    for (int i = 0; i < n; i++) err = fmax(err, fabs(re[i] - r0[i]));
    CHECK(err < 1e-5, "round trip max error %.2e", err);
    for (int i = 0; i < n; i++) {
        re[i] = (float)cos(2 * M_PI * 37 * i / n);
        im[i] = 0;
    }
    fft_forward(f, re, im);
    CHECK(fabs(re[37] - n / 2.0) < 1e-2 && fabs(re[36]) < 1e-2, "cosine lands in bin 37 (%.1f)", re[37]);
    fft_destroy(f);
}

static void test_resampler(void) {
    puts("resampler");
    double in_rate = 44100, out_rate = 48000;
    int n = 44100;
    float* x = malloc(sizeof(float) * n);
    for (int i = 0; i < n; i++) x[i] = 0.5f * (float)sin(2 * M_PI * 1000.0 * i / in_rate);
    resampler_t* r = resampler_create(in_rate, out_rate, 1024);
    float* y = malloc(sizeof(float) * 60000);
    int total = 0;
    for (int off = 0; off < n; off += 1000) {
        int k = n - off < 1000 ? n - off : 1000;
        total += resampler_process(r, x + off, k, y + total, 60000 - total);
    }
    CHECK(abs(total - 48000) < 40, "44.1k -> 48k produced %d samples for 1 s", total);
    double err = 0;
    int start = 2000;
    double best = 1e9;
    for (int lag = 0; lag < 40; lag++) {
        err = 0;
        for (int i = start; i < total - 100; i++) {
            double ref = 0.5 * sin(2 * M_PI * 1000.0 * (i - lag) / out_rate);
            err += (y[i] - ref) * (y[i] - ref);
        }
        if (err < best) best = err;
    }
    double snr = 10 * log10((0.125 * (total - 100 - start)) / best);
    CHECK(snr > 60, "1 kHz sine reconstruction SNR %.1f dB", snr);
    resampler_destroy(r);
    free(x);
    free(y);
}

static void run_proc(processor_t* p, const float* x, int n, float* y) {
    int lat = processor_latency(p);
    int total = 0;
    float* tmp = malloc(sizeof(float) * (size_t)(n + lat + 4 * PROC_N));
    float* buf = calloc((size_t)(n + lat + 4 * PROC_N), sizeof(float));
    memcpy(buf, x, sizeof(float) * (size_t)n);
    int len = n + lat + 2 * PROC_N;
    for (int off = 0; off < len; off += 700) {
        int k = len - off < 700 ? len - off : 700;
        total += processor_process(p, buf + off, k, tmp + total, len + 4 * PROC_N - total);
    }
    memcpy(y, tmp + lat, sizeof(float) * (size_t)n);
    free(tmp);
    free(buf);
}

static void test_wola_identity(void) {
    puts("processor passthrough");
    proc_params_t pp;
    proc_params_default(&pp);
    pp.suppress_db = 0;
    pp.gate = 0;
    pp.ceiling = 0;
    pp.limiter = 0;
    pp.level = 0;
    pp.extract = 0;
    pp.hpf_hz = 0;
    pp.lookahead_hops = 2;
    processor_t* p = processor_create(&pp);
    int n = 48000;
    float* x = malloc(sizeof(float) * n);
    float* y = malloc(sizeof(float) * n);
    for (int i = 0; i < n; i++) x[i] = 0.3f * frand();
    run_proc(p, x, n, y);
    double err = 0;
    for (int i = PROC_N; i < n - PROC_N; i++) err = fmax(err, fabs(y[i] - x[i]));
    CHECK(err < 1e-4, "WOLA reconstructs input exactly at the reported latency (max error %.2e)", err);
    processor_destroy(p);
    free(x);
    free(y);
}

static void test_denoise(void) {
    puts("noise suppression");
    proc_params_t pp;
    proc_params_default(&pp);
    pp.gate = 0;
    pp.ceiling = 0;
    pp.level = 0;
    processor_t* p = processor_create(&pp);
    int n = 48000 * 6;
    float* x = malloc(sizeof(float) * n);
    float* clean = malloc(sizeof(float) * n);
    float* y = malloc(sizeof(float) * n);
    for (int i = 0; i < n; i++) {
        double t = (double)i / 48000;
        int on = (int)(t * 2) % 2 == 1 && t > 2.0;
        double f0 = 140;
        double v = 0;
        for (int h = 1; h <= 12; h++) v += sin(2 * M_PI * f0 * h * t) / h;
        clean[i] = on ? (float)(0.15 * v) : 0.0f;
        x[i] = clean[i] + 0.02f * gauss();
    }
    run_proc(p, x, n, y);
    double noise_in = 0, noise_out = 0, sig_in = 0, sig_out = 0;
    for (int i = 48000 * 2; i < n; i++) {
        double t = (double)i / 48000;
        double phase = fmod(t * 2, 1.0);
        if (phase < 0.15 || phase > 0.85) continue;
        if (clean[i] == 0.0f) {
            noise_in += (double)x[i] * x[i];
            noise_out += (double)y[i] * y[i];
        } else {
            sig_in += (double)clean[i] * clean[i];
            sig_out += (double)y[i] * y[i];
        }
    }
    double nr = 10 * log10(noise_in / (noise_out + 1e-20));
    double sl = 10 * log10(sig_out / sig_in);
    CHECK(nr > 15, "stationary noise reduced by %.1f dB in pauses", nr);
    CHECK(sl > -2.0, "harmonic signal level change %.2f dB", sl);
    processor_destroy(p);
    free(x);
    free(clean);
    free(y);
}

static void test_gate(void) {
    puts("voice gate");
    proc_params_t pp;
    proc_params_default(&pp);
    pp.level = 0;
    processor_t* p = processor_create(&pp);
    int n = 48000 * 8;
    float* x = malloc(sizeof(float) * n);
    float* y = malloc(sizeof(float) * n);
    for (int i = 0; i < n; i++) {
        double t = (double)i / 48000;
        double v = 0.005 * gauss();
        if (t > 3 && t < 4) {
            for (int h = 1; h <= 10; h++) v += 0.12 * sin(2 * M_PI * 160 * h * t) / h;
        }
        if (t > 5.5 && t < 5.52) v += 0.8 * gauss();
        if (t > 6 && t < 7) v += 0.1 * gauss();
        x[i] = (float)v;
    }
    run_proc(p, x, n, y);
    double voice = 20 * log10(rms(y + 48000 * 3 + 4800, 38400) / rms(x + 48000 * 3 + 4800, 38400));
    double clap = 20 * log10(rms(y + (int)(48000 * 5.5), 960) / rms(x + (int)(48000 * 5.5), 960));
    double hiss = 20 * log10(rms(y + 48000 * 6 + 19200, 28800) / rms(x + 48000 * 6 + 19200, 28800));
    CHECK(voice > -2, "voiced tone passes (%.1f dB)", voice);
    CHECK(clap < -30, "loud click outside speech gated (%.1f dB)", clap);
    CHECK(hiss < -30, "loud broadband noise gated after its first 0.4 s (%.1f dB)", hiss);
    processor_destroy(p);
    free(x);
    free(y);
}

static void test_level(void) {
    puts("voice leveler");
    proc_params_t pp;
    proc_params_default(&pp);
    processor_t* p = processor_create(&pp);
    int n = 48000 * 10;
    float* x = malloc(sizeof(float) * n);
    float* y = malloc(sizeof(float) * n);
    double ph = 0, in_e = 0, out_e = 0;
    int m = 0;
    for (int i = 0; i < n; i++) {
        double t = (double)i / 48000;
        int on = t > 1 && fmod(t, 0.6) < 0.4;
        ph += 2 * M_PI * (140 + 20 * sin(2 * M_PI * 0.7 * t)) / 48000;
        double v = 0.0005 * gauss();
        if (on)
            for (int h = 1; h <= 10; h++) v += 0.012 * sin(h * ph) / h;
        x[i] = (float)v;
    }
    run_proc(p, x, n, y);
    for (int i = 48000 * 7; i < n; i++) {
        double ft = fmod((double)i / 48000, 0.6);
        if (ft < 0.05 || ft > 0.35) continue;
        in_e += (double)x[i] * x[i], out_e += (double)y[i] * y[i], m++;
    }
    double in = 10 * log10(in_e / m), out = 10 * log10(out_e / m);
    CHECK(out > pp.level_target_db - 3 && out < pp.level_target_db + 3, "quiet voice at %.1f dBFS leaves at %.1f dBFS",
          in, out);
    processor_destroy(p);
    free(x);
    free(y);
}

static void test_extract_golden(void) {
    puts("voice extractor");
    extractor_t* x = extract_create();
    FILE* f = fopen("tests/extract_golden.bin", "rb");
    uint32_t hdr[3] = {0, 0, 0};
    int has_magic = f && fread(hdr, sizeof(hdr), 1, f) == 1 && hdr[0] == GOLDEN_MAGIC;
    if (!x || !has_magic) {
        printf("  skipped mask golden test: %s%s%s\n", x ? "" : "weights are not version 3",
               !x && !has_magic ? "; " : "", has_magic ? "" : f ? "golden file has no magic" : "golden file missing");
        if (f) fclose(f);
        extract_destroy(x);
        return;
    }
    int t = (int)hdr[1], bins = (int)hdr[2];
    CHECK(bins >= EXTRACT_BINS, "golden vector has %d bins", bins);
    float* noisy = malloc(sizeof(float) * (size_t)t * bins);
    float* mask_ref = malloc(sizeof(float) * (size_t)t * EXTRACT_BINS);
    int ok = bins >= EXTRACT_BINS && fread(noisy, sizeof(float), (size_t)t * bins, f) == (size_t)t * bins &&
             fread(mask_ref, sizeof(float), (size_t)t * EXTRACT_BINS, f) == (size_t)t * EXTRACT_BINS;
    fclose(f);
    CHECK(ok, "golden vector readable (%d frames)", t);
    if (ok) {
        float dm = 0, mask[EXTRACT_BINS];
        for (int i = 0; i < t; i++) {
            extract_step(x, noisy + (size_t)i * bins, mask);
            for (int k = 0; k < EXTRACT_BINS; k++)
                dm = fmaxf(dm, fabsf(mask[k] - mask_ref[(size_t)i * EXTRACT_BINS + k]));
        }
        CHECK(dm < 1e-4f, "mask matches PyTorch (max err %.2g)", dm);
    }
    free(noisy);
    free(mask_ref);
    extract_destroy(x);
}

// Synthetic talker: harmonic complex near f0 with vibrato, about 4.5 syllables/s, utterances split by 0.35 s pauses.
static const double utt_len[] = {2.2, 1.7, 2.6, 1.9};
#define UTT_GAP 0.35

static double voice_env(double t) {
    double cycle = 0;
    for (int i = 0; i < 4; i++) cycle += utt_len[i] + UTT_GAP;
    double u = fmod(t, cycle);
    for (int i = 0; i < 4; i++) {
        if (u < utt_len[i]) {
            double s = sin(M_PI * fmod(u * 4.5, 1.0));
            double ramp = fmin(1.0, fmin(u, utt_len[i] - u) / 0.03);
            return (0.2 + 0.8 * s * s) * ramp;
        }
        u -= utt_len[i];
        if (u < UTT_GAP) return 0.0;
        u -= UTT_GAP;
    }
    return 0.0;
}

// level_db: rms over the samples where the talker is active.
static float* voice(int n, double level_db, double f0, double t0) {
    float* x = malloc(sizeof(float) * (size_t)n);
    double ph = 0, e = 0;
    int m = 0;
    for (int i = 0; i < n; i++) {
        double t = t0 + (double)i / RATE;
        double f = f0 * (1.0 + 0.08 * sin(2 * M_PI * 0.9 * t) + 0.04 * sin(2 * M_PI * 2.3 * t));
        ph += 2 * M_PI * f / RATE;
        double env = voice_env(t), v = 0;
        if (env > 0)
            for (int h = 1; h * f < 4000.0; h++) v += sin(h * ph) / h;
        x[i] = (float)(env * v);
        if (env > 0) e += (double)x[i] * x[i], m++;
    }
    double g = pow(10.0, level_db / 20.0) / sqrt(e / (m ? m : 1));
    for (int i = 0; i < n; i++) x[i] = (float)(x[i] * g);
    return x;
}

typedef struct {
    float *x, *y;
    int n, hops;
    unsigned char *voiced, *far;
    float* primary;
} scene_t;

static int sec(double s) { return (int)(s * RATE); }

static scene_t scene_new(double seconds, unsigned seed) {
    scene_t s = {0};
    rng = seed;
    s.n = sec(seconds);
    s.x = malloc(sizeof(float) * (size_t)s.n);
    for (int i = 0; i < s.n; i++) s.x[i] = 0.0003f * gauss();
    return s;
}

static void scene_add(scene_t* s, double at, double seconds, double level_db, double f0, double t0) {
    int a = sec(at), n = sec(seconds);
    if (a + n > s->n) n = s->n - a;
    float* v = voice(n, level_db, f0, t0);
    for (int i = 0; i < n; i++) s->x[a + i] += v[i];
    free(v);
}

// Feeds one hop at a time so the per-hop stats can be kept.
static void scene_run(scene_t* s, const proc_params_t* pp) {
    processor_t* p = processor_create(pp);
    int lat = processor_latency(p);
    int len = (s->n + lat + HOP - 1) / HOP * HOP + HOP;
    float* in = calloc((size_t)len, sizeof(float));
    float* out = calloc((size_t)len, sizeof(float));
    memcpy(in, s->x, sizeof(float) * (size_t)s->n);
    s->hops = len / HOP;
    s->voiced = calloc((size_t)s->hops, 1);
    s->far = calloc((size_t)s->hops, 1);
    s->primary = calloc((size_t)s->hops, sizeof(float));
    proc_stats_t* st = processor_stats(p);
    for (int h = 0; h < s->hops; h++) {
        processor_process(p, in + h * HOP, HOP, out + h * HOP, HOP);
        s->voiced[h] = (unsigned char)atomic_load(&st->voiced);
        s->far[h] = (unsigned char)atomic_load(&st->far);
        s->primary[h] = atomic_load(&st->primary_db);
    }
    s->y = malloc(sizeof(float) * (size_t)s->n);
    memcpy(s->y, out + lat, sizeof(float) * (size_t)s->n);
    processor_destroy(p);
    free(in);
    free(out);
}

static void scene_free(scene_t* s) {
    free(s->x);
    free(s->y);
    free(s->voiced);
    free(s->far);
    free(s->primary);
}

static double kept_db(const scene_t* s, double a, double b) {
    double ei = 0, eo = 0;
    for (int i = sec(a); i < sec(b) && i < s->n; i++) ei += (double)s->x[i] * s->x[i], eo += (double)s->y[i] * s->y[i];
    return 10 * log10((eo + 1e-20) / (ei + 1e-20));
}

static double out_db(const scene_t* s, double a, double b) {
    double e = 0;
    int m = 0;
    for (int i = sec(a); i < sec(b) && i < s->n; i++) e += (double)s->y[i] * s->y[i], m++;
    return 10 * log10(e / (m ? m : 1) + 1e-20);
}

static double share(const unsigned char* v, double a, double b) {
    int h0 = sec(a) / HOP, h1 = sec(b) / HOP, k = 0;
    for (int h = h0; h < h1; h++) k += v[h];
    return h1 > h0 ? (double)k / (h1 - h0) : 0.0;
}

static float primary_at(const scene_t* s, double t) { return s->primary[sec(t) / HOP]; }

static void tracker_params(proc_params_t* pp) {
    proc_params_default(pp);
    pp->level = 0;
    pp->extract = 0;
}

#define NEAR_DB -26.0
#define NEAR_F0 150.0

static double near_level(void) {
    scene_t s = scene_new(8.0, 1);
    scene_add(&s, 1.0, 7.0, NEAR_DB, NEAR_F0, 0.0);
    proc_params_t pp;
    tracker_params(&pp);
    scene_run(&s, &pp);
    double l = primary_at(&s, 7.9);
    scene_free(&s);
    return l;
}

static void test_synthetic_voice_is_detected_as_voiced(void) {
    puts("synthetic talker");
    scene_t s = scene_new(8.0, 1);
    scene_add(&s, 1.0, 7.0, NEAR_DB, NEAR_F0, 0.0);
    proc_params_t pp;
    tracker_params(&pp);
    scene_run(&s, &pp);
    double v = share(s.voiced, 1.2, 8.0), q = share(s.voiced, 0.1, 0.9);
    CHECK(v > 0.7, "voiced in %.0f%% of the hops while the talker is active", 100 * v);
    CHECK(q < 0.05, "voiced in %.0f%% of the hops of noise alone", 100 * q);
    CHECK(fabs(primary_at(&s, 7.9) - NEAR_DB) < 4, "tracked level %.1f dBFS for a talker at %.1f dBFS rms",
          primary_at(&s, 7.9), NEAR_DB);
    scene_free(&s);
}

// A voice 12 to 18 dB lower may be a soft word of the near talker: it is cut only after 0.5 s of speech.
static void test_far_voice_just_past_the_margin_is_cut_after_half_a_second(void) {
    puts("test_far_voice_just_past_the_margin_is_cut_after_half_a_second");
    scene_t s = scene_new(12.0, 1);
    scene_add(&s, 1.0, 6.0, NEAR_DB, NEAR_F0, 0.0);
    scene_add(&s, 7.5, 4.0, NEAR_DB - 16, 120.0, 3.0);
    proc_params_t pp;
    tracker_params(&pp);
    scene_run(&s, &pp);
    double far = kept_db(&s, 8.5, 11.5);
    CHECK(far < -25, "far voice 16 dB lower, after its first second: kept at %.1f dB", far);
    scene_free(&s);
}

static void test_soft_word_of_the_near_talker_passes(void) {
    puts("test_soft_word_of_the_near_talker_passes");
    scene_t s = scene_new(12.0, 1);
    scene_add(&s, 1.0, 5.0, NEAR_DB, NEAR_F0, 0.0);
    scene_add(&s, 6.5, 0.3, NEAR_DB - 14, NEAR_F0, 1.0);
    scene_add(&s, 7.2, 3.0, NEAR_DB, NEAR_F0, 2.0);
    proc_params_t pp;
    tracker_params(&pp);
    scene_run(&s, &pp);
    double soft = kept_db(&s, 6.5, 6.8), next = kept_db(&s, 7.2, 10.2);
    CHECK(soft > -3, "soft word 14 dB lower, 0.3 s long, between near speech: kept at %.1f dB", soft);
    CHECK(next > -3, "near speech after the soft word: kept at %.1f dB", next);
    scene_free(&s);
}

static void test_first_second_of_speech_passes_with_unknown_level(void) {
    puts("test_first_second_of_speech_passes_with_unknown_level");
    scene_t s = scene_new(3.0, 1);
    scene_add(&s, 1.0, 0.5, NEAR_DB, NEAR_F0, 0.0);
    scene_add(&s, 1.5, 0.5, NEAR_DB - 16, 120.0, 3.0);
    proc_params_t pp;
    tracker_params(&pp);
    scene_run(&s, &pp);
    double a = kept_db(&s, 1.0, 1.5), b = kept_db(&s, 1.5, 2.0);
    CHECK(share(s.voiced, 1.0, 2.0) > 0.6, "voiced in %.0f%% of the first second", 100 * share(s.voiced, 1.0, 2.0));
    CHECK(a > -3, "first 0.5 s at %.0f dBFS kept at %.1f dB", NEAR_DB, a);
    CHECK(b > -3, "next 0.5 s 16 dB quieter kept at %.1f dB", b);
    scene_free(&s);
}

// near 1-7 s, far voice 20 dB lower 7.5-11.5 s, near again 12-15 s.
static void test_far_voice_after_near_voice_is_cut(void) {
    puts("test_far_voice_after_near_voice_is_cut");
    puts("test_near_voice_passes_after_far_voice");
    scene_t s = scene_new(15.0, 1);
    scene_add(&s, 1.0, 6.0, NEAR_DB, NEAR_F0, 0.0);
    scene_add(&s, 7.5, 4.0, NEAR_DB - 20, 120.0, 3.0);
    scene_add(&s, 12.0, 3.0, NEAR_DB, NEAR_F0, 5.0);
    proc_params_t pp;
    tracker_params(&pp);
    scene_run(&s, &pp);
    double far = kept_db(&s, 7.5, 11.5), back = kept_db(&s, 12.0, 15.0);
    CHECK(share(s.voiced, 7.5, 11.5) > 0.6, "far voice voiced in %.0f%% of the hops", 100 * share(s.voiced, 7.5, 11.5));
    CHECK(far < -25, "far voice 20 dB lower, alone, after near speech: kept at %.1f dB", far);
    CHECK(back > -3, "near voice after the far voice: kept at %.1f dB", back);
    scene_free(&s);
}

static void test_far_burst_does_not_replace_primary_level(void) {
    puts("test_far_burst_does_not_replace_primary_level");
    scene_t s = scene_new(11.0, 1);
    scene_add(&s, 1.0, 10.0, NEAR_DB, NEAR_F0, 0.0);
    scene_add(&s, 7.0, 0.5, NEAR_DB + 15, 210.0, 2.0);
    proc_params_t pp;
    tracker_params(&pp);
    scene_run(&s, &pp);
    double before = primary_at(&s, 6.95);
    double after = -1000, moved = 0;
    for (double t = 7.0; t < 10.9; t += 0.05) {
        double d = fabs(primary_at(&s, t) - before);
        if (d > moved) moved = d, after = primary_at(&s, t);
    }
    CHECK(moved < 4, "0.5 s burst 15 dB louder moves the level from %.1f to %.1f dBFS (%.1f dB)", before, after, moved);
    scene_free(&s);
}

static void test_primary_level_recovers_after_long_far_speech(void) {
    puts("test_primary_level_recovers_after_long_far_speech");
    double moved_at = 7.0, total = 60.0;
    int all = 1;
    for (unsigned seed = 1; seed <= 4; seed++) {
        scene_t s = scene_new(moved_at + total, seed * 7919u);
        scene_add(&s, 1.0, 6.0, NEAR_DB, NEAR_F0, 0.0);
        scene_add(&s, moved_at, total, NEAR_DB - 18, NEAR_F0, 6.0);
        proc_params_t pp;
        tracker_params(&pp);
        scene_run(&s, &pp);
        double passed_at = -1;
        for (double t = moved_at; t + 2.0 <= moved_at + total; t += 0.25)
            if (kept_db(&s, t, t + 2.0) > -3) {
                passed_at = t - moved_at;
                break;
            }
        all = all && passed_at >= 0 && passed_at <= 45;
        printf("        noise seed %u: voiced %.0f%%, passes after %.2f s; level %.1f dBFS at +20 s, %.1f at +40 s, "
               "%.1f at +60 s; last 10 s kept at %.1f dB\n",
               seed, 100 * share(s.voiced, moved_at, moved_at + total), passed_at, primary_at(&s, moved_at + 20),
               primary_at(&s, moved_at + 40), primary_at(&s, moved_at + total - 0.1),
               kept_db(&s, moved_at + total - 10, moved_at + total));
        scene_free(&s);
    }
    CHECK(all, "near talker 18 dB lower passes again within 45 s for every noise seed (-1 = never)");
}

static void test_stale_saved_level_is_replaced(void) {
    puts("test_stale_saved_level_is_replaced");
    double lvl = near_level();
    scene_t s = scene_new(9.0, 1);
    scene_add(&s, 1.0, 8.0, NEAR_DB, NEAR_F0, 0.0);
    proc_params_t pp;
    tracker_params(&pp);
    pp.start_level_db = (float)(lvl + 25);
    scene_run(&s, &pp);
    double passed_at = -1;
    for (double t = 1.0; t + 1.0 <= 9.0; t += 0.1)
        if (kept_db(&s, t, t + 1.0) > -3) {
            passed_at = t - 1.0;
            break;
        }
    CHECK(passed_at >= 0 && passed_at <= 4, "saved level %.1f dBFS, 25 dB too high: speech passes after %.1f s",
          pp.start_level_db, passed_at);
    scene_free(&s);
}

static void test_saved_level_cuts_far_voice_that_talks_first(void) {
    puts("test_saved_level_cuts_far_voice_that_talks_first");
    double lvl = near_level();
    scene_t s = scene_new(7.0, 1);
    scene_add(&s, 1.0, 2.0, NEAR_DB - 16, 120.0, 3.0);
    scene_add(&s, 3.5, 3.5, NEAR_DB, NEAR_F0, 0.0);
    proc_params_t pp;
    tracker_params(&pp);
    pp.start_level_db = (float)lvl;
    scene_run(&s, &pp);
    double far = kept_db(&s, 1.0, 3.0), near = kept_db(&s, 3.5, 7.0);
    CHECK(far < -25, "saved level %.1f dBFS, far voice 16 dB lower talks first for 2 s: kept at %.1f dB",
          pp.start_level_db, far);
    CHECK(near > -3, "near voice after it: kept at %.1f dB", near);
    scene_free(&s);
}

static void test_leveler_does_not_raise_far_voice(void) {
    puts("test_leveler_does_not_raise_far_voice");
    scene_t s = scene_new(15.0, 1);
    scene_add(&s, 1.0, 6.0, NEAR_DB - 10, NEAR_F0, 0.0);
    scene_add(&s, 7.5, 7.5, NEAR_DB - 26, 120.0, 3.0);
    proc_params_t pp;
    tracker_params(&pp);
    pp.level = 1;
    scene_run(&s, &pp);
    double near = out_db(&s, 4.0, 7.0), far = out_db(&s, 7.5, 15.0);
    CHECK(near - far >= 20, "near voice leaves at %.1f dBFS, far voice alone at %.1f dBFS (%.1f dB below)", near, far,
          near - far);
    scene_free(&s);
}

static void test_near_off_passes_all_speech(void) {
    puts("test_near_off_passes_all_speech");
    scene_t s = scene_new(12.0, 1);
    scene_add(&s, 1.0, 6.0, NEAR_DB, NEAR_F0, 0.0);
    scene_add(&s, 7.5, 4.5, NEAR_DB - 16, 120.0, 3.0);
    proc_params_t pp;
    tracker_params(&pp);
    pp.near_db = 0;
    scene_run(&s, &pp);
    double near = kept_db(&s, 1.0, 7.0), far = kept_db(&s, 7.5, 12.0);
    CHECK(near > -3 && far > -3, "near_db = 0: near voice kept at %.1f dB, voice 16 dB lower at %.1f dB", near, far);
    scene_free(&s);
}

int main(void) {
    test_fft();
    test_resampler();
    test_wola_identity();
    test_denoise();
    test_gate();
    test_level();
    test_extract_golden();
    test_synthetic_voice_is_detected_as_voiced();
    test_first_second_of_speech_passes_with_unknown_level();
    test_far_voice_after_near_voice_is_cut();
    test_far_voice_just_past_the_margin_is_cut_after_half_a_second();
    test_soft_word_of_the_near_talker_passes();
    test_far_burst_does_not_replace_primary_level();
    test_primary_level_recovers_after_long_far_speech();
    test_stale_saved_level_is_replaced();
    test_saved_level_cuts_far_voice_that_talks_first();
    test_leveler_does_not_raise_far_voice();
    test_near_off_passes_all_speech();
    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
