#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../dsp/extract.h"
#include "../dsp/fft.h"
#include "../dsp/gmm.h"
#include "../dsp/processor.h"
#include "../dsp/resampler.h"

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
    pp.hpf_hz = 0;
    pp.lookahead_hops = 2;
    processor_t* p = processor_create(&pp, NULL);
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
    processor_t* p = processor_create(&pp, NULL);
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
    processor_t* p = processor_create(&pp, NULL);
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
    double hiss = 20 * log10(rms(y + 48000 * 6 + 4800, 38400) / rms(x + 48000 * 6 + 4800, 38400));
    CHECK(voice > -2, "voiced tone passes (%.1f dB)", voice);
    CHECK(clap < -30, "loud click outside speech gated (%.1f dB)", clap);
    CHECK(hiss < -30, "loud broadband noise gated (%.1f dB)", hiss);
    processor_destroy(p);
    free(x);
    free(y);
}

static void test_level(void) {
    puts("voice leveler");
    proc_params_t pp;
    proc_params_default(&pp);
    processor_t* p = processor_create(&pp, NULL);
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

static void test_gmm(void) {
    puts("gmm");
    int n = 2000, d = 4;
    float* x = malloc(sizeof(float) * n * d);
    for (int i = 0; i < n; i++)
        for (int j = 0; j < d; j++) x[i * d + j] = (i % 2 ? 3.0f : -3.0f) + gauss() * 0.5f;
    gmm_t g;
    CHECK(gmm_train(&g, x, n, d, 2, 20, 3) == 0, "trains on two clusters");
    float in[4] = {3, 3, 3, 3}, out[4] = {0, 0, 0, 0};
    float a = gmm_loglik(&g, in), b = gmm_loglik(&g, out);
    CHECK(a > b + 10, "in-cluster loglik %.1f beats between-cluster %.1f", a, b);
    CHECK(fabs(g.w[0] - 0.5f) < 0.05f, "mixture weights balanced (%.2f)", g.w[0]);
    gmm_free(&g);
    free(x);
}

static void test_extract_golden(void) {
    puts("voice extractor");
    extractor_t* x = extract_create();
    CHECK(x != NULL, "embedded weights load");
    FILE* f = fopen("tests/extract_golden.bin", "rb");
    CHECK(f != NULL, "golden vector present");
    if (!x || !f) {
        if (f) fclose(f);
        extract_destroy(x);
        return;
    }
    unsigned hdr[3];
    int ok = fread(hdr, sizeof(hdr), 1, f) == 1;
    int te = (int)hdr[0], t = (int)hdr[1], bins = (int)hdr[2];
    float* enroll = malloc(sizeof(float) * (size_t)te * bins);
    float* noisy = malloc(sizeof(float) * (size_t)t * bins);
    float emb_ref[EXTRACT_EMB], emb[EXTRACT_EMB];
    float* mask_ref = malloc(sizeof(float) * (size_t)t * EXTRACT_BINS);
    ok = ok && fread(enroll, sizeof(float), (size_t)te * bins, f) == (size_t)te * bins &&
         fread(noisy, sizeof(float), (size_t)t * bins, f) == (size_t)t * bins &&
         fread(emb_ref, sizeof(float), EXTRACT_EMB, f) == EXTRACT_EMB &&
         fread(mask_ref, sizeof(float), (size_t)t * EXTRACT_BINS, f) == (size_t)t * EXTRACT_BINS;
    fclose(f);
    CHECK(ok, "golden vector readable");
    extract_embed(x, enroll, te, bins, emb);
    float de = 0, dm = 0;
    for (int i = 0; i < EXTRACT_EMB; i++) de = fmaxf(de, fabsf(emb[i] - emb_ref[i]));
    extract_set_speakers(x, emb, 1);
    float mask[EXTRACT_BINS];
    for (int i = 0; i < t; i++) {
        extract_step(x, noisy + (size_t)i * bins, mask);
        for (int k = 0; k < EXTRACT_BINS; k++) dm = fmaxf(dm, fabsf(mask[k] - mask_ref[(size_t)i * EXTRACT_BINS + k]));
    }
    CHECK(de < 1e-4f, "embedding matches PyTorch (max err %.2g)", de);
    CHECK(dm < 1e-4f, "mask matches PyTorch (max err %.2g)", dm);
    free(enroll);
    free(noisy);
    free(mask_ref);
    extract_destroy(x);
}

int main(void) {
    test_fft();
    test_resampler();
    test_wola_identity();
    test_denoise();
    test_gate();
    test_level();
    test_gmm();
    test_extract_golden();
    printf("\n%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
