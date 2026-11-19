#include "common.h"

#include <ctype.h>
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../dsp/resampler.h"
#include "devices.h"

static int list_in(const char* csv, const char* name);

int valid_name(const char* s) {
    size_t n = strlen(s);
    if (n == 0 || n >= 32) return 0;
    for (size_t i = 0; i < n; i++)
        if (!isalnum((unsigned char)s[i]) && s[i] != '-' && s[i] != '_') return 0;
    return 1;
}

void voice_path(const char* name, char* out, size_t len) {
    snprintf(out, len, "%s/%s.vp", config_voices_dir(), name);
}

static int list_in(const char* csv, const char* name) {
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", csv);
    for (char* t = strtok(buf, ","); t; t = strtok(NULL, ","))
        if (!strcasecmp(t, name) || !strcasecmp(t, "all")) return 1;
    return 0;
}


int load_speakers(speakers_t* s, const char* allow_override, int verbose) {
    config_t cfg;
    config_load(&cfg);
    memset(s, 0, sizeof(*s));
    DIR* d = opendir(config_voices_dir());
    if (!d) return 0;
    struct dirent* e;
    while ((e = readdir(d)) && s->n < VOICE_MAX) {
        size_t n = strlen(e->d_name);
        if (n < 4 || strcmp(e->d_name + n - 3, ".vp")) continue;
        char path[1400];
        snprintf(path, sizeof(path), "%s/%s", config_voices_dir(), e->d_name);
        if (voice_load(&s->voices[s->n], path) == 0) s->n++;
        else if (verbose) fprintf(stderr, "warning: skipping unreadable voice %s\n", path);
    }
    closedir(d);
    const char* allow = allow_override && *allow_override ? allow_override : cfg.allow;
    int has_me = 0;
    for (int i = 0; i < s->n; i++) has_me |= !strcmp(s->voices[i].name, "me");
    for (int i = 0; i < s->n; i++) {
        if (allow && *allow) s->allowed[i] = list_in(allow, s->voices[i].name);
        else s->allowed[i] = has_me ? !strcmp(s->voices[i].name, "me") : 1;
    }
    speakers_embed(s);
    return s->n;
}

void free_speakers(speakers_t* s) {
    for (int i = 0; i < s->n; i++) voice_free(&s->voices[i]);
    s->n = 0;
}

AudioObjectID resolve_input(const char* sel, const config_t* cfg, char* err, int errlen) {
    if (sel) return devices_resolve_input(sel, err, errlen);
    if (cfg->input_uid[0]) {
        AudioObjectID id = devices_by_uid(cfg->input_uid);
        if (id != kAudioObjectUnknown) return id;
        fprintf(stderr, "warning: saved mic \"%s\" is not connected; using the system default\n", cfg->input_name);
    }
    AudioObjectID def = devices_default_input();
    dev_info_t info;
    devices_info(def, &info);
    if (info.is_clearly) {
        snprintf(err, (size_t)errlen, "the system default input is Clearly itself; pick a real mic with `clearly use`");
        return kAudioObjectUnknown;
    }
    return def;
}

void collect_frame(void* ctx, const proc_frame_t* f) {
    collector_t* c = ctx;
    if (c->frames >= c->cap) return;
    memcpy(c->spectra + (size_t)c->frames * PROC_BINS, f->power, sizeof(float) * PROC_BINS);
    c->voiced[c->frames] = (unsigned char)f->voiced;
    c->level[c->frames] = f->level_db;
    c->f0[c->frames] = f->f0;
    c->frames++;
    if (f->voiced) atomic_fetch_add(&c->voiced_count, 1);
}

int collector_init(collector_t* c, double seconds) {
    memset(c, 0, sizeof(*c));
    c->cap = (int)(seconds * PROC_RATE / PROC_HOP) + 64;
    c->spectra = malloc(sizeof(float) * (size_t)c->cap * PROC_BINS);
    c->voiced = calloc((size_t)c->cap, 1);
    c->level = calloc((size_t)c->cap, sizeof(float));
    c->f0 = calloc((size_t)c->cap, sizeof(float));
    return c->spectra && c->voiced && c->level && c->f0 ? 0 : -1;
}

void collector_free(collector_t* c) {
    free(c->spectra);
    free(c->voiced);
    free(c->level);
    free(c->f0);
}

int process_buffer(processor_t* p, const float* x, int n, double rate, float** out, int* out_n) {
    resampler_t* rs = rate != PROC_RATE ? resampler_create(rate, PROC_RATE, 4096) : NULL;
    int cap = (int)((double)n * PROC_RATE / rate) + 3 * PROC_N + 8192;
    float* y = calloc((size_t)cap, sizeof(float));
    float tmp[4096 * 8];
    float pout[4096 * 8 + PROC_HOP];
    int total = 0;
    float zeros[4096] = {0};
    int lat = processor_latency(p);
    int fed_tail = 0;
    for (int off = 0; off < n || fed_tail < lat + PROC_N; off += 4096) {
        const float* src;
        int k;
        if (off < n) {
            src = x + off;
            k = n - off < 4096 ? n - off : 4096;
        } else {
            src = zeros;
            k = 4096;
            fed_tail += k;
        }
        int m = k;
        const float* in48 = src;
        if (rs) {
            m = resampler_process(rs, src, k, tmp, (int)(sizeof(tmp) / sizeof(float)));
            in48 = tmp;
        }
        int got = processor_process(p, in48, m, pout, (int)(sizeof(pout) / sizeof(float)));
        if (total + got > cap) got = cap - total;
        memcpy(y + total, pout, sizeof(float) * (size_t)got);
        total += got;
    }
    resampler_destroy(rs);
    int want = (int)((double)n * PROC_RATE / rate);
    int skip = lat + (rs ? 16 : 0);
    if (skip > total) skip = total;
    if (want > total - skip) want = total - skip;
    memmove(y, y + skip, sizeof(float) * (size_t)want);
    *out = y;
    *out_n = want;
    return 0;
}

const char* const kEnrollPassages[ENROLL_PASSAGES] = {
    "  Good morning, everyone, and thanks for joining the call. Before we start, can you all hear\n"
    "  me clearly? Great. Today I want to walk through three things: where the project stands, what\n"
    "  changed since last week, and what we need to decide before Friday.\n"
    "  First, the status. We finished the new onboarding flow on Tuesday, and the early numbers\n"
    "  look encouraging. About seventy percent of new users now complete setup on their first\n"
    "  visit, up from roughly half a month ago. That is a big jump, but the sample is still small,\n"
    "  so let's not celebrate too quickly.\n"
    "  Second, what changed. The mobile team found a bug that made the app freeze when the network\n"
    "  dropped for a few seconds. They shipped a fix yesterday evening, and so far we have zero new\n"
    "  reports. Thank you, that was quick work.\n"
    "  Third, the decision. We can either launch to every customer next Monday, or roll it out\n"
    "  slowly over two weeks. I lean toward the slower option, because it gives support time to\n"
    "  adjust and lets us watch the numbers carefully. But I would really like to hear your view.\n"
    "  Who wants to go first? Maybe someone from sales, since your customers will feel the change\n"
    "  the most. Take your time, and please be honest about any worries. If something feels rushed,\n"
    "  now is the moment to say so.\n"
    "  If you finish reading early, keep talking naturally: describe your day, your work, or what\n"
    "  you see around you.\n",
    "  Last weekend I finally took the train up to the mountains, something I had been promising\n"
    "  myself for months. The station was almost empty at six in the morning, just a few hikers\n"
    "  with heavy backpacks and a man selling hot coffee from a small cart.\n"
    "  The ride took about three hours. Outside the window, the city slowly faded into rice fields,\n"
    "  then into thick green forest. At one point the train stopped in the middle of nowhere for\n"
    "  twenty minutes, and nobody seemed to mind. A little girl across from me counted every cow\n"
    "  she could see, and by the end she had reached forty-two.\n"
    "  When I arrived, the air was cool and smelled like rain. I walked up a narrow path to a\n"
    "  waterfall that a friend had told me about. It was louder than I expected, and the water was\n"
    "  freezing, but I put my feet in anyway. For a while I just sat there, listening, not checking\n"
    "  my phone at all.\n"
    "  On the way back I bought a bag of oranges from an old woman at the market. She insisted I\n"
    "  try one first, and honestly, it was the sweetest orange I have ever had. I already want to\n"
    "  go back next month, maybe with a few friends this time.\n"
    "  If you finish reading early, keep talking naturally: describe your day, your work, or what\n"
    "  you see around you.\n",
    "  Let me explain how the new deployment pipeline works, step by step. When you push a change,\n"
    "  the build server checks out the code, installs dependencies, and runs the unit tests. That\n"
    "  usually takes around four minutes. If anything fails, you get a message in the team channel\n"
    "  with a link to the logs.\n"
    "  Next, the integration tests start. These spin up a temporary database, load about ten\n"
    "  thousand sample records, and run the full set of API checks against it. This stage is\n"
    "  slower, closer to twelve minutes, so we run the tests in parallel across six machines.\n"
    "  If everything passes, the change goes to staging automatically. Staging mirrors production\n"
    "  as closely as we can afford: same operating system, same memory limits, and a copy of last\n"
    "  night's anonymised data. Please click through your feature there before you ask for a\n"
    "  release.\n"
    "  Releases go out on Tuesdays and Thursdays at two in the afternoon. We tag the version, for\n"
    "  example three point fourteen point one, and the system rolls it out to five percent of\n"
    "  servers first. After thirty minutes with no new errors, it continues to the rest.\n"
    "  If something does go wrong, rolling back is one command, and it takes less than ninety\n"
    "  seconds. So don't be afraid to ship small changes often.\n"
    "  If you finish reading early, keep talking naturally: describe your day, your work, or what\n"
    "  you see around you.\n",
    "  Okay, wait, wait. Can I jump in for a second? I think we're missing something really\n"
    "  important here. Everyone keeps talking about the price, but the customers told us, again and\n"
    "  again, that the problem is speed, not cost!\n"
    "  Look at the survey. Eight out of ten people said the reports take too long to load. Eight\n"
    "  out of ten! That's not a small complaint. That's the main reason they're leaving. So why are\n"
    "  we spending the whole meeting on discounts?\n"
    "  I'm not saying the price doesn't matter. Of course it matters. But if we cut the price and\n"
    "  the product is still slow, what happens? They'll pay less, and then they'll leave anyway. We\n"
    "  lose twice.\n"
    "  Here's what I'd suggest. Give the performance team two weeks, just two weeks, to fix the\n"
    "  slowest reports. Then we look at the numbers again. If people are still unhappy, fine, we\n"
    "  talk about pricing. Does that sound fair?\n"
    "  And honestly, I'm excited about this. I really think we can turn it around. We've done\n"
    "  harder things before. Remember the outage last spring? Everyone said it would take a month,\n"
    "  and we fixed it in four days. So yes, I believe we can do this. Who's with me?\n"
    "  If you finish reading early, keep talking naturally: describe your day, your work, or what\n"
    "  you see around you.\n",
    "  Hi, it's me. Sorry, I know it's late, I just wanted to call before you went to sleep. No,\n"
    "  nothing's wrong, everything's fine. I just had a long day and wanted to hear a familiar\n"
    "  voice.\n"
    "  Work was busy, as usual. We had back-to-back meetings until almost five, and then I stayed a\n"
    "  bit longer to finish a report. By the time I left the office, the streets were quiet and the\n"
    "  shops were closing. I picked up some noodles on the way home and ate them by the window.\n"
    "  How was your day? Did you manage to see the doctor? Good, I'm glad it was nothing serious.\n"
    "  Make sure you rest this week, okay? Don't try to do everything at once.\n"
    "  Oh, and before I forget, Mum asked if we're coming for dinner on Sunday. I said probably\n"
    "  yes, but I wanted to check with you first. She's planning to cook that fish soup you like,\n"
    "  with the lemon leaves.\n"
    "  Anyway, I won't keep you too long. Get some sleep, and call me tomorrow if you have time.\n"
    "  Speak softly if you need to, I can still hear you. Goodnight, take care.\n"
    "  If you finish reading early, keep talking naturally: describe your day, your work, or what\n"
    "  you see around you.\n",
};
double collector_speech_seconds(collector_t* c) {
    return atomic_load(&c->voiced_count) * (double)PROC_HOP / PROC_RATE;
}

processor_t* enroll_processor_create(void) {
    proc_params_t pp;
    proc_params_default(&pp);
    pp.gate = 0;
    pp.speaker_gate = 0;
    pp.ceiling = 0;
    return processor_create(&pp, NULL);
}

#define REC_MAGIC 0x43524C43u
#define REC_VERSION 1u
#define ENROLL_NEAR_DB 12.0f
#define MIN_RECORDING_SPEECH 4.0

static void recordings_dir(const char* name, char* out, size_t len) {
    snprintf(out, len, "%s/%s.rec", config_voices_dir(), name);
}

static int cmp_level(const void* a, const void* b) {
    float x = *(const float*)a, y = *(const float*)b;
    return (x > y) - (x < y);
}

static int rec_index(const char* fname) {
    size_t n = strlen(fname);
    if (n < 5 || strcmp(fname + n - 4, ".rec")) return -1;
    for (size_t i = 0; i + 4 < n; i++)
        if (!isdigit((unsigned char)fname[i])) return -1;
    return atoi(fname);
}

// Sorted recording indices of a voice; returns the count (at most max).
static int list_recordings(const char* name, int* idx, int max) {
    char dir[1400];
    recordings_dir(name, dir, sizeof(dir));
    DIR* d = opendir(dir);
    if (!d) return 0;
    int n = 0;
    struct dirent* e;
    while ((e = readdir(d)) && n < max) {
        int i = rec_index(e->d_name);
        if (i >= 0) idx[n++] = i;
    }
    closedir(d);
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && idx[j - 1] > idx[j]; j--) {
            int t = idx[j];
            idx[j] = idx[j - 1];
            idx[j - 1] = t;
        }
    return n;
}

int voice_recordings(const char* name) {
    int idx[1000];
    return list_recordings(name, idx, 1000);
}

const char* enroll_passage(int recording) {
    if (recording < 0) recording = 0;
    return kEnrollPassages[recording % ENROLL_PASSAGES];
}

static void recording_path(const char* name, int i, char* out, size_t len) {
    char dir[1400];
    recordings_dir(name, dir, sizeof(dir));
    snprintf(out, len, "%s/%03d.rec", dir, i);
}

// Keeps the speech near the speaker's own level plus the two frames before each, which the deltas need.
static int write_recording(const collector_t* c, const char* path, double* speech, char* err, int errlen) {
    int T = c->frames;
    unsigned char* near = calloc((size_t)T + 2, 1);
    float* lv = malloc(sizeof(float) * (size_t)(T ? T : 1));
    int nv = 0;
    for (int t = 0; t < T; t++)
        if (c->voiced[t]) lv[nv++] = c->level[t];
    int nn = 0;
    if (nv) {
        qsort(lv, (size_t)nv, sizeof(float), cmp_level);
        float cut = lv[nv / 2] - ENROLL_NEAR_DB;
        for (int t = 0; t < T; t++)
            if (c->voiced[t] && c->level[t] >= cut) near[t] = 1, nn++;
    }
    free(lv);
    *speech = nn * (double)PROC_HOP / PROC_RATE;
    if (*speech < MIN_RECORDING_SPEECH) {
        snprintf(err, (size_t)errlen, "only %.1f s of clear voiced speech captured; need at least %.0f s", *speech,
                 MIN_RECORDING_SPEECH);
        free(near);
        return -1;
    }
    uint32_t kept = 0;
    for (int t = 0; t < T; t++) kept += near[t] || near[t + 1] || near[t + 2];
    FILE* f = fopen(path, "wb");
    if (!f) {
        snprintf(err, (size_t)errlen, "cannot write %s", path);
        free(near);
        return -1;
    }
    uint32_t hdr[4] = {REC_MAGIC, REC_VERSION, PROC_BINS, kept};
    int ok = fwrite(hdr, sizeof(hdr), 1, f) == 1;
    for (int t = 0; ok && t < T; t++) {
        if (!(near[t] || near[t + 1] || near[t + 2])) continue;
        ok = fwrite(&near[t], 1, 1, f) == 1 && fwrite(&c->level[t], sizeof(float), 1, f) == 1 &&
             fwrite(&c->f0[t], sizeof(float), 1, f) == 1 &&
             fwrite(c->spectra + (size_t)t * PROC_BINS, sizeof(float) * PROC_BINS, 1, f) == 1;
    }
    free(near);
    if (fclose(f) != 0 || !ok) {
        unlink(path);
        snprintf(err, (size_t)errlen, "cannot write %s", path);
        return -1;
    }
    return 0;
}

// Appends one recording to c; marks the last quarter of its speech as held out for calibration.
static int read_recording(const char* path, collector_t* c, unsigned char** held) {
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    uint32_t hdr[4];
    if (fread(hdr, sizeof(hdr), 1, f) != 1 || hdr[0] != REC_MAGIC || hdr[1] != REC_VERSION || hdr[2] != PROC_BINS ||
        hdr[3] > 10000000u) {
        fclose(f);
        return -1;
    }
    int n = (int)hdr[3], base = c->frames, need = base + n;
    if (need > c->cap) {
        int cap = need + 1024;
        float* sp = realloc(c->spectra, sizeof(float) * (size_t)cap * PROC_BINS);
        unsigned char* vo = realloc(c->voiced, (size_t)cap);
        float* lv = realloc(c->level, sizeof(float) * (size_t)cap);
        float* f0 = realloc(c->f0, sizeof(float) * (size_t)cap);
        unsigned char* he = realloc(*held, (size_t)cap);
        if (sp) c->spectra = sp;
        if (vo) c->voiced = vo;
        if (lv) c->level = lv;
        if (f0) c->f0 = f0;
        if (he) *held = he;
        if (!sp || !vo || !lv || !f0 || !he) {
            fclose(f);
            return -1;
        }
        c->cap = cap;
    }
    int ok = 1, voiced = 0;
    for (int t = base; ok && t < need; t++) {
        ok = fread(&c->voiced[t], 1, 1, f) == 1 && fread(&c->level[t], sizeof(float), 1, f) == 1 &&
             fread(&c->f0[t], sizeof(float), 1, f) == 1 &&
             fread(c->spectra + (size_t)t * PROC_BINS, sizeof(float) * PROC_BINS, 1, f) == 1;
        voiced += ok && c->voiced[t];
    }
    fclose(f);
    if (!ok) return -1;
    int seen = 0;
    for (int t = base; t < need; t++) {
        seen += c->voiced[t];
        (*held)[t] = seen > voiced * 3 / 4;
    }
    c->frames = need;
    return 0;
}

static void remove_recordings(const char* name) {
    int idx[1000];
    int n = list_recordings(name, idx, 1000);
    char path[1500];
    for (int i = 0; i < n; i++) {
        recording_path(name, idx[i], path, sizeof(path));
        unlink(path);
    }
    recordings_dir(name, path, sizeof(path));
    rmdir(path);
}

int voice_forget(const char* name) {
    char path[1400];
    voice_path(name, path, sizeof(path));
    int had = voice_recordings(name) > 0;
    remove_recordings(name);
    return unlink(path) == 0 || had ? 0 : -1;
}

int enroll_train_save(collector_t* c, const char* name, const char* device, int add, voice_report_t* rep,
                      int* recordings, char* path, size_t path_len, char* err, int errlen) {
    char dir[1400], rec[1500];
    recordings_dir(name, dir, sizeof(dir));
    mkdir(dir, 0700);
    int idx[1000];
    int n = list_recordings(name, idx, 1000);
    if (n >= 1000) {
        snprintf(err, (size_t)errlen, "too many recordings for %s", name);
        return -1;
    }
    int fresh = n ? idx[n - 1] + 1 : 1;
    recording_path(name, fresh, rec, sizeof(rec));
    double speech;
    if (write_recording(c, rec, &speech, err, errlen) != 0) return -1;

    if (add) {
        n = list_recordings(name, idx, 1000);
    } else {
        idx[0] = fresh;
        n = 1;
    }
    collector_t all = {0};
    unsigned char* held = NULL;
    int used = 0;
    for (int i = 0; i < n; i++) {
        char p[1500];
        recording_path(name, idx[i], p, sizeof(p));
        if (read_recording(p, &all, &held) == 0) used++;
    }
    mfcc_t* m = mfcc_create(PROC_N, PROC_RATE);
    voice_t v;
    int rc = voice_train(&v, name, all.spectra, all.voiced, all.f0, all.level, held, all.frames, PROC_BINS,
                         (double)PROC_RATE / PROC_HOP, m, rep, err, errlen);
    mfcc_destroy(m);
    collector_free(&all);
    free(held);
    if (rc != 0) {
        unlink(rec);
        return -1;
    }
    snprintf(v.device, sizeof(v.device), "%s", device);
    voice_path(name, path, path_len);
    rc = voice_save(&v, path);
    voice_free(&v);
    if (rc != 0) {
        snprintf(err, (size_t)errlen, "cannot write %s", path);
        return -1;
    }
    if (!add) {
        int old[1000];
        int k = list_recordings(name, old, 1000);
        for (int i = 0; i < k; i++)
            if (old[i] != fresh) {
                char p[1500];
                recording_path(name, old[i], p, sizeof(p));
                unlink(p);
            }
    }
    if (recordings) *recordings = used;
    return 0;
}

int speakers_embed(speakers_t* s) {
    extractor_t* x = extract_create();
    if (!x) return 0;
    int done = 0;
    for (int v = 0; v < s->n; v++) {
        s->has_emb[v] = 0;
        if (!s->allowed[v]) continue;
        int idx[1000];
        int nr = list_recordings(s->voices[v].name, idx, 1000);
        collector_t c = {0};
        unsigned char* held = NULL;
        for (int r = 0; r < nr; r++) {
            char path[1600];
            recording_path(s->voices[v].name, idx[r], path, sizeof(path));
            read_recording(path, &c, &held);
        }
        int nv = 0;
        for (int t = 0; t < c.frames; t++)
            if (c.voiced[t]) {
                if (nv != t) memmove(c.spectra + (size_t)nv * PROC_BINS, c.spectra + (size_t)t * PROC_BINS, sizeof(float) * PROC_BINS);
                nv++;
            }
        if (nv > 0 && extract_embed(x, c.spectra, nv, PROC_BINS, s->emb[v]) == 0) s->has_emb[v] = 1, done++;
        free(held);
        collector_free(&c);
    }
    extract_destroy(x);
    return done;
}
