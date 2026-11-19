// Minimal HTTP/1.1 server for the local UI: one request per connection, localhost only.
// API and page are documented in docs/WEB.md.
#include "web.h"

#include <arpa/inet.h>
#include <errno.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "../dsp/resampler.h"
#include "../shared/clearly_ids.h"
#include "common.h"
#include "config.h"
#include "devices.h"
#include "engine.h"
#include "tuning.h"
#include "web_index.h"

#define MAX_BODY (8u << 20)
#define CLIP_SECONDS 30
#define IDLE_TIMEOUT 15.0
#define MIN_SPEECH 8.0

typedef struct {
    char method[8];
    char path[256];
    char query[2048];
    char host[256];
    char origin[256];
    int xclearly;
    char* body;
    size_t body_len;
} req_t;

typedef struct {
    char* p;
    size_t n, cap;
} sb_t;

enum { MODE_NONE, MODE_ENROLL, MODE_TEST };

typedef struct {
    int mode;
    int browser;
    char name[32];
    char device[256];
    double seconds;
    double started;
    double last_seen;
    double fed_seconds;
    double rate;
    float strictness;
    int add;
    processor_t* proc;
    speakers_t spk;
    int has_spk;
    collector_t col;
    int has_col;
    engine_t* eng;
    resampler_t* rs;
} session_t;

typedef struct {
    float* in;
    float* out;
    int cap;
    long in_w, out_w;
    int ready;
} clips_t;

static session_t S;
static clips_t C;
static int g_port;
static volatile sig_atomic_t g_web_stop = 0;
static float g_rs_buf[4096 * 8];
static float g_out_buf[4096 * 8 + PROC_HOP];

static void on_stop(int s) { (void)s; g_web_stop = 1; }

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void sb_printf(sb_t* b, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    va_list ap2;
    va_copy(ap2, ap);
    int k = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (k < 0) {
        va_end(ap2);
        return;
    }
    if (b->n + (size_t)k + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 1024;
        while (cap < b->n + (size_t)k + 1) cap *= 2;
        char* p = realloc(b->p, cap);
        if (!p) {
            va_end(ap2);
            return;
        }
        b->p = p;
        b->cap = cap;
    }
    vsnprintf(b->p + b->n, (size_t)k + 1, fmt, ap2);
    va_end(ap2);
    b->n += (size_t)k;
}

static void sb_str(sb_t* b, const char* s) {
    sb_printf(b, "\"");
    for (const unsigned char* c = (const unsigned char*)s; *c; c++) {
        if (*c == '"' || *c == '\\') sb_printf(b, "\\%c", *c);
        else if (*c == '\n') sb_printf(b, "\\n");
        else if (*c < 0x20) sb_printf(b, "\\u%04x", *c);
        else sb_printf(b, "%c", *c);
    }
    sb_printf(b, "\"");
}

static float finite_or(float v, float d) { return isfinite(v) ? v : d; }

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Finds `key` in an x-www-form-urlencoded query and decodes its value into out.
static int query_get(const char* q, const char* key, char* out, size_t len) {
    size_t kl = strlen(key);
    for (const char* p = q; p && *p;) {
        const char* amp = strchr(p, '&');
        const char* end = amp ? amp : p + strlen(p);
        if ((size_t)(end - p) > kl && !strncmp(p, key, kl) && p[kl] == '=') {
            size_t o = 0;
            for (const char* s = p + kl + 1; s < end && o + 1 < len; s++) {
                if (*s == '+') out[o++] = ' ';
                else if (*s == '%' && s + 2 < end && hexval(s[1]) >= 0 && hexval(s[2]) >= 0) {
                    out[o++] = (char)(hexval(s[1]) * 16 + hexval(s[2]));
                    s += 2;
                } else out[o++] = *s;
            }
            out[o] = 0;
            return 1;
        }
        p = amp ? amp + 1 : NULL;
    }
    if (len) out[0] = 0;
    return 0;
}

static const char* reason(int code) {
    switch (code) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 409: return "Conflict";
        case 413: return "Payload Too Large";
        case 431: return "Request Header Fields Too Large";
        default: return "Internal Server Error";
    }
}

static void send_all(int fd, const void* data, size_t len) {
    const char* p = data;
    while (len) {
        ssize_t k = send(fd, p, len, 0);
        if (k <= 0) {
            if (k < 0 && errno == EINTR) continue;
            return;
        }
        p += k;
        len -= (size_t)k;
    }
}

static void respond(int fd, int code, const char* ctype, const void* body, size_t len) {
    char h[768];
    int hl = snprintf(h, sizeof(h),
                      "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                      "Connection: close\r\nX-Content-Type-Options: nosniff\r\nReferrer-Policy: no-referrer\r\n"
                      "Content-Security-Policy: default-src 'self'; script-src 'self' 'unsafe-inline' blob:; "
                      "style-src 'self' 'unsafe-inline'; media-src 'self' blob:; frame-ancestors 'none'\r\n\r\n",
                      code, reason(code), ctype, len);
    send_all(fd, h, (size_t)hl);
    send_all(fd, body, len);
}

static void respond_json(int fd, int code, sb_t* b) {
    respond(fd, code, "application/json; charset=utf-8", b->p ? b->p : "{}", b->p ? b->n : 2);
}

static void respond_error(int fd, int code, const char* msg) {
    sb_t b = {0};
    sb_printf(&b, "{\"ok\":false,\"error\":");
    sb_str(&b, msg);
    sb_printf(&b, "}");
    respond_json(fd, code, &b);
    free(b.p);
}

static int read_request(int fd, req_t* r) {
    char buf[16384];
    size_t n = 0;
    char* end = NULL;
    while (!end) {
        if (n >= sizeof(buf) - 1) return 431;
        ssize_t k = recv(fd, buf + n, sizeof(buf) - 1 - n, 0);
        if (k <= 0) return -1;
        n += (size_t)k;
        buf[n] = 0;
        end = strstr(buf, "\r\n\r\n");
    }
    size_t hdr_len = (size_t)(end - buf) + 4;
    char target[2400];
    if (sscanf(buf, "%7s %2399s", r->method, target) != 2) return 400;
    char* q = strchr(target, '?');
    if (q) {
        *q = 0;
        snprintf(r->query, sizeof(r->query), "%s", q + 1);
    }
    snprintf(r->path, sizeof(r->path), "%s", target);
    long clen = 0;
    char* line = strstr(buf, "\r\n") + 2;
    while (line < end) {
        char* eol = strstr(line, "\r\n");
        *eol = 0;
        char* colon = strchr(line, ':');
        if (colon) {
            *colon = 0;
            char* v = colon + 1;
            while (*v == ' ' || *v == '\t') v++;
            if (!strcasecmp(line, "Content-Length")) clen = atol(v);
            else if (!strcasecmp(line, "Host")) snprintf(r->host, sizeof(r->host), "%s", v);
            else if (!strcasecmp(line, "Origin")) snprintf(r->origin, sizeof(r->origin), "%s", v);
            else if (!strcasecmp(line, "X-Clearly")) r->xclearly = 1;
        }
        line = eol + 2;
    }
    if (clen < 0 || (unsigned long)clen > MAX_BODY) return 413;
    if (clen > 0) {
        r->body = malloc((size_t)clen);
        if (!r->body) return 413;
        size_t have = n - hdr_len;
        if (have > (size_t)clen) have = (size_t)clen;
        memcpy(r->body, buf + hdr_len, have);
        while (have < (size_t)clen) {
            ssize_t k = recv(fd, r->body + have, (size_t)clen - have, 0);
            if (k <= 0) return -1;
            have += (size_t)k;
        }
        r->body_len = (size_t)clen;
    }
    return 0;
}

// Blocks DNS rebinding and cross-site requests: only our own origin may talk to the API.
static int request_allowed(const req_t* r) {
    char a[64], b[64];
    snprintf(a, sizeof(a), "127.0.0.1:%d", g_port);
    snprintf(b, sizeof(b), "localhost:%d", g_port);
    if (strcmp(r->host, a) && strcmp(r->host, b)) return 0;
    if (r->origin[0]) {
        char oa[80], ob[80];
        snprintf(oa, sizeof(oa), "http://%s", a);
        snprintf(ob, sizeof(ob), "http://%s", b);
        if (strcmp(r->origin, oa) && strcmp(r->origin, ob)) return 0;
    }
    if (strcmp(r->method, "GET") && !r->xclearly) return 0;
    return 1;
}

static void clip_push(float* ring, int cap, long* w, const float* x, int n) {
    for (int i = 0; i < n; i++) ring[(*w + i) % cap] = x[i];
    *w += n;
}

static void test_tap(void* ctx, const float* in, int n_in, const float* out, int n_out) {
    (void)ctx;
    clip_push(C.in, C.cap, &C.in_w, in, n_in);
    clip_push(C.out, C.cap, &C.out_w, out, n_out);
}

static void session_teardown(void) {
    if (S.eng) engine_stop(S.eng);
    if (S.proc) processor_destroy(S.proc);
    if (S.has_col) collector_free(&S.col);
    if (S.has_spk) free_speakers(&S.spk);
    resampler_destroy(S.rs);
    memset(&S, 0, sizeof(S));
}

static void clips_reset(void) {
    free(C.in);
    free(C.out);
    memset(&C, 0, sizeof(C));
}

static void api_tuning(int fd) {
    sb_t b = {0};
    proc_params_t def;
    proc_params_default(&def);
    sb_printf(&b, "{\"extract\":%s,\"tunings\":[", def.extract ? "true" : "false");
    for (int i = 0; i < TUNING_COUNT; i++) {
        const tuning_def_t* t = &kTunings[i];
        sb_printf(&b, "%s{\"key\":", i ? "," : "");
        sb_str(&b, t->key);
        sb_printf(&b, ",\"label\":");
        sb_str(&b, t->label);
        sb_printf(&b, ",\"help\":");
        sb_str(&b, t->help);
        sb_printf(&b, ",\"unit\":");
        sb_str(&b, t->unit);
        sb_printf(&b, ",\"min\":%g,\"max\":%g,\"step\":%g,\"decimals\":%d,\"sign\":%s}", t->min, t->max, t->step,
                  t->decimals, t->sign ? "true" : "false");
    }
    sb_printf(&b, "],\"presets\":[");
    for (int i = 0; i < PRESET_COUNT; i++) {
        const preset_def_t* p = tuning_preset(i);
        sb_printf(&b, "%s{\"name\":", i ? "," : "");
        sb_str(&b, p->name);
        sb_printf(&b, ",\"help\":");
        sb_str(&b, p->help);
        sb_printf(&b, ",\"values\":[");
        for (int k = 0; k < TUNING_COUNT; k++) sb_printf(&b, "%s%g", k ? "," : "", p->values[k]);
        sb_printf(&b, "]}");
    }
    sb_printf(&b, "]}");
    respond_json(fd, 200, &b);
}

static void api_state(int fd) {
    config_t cfg;
    config_load(&cfg);
    sb_t b = {0};
    AudioObjectID mic = devices_by_uid(CLEARLY_MIC_UID);
    AudioObjectID feed = devices_by_uid(CLEARLY_FEED_UID);
    AudioObjectID def = devices_default_input();
    AudioObjectID sel = cfg.input_uid[0] ? devices_by_uid(cfg.input_uid) : kAudioObjectUnknown;
    sb_printf(&b, "{\"driver\":%s,\"config_dir\":", mic && feed ? "true" : "false");
    sb_str(&b, config_dir());
    sb_printf(&b, ",\"input\":{\"uid\":");
    sb_str(&b, cfg.input_uid);
    sb_printf(&b, ",\"name\":");
    sb_str(&b, cfg.input_name);
    sb_printf(&b, ",\"channel\":%d,\"connected\":%s},\"devices\":[", cfg.channel, sel ? "true" : "false");
    dev_info_t list[128];
    int n = devices_list(list, 128);
    int first = 1;
    for (int i = 0; i < n; i++) {
        if (list[i].in_ch == 0 || list[i].is_clearly) continue;
        sb_printf(&b, "%s{\"uid\":", first ? "" : ",");
        first = 0;
        sb_str(&b, list[i].uid);
        sb_printf(&b, ",\"name\":");
        sb_str(&b, list[i].name);
        sb_printf(&b, ",\"channels\":%d,\"rate\":%.0f,\"default\":%s}", list[i].in_ch, list[i].rate,
                  list[i].id == def ? "true" : "false");
    }
    sb_printf(&b, "],\"voices\":[");
    speakers_t spk;
    load_speakers(&spk, NULL, 0);
    for (int i = 0; i < spk.n; i++) {
        sb_printf(&b, "%s{\"name\":", i ? "," : "");
        sb_str(&b, spk.voices[i].name);
        sb_printf(&b, ",\"allowed\":%s,\"speech\":%.1f,\"recordings\":%d,\"device\":", spk.allowed[i] ? "true" : "false",
                  spk.voices[i].speech_seconds, voice_recordings(spk.voices[i].name));
        sb_str(&b, spk.voices[i].device);
        sb_printf(&b, "}");
    }
    free_speakers(&spk);
    sb_printf(&b, "],\"allow\":");
    sb_str(&b, cfg.allow);
    sb_printf(&b, ",\"passages\":[");
    for (int i = 0; i < ENROLL_PASSAGES; i++) {
        sb_printf(&b, "%s", i ? "," : "");
        sb_str(&b, kEnrollPassages[i]);
    }
    sb_printf(&b, "]");
    sb_printf(&b, ",\"min_speech\":%.0f}", MIN_SPEECH);
    respond_json(fd, 200, &b);
    free(b.p);
}

static void api_session(int fd) {
    sb_t b = {0};
    if (S.mode) S.last_seen = now_s();
    sb_printf(&b, "{\"active\":%s,\"clips\":%s", S.mode ? "true" : "false", C.ready ? "true" : "false");
    if (S.mode) {
        proc_stats_t* st = processor_stats(S.proc);
        double elapsed = S.browser ? S.fed_seconds : now_s() - S.started;
        sb_printf(&b, ",\"mode\":\"%s\",\"source\":\"%s\",\"name\":", S.mode == MODE_ENROLL ? "enroll" : "test",
                  S.browser ? "browser" : "device");
        sb_str(&b, S.name);
        sb_printf(&b, ",\"device\":");
        sb_str(&b, S.device);
        sb_printf(&b,
                  ",\"elapsed\":%.2f,\"target\":%.0f,\"level\":%.1f,\"out\":%.1f,\"snr\":%.1f,\"voicing\":%.2f,"
                  "\"voiced\":%s,\"match\":%.2f,\"gate\":%s,\"speech\":%.2f,\"speaker_check\":%s",
                  elapsed, S.seconds, finite_or(atomic_load(&st->in_db), -120), finite_or(atomic_load(&st->out_db), -120),
                  finite_or(atomic_load(&st->snr_db), 0), finite_or(atomic_load(&st->voicing), 0),
                  atomic_load(&st->voiced) ? "true" : "false", finite_or(atomic_load(&st->speaker), 0),
                  atomic_load(&st->gate_open) ? "true" : "false", S.has_col ? collector_speech_seconds(&S.col) : 0.0,
                  S.has_spk && speakers_any_allowed(&S.spk) ? "true" : "false");
        if (S.eng && atomic_load(&engine_stats(S.eng)->device_changed)) sb_printf(&b, ",\"device_changed\":true");
    }
    sb_printf(&b, "}");
    respond_json(fd, 200, &b);
    free(b.p);
}

static void api_input(int fd, const req_t* r) {
    char uid[256], ch[16];
    query_get(r->query, "uid", uid, sizeof(uid));
    config_t cfg;
    config_load(&cfg);
    if (uid[0]) {
        AudioObjectID id = devices_by_uid(uid);
        dev_info_t info;
        if (id == kAudioObjectUnknown || devices_info(id, &info) != 0 || info.in_ch == 0 || info.is_clearly) {
            respond_error(fd, 400, "that microphone is not connected");
            return;
        }
        snprintf(cfg.input_uid, sizeof(cfg.input_uid), "%s", info.uid);
        snprintf(cfg.input_name, sizeof(cfg.input_name), "%s", info.name);
    } else {
        cfg.input_uid[0] = 0;
        cfg.input_name[0] = 0;
    }
    if (query_get(r->query, "channel", ch, sizeof(ch))) cfg.channel = atoi(ch);
    if (config_save(&cfg) != 0) {
        respond_error(fd, 500, "cannot write config");
        return;
    }
    respond(fd, 200, "application/json", "{\"ok\":true}", 11);
}

static void api_allow(int fd, const req_t* r) {
    char names[512];
    query_get(r->query, "names", names, sizeof(names));
    if (names[0]) {
        speakers_t spk;
        load_speakers(&spk, names, 0);
        int any = speakers_any_allowed(&spk);
        free_speakers(&spk);
        if (!any) {
            respond_error(fd, 400, "allow at least one enrolled voice");
            return;
        }
    }
    config_t cfg;
    config_load(&cfg);
    snprintf(cfg.allow, sizeof(cfg.allow), "%s", names);
    config_save(&cfg);
    respond(fd, 200, "application/json", "{\"ok\":true}", 11);
}

static void api_forget(int fd, const req_t* r) {
    char name[64];
    query_get(r->query, "name", name, sizeof(name));
    if (!valid_name(name)) {
        respond_error(fd, 400, "bad voice name");
        return;
    }
    if (voice_forget(name) != 0) {
        respond_error(fd, 404, "no such voice");
        return;
    }
    respond(fd, 200, "application/json", "{\"ok\":true}", 11);
}

static void api_start(int fd, const req_t* r) {
    char mode[16], source[16], name[64], v[64], label[256];
    query_get(r->query, "mode", mode, sizeof(mode));
    query_get(r->query, "source", source, sizeof(source));
    session_teardown();
    S.browser = !strcmp(source, "browser");
    char err[256] = "";
    if (!strcmp(mode, "enroll")) {
        query_get(r->query, "name", name, sizeof(name));
        if (!valid_name(name)) {
            respond_error(fd, 400, "name must be 1-31 letters, digits, - or _");
            return;
        }
        S.mode = MODE_ENROLL;
        snprintf(S.name, sizeof(S.name), "%s", name);
        S.add = query_get(r->query, "add", v, sizeof(v)) && !strcmp(v, "1");
        S.seconds = query_get(r->query, "seconds", v, sizeof(v)) ? atof(v) : 60;
        if (S.seconds < 15) S.seconds = 15;
        if (S.seconds > 180) S.seconds = 180;
        S.proc = enroll_processor_create();
        if (collector_init(&S.col, S.seconds + 10) != 0) {
            session_teardown();
            respond_error(fd, 500, "out of memory");
            return;
        }
        S.has_col = 1;
        processor_set_frame_cb(S.proc, collect_frame, &S.col);
    } else if (!strcmp(mode, "test")) {
        S.mode = MODE_TEST;
        S.seconds = 600;
        load_speakers(&S.spk, NULL, 0);
        S.has_spk = 1;
        proc_params_t pp;
        proc_params_default(&pp);
        float tv[TUNING_COUNT];
        tuning_defaults(tv);
        for (int i = 0; i < TUNING_COUNT; i++)
            if (query_get(r->query, kTunings[i].key, v, sizeof(v))) tv[i] = (float)atof(v);
        tuning_apply(tv, &pp);
        S.strictness = pp.threshold_offset;
        if (query_get(r->query, "extract", v, sizeof(v))) pp.extract = !strcmp(v, "1");
        S.proc = processor_create(&pp, &S.spk);
        clips_reset();
        C.cap = CLIP_SECONDS * PROC_RATE;
        C.in = calloc((size_t)C.cap, sizeof(float));
        C.out = calloc((size_t)C.cap, sizeof(float));
        if (!C.in || !C.out) {
            clips_reset();
            session_teardown();
            respond_error(fd, 500, "out of memory");
            return;
        }
    } else {
        respond_error(fd, 400, "mode must be enroll or test");
        return;
    }

    if (S.browser) {
        S.rate = query_get(r->query, "rate", v, sizeof(v)) ? atof(v) : PROC_RATE;
        if (S.rate < 8000 || S.rate > 192000) {
            session_teardown();
            respond_error(fd, 400, "unsupported sample rate");
            return;
        }
        if (S.rate != PROC_RATE) S.rs = resampler_create(S.rate, PROC_RATE, 4096);
        query_get(r->query, "label", label, sizeof(label));
        snprintf(S.device, sizeof(S.device), "browser:%s", label[0] ? label : "default mic");
    } else {
        config_t cfg;
        config_load(&cfg);
        AudioObjectID in = resolve_input(NULL, &cfg, err, sizeof(err));
        if (in == kAudioObjectUnknown) {
            session_teardown();
            respond_error(fd, 409, err);
            return;
        }
        dev_info_t info;
        devices_info(in, &info);
        snprintf(S.device, sizeof(S.device), "%s", info.name);
        engine_cfg_t ec = {.in_dev = in,
                           .channel = cfg.channel >= 1 ? cfg.channel - 1 : -1,
                           .proc = S.proc,
                           .tap = S.mode == MODE_TEST ? test_tap : NULL};
        S.eng = engine_start(&ec, err, sizeof(err));
        if (!S.eng) {
            session_teardown();
            respond_error(fd, 409, err);
            return;
        }
    }
    S.started = S.last_seen = now_s();
    fprintf(stderr, "session: %s from %s\n", S.mode == MODE_ENROLL ? "enroll" : "test", S.device);
    sb_t b = {0};
    sb_printf(&b, "{\"ok\":true,\"device\":");
    sb_str(&b, S.device);
    sb_printf(&b, "}");
    respond_json(fd, 200, &b);
    free(b.p);
}

static void api_chunk(int fd, const req_t* r) {
    if (!S.mode || !S.browser) {
        respond_error(fd, 409, "no browser session running");
        return;
    }
    S.last_seen = now_s();
    const float* x = (const float*)(const void*)r->body;
    int n = (int)(r->body_len / sizeof(float));
    for (int off = 0; off < n; off += 4096) {
        int k = n - off < 4096 ? n - off : 4096;
        const float* in48 = x + off;
        int m = k;
        if (S.rs) {
            m = resampler_process(S.rs, x + off, k, g_rs_buf, (int)(sizeof(g_rs_buf) / sizeof(float)));
            in48 = g_rs_buf;
        }
        int got = processor_process(S.proc, in48, m, g_out_buf, (int)(sizeof(g_out_buf) / sizeof(float)));
        if (S.mode == MODE_TEST) test_tap(NULL, in48, m, g_out_buf, got);
    }
    S.fed_seconds += n / S.rate;
    respond(fd, 200, "application/json", "{\"ok\":true}", 11);
}

static void api_stop(int fd, int save) {
    if (!S.mode) {
        respond_error(fd, 409, "nothing is running");
        return;
    }
    if (S.eng) {
        engine_stop(S.eng);
        S.eng = NULL;
    }
    if (S.mode == MODE_TEST) {
        C.ready = save && C.in_w > 0;
        session_teardown();
        respond(fd, 200, "application/json", "{\"ok\":true}", 11);
        return;
    }
    if (!save) {
        session_teardown();
        respond(fd, 200, "application/json", "{\"ok\":true}", 11);
        return;
    }
    voice_report_t rep;
    char path[1400], err[256];
    fprintf(stderr, "training \"%s\" on %d frames...\n", S.name, S.col.frames);
    int recs = 0;
    int rc = enroll_train_save(&S.col, S.name, S.device, S.add, &rep, &recs, path, sizeof(path), err, sizeof(err));
    sb_t b = {0};
    if (rc != 0) {
        session_teardown();
        respond_error(fd, 400, err);
        return;
    }
    fprintf(stderr, "saved %s (speech %.1f s, EER %.1f%%)\n", path, rep.speech_seconds, rep.eer * 100);
    sb_printf(&b, "{\"ok\":true,\"name\":");
    sb_str(&b, S.name);
    sb_printf(&b, ",\"speech\":%.1f,\"user_margin\":%.2f,\"impostor_margin\":%.2f,\"eer\":%.4f,\"recordings\":%d}",
              rep.speech_seconds, rep.user_mean, rep.imp_mean, rep.eer, recs);
    session_teardown();
    respond_json(fd, 200, &b);
    free(b.p);
}

static void put16(unsigned char* p, unsigned v) {
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}
static void put32(unsigned char* p, unsigned v) {
    put16(p, v & 0xFFFF);
    put16(p + 2, v >> 16);
}

static void api_clip(int fd, const req_t* r) {
    char which[8];
    query_get(r->query, "which", which, sizeof(which));
    if (!C.ready) {
        respond_error(fd, 404, "no recording yet");
        return;
    }
    const float* ring = strcmp(which, "out") ? C.in : C.out;
    long w = strcmp(which, "out") ? C.in_w : C.out_w;
    int n = w < C.cap ? (int)w : C.cap;
    long start = w - n;
    size_t bytes = 44 + (size_t)n * 2;
    unsigned char* buf = malloc(bytes);
    if (!buf) {
        respond_error(fd, 500, "out of memory");
        return;
    }
    memcpy(buf, "RIFF", 4);
    put32(buf + 4, (unsigned)(bytes - 8));
    memcpy(buf + 8, "WAVEfmt ", 8);
    put32(buf + 16, 16);
    put16(buf + 20, 1);
    put16(buf + 22, 1);
    put32(buf + 24, PROC_RATE);
    put32(buf + 28, PROC_RATE * 2);
    put16(buf + 32, 2);
    put16(buf + 34, 16);
    memcpy(buf + 36, "data", 4);
    put32(buf + 40, (unsigned)n * 2);
    for (int i = 0; i < n; i++) {
        float v = ring[(start + i) % C.cap];
        if (v > 1) v = 1;
        if (v < -1) v = -1;
        put16(buf + 44 + i * 2, (unsigned)(short)lrintf(v * 32767.0f) & 0xFFFF);
    }
    respond(fd, 200, "audio/wav", buf, bytes);
    free(buf);
}

static void handle(int fd) {
    req_t r;
    memset(&r, 0, sizeof(r));
    int rc = read_request(fd, &r);
    if (rc < 0) goto done;
    if (rc > 0) {
        respond_error(fd, rc, reason(rc));
        goto done;
    }
    if (!request_allowed(&r)) {
        respond_error(fd, 403, "forbidden");
        goto done;
    }
    int get = !strcmp(r.method, "GET"), post = !strcmp(r.method, "POST");
    if (get && (!strcmp(r.path, "/") || !strcmp(r.path, "/index.html")))
        respond(fd, 200, "text/html; charset=utf-8", index_html, index_html_len);
    else if (get && !strcmp(r.path, "/api/state")) api_state(fd);
    else if (get && !strcmp(r.path, "/api/tuning")) api_tuning(fd);
    else if (get && !strcmp(r.path, "/api/session")) api_session(fd);
    else if (get && !strcmp(r.path, "/api/clip")) api_clip(fd, &r);
    else if (post && !strcmp(r.path, "/api/input")) api_input(fd, &r);
    else if (post && !strcmp(r.path, "/api/allow")) api_allow(fd, &r);
    else if (post && !strcmp(r.path, "/api/forget")) api_forget(fd, &r);
    else if (post && !strcmp(r.path, "/api/session/start")) api_start(fd, &r);
    else if (post && !strcmp(r.path, "/api/session/chunk")) api_chunk(fd, &r);
    else if (post && !strcmp(r.path, "/api/session/stop")) api_stop(fd, 1);
    else if (post && !strcmp(r.path, "/api/session/cancel")) api_stop(fd, 0);
    else if (get || post) respond_error(fd, 404, "not found");
    else respond_error(fd, 405, "method not allowed");
done:
    free(r.body);
}

static int listen_on(int port) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr*)&a, sizeof(a)) != 0 || listen(s, 32) != 0) {
        close(s);
        return -1;
    }
    return s;
}

int web_serve(int port, int port_fixed, int open_browser) {
    int ls = -1;
    for (int p = port; p < port + (port_fixed ? 1 : 20) && ls < 0; p++) {
        ls = listen_on(p);
        if (ls >= 0) g_port = p;
    }
    if (ls < 0) {
        fprintf(stderr, "error: cannot listen on 127.0.0.1:%d (%s)\n", port, strerror(errno));
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_stop);
    signal(SIGTERM, on_stop);
    char url[64];
    snprintf(url, sizeof(url), "http://localhost:%d", g_port);
    printf("Clearly UI on %s (localhost only). Ctrl-C to stop.\n", url);
    fflush(stdout);
    if (open_browser) {
        char cmd[128];
        snprintf(cmd, sizeof(cmd), "open '%s' >/dev/null 2>&1", url);
        if (system(cmd) != 0) fprintf(stderr, "open %s in your browser\n", url);
    }
    while (!g_web_stop) {
        struct pollfd pfd = {ls, POLLIN, 0};
        int pr = poll(&pfd, 1, 250);
        if (S.mode && now_s() - S.last_seen > IDLE_TIMEOUT) {
            fprintf(stderr, "session abandoned (page closed?); stopped\n");
            session_teardown();
        }
        if (pr <= 0) continue;
        int fd = accept(ls, NULL, NULL);
        if (fd < 0) continue;
        struct timeval tv = {5, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
        handle(fd);
        close(fd);
    }
    session_teardown();
    clips_reset();
    close(ls);
    printf("\nstopped\n");
    return 0;
}
