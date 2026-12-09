#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "../dsp/processor.h"
#include "../dsp/resampler.h"
#include "../shared/clearly_ids.h"
#include "common.h"
#include "config.h"
#include "devices.h"
#include "engine.h"
#include "wav.h"
#include "web.h"

static volatile sig_atomic_t g_stop = 0;
static void on_signal(int s) { (void)s; g_stop = 1; }

static void usage(void) {
    puts("clearly: virtual microphone that keeps the voice nearest the mic\n"
         "\n"
         "usage:\n"
         "  clearly devices                         list audio inputs\n"
         "  clearly use <id|uid|name> [--channel N] choose the physical mic feeding Clearly (N: 1-based, 0 = mix)\n"
         "  clearly run [options]                   stream into \"" CLEARLY_MIC_NAME "\"\n"
         "  clearly process <in.wav> <out.wav> [options]\n"
         "  clearly eval <near.wav> <far.wav> [--gap DB] [options]\n"
         "                                          score a near and a far talker; see `clearly eval --help`\n"
         "  clearly status\n"
         "  clearly web [--port 3456] [--no-open]  local page to test Clearly live\n"
         "  clearly forget-voices [--yes]           delete voice profiles left by earlier versions\n"
         "\n"
         "options (run, process, eval):\n"
         "  --input X            physical mic for this run (run only)\n"
         "  --channel N          input channel, 1-based; 0 mixes all (run only)\n"
         "  --near DB            voices this much quieter than the nearest voice count as background\n"
         "                       (default 12, 0 = off)\n"
         "  --no-gate            noise suppression only, never gate\n"
         "  --extract            turn on the near-voice mask (off by default)\n"
         "  --no-extract         turn off the near-voice mask\n"
         "  --suppress DB        max stationary-noise reduction (default 30)\n"
         "  --floor DB           attenuation of sound that is not the nearest voice (default 45)\n"
         "  --lookahead MS       start passing this early before detected speech (default 53)\n"
         "  --hangover MS        keep passing this long after speech (default 300)\n"
         "  --voicing X          voicing threshold 0..1 (default 0.5)\n"
         "  --gain DB            output makeup gain (default 0)\n"
         "  --no-ceiling         don't clamp non-voice sounds louder than the nearest voice\n"
         "  --no-level           don't bring the nearest voice to a steady meeting level (on by default)\n"
         "  --quiet              no live meter (run only)");
}

typedef struct {
    proc_params_t pp;
    const char* input;
    int channel;
    int channel_set;
    int quiet;
} run_opts_t;

static int parse_dsp_opt(run_opts_t* o, int argc, char** argv, int* i) {
    const char* a = argv[*i];
#define NEXT() (*i + 1 < argc ? argv[++*i] : (fprintf(stderr, "%s needs a value\n", a), exit(2), ""))
    if (!strcmp(a, "--input")) o->input = NEXT();
    else if (!strcmp(a, "--channel")) { o->channel = atoi(NEXT()); o->channel_set = 1; }
    else if (!strcmp(a, "--no-gate")) o->pp.gate = 0;
    else if (!strcmp(a, "--extract")) o->pp.extract = 1;
    else if (!strcmp(a, "--no-extract")) o->pp.extract = 0;
    else if (!strcmp(a, "--no-ceiling")) o->pp.ceiling = 0;
    else if (!strcmp(a, "--no-level")) o->pp.level = 0;
    else if (!strcmp(a, "--suppress")) o->pp.suppress_db = (float)atof(NEXT());
    else if (!strcmp(a, "--floor")) o->pp.floor_db = (float)atof(NEXT());
    else if (!strcmp(a, "--lookahead")) o->pp.lookahead_hops = (int)lround(atof(NEXT()) / 1000.0 * PROC_RATE / PROC_HOP);
    else if (!strcmp(a, "--hangover")) o->pp.hangover_ms = (float)atof(NEXT());
    else if (!strcmp(a, "--near")) o->pp.near_db = (float)atof(NEXT());
    else if (!strcmp(a, "--voicing")) o->pp.voicing_min = (float)atof(NEXT());
    else if (!strcmp(a, "--gain")) o->pp.gain_db = (float)atof(NEXT());
    else if (!strcmp(a, "--quiet")) o->quiet = 1;
    else return 0;
#undef NEXT
    return 1;
}


static int cmd_devices(void) {
    dev_info_t list[128];
    int n = devices_list(list, 128);
    AudioObjectID def = devices_default_input();
    config_t cfg;
    config_load(&cfg);
    printf("    %-5s %-36s %-4s %-8s %s\n", "id", "input", "ch", "rate", "uid");
    for (int i = 0; i < n; i++) {
        if (list[i].in_ch == 0) continue;
        char mark = ' ';
        if (list[i].is_clearly) mark = '~';
        else if (cfg.input_uid[0] && !strcmp(cfg.input_uid, list[i].uid)) mark = '>';
        printf(" %c%c %-5u %-36.36s %-4d %-8.0f %s\n", mark, list[i].id == def ? '*' : ' ', list[i].id, list[i].name,
               list[i].in_ch, list[i].rate, list[i].uid);
    }
    puts("\n  > feeds Clearly   * system default   ~ Clearly virtual mic");
    return 0;
}


static int cmd_use(int argc, char** argv) {
    if (argc < 1) {
        fprintf(stderr, "usage: clearly use <id|uid|name> [--channel N]\n");
        return 2;
    }
    config_t cfg;
    config_load(&cfg);
    char err[256];
    AudioObjectID id = devices_resolve_input(argv[0], err, sizeof(err));
    if (id == kAudioObjectUnknown) {
        fprintf(stderr, "error: %s\n", err);
        return 1;
    }
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--channel")) cfg.channel = atoi(argv[i + 1]);
    dev_info_t info;
    devices_info(id, &info);
    snprintf(cfg.input_uid, sizeof(cfg.input_uid), "%s", info.uid);
    snprintf(cfg.input_name, sizeof(cfg.input_name), "%s", info.name);
    if (config_save(&cfg) != 0) {
        fprintf(stderr, "error: cannot write config in %s\n", config_dir());
        return 1;
    }
    if (cfg.channel >= 1) printf("Clearly now listens to: %s, channel %d of %d (%.0f Hz)\n", info.name, cfg.channel, info.in_ch, info.rate);
    else printf("Clearly now listens to: %s, all %d channels mixed (%.0f Hz)\n", info.name, info.in_ch, info.rate);
    return 0;
}


static void print_mode(const proc_params_t* pp, const processor_t* proc) {
    const char* mask = processor_extracting(proc) ? "on" : pp->extract ? "off (weights missing)" : "off";
    if (!pp->gate) {
        printf("mode: noise suppression only (no gate)   mask %s\n", mask);
        return;
    }
    char near[48];
    if (pp->near_db > 0) snprintf(near, sizeof(near), "%.0f dB below it is background", pp->near_db);
    else snprintf(near, sizeof(near), "off, every voice passes");
    char level[64];
    if (isfinite(pp->start_level_db)) snprintf(level, sizeof(level), "saved level %.1f dBFS", pp->start_level_db);
    else snprintf(level, sizeof(level), "level learned from the first speech");
    printf("mode: nearest voice   --near %s   mask %s   %s\n", near, mask, level);
}

static int cmd_run(int argc, char** argv) {
    run_opts_t o;
    memset(&o, 0, sizeof(o));
    proc_params_default(&o.pp);
    for (int i = 0; i < argc; i++)
        if (!parse_dsp_opt(&o, argc, argv, &i)) {
            fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    config_t cfg;
    config_load(&cfg);
    char err[256];
    AudioObjectID feed = devices_by_uid(CLEARLY_FEED_UID);
    if (feed == kAudioObjectUnknown) {
        fprintf(stderr, "error: Clearly driver not loaded. Install it with `sudo make install`.\n");
        return 1;
    }
    int channel = o.channel_set ? o.channel : cfg.channel;
    int shown = 0;
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    while (!g_stop) {
        AudioObjectID in = resolve_input(o.input, &cfg, err, sizeof(err));
        if (in == kAudioObjectUnknown) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        dev_info_t info;
        devices_info(in, &info);
        proc_params_t pp = o.pp;
        level_load(&pp, info.uid);
        processor_t* proc = processor_create(&pp);
        if (!shown++) print_mode(&pp, proc);
        engine_cfg_t ec = {.in_dev = in, .channel = channel >= 1 ? channel - 1 : -1, .out_dev = feed, .proc = proc};
        engine_t* eng = engine_start(&ec, err, sizeof(err));
        if (!eng) {
            fprintf(stderr, "error: %s; retrying in 2 s\n", err);
            processor_destroy(proc);
            sleep(2);
            continue;
        }
        printf("%s (%.0f Hz) -> %s   latency ~%.0f ms   Ctrl-C to stop\n", info.name, info.rate, CLEARLY_MIC_NAME,
               (processor_latency(proc) + PROC_HOP + 1024) * 1000.0 / PROC_RATE);
        proc_stats_t* st = processor_stats(proc);
        engine_stats_t* es = engine_stats(eng);
        while (!g_stop && !atomic_load(&es->device_changed)) {
            usleep(100000);
            if (o.quiet) continue;
            float prim = atomic_load(&st->primary_db);
            char pl[16];
            if (isfinite(prim)) snprintf(pl, sizeof(pl), "%6.1f", prim);
            else snprintf(pl, sizeof(pl), "%6s", "--");
            printf("\r\033[K in %6.1f dB  out %6.1f dB  snr %5.1f  voice %.2f  near %.2f  primary %s dBFS  %s  buf %4.1f ms  drift %+5.0f ppm  xrun %ld",
                   atomic_load(&st->in_db), atomic_load(&st->out_db), atomic_load(&st->snr_db), atomic_load(&st->voicing),
                   atomic_load(&st->near), pl, atomic_load(&st->gate_open) ? "[OPEN]" : "[ -- ]", atomic_load(&es->fill_ms),
                   atomic_load(&es->drift_ppm), atomic_load(&es->underruns) + atomic_load(&es->overruns));
            fflush(stdout);
        }
        int changed = atomic_load(&es->device_changed);
        engine_stop(eng);
        level_save(info.uid, processor_primary_db(proc));
        processor_destroy(proc);
        if (!o.quiet) printf("\n");
        if (changed && !g_stop) {
            fprintf(stderr, "input device changed; restarting\n");
            sleep(1);
        }
    }
    return 0;
}

static int cmd_process(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: clearly process <in.wav> <out.wav> [options]\n");
        return 2;
    }
    run_opts_t o;
    memset(&o, 0, sizeof(o));
    proc_params_default(&o.pp);
    for (int i = 2; i < argc; i++)
        if (!parse_dsp_opt(&o, argc, argv, &i)) {
            fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    char err[256];
    float* x;
    int n;
    double rate;
    if (wav_read_mono(argv[0], &x, &n, &rate, err, sizeof(err)) != 0) {
        fprintf(stderr, "error: %s\n", err);
        return 1;
    }
    processor_t* proc = processor_create(&o.pp);
    print_mode(&o.pp, proc);
    float* y;
    int yn;
    process_buffer(proc, x, n, rate, &y, &yn);
    int rc = wav_write_mono16(argv[1], y, yn, PROC_RATE);
    if (rc != 0) fprintf(stderr, "error: cannot write %s\n", argv[1]);
    else printf("wrote %s (%.1f s at 48 kHz)\n", argv[1], yn / (double)PROC_RATE);
    free(x);
    free(y);
    processor_destroy(proc);
    return rc ? 1 : 0;
}

#define EVAL_FRAME (PROC_RATE / 100)
#define EVAL_ACTIVE_DB 30.0
#define EVAL_CUT_DB -6.0
#define EVAL_DROPOUT_FRAMES 3

static void eval_usage(void) {
    puts("usage: clearly eval <near.wav> <far.wav> [--gap DB] [options]\n"
         "\n"
         "Scores how well Clearly keeps a near talker and lowers a far talker.\n"
         "near.wav: one take of the near talker alone. far.wav: one take of a far talker alone.\n"
         "The far take is scaled so its active level is --gap dB (default 16) below the near take's.\n"
         "Scene, with 1 s pauses: near alone, far alone, near again, near and far at the same time\n"
         "(the far take loops under the near take). The leveler is off, so output and input levels compare.\n"
         "All tuning options of `clearly process` apply. The saved level of a mic is not used.\n"
         "\n"
         "How each number is computed (10 ms frames, output aligned to input by the processor latency):\n"
         "  active frame      a frame of a take within 30 dB of that take's loudest frame\n"
         "  active level      mean power of the active frames of a take, in dBFS\n"
         "  near speech kept  output energy / input energy over the active near frames of both near-alone parts\n"
         "  near cut > 6 dB   share of those frames where output energy / input energy is below -6 dB\n"
         "  dropouts          runs of 3 or more back-to-back active near frames that are each cut by more\n"
         "                    than 6 dB (30 ms or more), counted over both near-alone parts\n"
         "  far alone         output energy / input energy over the active frames of the far-alone part\n"
         "  far in overlap    estimate: a second run gets the same scene without the far talker. In each frame\n"
         "                    of the overlap part, the second run's output is scaled to fit the output\n"
         "                    (least squares) and taken away. Energy of what is left / energy of the far\n"
         "                    input. A change to the near voice that is not a plain gain counts as far voice,\n"
         "                    and far voice that lines up with the near voice is lost, so read it to a few dB.");
}

static double eval_energy(const float* x, int n) {
    double s = 0;
    for (int i = 0; i < n; i++) s += (double)x[i] * x[i];
    return s;
}

static double eval_db(double num, double den) { return 10.0 * log10(num / (den + 1e-20) + 1e-12); }

static float* eval_load48(const char* path, int* n_out) {
    float* x;
    int n;
    double rate;
    char err[256];
    if (wav_read_mono(path, &x, &n, &rate, err, sizeof(err)) != 0) {
        fprintf(stderr, "error: %s\n", err);
        return NULL;
    }
    if (rate == PROC_RATE) {
        *n_out = n;
        return x;
    }
    resampler_t* rs = resampler_create(rate, PROC_RATE, 4096);
    int cap = (int)((double)n * PROC_RATE / rate) + 2 * resampler_max_out(rs, 4096) + 64;
    float* y = calloc((size_t)cap, sizeof(float));
    float zeros[4096] = {0};
    int total = 0;
    for (int off = 0; off < n + 4096; off += 4096) {
        int k = off < n ? (n - off < 4096 ? n - off : 4096) : 4096;
        const float* src = off < n ? x + off : zeros;
        total += resampler_process(rs, src, k, y + total, cap - total);
    }
    resampler_destroy(rs);
    free(x);
    *n_out = total;
    return y;
}

// Marks the frames of a take within EVAL_ACTIVE_DB of its loudest frame; returns their mean power in dBFS.
static double eval_active(const float* x, int n, unsigned char* act) {
    int nf = n / EVAL_FRAME;
    double peak = 0;
    for (int f = 0; f < nf; f++) {
        double e = eval_energy(x + f * EVAL_FRAME, EVAL_FRAME);
        if (e > peak) peak = e;
    }
    double thr = peak * pow(10.0, -EVAL_ACTIVE_DB / 10.0), sum = 0;
    int cnt = 0;
    for (int f = 0; f < nf; f++) {
        double e = eval_energy(x + f * EVAL_FRAME, EVAL_FRAME);
        int a = peak > 0 && e >= thr;
        if (act) act[f] = (unsigned char)a;
        if (a) sum += e, cnt++;
    }
    return cnt ? 10.0 * log10(sum / ((double)cnt * EVAL_FRAME) + 1e-20) : -INFINITY;
}

typedef struct {
    double in_e, out_e;
    int frames, cut, dropouts;
} eval_acc_t;

static void eval_part(eval_acc_t* a, const float* x, const float* y, const unsigned char* act, int nf) {
    int run = 0;
    for (int f = 0; f <= nf; f++) {
        int is_cut = 0;
        if (f < nf && act[f]) {
            double ie = eval_energy(x + f * EVAL_FRAME, EVAL_FRAME), oe = eval_energy(y + f * EVAL_FRAME, EVAL_FRAME);
            a->in_e += ie;
            a->out_e += oe;
            a->frames++;
            is_cut = eval_db(oe, ie) < EVAL_CUT_DB;
            a->cut += is_cut;
        }
        if (is_cut) run++;
        else {
            a->dropouts += run >= EVAL_DROPOUT_FRAMES;
            run = 0;
        }
    }
}

// Returns the output of a fresh processor, aligned to x by the processor latency.
static float* eval_run(const proc_params_t* pp, const float* x, int n, processor_t** keep) {
    processor_t* p = processor_create(pp);
    int lat = processor_latency(p);
    int len = n + lat + 2 * PROC_N;
    float* in = calloc((size_t)len, sizeof(float));
    float* out = calloc((size_t)len + PROC_N, sizeof(float));
    memcpy(in, x, sizeof(float) * (size_t)n);
    int got = 0;
    for (int off = 0; off < len; off += PROC_HOP) {
        int k = len - off < PROC_HOP ? len - off : PROC_HOP;
        got += processor_process(p, in + off, k, out + got, len + PROC_N - got);
    }
    memmove(out, out + lat, sizeof(float) * (size_t)n);
    free(in);
    if (keep) *keep = p;
    else processor_destroy(p);
    return out;
}

static int cmd_eval(int argc, char** argv) {
    for (int i = 0; i < argc; i++)
        if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
            eval_usage();
            return 0;
        }
    if (argc < 2) {
        eval_usage();
        return 2;
    }
    run_opts_t o;
    memset(&o, 0, sizeof(o));
    proc_params_default(&o.pp);
    double gap = 16.0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--gap") && i + 1 < argc) gap = atof(argv[++i]);
        else if (!parse_dsp_opt(&o, argc, argv, &i)) {
            fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    }
    o.pp.level = 0;
    int nn, nf;
    float* near = eval_load48(argv[0], &nn);
    if (!near) return 1;
    float* far = eval_load48(argv[1], &nf);
    if (!far) {
        free(near);
        return 1;
    }
    nn -= nn % EVAL_FRAME;
    nf -= nf % EVAL_FRAME;
    unsigned char* nact = calloc((size_t)(nn / EVAL_FRAME + 1), 1);
    unsigned char* fact = calloc((size_t)(nf / EVAL_FRAME + 1), 1);
    double near_db = eval_active(near, nn, nact), far_db = eval_active(far, nf, fact);
    if (!isfinite(near_db) || !isfinite(far_db)) {
        fprintf(stderr, "error: %s is silent\n", isfinite(near_db) ? argv[1] : argv[0]);
        free(near), free(far), free(nact), free(fact);
        return 1;
    }
    float g = (float)pow(10.0, (near_db - gap - far_db) / 20.0);
    for (int i = 0; i < nf; i++) far[i] *= g;

    int pause = PROC_RATE;
    int a0 = pause, b0 = a0 + nn + pause, c0 = b0 + nf + pause, d0 = c0 + nn + pause, total = d0 + nn + pause;
    float* scene = calloc((size_t)total, sizeof(float));
    float* nearpart = calloc((size_t)total, sizeof(float));
    for (int i = 0; i < nn; i++) {
        scene[a0 + i] = scene[c0 + i] = nearpart[a0 + i] = nearpart[c0 + i] = nearpart[d0 + i] = near[i];
        scene[d0 + i] = near[i] + far[i % nf];
    }
    for (int i = 0; i < nf; i++) scene[b0 + i] = far[i];

    processor_t* p;
    float* y = eval_run(&o.pp, scene, total, &p);
    float* yn = eval_run(&o.pp, nearpart, total, NULL);

    eval_acc_t na = {0}, fa = {0};
    eval_part(&na, scene + a0, y + a0, nact, nn / EVAL_FRAME);
    eval_part(&na, scene + c0, y + c0, nact, nn / EVAL_FRAME);
    eval_part(&fa, scene + b0, y + b0, fact, nf / EVAL_FRAME);

    double res = 0, far_in = 0;
    for (int f = 0; f < nn / EVAL_FRAME; f++) {
        const float *a = y + d0 + f * EVAL_FRAME, *b = yn + d0 + f * EVAL_FRAME;
        double ab = 0, bb = 0;
        for (int i = 0; i < EVAL_FRAME; i++) ab += (double)a[i] * b[i], bb += (double)b[i] * b[i];
        double k = bb > 0 ? ab / bb : 0.0;
        for (int i = 0; i < EVAL_FRAME; i++) {
            double r = a[i] - k * b[i];
            res += r * r;
        }
    }
    for (int i = 0; i < nn; i++) far_in += (double)far[i % nf] * far[i % nf];

    printf("near: %s, %.1f s, active level %.1f dBFS\n", argv[0], nn / (double)PROC_RATE, near_db);
    printf("far:  %s, %.1f s, active level %.1f dBFS (scaled %+.1f dB to a %.1f dB gap)\n", argv[1],
           nf / (double)PROC_RATE, far_db + 20.0 * log10(g), 20.0 * log10(g), gap);
    print_mode(&o.pp, p);
    printf("\n  %-40s %10s\n", "metric", "value");
    printf("  %-40s %7.1f dB\n", "near speech kept", eval_db(na.out_e, na.in_e));
    printf("  %-40s %7.1f %%   (%d of %d frames)\n", "near speech frames cut by more than 6 dB",
           na.frames ? 100.0 * na.cut / na.frames : 0.0, na.cut, na.frames);
    printf("  %-40s %7d\n", "dropouts of 30 ms or more in near speech", na.dropouts);
    printf("  %-40s %7.1f dB\n", "far alone", eval_db(fa.out_e, fa.in_e));
    printf("  %-40s %7.1f dB\n", "far in overlap (estimate)", eval_db(res, far_in));

    processor_destroy(p);
    free(near), free(far), free(nact), free(fact), free(scene), free(nearpart), free(y), free(yn);
    return 0;
}

static int cmd_status(void) {
    AudioObjectID mic = devices_by_uid(CLEARLY_MIC_UID);
    AudioObjectID feed = devices_by_uid(CLEARLY_FEED_UID);
    printf("driver:  %s\n", mic && feed ? "loaded (" CLEARLY_MIC_NAME " + hidden " CLEARLY_FEED_NAME ")"
                                        : "not loaded; run `sudo make install`");
    config_t cfg;
    config_load(&cfg);
    if (cfg.input_uid[0]) {
        AudioObjectID in = devices_by_uid(cfg.input_uid);
        printf("input:   %s%s\n", cfg.input_name, in ? "" : " (not connected)");
    } else {
        dev_info_t info;
        devices_info(devices_default_input(), &info);
        printf("input:   system default (%s); pin one with `clearly use`\n", info.name);
    }
    const char* uid = cfg.input_uid;
    dev_info_t def;
    if (!uid[0] && devices_info(devices_default_input(), &def) == 0) uid = def.uid;
    float level = config_level(&cfg, uid);
    if (isfinite(level)) printf("level:   %.1f dBFS, nearest voice last heard on this mic\n", level);
    printf("config:  %s\n", config_dir());
    if (voices_data_exists())
        printf("note:    voice profiles of an earlier version are still in %s; Clearly no longer uses them.\n"
               "         Delete them with `clearly forget-voices`.\n", config_voices_dir());
    return 0;
}

static int cmd_forget_voices(int argc, char** argv) {
    int yes = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--yes") || !strcmp(argv[i], "-y")) yes = 1;
        else {
            fprintf(stderr, "usage: clearly forget-voices [--yes]\n");
            return 2;
        }
    }
    if (!voices_data_exists()) {
        printf("no saved voice data in %s\n", config_dir());
        return 0;
    }
    if (!yes) {
        printf("Delete %s and every voice profile in it? This cannot be undone. [y/N] ", config_voices_dir());
        fflush(stdout);
        char line[16];
        if (!fgets(line, sizeof(line), stdin) || (strcasecmp(line, "y\n") && strcasecmp(line, "yes\n"))) {
            puts("nothing deleted");
            return 1;
        }
    }
    if (voices_data_delete() != 0) {
        fprintf(stderr, "error: could not delete everything in %s\n", config_voices_dir());
        return 1;
    }
    printf("deleted %s\n", config_voices_dir());
    return 0;
}

static int cmd_web(int argc, char** argv) {
    int port = 3456, fixed = 0, open_browser = 1;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--port") && i + 1 < argc) {
            port = atoi(argv[++i]);
            fixed = 1;
        } else if (!strcmp(argv[i], "--no-open")) open_browser = 0;
        else {
            fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (port < 1 || port > 65535) {
        fprintf(stderr, "error: bad port\n");
        return 2;
    }
    return web_serve(port, fixed, open_browser);
}

int main(int argc, char** argv) {
    if (argc < 2 || !strcmp(argv[1], "help") || !strcmp(argv[1], "--help") || !strcmp(argv[1], "-h")) {
        usage();
        return argc < 2 ? 2 : 0;
    }
    const char* cmd = argv[1];
    int sub_argc = argc - 2;
    char** sub_argv = argv + 2;
    if (!strcmp(cmd, "devices")) return cmd_devices();
    if (!strcmp(cmd, "use")) return cmd_use(sub_argc, sub_argv);
    if (!strcmp(cmd, "run")) return cmd_run(sub_argc, sub_argv);
    if (!strcmp(cmd, "process")) return cmd_process(sub_argc, sub_argv);
    if (!strcmp(cmd, "status")) return cmd_status();
    if (!strcmp(cmd, "eval")) return cmd_eval(sub_argc, sub_argv);
    if (!strcmp(cmd, "forget-voices")) return cmd_forget_voices(sub_argc, sub_argv);
    if (!strcmp(cmd, "web")) return cmd_web(sub_argc, sub_argv);
    fprintf(stderr, "unknown command %s\n\n", cmd);
    usage();
    return 2;
}
