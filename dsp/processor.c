#include "processor.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "biquad.h"
#include "extract.h"
#include "fft.h"

#define N PROC_N
#define HOP PROC_HOP
#define BINS PROC_BINS
#define MS_SUBWIN 12
#define MS_NSUB 12
#define MS_BIAS 1.6f
#define DD_ALPHA 0.97f
#define PSD_SMOOTH 0.85f
#define VOICED_RUN 3
#define LEVEL_STEP 0.05f
#define LEVEL_STEP_FAST 0.3f
#define LEVEL_FAST_HOPS 150
#define SCORE_CLIP 10.0f
#define SNR_SPAN_DB 15.0f
#define BELIEF_SPAN 48.0f
#define BELIEF_CARRY 6.0f
#define BELIEF_GAP_DECAY 0.97f
#define BELIEF_RELAX (1.0f / 300.0f)
#define BELIEF_WIDTH 0.5f
#define FAR_ALPHA 0.15f
#define ONSET_SNR_DB 12.0f
#define ONSET_EXTRA_DB 10.0f
#define ONSET_RUN 3
#define ONSET_MAX 15
#define ONSET_HOLD 2
#define FAR_FORGET 30
#define FAR_MARGIN 2.0f
#define FAR_SEED -1.0f
#define FAR_RUN 4
#define EXTRACT_HF_LO 107
#define EXTRACT_FLOOR 0.3f
#define EXTRACT_RELEASE 0.875f
#define EXTRACT_KEEP 0.398f
#define EXTRACT_MINE_HOPS 5
#define LEVEL_MIN_DB -6.0f
#define LEVEL_MAX_DB 24.0f

struct processor {
    proc_params_t p;
    const speakers_t* speakers;
    int use_speaker;

    fft_t* fft;
    float win[N];
    float ana[N];
    float ola[N];
    float re[N], im[N];
    float power[BINS], clean[BINS];
    float smooth[BINS], curmin[BINS], minbuf[MS_NSUB][BINS], noise[BINS];
    float s2prev[BINS], gain[BINS];
    int ms_count, ms_idx;
    long frame;

    biquad_t hpf;
    float acc[HOP];
    int acc_fill;

    voicing_t* voicing;
    mfcc_t* mfcc;
    float ceps[3][FEAT_CEPS];
    float feat[FEAT_DIM];
    float belief, belief_n, center;
    float far_conf, far_gain;
    int was_far, far_run;
    float prev_snr;
    int voiced_run;

    float delay[(PROC_MAX_LOOKAHEAD + 1) * HOP];
    float slot_gain[PROC_MAX_LOOKAHEAD + 1], slot_far[PROC_MAX_LOOKAHEAD + 1];
    float applied_gain;
    int delay_idx;
    long last_active, last_near, last_onset, last_voiced, last_mine;
    int onset_run, onset_len;
    float pass_now;
    int hang_hops;
    float gate_gain, gate_floor, att_coef, rel_coef;
    float author_db;
    int level_n;
    float limiter_env, limiter_rel;
    float makeup, level_gain;
    float gmin;
    int band_lo, band_hi, wide_hi;

    extractor_t* ext;
    float mask[EXTRACT_BINS], mask_hold[EXTRACT_BINS], xpow[EXTRACT_BINS], xgain[BINS];
    float dre[N], dim[N], dola[N], det[HOP];

    proc_frame_cb cb;
    void* cb_ctx;
    proc_stats_t stats;
};

void proc_params_default(proc_params_t* p) {
    p->suppress_db = 30.0f;
    p->floor_db = 45.0f;
    p->hangover_ms = 300.0f;
    p->lookahead_hops = 5;
    p->voicing_min = 0.5f;
    p->snr_min_db = 5.0f;
    p->threshold_offset = 0.0f;
    p->hold = 2.0f;
    p->near_db = 12.0f;
    p->gain_db = 0.0f;
    p->ceiling_margin_db = 3.0f;
    p->level_target_db = -20.0f;
    p->hpf_hz = 80.0f;
    p->gate = 1;
    p->speaker_gate = 1;
    p->ceiling = 1;
    p->limiter = 1;
    p->level = 1;
    p->extract = 1;
}

static float db_to_lin(float db) { return powf(10.0f, db / 20.0f); }

// Gain that brings your voice to the target level, from your tracked speaking level.
// Your level today may differ from enrollment; the first 1.6 s of verified speech adapt it fast.
static void track_level(processor_t* p, float level_db, int verified) {
    float step = verified && p->level_n++ < LEVEL_FAST_HOPS ? LEVEL_STEP_FAST : LEVEL_STEP;
    p->author_db += level_db > p->author_db ? step : -step;
}

static float voice_level_gain(const processor_t* p) {
    float g = p->p.level_target_db - p->author_db;
    return db_to_lin(g < LEVEL_MIN_DB ? LEVEL_MIN_DB : g > LEVEL_MAX_DB ? LEVEL_MAX_DB : g);
}

processor_t* processor_create(const proc_params_t* params, const speakers_t* speakers) {
    processor_t* p = calloc(1, sizeof(*p));
    p->p = *params;
    if (p->p.lookahead_hops < 0) p->p.lookahead_hops = 0;
    if (p->p.lookahead_hops > PROC_MAX_LOOKAHEAD) p->p.lookahead_hops = PROC_MAX_LOOKAHEAD;
    p->speakers = speakers;
    p->use_speaker = p->p.speaker_gate && speakers_any_allowed(speakers);
    p->fft = fft_create(N);
    for (int i = 0; i < N; i++) p->win[i] = (float)sin(M_PI * i / N);
    if (p->p.hpf_hz > 0) biquad_butter(&p->hpf, PROC_RATE, p->p.hpf_hz, 1);
    p->voicing = voicing_create(PROC_RATE);
    p->mfcc = mfcc_create(N, PROC_RATE);
    p->gmin = db_to_lin(-p->p.suppress_db);
    p->gate_floor = db_to_lin(-p->p.floor_db);
    p->gate_gain = p->p.gate ? p->gate_floor : 1.0f;
    p->att_coef = expf(-1.0f / (0.002f * PROC_RATE));
    p->rel_coef = expf(-1.0f / (0.040f * PROC_RATE));
    p->limiter_rel = expf(-1.0f / (0.050f * PROC_RATE));
    p->makeup = db_to_lin(p->p.gain_db);
    p->hang_hops = (int)(p->p.hangover_ms / 1000.0f * PROC_RATE / HOP + 0.5f);
    p->last_active = p->last_near = p->last_onset = p->last_voiced = p->last_mine = -1000000;
    p->author_db = speakers_level_db(speakers);
    p->level_gain = p->p.level ? voice_level_gain(p) : 1.0f;
    p->band_lo = (int)(300.0 * N / PROC_RATE);
    p->band_hi = (int)(3500.0 * N / PROC_RATE);
    p->wide_hi = (int)(8000.0 * N / PROC_RATE);
    for (int k = 0; k < BINS; k++) p->gain[k] = 1.0f;
    for (int i = 0; i <= PROC_MAX_LOOKAHEAD; i++) p->slot_gain[i] = p->slot_far[i] = 1.0f;
    p->far_gain = 1.0f;
    p->applied_gain = 1.0f;
    p->center = p->p.threshold_offset - p->p.hold;
    p->belief = p->center;
    if (p->p.extract && speakers) {
        float embs[EXTRACT_MAX_SPK * EXTRACT_EMB];
        int n = 0;
        for (int i = 0; i < speakers->n && n < EXTRACT_MAX_SPK; i++)
            if (speakers->allowed[i] && speakers->has_emb[i])
                memcpy(embs + (size_t)n++ * EXTRACT_EMB, speakers->emb[i], sizeof(float) * EXTRACT_EMB);
        if (n && (p->ext = extract_create())) extract_set_speakers(p->ext, embs, n);
    }
    return p;
}

void processor_destroy(processor_t* p) {
    if (!p) return;
    fft_destroy(p->fft);
    extract_destroy(p->ext);
    voicing_destroy(p->voicing);
    mfcc_destroy(p->mfcc);
    free(p);
}

void processor_set_frame_cb(processor_t* p, proc_frame_cb cb, void* ctx) {
    p->cb = cb;
    p->cb_ctx = ctx;
}

int processor_extracting(const processor_t* p) { return p->ext != NULL; }

int processor_latency(const processor_t* p) { return (N - HOP) + p->p.lookahead_hops * HOP; }

proc_stats_t* processor_stats(processor_t* p) { return &p->stats; }

// Minimum-statistics noise PSD (Martin 2001, simplified to fixed sub-windows).
static void update_noise(processor_t* p) {
    if (p->frame == 0) {
        for (int k = 0; k < BINS; k++) {
            p->smooth[k] = p->curmin[k] = p->noise[k] = p->power[k];
            for (int s = 0; s < MS_NSUB; s++) p->minbuf[s][k] = p->power[k];
        }
        return;
    }
    for (int k = 0; k < BINS; k++) {
        p->smooth[k] = PSD_SMOOTH * p->smooth[k] + (1.0f - PSD_SMOOTH) * p->power[k];
        if (p->smooth[k] < p->curmin[k]) p->curmin[k] = p->smooth[k];
    }
    if (++p->ms_count == MS_SUBWIN) {
        p->ms_count = 0;
        memcpy(p->minbuf[p->ms_idx], p->curmin, sizeof(p->curmin));
        p->ms_idx = (p->ms_idx + 1) % MS_NSUB;
        memcpy(p->curmin, p->smooth, sizeof(p->curmin));
    }
    for (int k = 0; k < BINS; k++) {
        float m = p->curmin[k];
        for (int s = 0; s < MS_NSUB; s++)
            if (p->minbuf[s][k] < m) m = p->minbuf[s][k];
        p->noise[k] = MS_BIAS * m + 1e-12f;
    }
}

static void process_hop(processor_t* p, float* out) {
    memmove(p->ana, p->ana + HOP, sizeof(float) * (N - HOP));
    memcpy(p->ana + N - HOP, p->acc, sizeof(float) * HOP);
    for (int i = 0; i < N; i++) {
        p->re[i] = p->ana[i] * p->win[i];
        p->im[i] = 0.0f;
    }
    fft_forward(p->fft, p->re, p->im);
    for (int k = 0; k < BINS; k++) p->power[k] = p->re[k] * p->re[k] + p->im[k] * p->im[k];

    update_noise(p);

    double sp = 0, sn = 0;
    for (int k = p->band_lo; k <= p->band_hi; k++) {
        sp += p->power[k];
        sn += p->noise[k];
    }
    float snr_db = 10.0f * log10f((float)(sp / (sn + 1e-20)) + 1e-6f);
    for (int k = p->band_hi + 1; k <= p->wide_hi; k++) {
        sp += p->power[k];
        sn += p->noise[k];
    }
    float wide_snr_db = 10.0f * log10f((float)(sp / (sn + 1e-20)) + 1e-6f);

    float g[BINS];
    for (int k = 0; k < BINS; k++) {
        float gamma = p->power[k] / p->noise[k];
        float ml = gamma - 1.0f > 0.0f ? gamma - 1.0f : 0.0f;
        float xi = DD_ALPHA * p->s2prev[k] / p->noise[k] + (1.0f - DD_ALPHA) * ml;
        float gk = xi / (1.0f + xi);
        g[k] = gk > p->gmin ? gk : p->gmin;
    }
    for (int k = 0; k < BINS; k++) {
        float l = g[k > 0 ? k - 1 : k], r = g[k < BINS - 1 ? k + 1 : k];
        float s = 0.25f * l + 0.5f * g[k] + 0.25f * r;
        p->gain[k] = s > p->gmin ? s : p->gmin;
        p->clean[k] = p->gain[k] * p->gain[k] * p->power[k];
        p->s2prev[k] = p->clean[k];
    }
    // Detection keeps the Wiener signal; the extractor's mask only shapes the output audio.
    if (p->ext) {
        // The extractor was trained on voices at -35 to -15 dBFS; a quiet mic gets a weak mask.
        float lg = voice_level_gain(p), lg2 = lg * lg;
        for (int k = 0; k < EXTRACT_BINS; k++) p->xpow[k] = p->power[k] * lg2;
        extract_step(p->ext, p->xpow, p->mask);
        // The mask sometimes drops your own voice for a few hops; a floor and a slow release keep words whole.
        // The floor follows the speaker match, so a voice that is not yours still gets the full mask.
        float you = p->use_speaker ? p->pass_now : 0.0f;
        float floor = EXTRACT_FLOOR * you;
        for (int k = 0; k < EXTRACT_BINS; k++) {
            float m = p->mask[k], r = p->mask_hold[k] * EXTRACT_RELEASE;
            m = m > r ? m : r;
            p->mask_hold[k] = m;
            p->mask[k] = m > floor ? m : floor;
        }
        // Right after a frame verified as you, the mask may shape your spectrum but not drop it below -4 dB overall.
        double pe = 0, ke = 0;
        for (int k = 0; k < EXTRACT_BINS; k++) pe += p->power[k], ke += p->mask[k] * p->mask[k] * p->power[k];
        double want = p->frame - p->last_mine <= EXTRACT_MINE_HOPS ? EXTRACT_KEEP * you * pe : 0.0;
        if (pe > 0 && ke < want) {
            float sc = sqrtf((float)(want / (ke + 1e-20)));
            for (int k = 0; k < EXTRACT_BINS; k++) p->mask[k] = fminf(1.0f, p->mask[k] * sc);
        }
        float hf = 0.0f;
        for (int k = EXTRACT_HF_LO; k < EXTRACT_BINS; k++) hf += p->mask[k];
        hf /= (float)(EXTRACT_BINS - EXTRACT_HF_LO);
        for (int k = 0; k < BINS; k++) {
            float gk = k < EXTRACT_BINS ? p->mask[k] : p->gain[k] * hf;
            p->xgain[k] = gk > p->gmin ? gk : p->gmin;
        }
        memcpy(p->dre, p->re, sizeof(p->dre));
        memcpy(p->dim, p->im, sizeof(p->dim));
        for (int k = 0; k < BINS; k++) {
            float gk = p->gain[k];
            p->dre[k] *= gk;
            p->dim[k] *= gk;
            if (k > 0 && k < N / 2) {
                p->dre[N - k] *= gk;
                p->dim[N - k] *= gk;
            }
        }
        fft_inverse(p->fft, p->dre, p->dim);
        for (int i = 0; i < N; i++) p->dola[i] += p->dre[i] * p->win[i];
        memcpy(p->det, p->dola, sizeof(p->det));
        memmove(p->dola, p->dola + HOP, sizeof(float) * (N - HOP));
        memset(p->dola + N - HOP, 0, sizeof(float) * HOP);
    }

    double e = 0;
    for (int k = 0; k < BINS; k++) e += (k == 0 || k == BINS - 1) ? p->clean[k] : 2.0 * p->clean[k];
    float level_db = 10.0f * log10f((float)(e / ((double)N * N * 0.5)) + 1e-12f);

    mfcc_compute(p->mfcc, p->clean, 1.0f, p->ceps[0]);

    const float* out_gain = p->ext ? p->xgain : p->gain;
    for (int k = 0; k < BINS; k++) {
        float gk = out_gain[k];
        p->re[k] *= gk;
        p->im[k] *= gk;
        if (k > 0 && k < N / 2) {
            p->re[N - k] *= gk;
            p->im[N - k] *= gk;
        }
    }
    fft_inverse(p->fft, p->re, p->im);
    for (int i = 0; i < N; i++) p->ola[i] += p->re[i] * p->win[i];

    float* slot = p->delay + p->delay_idx * HOP;
    memcpy(slot, p->ola, sizeof(float) * HOP);
    memmove(p->ola, p->ola + HOP, sizeof(float) * (N - HOP));
    memset(p->ola + N - HOP, 0, sizeof(float) * HOP);

    float voicing = voicing_push(p->voicing, p->ext ? p->det : slot, HOP);
    float f0 = voicing_f0(p->voicing);
    feat_stack(p->ceps[0], p->ceps[2], f0, p->feat);
    memcpy(p->ceps[2], p->ceps[1], sizeof(p->ceps[1]));
    memcpy(p->ceps[1], p->ceps[0], sizeof(p->ceps[0]));
    // Voicing lags the spectral frame by a hop, and noise onsets fake one-frame pitch; require a run.
    float s2 = snr_db < p->prev_snr ? snr_db : p->prev_snr;
    p->prev_snr = snr_db;
    int cand = voicing >= p->p.voicing_min && s2 >= p->p.snr_min_db && p->frame >= 2;
    p->voiced_run = cand ? p->voiced_run + 1 : 0;
    int voiced = p->voiced_run >= VOICED_RUN;

    // A voice well below the author's speaking level is someone further from the mic. See docs/VOICEPRINT.md.
    int near = p->p.near_db <= 0.0f || level_db >= p->author_db - p->p.near_db;
    int far = voiced && !near;
    // Consonants before the first vowel ("ch", "s", "t") carry no pitch; open early on sustained near energy.
    int rising = !voiced && wide_snr_db >= ONSET_SNR_DB && level_db <= p->author_db &&
                 level_db >= p->author_db - p->p.near_db - ONSET_EXTRA_DB;
    p->onset_run = rising ? p->onset_run + 1 : 0;
    if (voiced || !rising) p->onset_len = 0;
    if (p->onset_run >= ONSET_RUN && p->onset_len < ONSET_MAX) {
        p->last_onset = p->frame;
        p->onset_len++;
        if (near) p->far_gain = 1.0f;
    }
    // Pass level follows a running speaker confidence over the utterance. See docs/VOICEPRINT.md.
    float match = 1.0f;
    if (p->use_speaker) {
        float s = 0.0f;
        if (voiced) {
            s = speakers_score(p->speakers, p->feat);
            if (s < -SCORE_CLIP) s = -SCORE_CLIP;
            if (s > SCORE_CLIP) s = SCORE_CLIP;
            float w = (snr_db - p->p.snr_min_db) / SNR_SPAN_DB;
            w = w < 0.25f ? 0.25f : w > 1.0f ? 1.0f : w;
            if (far && !p->was_far) {
                // A quieter frame straight after yours is usually your word trailing off.
                int tail = p->frame - p->last_near <= 2;
                p->far_conf = tail && p->belief > p->center + FAR_SEED ? p->belief : p->center + FAR_SEED;
            }
            if (!far) p->last_near = p->frame;
            p->was_far = far;
            if (!far) {
                p->belief_n = p->belief_n + w < BELIEF_SPAN ? p->belief_n + w : BELIEF_SPAN;
                p->belief += w * (s - p->belief) / p->belief_n;
            }
        } else {
            if (p->belief_n > BELIEF_CARRY) p->belief_n = BELIEF_CARRY + (p->belief_n - BELIEF_CARRY) * BELIEF_GAP_DECAY;
            p->belief += BELIEF_RELAX * (p->center - p->belief);
        }
        match = 1.0f / (1.0f + expf((p->center - p->belief) / BELIEF_WIDTH));
        // A quieter voice is judged on its own recent frames, not on the confidence carried from yours.
        if (far) {
            p->far_conf += FAR_ALPHA * (s - p->far_conf);
            p->far_gain = 1.0f / (1.0f + expf((p->center + FAR_MARGIN - p->far_conf) / BELIEF_WIDTH));
        } else if (voiced || p->frame - p->last_voiced > FAR_FORGET) {
            p->far_gain = 1.0f;
        }
        if (voiced) p->last_voiced = p->frame;
        p->far_run = far && p->far_gain < 0.5f ? p->far_run + 1 : 0;
        int mine = voiced && s > p->center && (far ? p->far_conf > p->center : match > 0.5f);
        if (mine) track_level(p, level_db, 1), p->last_mine = p->frame;
        if (voiced && (near || p->far_gain > 0.5f)) p->last_active = p->frame;
        if (p->far_run >= FAR_RUN && p->frame - p->last_active <= (long)(p->p.lookahead_hops + p->hang_hops))
            p->last_active = p->frame - p->p.lookahead_hops - p->hang_hops - 1;
    } else if (voiced && near) {
        track_level(p, level_db, 0);
        p->last_active = p->frame;
    }
    p->pass_now = match;

    float frame_gain = 1.0f;
    if (p->p.ceiling && !voiced) {
        float ceiling = p->author_db - p->p.ceiling_margin_db;
        if (level_db > ceiling) frame_gain = db_to_lin(ceiling - level_db);
    }
    p->slot_gain[p->delay_idx] = frame_gain;
    if (voiced && p->voiced_run == VOICED_RUN)
        for (int i = 0; i <= p->p.lookahead_hops; i++) p->slot_gain[i] = 1.0f;
    p->slot_far[p->delay_idx] = p->use_speaker ? p->far_gain : 1.0f;
    // A near word opens its lookahead too; the slots may still hold a background voice's low gain.
    if ((voiced && !far && p->voiced_run == VOICED_RUN) || (near && p->onset_run == ONSET_RUN && p->onset_len == 1))
        for (int i = 0; i <= p->p.lookahead_hops; i++) p->slot_far[i] = 1.0f;

    int L = p->p.lookahead_hops;
    int out_idx = (p->delay_idx + 1) % (L + 1);
    const float* src = p->delay + out_idx * HOP;
    float g0 = p->applied_gain, g1 = p->slot_gain[out_idx];
    p->applied_gain = g1;
    p->delay_idx = out_idx;

    int active = (p->frame - p->last_active) <= (long)(L + p->hang_hops) ||
                 (p->frame - p->last_onset) <= (long)(L + ONSET_HOLD);
    float pass = active ? p->pass_now * p->slot_far[out_idx] : 0.0f;
    int open = !p->p.gate || pass >= 0.5f;
    float target = p->p.gate ? p->gate_floor + (1.0f - p->gate_floor) * pass : 1.0f;
    float lg0 = p->level_gain, lg1 = p->p.level ? voice_level_gain(p) : 1.0f;
    p->level_gain = lg1;
    double in_e = 0, out_e = 0;
    for (int i = 0; i < HOP; i++) {
        float c = target > p->gate_gain ? p->att_coef : p->rel_coef;
        p->gate_gain = target + c * (p->gate_gain - target);
        float ramp = g0 + (g1 - g0) * (float)i / HOP;
        float lg = lg0 + (lg1 - lg0) * (float)i / HOP;
        float y = src[i] * ramp * p->gate_gain * p->makeup * lg;
        if (p->p.limiter) {
            float a = fabsf(y);
            p->limiter_env = a > p->limiter_env ? a : p->limiter_env * p->limiter_rel;
            if (p->limiter_env > 0.89f) y *= 0.89f / p->limiter_env;
        }
        out[i] = y;
        in_e += (double)p->acc[i] * p->acc[i];
        out_e += (double)y * y;
    }

    if (p->cb) {
        proc_frame_t f = {p->clean, BINS, voiced, snr_db, voicing, level_db, f0, p->power};
        p->cb(p->cb_ctx, &f);
    }

    atomic_store_explicit(&p->stats.in_db, 10.0f * log10f((float)(in_e / HOP) + 1e-12f), memory_order_relaxed);
    atomic_store_explicit(&p->stats.out_db, 10.0f * log10f((float)(out_e / HOP) + 1e-12f), memory_order_relaxed);
    atomic_store_explicit(&p->stats.snr_db, snr_db, memory_order_relaxed);
    atomic_store_explicit(&p->stats.voicing, voicing, memory_order_relaxed);
    atomic_store_explicit(&p->stats.speaker, p->use_speaker ? p->belief - p->center : 0.0f, memory_order_relaxed);
    atomic_store_explicit(&p->stats.voiced, voiced, memory_order_relaxed);
    atomic_store_explicit(&p->stats.far, far, memory_order_relaxed);
    atomic_store_explicit(&p->stats.gate_open, open, memory_order_relaxed);
    atomic_store_explicit(&p->stats.frames, p->frame + 1, memory_order_relaxed);
    p->frame++;
}

int processor_process(processor_t* p, const float* in, int n, float* out, int max_out) {
    int produced = 0;
    for (int i = 0; i < n; i++) {
        float x = in[i];
        if (p->p.hpf_hz > 0) x = biquad_run(&p->hpf, x);
        p->acc[p->acc_fill++] = x;
        if (p->acc_fill == HOP) {
            p->acc_fill = 0;
            if (produced + HOP > max_out) continue;
            process_hop(p, out + produced);
            produced += HOP;
        }
    }
    return produced;
}
