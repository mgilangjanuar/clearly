#include "common.h"

#include <dirent.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../dsp/resampler.h"
#include "devices.h"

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

const char* const kTestPassage =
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
    "  you see around you.\n";

void level_load(proc_params_t* p, const char* uid) {
    config_t cfg;
    config_load(&cfg);
    p->start_level_db = config_level(&cfg, uid);
}

void level_save(const char* uid, float primary_db) {
    if (!isfinite(primary_db) || !uid || !*uid) return;
    config_t cfg;
    config_load(&cfg);
    config_set_level(&cfg, uid, primary_db);
    config_save(&cfg);
}

static int remove_tree(const char* path) {
    DIR* d = opendir(path);
    if (!d) return unlink(path);
    struct dirent* e;
    int rc = 0;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char child[1600];
        snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
        struct stat st;
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) rc |= remove_tree(child);
        else rc |= unlink(child);
    }
    closedir(d);
    return rc | rmdir(path);
}

int voices_data_exists(void) {
    struct stat st;
    return stat(config_voices_dir(), &st) == 0 && S_ISDIR(st.st_mode);
}

int voices_data_delete(void) { return voices_data_exists() ? remove_tree(config_voices_dir()) : 0; }
