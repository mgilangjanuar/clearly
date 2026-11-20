// Builds a meeting-like mix from TTS clips, runs it through the processor with the
// enrolled voices in $CLEARLY_HOME, and checks what survives per segment.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../cli/common.h"
#include "../cli/wav.h"
#include "../dsp/processor.h"
#include "../dsp/resampler.h"

typedef struct {
    const char* label;
    int start, len;
    int expect_pass;
} seg_t;

static unsigned rng = 99;
static float frand(void) {
    rng = rng * 1664525u + 1013904223u;
    return (float)((rng >> 8) & 0xFFFFFF) / 16777216.0f * 2.0f - 1.0f;
}

static float* load48(const char* path, int* n) {
    float* x;
    double rate;
    char err[256];
    if (wav_read_mono(path, &x, n, &rate, err, sizeof(err)) != 0) {
        fprintf(stderr, "%s\n", err);
        exit(1);
    }
    if (rate != PROC_RATE) {
        fprintf(stderr, "%s must be 48 kHz\n", path);
        exit(1);
    }
    return x;
}

static double energy(const float* x, int n) {
    double s = 0;
    for (int i = 0; i < n; i++) s += (double)x[i] * x[i];
    return s;
}

static int load_voices(speakers_t* s, const char* dir, const char* allow) {
    memset(s, 0, sizeof(*s));
    const char* names[] = {"author", "colleague"};
    for (int i = 0; i < 2; i++) {
        char path[1024];
        snprintf(path, sizeof(path), "%s/voices/%s.vp", dir, names[i]);
        if (voice_load(&s->voices[s->n], path) == 0) {
            s->allowed[s->n] = strstr(allow, names[i]) != NULL;
            s->n++;
        }
    }
    speakers_embed(s);
    return s->n;
}

static int run_case(const char* title, const char* home, const char* allow, const float* mix, int n, const seg_t* segs,
                    int nseg, const char* out_path) {
    speakers_t spk;
    load_voices(&spk, home, allow);
    proc_params_t pp;
    proc_params_default(&pp);
    pp.level = 0;
    processor_t* p = processor_create(&pp, &spk);
    int lat = processor_latency(p);
    int len = n + lat + 2 * PROC_N;
    float* in = calloc((size_t)len, sizeof(float));
    float* out = calloc((size_t)len + PROC_N, sizeof(float));
    memcpy(in, mix, sizeof(float) * (size_t)n);
    int total = 0;
    for (int off = 0; off < len; off += 512) {
        int k = len - off < 512 ? len - off : 512;
        total += processor_process(p, in + off, k, out + total, len + PROC_N - total);
    }
    const float* y = out + lat;
    if (out_path) wav_write_mono16(out_path, y, n, PROC_RATE);

    printf("\n%s (allowed: %s, %d voice%s enrolled)\n", title, allow, spk.n, spk.n == 1 ? "" : "s");
    printf("  %-28s %10s   %s\n", "segment", "kept", "verdict");
    int fails = 0;
    for (int i = 0; i < nseg; i++) {
        double kept = 10 * log10(energy(y + segs[i].start, segs[i].len) / (energy(mix + segs[i].start, segs[i].len) + 1e-20) + 1e-12);
        int ok = segs[i].expect_pass ? kept > -6.0 : kept < -15.0;
        fails += !ok;
        printf("  %-28s %7.1f dB   %s (%s)\n", segs[i].label, kept, ok ? "ok  " : "FAIL",
               segs[i].expect_pass ? "should pass" : "should be removed");
    }
    processor_destroy(p);
    for (int i = 0; i < spk.n; i++) voice_free(&spk.voices[i]);
    free(in);
    free(out);
    return fails;
}

// Runs x through a processor with extraction on and the speaker check off, so only the extractor removes voices.
static float* extract_only(const char* home, const float* x, int n, int* extracting) {
    speakers_t spk;
    load_voices(&spk, home, "author");
    proc_params_t pp;
    proc_params_default(&pp);
    pp.extract = 1;
    pp.speaker_gate = 0;
    pp.level = 0;
    processor_t* p = processor_create(&pp, &spk);
    *extracting = processor_extracting(p);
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
    for (int i = 0; i < spk.n; i++) voice_free(&spk.voices[i]);
    free(in);
    free(out);
    return y;
}

static double kept_db(const float* y, const float* x, int n) { return 10 * log10(energy(y, n) / (energy(x, n) + 1e-20) + 1e-12); }

// The extractor alone: the author passes, an unenrolled voice talking alone is removed. Overlap SDR is reported only.
static int run_extract(const char* home, const float* author, int na, const float* other, int no, const char* label,
                       int strict, const char* out_path) {
    int n = na < no ? na : no, ext = 0;
    float g = (float)sqrt(energy(author, n) / (energy(other, n) + 1e-20));
    float* o = malloc(sizeof(float) * (size_t)n);
    float* mix = malloc(sizeof(float) * (size_t)n);
    for (int i = 0; i < n; i++) o[i] = g * other[i], mix[i] = author[i] + o[i];
    float* ya = extract_only(home, author, n, &ext);
    float* yo = extract_only(home, o, n, &ext);
    float* ym = extract_only(home, mix, n, &ext);
    if (out_path) wav_write_mono16(out_path, ym, n, PROC_RATE);
    double ka = kept_db(ya, author, n), ko = kept_db(yo, o, n);
    double err = 0, err_in = 0;
    for (int i = 0; i < n; i++) err += (double)(ym[i] - author[i]) * (ym[i] - author[i]), err_in += (double)o[i] * o[i];
    double sdr_gain = 10 * log10(err_in / (err + 1e-20));
    int ok = ext && ka > -4.0 && (!strict || ko < -10.0);
    printf("  %-28s author alone %5.1f dB, other alone %6.1f dB, overlap SDR %+5.1f dB   %s\n", label, ka, ko, sdr_gain,
           ok ? "ok" : "FAIL");
    free(o);
    free(mix);
    free(ya);
    free(yo);
    free(ym);
    return !ok;
}

int main(int argc, char** argv) {
    if (argc < 7) {
        fprintf(stderr, "usage: test_e2e <home> <author.wav> <colleague.wav> <stranger.wav> <stranger2.wav> <outdir>\n");
        return 2;
    }
    const char* home = argv[1];
    int na, nc, ns, ns2;
    float* author = load48(argv[2], &na);
    float* colleague = load48(argv[3], &nc);
    float* stranger = load48(argv[4], &ns);
    float* stranger2 = load48(argv[5], &ns2);
    const char* outdir = argv[6];

    int gap = PROC_RATE;
    int clicks = PROC_RATE;
    int total = gap * 2 + na + gap + nc + gap + clicks + gap + ns + gap + ns2 + gap + na + gap + nc + gap + na + gap;
    float* mix = calloc((size_t)total, sizeof(float));
    float* far = malloc(sizeof(float) * (size_t)nc);
    for (int i = 0; i < nc; i++) far[i] = 0.2f * colleague[i];
    seg_t segs[12];
    int nseg = 0;
    int pos = gap * 2;
#define ADD(label, src, len, pass)                                          \
    do {                                                                    \
        for (int i = 0; i < (len); i++) mix[pos + i] += (src)[i];           \
        segs[nseg++] = (seg_t){label, pos + 2400, (len) - 4800, pass};      \
        pos += (len) + gap;                                                 \
    } while (0)
    ADD("author speaks", author, na, 1);
    ADD("lookalike colleague (neg.)", colleague, nc, 0);
    float* burst = calloc((size_t)clicks, sizeof(float));
    for (int k = 0; k < 8; k++)
        for (int i = 0; i < 600; i++) burst[k * 6000 + i] = 0.7f * frand() * expf(-i / 120.0f);
    ADD("keyboard / clatter", burst, clicks, 0);
    ADD("stranger, male, unenrolled", stranger, ns, 0);
    ADD("stranger, female, unenrolled", stranger2, ns2, 0);
    ADD("author speaks again", author, na, 1);
    ADD("colleague far away, -14 dB", far, nc, 0);
    for (int i = 0; i < na; i++) mix[pos + i] += 0.2f * colleague[i % nc];
    ADD("author over far colleague", author, na, 1);
    for (int i = 0; i < total; i++) mix[i] += 0.01f * frand();
    segs[nseg++] = (seg_t){"fan noise only (lead-in)", PROC_RATE, PROC_RATE / 2, 0};

    char path[1024];
    snprintf(path, sizeof(path), "%s/mix.wav", outdir);
    wav_write_mono16(path, mix, total, PROC_RATE);

    int fails = 0;
    snprintf(path, sizeof(path), "%s/out_author_only.wav", outdir);
    fails += run_case("case 1: author gate, lookalike colleague enrolled as negative", home, "author", mix, total, segs, nseg, path);

    seg_t both[12];
    memcpy(both, segs, sizeof(segs));
    both[1].expect_pass = 1;
    snprintf(path, sizeof(path), "%s/out_author_colleague.wav", outdir);
    fails += run_case("case 2: author and colleague both allowed", home, "author,colleague", mix, total, both, nseg, path);

    printf("\ncase 3: voice extraction only, speaker check off (allowed: author)\n");
    snprintf(path, sizeof(path), "%s/out_extract_stranger.wav", outdir);
    fails += run_extract(home, author, na, stranger, ns, "male stranger, unenrolled", 1, path);
    snprintf(path, sizeof(path), "%s/out_extract_colleague.wav", outdir);
    fails += run_extract(home, author, na, colleague, nc, "lookalike colleague (info)", 0, path);

    printf("\n%s (%d failure%s); listen: %s/mix.wav vs out_*.wav\n", fails ? "FAILED" : "PASSED", fails,
           fails == 1 ? "" : "s", outdir);
    free(mix);
    free(burst);
    free(far);
    free(author);
    free(colleague);
    free(stranger);
    free(stranger2);
    return fails ? 1 : 0;
}
