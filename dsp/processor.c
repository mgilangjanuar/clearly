#include "processor.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "biquad.h"
#include "extract.h"
#include "features.h"
#include "fft.h"

#define N PROC_N
#define HOP PROC_HOP
#define BINS PROC_BINS
#define MS_SUBWIN 12
#define MS_NSUB 12
#define MS_BIAS 1.6f
#define DD_ALPHA 0.97f
#define PSD_SMOOTH 0.85f
#define PSD_SMOOTH_DOWN 0.6f
#define PSD_FAST_OVER 4.0f
#define VOICED_RUN 3
#define LEVEL_QUANTILE 0.8f
#define LEVEL_STEP 0.08f
#define LEVEL_FAST 4.0f
#define LEVEL_FAST_HOPS 150
#define LEVEL_SLEW_DB 1.0f
#define LEVEL_SLEW_DOWN_DB 0.2f
#define LEVEL_HEADROOM_DB 6.0f
#define LEVEL_SNR_DB 12.0f
#define COLD_BOOST_DB 6.0f
#define RESEED_DB 24.0f
#define RESEED_HOPS 5
#define FAR_LONG_HOPS 20
#define LEVEL_DEFAULT_DB -30.0f
#define COLD_HOPS 94
#define CONFIRM_HOPS 10
#define STALE_HOPS 280
#define RECOVER_FAR_HOPS 1875
#define RECOVER_STEP_DB (1.0f / 93.75f)
#define NEAR_WIDTH_DB 2.0f
#define FAR_ALPHA 0.15f
#define FAR_SEED_DB 4.0f
#define TAIL_MIN_RUN 3
#define ONSET_REARM 30
#define TRK_NONE 0
#define TRK_TAIL 1
#define TRK_FAR 2
#define TRK_MAYBE 3
#define MAYBE_ALPHA 0.3f
#define MAYBE_HOPS 47
#define SURE_FAR_DB 6.0f
#define ONSET_SNR_DB 12.0f
#define ONSET_EXTRA_DB 10.0f
#define ONSET_RUN 3
#define ONSET_MAX 15
#define ONSET_HOLD 2
#define TRK_FORGET 30
#define FAR_FORGET 280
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
    float far_gap, far_gain, near_now;
    int trk, far_run, far_since_near, near_run, quiet_run, far_len, loud_run, maybe_n, maybe_total;
    float prev_snr;
    int voiced_run;

    float delay[(PROC_MAX_LOOKAHEAD + 1) * HOP];
    float slot_gain[PROC_MAX_LOOKAHEAD + 1], slot_far[PROC_MAX_LOOKAHEAD + 1];
    float applied_gain;
    int delay_idx;
    long last_active, last_near, last_onset, last_voiced, last_mine, last_far, last_far_long;
    int onset_run, onset_len;
    int hang_hops;
    float gate_gain, gate_floor, att_coef, rel_coef;
    float primary_db, level_ref, maybe_gap;
    int have_level, confirmed, level_n, near_n;
    float cold[COLD_HOPS];
    int cold_n, cold_at, seed_n;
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
    p->near_db = 12.0f;
    p->start_level_db = NAN;
    p->gain_db = 0.0f;
    p->ceiling_margin_db = 3.0f;
    p->level_target_db = -20.0f;
    p->hpf_hz = 80.0f;
    p->gate = 1;
    p->ceiling = 1;
    p->limiter = 1;
    p->level = 1;
    p->extract = 0;
}

static float db_to_lin(float db) { return powf(10.0f, db / 20.0f); }

static float cold_percentile(const processor_t* p) {
    float v[COLD_HOPS];
    int n = p->cold_n;
    memcpy(v, p->cold, sizeof(float) * (size_t)n);
    for (int i = 1; i < n; i++) {
        float x = v[i];
        int j = i;
        for (; j > 0 && v[j - 1] > x; j--) v[j] = v[j - 1];
        v[j] = x;
    }
    return v[(int)(LEVEL_QUANTILE * (float)(n - 1) + 0.5f)];
}

// Until near speech confirms a saved level, the last second of voiced speech can replace it.
static void seed_level(processor_t* p, float level_db, int far) {
    // Quiet pitched noise can fill the buffer first; a much louder voice is the talker, so start over.
    if (p->cold_n && level_db > cold_percentile(p) + p->p.near_db) p->cold_n = p->cold_at = p->seed_n = 0;
    p->cold[p->cold_at] = level_db;
    p->cold_at = (p->cold_at + 1) % COLD_HOPS;
    if (p->cold_n < COLD_HOPS) p->cold_n++;
    int known = isfinite(p->p.start_level_db);
    if (!known) p->primary_db = cold_percentile(p), p->have_level = 1;
    if (known && !far && ++p->near_n >= CONFIRM_HOPS) p->confirmed = 1;
    if (!p->confirmed && ++p->seed_n >= (known ? STALE_HOPS : COLD_HOPS)) {
        p->primary_db = cold_percentile(p);
        p->confirmed = 1;
    }
}

// Quantile tracker: the level settles where LEVEL_QUANTILE of the near voiced frames are below it.
static void track_level(processor_t* p, float level_db) {
    float step = LEVEL_STEP * (p->level_n++ < LEVEL_FAST_HOPS ? LEVEL_FAST : 1.0f);
    p->primary_db += level_db > p->primary_db ? step * LEVEL_QUANTILE : -step * (1.0f - LEVEL_QUANTILE);
}

static float voice_level_gain(const processor_t* p) {
    float g = p->p.level_target_db - p->level_ref;
    if (!p->confirmed && g > COLD_BOOST_DB) g = COLD_BOOST_DB;
    return db_to_lin(g < LEVEL_MIN_DB ? LEVEL_MIN_DB : g > LEVEL_MAX_DB ? LEVEL_MAX_DB : g);
}

processor_t* processor_create(const proc_params_t* params) {
    processor_t* p = calloc(1, sizeof(*p));
    p->p = *params;
    if (p->p.lookahead_hops < 0) p->p.lookahead_hops = 0;
    if (p->p.lookahead_hops > PROC_MAX_LOOKAHEAD) p->p.lookahead_hops = PROC_MAX_LOOKAHEAD;
    p->fft = fft_create(N);
    for (int i = 0; i < N; i++) p->win[i] = (float)sin(M_PI * i / N);
    if (p->p.hpf_hz > 0) biquad_butter(&p->hpf, PROC_RATE, p->p.hpf_hz, 1);
    p->voicing = voicing_create(PROC_RATE);
    p->gmin = db_to_lin(-p->p.suppress_db);
    p->gate_floor = db_to_lin(-p->p.floor_db);
    p->gate_gain = p->p.gate ? p->gate_floor : 1.0f;
    p->att_coef = expf(-1.0f / (0.002f * PROC_RATE));
    p->rel_coef = expf(-1.0f / (0.040f * PROC_RATE));
    p->limiter_rel = expf(-1.0f / (0.050f * PROC_RATE));
    p->makeup = db_to_lin(p->p.gain_db);
    p->hang_hops = (int)(p->p.hangover_ms / 1000.0f * PROC_RATE / HOP + 0.5f);
    p->last_active = p->last_near = p->last_onset = p->last_voiced = p->last_mine = p->last_far = p->last_far_long = -1000000;
    p->have_level = isfinite(p->p.start_level_db);
    p->primary_db = p->level_ref = p->have_level ? p->p.start_level_db : LEVEL_DEFAULT_DB;
    p->near_now = 1.0f;
    p->level_gain = p->p.level ? voice_level_gain(p) : 1.0f;
    p->band_lo = (int)(300.0 * N / PROC_RATE);
    p->band_hi = (int)(3500.0 * N / PROC_RATE);
    p->wide_hi = (int)(8000.0 * N / PROC_RATE);
    for (int k = 0; k < BINS; k++) p->gain[k] = 1.0f;
    for (int i = 0; i <= PROC_MAX_LOOKAHEAD; i++) p->slot_gain[i] = p->slot_far[i] = 1.0f;
    p->far_gain = 1.0f;
    p->applied_gain = 1.0f;
    if (p->p.extract) p->ext = extract_create();
    return p;
}

void processor_destroy(processor_t* p) {
    if (!p) return;
    fft_destroy(p->fft);
    extract_destroy(p->ext);
    voicing_destroy(p->voicing);
    free(p);
}

void processor_set_frame_cb(processor_t* p, proc_frame_cb cb, void* ctx) {
    p->cb = cb;
    p->cb_ctx = ctx;
}

int processor_extracting(const processor_t* p) { return p->ext != NULL; }

float processor_primary_db(const processor_t* p) { return p->have_level ? p->primary_db : NAN; }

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
        // Follow a fall fast, so a short pause between words shows the real noise floor.
        float a = p->power[k] < p->smooth[k] && p->smooth[k] > PSD_FAST_OVER * p->noise[k] ? PSD_SMOOTH_DOWN : PSD_SMOOTH;
        p->smooth[k] = a * p->smooth[k] + (1.0f - a) * p->power[k];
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
        // The mask sometimes drops the near voice for a few hops; a floor and a slow release keep words whole.
        // The floor follows the near decision, so a far voice still gets the full mask.
        float you = p->near_now;
        float floor = EXTRACT_FLOOR * you;
        for (int k = 0; k < EXTRACT_BINS; k++) {
            float m = p->mask[k], r = p->mask_hold[k] * EXTRACT_RELEASE;
            m = m > r ? m : r;
            p->mask_hold[k] = m;
            p->mask[k] = m > floor ? m : floor;
        }
        // Right after a near voiced frame, the mask may shape the spectrum but not drop it below -4 dB overall.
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
    // Voicing lags the spectral frame by a hop, and noise onsets fake one-frame pitch; require a run.
    float s2 = snr_db < p->prev_snr ? snr_db : p->prev_snr;
    p->prev_snr = snr_db;
    int cand = voicing >= p->p.voicing_min && s2 >= p->p.snr_min_db && p->frame >= 2;
    p->voiced_run = cand ? p->voiced_run + 1 : 0;
    int voiced = p->voiced_run >= VOICED_RUN;

    // A voice well below the primary level is someone further from the mic. See docs/HOW_IT_WORKS.md.
    int judged = p->p.near_db > 0.0f && (p->confirmed || isfinite(p->p.start_level_db));
    if (p->frame - p->last_voiced > TRK_FORGET) p->trk = TRK_NONE, p->near_run = 0;
    int below = voiced && judged && p->primary_db - level_db > p->p.near_db;
    // Speech far above a confirmed level means the level came from something else: learn it again.
    p->loud_run = voiced && p->confirmed && level_db > p->primary_db + RESEED_DB ? p->loud_run + 1 : voiced ? 0 : p->loud_run;
    if (p->loud_run >= RESEED_HOPS) {
        p->confirmed = p->cold_n = p->cold_at = p->seed_n = p->near_n = p->loud_run = 0;
        p->p.start_level_db = NAN;
        p->trk = TRK_NONE;
        below = 0;
    }
    // Pitched room noise just over the noise floor is not the talker: it must not set the level.
    int clear = s2 >= LEVEL_SNR_DB;
    if (voiced && clear && !p->confirmed) seed_level(p, level_db, below);
    float gap = p->primary_db - level_db;
    // One loud syllable does not make a far voice near: a far utterance ends when its smoothed gap closes.
    int was_far = p->trk == TRK_FAR;
    // The proof must fit in the lookahead, or the start of a soft near word is lost.
    int maybe_min = p->p.lookahead_hops - VOICED_RUN > 1 ? p->p.lookahead_hops - VOICED_RUN : 1;
    // Speech well inside the near range is the near talker: it ends a far verdict at once.
    int sure = voiced && gap < 0.5f * p->p.near_db;
    if (sure) p->trk = TRK_NONE;
    if (voiced && judged) {
        // After a far verdict the next utterance starts as far until its level says near.
        int far_recent = p->last_far_long > p->last_near && p->frame - p->last_far_long <= FAR_FORGET;
        if (p->trk == TRK_NONE && !sure && (below || far_recent)) {
            // A quieter frame straight after near speech is usually a word trailing off.
            int tail = p->frame - p->last_near <= 10 && p->near_run >= TAIL_MIN_RUN;
            // With no far talker heard lately, a quiet utterance may be a soft word of the near talker: wait for proof.
            p->trk = tail ? TRK_TAIL : far_recent ? TRK_FAR : TRK_MAYBE;
            p->far_gap = tail ? 0.0f : far_recent ? p->p.near_db + FAR_SEED_DB : gap;
            p->maybe_n = 0;
            p->maybe_gap = gap;
        } else if (p->trk == TRK_TAIL && !below) {
            p->trk = TRK_NONE;
        }
        if (p->trk == TRK_MAYBE) {
            p->far_gap += MAYBE_ALPHA * (gap - p->far_gap);
            p->maybe_n++;
            p->maybe_total++;
            // The loudest frame so far decides: the first frames of any word are quiet.
            if (gap < p->maybe_gap) p->maybe_gap = gap;
            int deep = p->maybe_n >= maybe_min && p->maybe_gap > p->p.near_db + SURE_FAR_DB;
            p->trk = p->far_gap <= p->p.near_db ? TRK_NONE : deep || p->maybe_total >= MAYBE_HOPS ? TRK_FAR : TRK_MAYBE;
        } else if (p->trk != TRK_NONE) {
            p->far_gap += FAR_ALPHA * (gap - p->far_gap);
            p->trk = p->far_gap > p->p.near_db ? TRK_FAR : p->trk == TRK_FAR ? TRK_NONE : TRK_TAIL;
        }
    }
    int far = voiced && p->trk == TRK_FAR;
    int near = !judged || gap <= p->p.near_db;
    // Consonants before the first vowel ("ch", "s", "t") carry no pitch; open early on sustained near energy.
    int rising = !voiced && wide_snr_db >= ONSET_SNR_DB && level_db <= p->primary_db + 0.5f * p->p.near_db &&
                 level_db >= p->primary_db - p->p.near_db - ONSET_EXTRA_DB;
    p->onset_run = rising ? p->onset_run + 1 : 0;
    // Steady noise at speech level is not a word onset: after one early opening, wait for a voice or a quiet gap.
    p->quiet_run = rising ? 0 : p->quiet_run + 1;
    if (voiced || p->quiet_run >= ONSET_REARM) p->onset_len = 0;
    // While a far verdict holds, only energy at the near level may open early.
    if (p->onset_run >= ONSET_RUN && p->onset_len < ONSET_MAX && (near || p->far_gain >= 0.5f)) {
        p->last_onset = p->frame;
        p->onset_len++;
        if (near) p->far_gain = p->near_now = 1.0f;
    }
    int left_far = voiced && was_far && !far;
    if (far) {
        p->near_run = 0;
        p->last_far = p->frame;
        if (++p->far_len >= FAR_LONG_HOPS) p->last_far_long = p->frame;
        if (!was_far) p->last_onset = -1000000;
        p->far_gain = 1.0f / (1.0f + expf((p->far_gap - p->p.near_db) / NEAR_WIDTH_DB));
        // After 20 s of far speech with no near speech the talker may have moved back; let the level come down.
        if (++p->far_since_near > RECOVER_FAR_HOPS) p->primary_db -= RECOVER_STEP_DB;
    } else if (voiced || p->frame - p->last_voiced > (p->frame - p->last_far_long <= FAR_FORGET ? FAR_FORGET : TRK_FORGET)) {
        // Only a far utterance of some length holds its verdict; a quiet syllable of the near talker does not.
        p->far_gain = 1.0f;
        p->far_len = 0;
    }
    if (voiced) {
        p->last_voiced = p->frame;
        p->near_now = far ? p->far_gain : 1.0f;
        if (!far) {
            p->last_mine = p->frame;
            if (p->trk != TRK_MAYBE) p->last_near = p->frame;
            if (p->trk == TRK_NONE) p->near_run++;
            if (p->trk == TRK_NONE && p->maybe_total > 0) p->maybe_total -= p->maybe_total > 1 ? 2 : 1;
            // Only speech well inside the near range proves the talker did not move back.
            if (gap < 0.5f * p->p.near_db) p->far_since_near = 0;
            if (p->confirmed && clear && p->trk == TRK_NONE) track_level(p, level_db);
        }
        // A quiet utterance opens the gate only after its first frames show it is not deep below the near level.
        int unproven = p->trk == TRK_MAYBE && p->maybe_n < maybe_min;
        if (!unproven && (!far || p->far_gain > 0.5f)) p->last_active = p->frame;
    }
    p->far_run = far && p->far_gain < 0.5f ? p->far_run + 1 : 0;
    if (p->far_run >= FAR_RUN && p->frame - p->last_active <= (long)(p->p.lookahead_hops + p->hang_hops))
        p->last_active = p->frame - p->p.lookahead_hops - p->hang_hops - 1;
    // The gain falls fast and rises slowly, and a voiced frame never leaves more than LEVEL_HEADROOM_DB over the target.
    float ref_step = p->primary_db - p->level_ref;
    p->level_ref += ref_step > LEVEL_SLEW_DB ? LEVEL_SLEW_DB : ref_step < -LEVEL_SLEW_DOWN_DB ? -LEVEL_SLEW_DOWN_DB : ref_step;
    if (voiced && level_db - LEVEL_HEADROOM_DB > p->level_ref) p->level_ref = level_db - LEVEL_HEADROOM_DB;

    float frame_gain = 1.0f;
    if (p->p.ceiling && !voiced && p->have_level) {
        float ceiling = p->primary_db - p->p.ceiling_margin_db;
        if (level_db > ceiling) frame_gain = db_to_lin(ceiling - level_db);
    }
    p->slot_gain[p->delay_idx] = frame_gain;
    if (voiced && p->voiced_run == VOICED_RUN)
        for (int i = 0; i <= p->p.lookahead_hops; i++) p->slot_gain[i] = 1.0f;
    p->slot_far[p->delay_idx] = p->far_gain;
    // A far utterance closes its own lookahead, so its first sound does not pass.
    if (far && !was_far)
        for (int i = 0; i <= p->p.lookahead_hops; i++) p->slot_far[i] = p->far_gain;
    // A near word opens its lookahead too; the slots may still hold a background voice's low gain.
    if (left_far || (voiced && !far && p->voiced_run == VOICED_RUN) || (near && p->onset_run == ONSET_RUN && p->onset_len == 1))
        for (int i = 0; i <= p->p.lookahead_hops; i++) p->slot_far[i] = 1.0f;

    int L = p->p.lookahead_hops;
    int out_idx = (p->delay_idx + 1) % (L + 1);
    const float* src = p->delay + out_idx * HOP;
    float g0 = p->applied_gain, g1 = p->slot_gain[out_idx];
    p->applied_gain = g1;
    p->delay_idx = out_idx;

    int active = (p->frame - p->last_active) <= (long)(L + p->hang_hops) ||
                 (p->frame - p->last_onset) <= (long)(L + ONSET_HOLD);
    float pass = active ? p->slot_far[out_idx] : 0.0f;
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
    atomic_store_explicit(&p->stats.near, p->near_now, memory_order_relaxed);
    atomic_store_explicit(&p->stats.primary_db, processor_primary_db(p), memory_order_relaxed);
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
