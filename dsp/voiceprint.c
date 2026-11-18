#include "voiceprint.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define USER_K 8
#define IMP_K 16
#define EM_ITERS 25
#define SCORE_ALPHA 0.06f

// Synthetic impostor cohort: the author's own speech with a different vocal-tract length
// and/or a shifted long-term spectral envelope (low-order cepstral offset). See docs/VOICEPRINT.md.
static const float kWarps[] = {0.86f, 0.91f, 0.96f, 1.0f, 1.0f, 1.0f, 1.0f, 1.04f, 1.09f, 1.15f, 0.93f, 1.07f};
#define N_COHORT ((int)(sizeof(kWarps) / sizeof(kWarps[0])))
#define OFFSET_CEPS 10

typedef struct {
    float warp;
    float offset[FEAT_CEPS];
    float f0_scale;
} cohort_t;

// held selects frames: NULL takes all, otherwise only frames where held[t] == want.
static int build_feats(const float* spectra, const unsigned char* voiced, const float* f0, int frames, int bins,
                       mfcc_t* m, const cohort_t* co, const unsigned char* held, int want, float* out) {
    float c[3][FEAT_CEPS];
    int n = 0;
    memset(c, 0, sizeof(c));
    for (int t = 0; t < frames; t++) {
        memcpy(c[2], c[1], sizeof(c[1]));
        memcpy(c[1], c[0], sizeof(c[0]));
        mfcc_compute(m, spectra + (size_t)t * bins, co ? co->warp : 1.0f, c[0]);
        if (co)
            for (int j = 0; j < FEAT_CEPS; j++) c[0][j] += co->offset[j];
        if (t < 2 || !voiced[t] || (held && held[t] != want)) continue;
        feat_stack(c[0], c[2], f0[t] * (co ? co->f0_scale : 1.0f), out + (size_t)n * FEAT_DIM);
        n++;
    }
    return n;
}

int voice_features(const float* spectra, const unsigned char* voiced, const float* f0, int frames, int bins, mfcc_t* m,
                   float* out) {
    return build_feats(spectra, voiced, f0, frames, bins, m, NULL, NULL, 0, out);
}

static void make_cohort(cohort_t* co, const float* feats, int n) {
    float mean[FEAT_CEPS] = {0}, sd[FEAT_CEPS] = {0};
    for (int i = 0; i < n; i++)
        for (int j = 0; j < FEAT_CEPS; j++) mean[j] += feats[(size_t)i * FEAT_DIM + j] / n;
    for (int i = 0; i < n; i++)
        for (int j = 0; j < FEAT_CEPS; j++) {
            float d = feats[(size_t)i * FEAT_DIM + j] - mean[j];
            sd[j] += d * d / n;
        }
    unsigned s = 2024;
    for (int c = 0; c < N_COHORT; c++) {
        co[c].warp = kWarps[c];
        memset(co[c].offset, 0, sizeof(co[c].offset));
        s = s * 1664525u + 1013904223u;
        float oct = 0.08f + 0.27f * (float)((s >> 8) & 0xFFFF) / 65535.0f;
        co[c].f0_scale = c % 3 == 2 ? 1.0f : exp2f((s >> 29) & 1 ? oct : -oct);
        int shift = kWarps[c] == 1.0f || c >= N_COHORT - 2;
        for (int j = 0; shift && j < OFFSET_CEPS; j++) {
            s = s * 1664525u + 1013904223u;
            float u = (float)((s >> 8) & 0xFFFF) / 65535.0f;
            float sign = (s >> 30) & 1 ? 1.0f : -1.0f;
            co[c].offset[j] = sign * (0.5f + 0.7f * u) * sqrtf(sd[j]);
        }
    }
}

static void ema_scores(const gmm_t* u, const gmm_t* imp, const float* x, int n, float* out, int* nout) {
    float ema = 0;
    for (int i = 0; i < n; i++) {
        const float* f = x + (size_t)i * FEAT_DIM;
        float s = gmm_loglik(u, f) - gmm_loglik(imp, f);
        ema = i == 0 ? s : ema + SCORE_ALPHA * (s - ema);
        if (i >= 5) out[(*nout)++] = ema;
    }
}

static int cmp_float(const void* a, const void* b) {
    float x = *(const float*)a, y = *(const float*)b;
    return (x > y) - (x < y);
}

int voice_train(voice_t* v, const char* name, const float* spectra, const unsigned char* voiced,
                const float* f0, const float* level_db, const unsigned char* held, int frames, int bins,
                double frames_per_sec, mfcc_t* m, voice_report_t* report, char* err, int errlen) {
    memset(v, 0, sizeof(*v));
    snprintf(v->name, sizeof(v->name), "%s", name);
    float* lv = malloc(sizeof(float) * (size_t)(frames ? frames : 1));
    int nv = 0;
    for (int t = 0; t < frames; t++)
        if (voiced[t]) lv[nv++] = level_db[t];
    v->speech_seconds = (float)(nv / frames_per_sec);
    if (v->speech_seconds < 8.0f) {
        snprintf(err, (size_t)errlen, "only %.1f s of clear voiced speech captured; need at least 8 s", v->speech_seconds);
        free(lv);
        return -1;
    }
    qsort(lv, (size_t)nv, sizeof(float), cmp_float);
    v->level_db = lv[nv / 2];
    free(lv);

    float* train = malloc(sizeof(float) * (size_t)frames * FEAT_DIM);
    float* heldf = malloc(sizeof(float) * (size_t)frames * FEAT_DIM);
    float* imp = malloc(sizeof(float) * (size_t)frames * N_COHORT * FEAT_DIM);
    float* imp_held = malloc(sizeof(float) * (size_t)frames * FEAT_DIM);
    float* us = malloc(sizeof(float) * (size_t)frames);
    float* is = malloc(sizeof(float) * (size_t)frames * N_COHORT);
    cohort_t cohort[N_COHORT];
    int rc = -1;

    int ntr = build_feats(spectra, voiced, f0, frames, bins, m, NULL, held, 0, train);
    int nhe = build_feats(spectra, voiced, f0, frames, bins, m, NULL, held, 1, heldf);
    make_cohort(cohort, train, ntr);
    int nimp = 0;
    for (int c = 0; c < N_COHORT; c++)
        nimp += build_feats(spectra, voiced, f0, frames, bins, m, &cohort[c], held, 0, imp + (size_t)nimp * FEAT_DIM);

    if (gmm_train(&v->user, train, ntr, FEAT_DIM, USER_K, EM_ITERS, 7) != 0 ||
        gmm_train(&v->imp, imp, nimp, FEAT_DIM, IMP_K, EM_ITERS, 11) != 0) {
        snprintf(err, (size_t)errlen, "not enough speech frames to train (%d)", ntr);
        goto done;
    }

    int nus = 0, nis = 0;
    ema_scores(&v->user, &v->imp, heldf, nhe, us, &nus);
    for (int c = 0; c < N_COHORT; c++) {
        int n = build_feats(spectra, voiced, f0, frames, bins, m, &cohort[c], held, 1, imp_held);
        ema_scores(&v->user, &v->imp, imp_held, n, is, &nis);
    }
    if (nus < 10 || nis < 10) {
        snprintf(err, (size_t)errlen, "held-out speech too short to calibrate");
        goto done;
    }
    qsort(us, (size_t)nus, sizeof(float), cmp_float);
    qsort(is, (size_t)nis, sizeof(float), cmp_float);

    // Equal-error threshold between held-out user and synthetic impostor scores.
    float eer_thr = 0, eer = 1;
    for (int i = 0; i < nus; i++) {
        float t = us[i];
        float frr = (float)i / nus;
        int far_n = 0;
        while (far_n < nis && is[far_n] < t) far_n++;
        float far = (float)(nis - far_n) / nis;
        float e = frr > far ? frr : far;
        if (e < eer) {
            eer = e;
            eer_thr = t;
        }
    }
    float p10 = us[nus / 10];
    v->thr = eer_thr < p10 ? eer_thr : p10;

    if (report) {
        double su = 0, si = 0;
        for (int i = 0; i < nus; i++) su += us[i];
        for (int i = 0; i < nis; i++) si += is[i];
        report->speech_seconds = v->speech_seconds;
        report->user_mean = (float)(su / nus) - v->thr;
        report->imp_mean = (float)(si / nis) - v->thr;
        report->eer = eer;
    }
    rc = 0;
done:
    free(train); free(heldf); free(imp); free(imp_held); free(us); free(is);
    if (rc != 0) voice_free(v);
    return rc;
}

#define VP_MAGIC 0x50564C43u
#define VP_VERSION 1u

int voice_save(const voice_t* v, const char* path) {
    FILE* f = fopen(path, "wb");
    if (!f) return -1;
    uint32_t hdr[2] = {VP_MAGIC, VP_VERSION};
    int ok = fwrite(hdr, sizeof(hdr), 1, f) == 1 && fwrite(v->name, sizeof(v->name), 1, f) == 1 &&
             fwrite(v->device, sizeof(v->device), 1, f) == 1 && fwrite(&v->thr, sizeof(float), 1, f) == 1 &&
             fwrite(&v->level_db, sizeof(float), 1, f) == 1 &&
             fwrite(&v->speech_seconds, sizeof(float), 1, f) == 1 && gmm_write(&v->user, f) == 0 &&
             gmm_write(&v->imp, f) == 0;
    return fclose(f) == 0 && ok ? 0 : -1;
}

int voice_load(voice_t* v, const char* path) {
    memset(v, 0, sizeof(*v));
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    uint32_t hdr[2];
    int ok = fread(hdr, sizeof(hdr), 1, f) == 1 && hdr[0] == VP_MAGIC && hdr[1] == VP_VERSION &&
             fread(v->name, sizeof(v->name), 1, f) == 1 && fread(v->device, sizeof(v->device), 1, f) == 1 &&
             fread(&v->thr, sizeof(float), 1, f) == 1 && fread(&v->level_db, sizeof(float), 1, f) == 1 &&
             fread(&v->speech_seconds, sizeof(float), 1, f) == 1 && gmm_read(&v->user, f) == 0 &&
             gmm_read(&v->imp, f) == 0 && v->user.d == FEAT_DIM && v->imp.d == FEAT_DIM;
    fclose(f);
    v->name[VOICE_NAME_MAX - 1] = 0;
    v->device[sizeof(v->device) - 1] = 0;
    if (!ok) {
        voice_free(v);
        return -1;
    }
    return 0;
}

void voice_free(voice_t* v) {
    gmm_free(&v->user);
    gmm_free(&v->imp);
}

int speakers_any_allowed(const speakers_t* s) {
    if (!s) return 0;
    for (int i = 0; i < s->n; i++)
        if (s->allowed[i]) return 1;
    return 0;
}

float speakers_score(const speakers_t* s, const float* feat) {
    float user_ll[VOICE_MAX];
    float best_other = -INFINITY;
    for (int i = 0; i < s->n; i++) {
        user_ll[i] = gmm_loglik(&s->voices[i].user, feat);
        if (!s->allowed[i] && user_ll[i] > best_other) best_other = user_ll[i];
    }
    float best = -INFINITY;
    for (int i = 0; i < s->n; i++) {
        if (!s->allowed[i]) continue;
        float rival = gmm_loglik(&s->voices[i].imp, feat);
        if (best_other > rival) rival = best_other;
        float score = user_ll[i] - rival - s->voices[i].thr;
        if (score > best) best = score;
    }
    return best;
}

float speakers_level_db(const speakers_t* s) {
    float best = -INFINITY;
    for (int i = 0; s && i < s->n; i++)
        if (s->allowed[i] && s->voices[i].level_db > best) best = s->voices[i].level_db;
    return isfinite(best) ? best : -30.0f;
}
