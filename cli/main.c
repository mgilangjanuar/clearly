#include <ctype.h>
#include <dirent.h>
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
    puts("clearly: author-only virtual microphone\n"
         "\n"
         "usage:\n"
         "  clearly devices                         list audio inputs\n"
         "  clearly use <id|uid|name> [--channel N] choose the physical mic feeding Clearly (N: 1-based, 0 = mix)\n"
         "  clearly enroll --name <who> [--add] [--seconds 60] [--input X] [--wav file]\n"
         "  clearly voices                          list enrolled voices\n"
         "  clearly allow <name[,name]>|all         voices allowed through (others are rejected)\n"
         "  clearly forget <name>                   delete a voice\n"
         "  clearly run [options]                   stream into \"" CLEARLY_MIC_NAME "\"\n"
         "  clearly process <in.wav> <out.wav> [options]\n"
         "  clearly score <file.wav> [--voice a,b] how well a recording matches the allowed voices\n"
         "  clearly status\n"
         "  clearly web [--port 3456] [--no-open]  local page to enroll and test voices\n"
         "\n"
         "options (run, process):\n"
         "  --input X            physical mic for this run (run only)\n"
         "  --channel N          input channel, 1-based; 0 mixes all\n"
         "  --voice a,b          override allowed voices\n"
         "  --no-speaker         voice gate without speaker check\n"
         "  --no-gate            noise suppression only, never gate\n"
         "  --no-extract         turn off voice extraction of the allowed voices (on by default)\n"
         "  --suppress DB        max stationary-noise reduction (default 30)\n"
         "  --floor DB           attenuation of sound that is not an allowed voice (default 45)\n"
         "  --lookahead MS       start passing this early before detected speech (default 53)\n"
         "  --hangover MS        keep passing this long after speech (default 300)\n"
         "  --strictness X       raise (>0) or lower (<0) the speaker threshold (default 0)\n"
         "  --hold X             how far below your enrolled match your voice still passes (default 2)\n"
         "  --near DB            voices this far below your level count as background (default 12, 0 = off)\n"
         "  --voicing X          voicing threshold 0..1 (default 0.5)\n"
         "  --gain DB            output makeup gain (default 0)\n"
         "  --no-ceiling         don't clamp non-voice sounds louder than your voice\n"
         "  --no-level           don't bring your voice to a steady meeting level (on by default)\n"
         "  --quiet              no live meter");
}

typedef struct {
    proc_params_t pp;
    const char* input;
    int channel;
    int channel_set;
    const char* voice;
    int quiet;
} run_opts_t;

static int parse_dsp_opt(run_opts_t* o, int argc, char** argv, int* i) {
    const char* a = argv[*i];
#define NEXT() (*i + 1 < argc ? argv[++*i] : (fprintf(stderr, "%s needs a value\n", a), exit(2), ""))
    if (!strcmp(a, "--input")) o->input = NEXT();
    else if (!strcmp(a, "--channel")) { o->channel = atoi(NEXT()); o->channel_set = 1; }
    else if (!strcmp(a, "--voice")) o->voice = NEXT();
    else if (!strcmp(a, "--no-speaker")) o->pp.speaker_gate = 0;
    else if (!strcmp(a, "--no-gate")) o->pp.gate = 0;
    else if (!strcmp(a, "--extract")) o->pp.extract = 1;
    else if (!strcmp(a, "--no-extract")) o->pp.extract = 0;
    else if (!strcmp(a, "--no-ceiling")) o->pp.ceiling = 0;
    else if (!strcmp(a, "--no-level")) o->pp.level = 0;
    else if (!strcmp(a, "--suppress")) o->pp.suppress_db = (float)atof(NEXT());
    else if (!strcmp(a, "--floor")) o->pp.floor_db = (float)atof(NEXT());
    else if (!strcmp(a, "--lookahead")) o->pp.lookahead_hops = (int)lround(atof(NEXT()) / 1000.0 * PROC_RATE / PROC_HOP);
    else if (!strcmp(a, "--hangover")) o->pp.hangover_ms = (float)atof(NEXT());
    else if (!strcmp(a, "--strictness")) o->pp.threshold_offset = (float)atof(NEXT());
    else if (!strcmp(a, "--hold")) o->pp.hold = (float)atof(NEXT());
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


static int cmd_enroll(int argc, char** argv) {
    const char* name = NULL;
    const char* wav = NULL;
    const char* input = NULL;
    double seconds = 60;
    int add = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--name") && i + 1 < argc) name = argv[++i];
        else if (!strcmp(argv[i], "--add")) add = 1;
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) wav = argv[++i];
        else if (!strcmp(argv[i], "--input") && i + 1 < argc) input = argv[++i];
        else if (!strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = atof(argv[++i]);
        else {
            fprintf(stderr, "unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if (!name) name = "me";
    if (!valid_name(name)) {
        fprintf(stderr, "error: name must be 1-31 chars of letters, digits, - or _\n");
        return 2;
    }
    if (seconds < 15) seconds = 15;

    processor_t* proc = enroll_processor_create();
    collector_t col;
    char device_name[256] = "";
    char err[256];

    if (wav) {
        float* x;
        int n;
        double rate;
        if (wav_read_mono(wav, &x, &n, &rate, err, sizeof(err)) != 0) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        collector_init(&col, (double)n / rate + 2);
        processor_set_frame_cb(proc, collect_frame, &col);
        float* y;
        int yn;
        process_buffer(proc, x, n, rate, &y, &yn);
        free(x);
        free(y);
        snprintf(device_name, sizeof(device_name), "file:%s", wav);
    } else {
        config_t cfg;
        config_load(&cfg);
        AudioObjectID in = resolve_input(input, &cfg, err, sizeof(err));
        if (in == kAudioObjectUnknown) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        dev_info_t info;
        devices_info(in, &info);
        snprintf(device_name, sizeof(device_name), "%s", info.name);
        collector_init(&col, seconds + 2);
        processor_set_frame_cb(proc, collect_frame, &col);
        engine_cfg_t ec = {.in_dev = in, .channel = cfg.channel >= 1 ? cfg.channel - 1 : -1, .proc = proc};
        engine_t* eng = engine_start(&ec, err, sizeof(err));
        if (!eng) {
            fprintf(stderr, "error: %s\n", err);
            return 1;
        }
        printf("Enrolling \"%s\" from %s for %.0f s. Read this aloud at your normal meeting volume:\n\n%s\n", name,
               info.name, seconds, enroll_passage(add ? voice_recordings(name) : 0));
        signal(SIGINT, on_signal);
        int ticks = (int)(seconds * 10);
        proc_stats_t* st = processor_stats(proc);
        for (int t = 0; t < ticks && !g_stop; t++) {
            usleep(100000);
            float lvl = atomic_load(&st->in_db);
            int bars = (int)((lvl + 60) / 3);
            if (bars < 0) bars = 0;
            if (bars > 20) bars = 20;
            printf("\r\033[K  %4.0fs left  level [%-20.*s]  speech captured %.1fs", (ticks - t) / 10.0, bars,
                   "||||||||||||||||||||", collector_speech_seconds(&col));
            fflush(stdout);
        }
        printf("\n");
        engine_stop(eng);
        if (g_stop) {
            fprintf(stderr, "cancelled\n");
            return 130;
        }
    }

    voice_report_t rep;
    char path[1400];
    printf("training voice model on %d frames...\n", col.frames);
    int recs = 0;
    int rc = enroll_train_save(&col, name, device_name, add, &rep, &recs, path, sizeof(path), err, sizeof(err));
    collector_free(&col);
    processor_destroy(proc);
    if (rc != 0) {
        fprintf(stderr, "error: %s\n", err);
        return 1;
    }
    printf("saved %s (%d recording%s)\n  speech %.1f s, your margin %+.2f, impostor margin %+.2f, EER %.1f%%\n", path, recs,
           recs == 1 ? "" : "s", rep.speech_seconds, rep.user_mean, rep.imp_mean, rep.eer * 100);
    if (rep.eer > 0.15f) printf("  note: weak separation; re-enroll in a quieter room or speak longer\n");
    return 0;
}

static int cmd_voices(void) {
    speakers_t s;
    load_speakers(&s, NULL, 1);
    if (s.n == 0) {
        puts("no voices enrolled; run `clearly enroll --name me`");
        return 0;
    }
    printf("  %-20s %-8s %-8s %s\n", "voice", "role", "speech", "enrolled on");
    for (int i = 0; i < s.n; i++)
        printf("  %-20s %-8s %5.1fs   %s\n", s.voices[i].name, s.allowed[i] ? "allowed" : "rejected",
               s.voices[i].speech_seconds, s.voices[i].device);
    free_speakers(&s);
    return 0;
}

static int cmd_allow(int argc, char** argv) {
    if (argc < 1) {
        fprintf(stderr, "usage: clearly allow <name[,name]>|all\n");
        return 2;
    }
    speakers_t s;
    load_speakers(&s, argv[0], 0);
    int any = speakers_any_allowed(&s);
    free_speakers(&s);
    if (!any) {
        fprintf(stderr, "error: none of \"%s\" are enrolled\n", argv[0]);
        return 1;
    }
    config_t cfg;
    config_load(&cfg);
    snprintf(cfg.allow, sizeof(cfg.allow), "%s", argv[0]);
    config_save(&cfg);
    return cmd_voices();
}

static int cmd_forget(int argc, char** argv) {
    if (argc < 1 || !valid_name(argv[0])) {
        fprintf(stderr, "usage: clearly forget <name>\n");
        return 2;
    }
    if (voice_forget(argv[0]) != 0) {
        fprintf(stderr, "error: no voice named %s\n", argv[0]);
        return 1;
    }
    printf("deleted %s\n", argv[0]);
    return 0;
}

static void print_speaker_summary(const speakers_t* s, const proc_params_t* pp) {
    if (!pp->gate) {
        puts("mode: noise suppression only (no gate)");
        return;
    }
    if (!pp->speaker_gate || !speakers_any_allowed(s)) {
        puts(s->n == 0 && pp->speaker_gate ? "mode: voice gate (no voices enrolled; run `clearly enroll`)"
                                           : "mode: voice gate (any speaker)");
        return;
    }
    printf("mode: author gate  allowed:");
    for (int i = 0; i < s->n; i++)
        if (s->allowed[i]) printf(" %s", s->voices[i].name);
    printf("  rejected:");
    int none = 1;
    for (int i = 0; i < s->n; i++)
        if (!s->allowed[i]) {
            printf(" %s", s->voices[i].name);
            none = 0;
        }
    printf("%s\n", none ? " (synthetic impostors only)" : "");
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
    speakers_t spk;
    load_speakers(&spk, o.voice, 1);
    print_speaker_summary(&spk, &o.pp);
    int channel = o.channel_set ? o.channel : cfg.channel;
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);

    while (!g_stop) {
        AudioObjectID in = resolve_input(o.input, &cfg, err, sizeof(err));
        if (in == kAudioObjectUnknown) {
            fprintf(stderr, "error: %s\n", err);
            free_speakers(&spk);
            return 1;
        }
        dev_info_t info;
        devices_info(in, &info);
        processor_t* proc = processor_create(&o.pp, &spk);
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
            printf("\r\033[K in %6.1f dB  out %6.1f dB  snr %5.1f  voice %.2f  match %+6.2f  %s  buf %4.1f ms  drift %+5.0f ppm  xrun %ld",
                   atomic_load(&st->in_db), atomic_load(&st->out_db), atomic_load(&st->snr_db), atomic_load(&st->voicing),
                   atomic_load(&st->speaker), atomic_load(&st->gate_open) ? "[OPEN]" : "[ -- ]", atomic_load(&es->fill_ms),
                   atomic_load(&es->drift_ppm), atomic_load(&es->underruns) + atomic_load(&es->overruns));
            fflush(stdout);
        }
        int changed = atomic_load(&es->device_changed);
        engine_stop(eng);
        processor_destroy(proc);
        if (!o.quiet) printf("\n");
        if (changed && !g_stop) {
            fprintf(stderr, "input device changed; restarting\n");
            sleep(1);
        }
    }
    free_speakers(&spk);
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
    speakers_t spk;
    load_speakers(&spk, o.voice, 1);
    print_speaker_summary(&spk, &o.pp);
    processor_t* proc = processor_create(&o.pp, &spk);
    float* y;
    int yn;
    process_buffer(proc, x, n, rate, &y, &yn);
    int rc = wav_write_mono16(argv[1], y, yn, PROC_RATE);
    if (rc != 0) fprintf(stderr, "error: cannot write %s\n", argv[1]);
    else printf("wrote %s (%.1f s at 48 kHz)\n", argv[1], yn / (double)PROC_RATE);
    free(x);
    free(y);
    processor_destroy(proc);
    free_speakers(&spk);
    return rc ? 1 : 0;
}

static int cmd_score(int argc, char** argv) {
    if (argc < 1) {
        fprintf(stderr, "usage: clearly score <file.wav> [--voice a,b]\n");
        return 2;
    }
    const char* allow = NULL;
    for (int i = 1; i + 1 < argc; i++)
        if (!strcmp(argv[i], "--voice")) allow = argv[i + 1];
    char err[256];
    float* x;
    int n;
    double rate;
    if (wav_read_mono(argv[0], &x, &n, &rate, err, sizeof(err)) != 0) {
        fprintf(stderr, "error: %s\n", err);
        return 1;
    }
    speakers_t spk;
    load_speakers(&spk, allow, 1);
    if (!speakers_any_allowed(&spk)) {
        fprintf(stderr, "error: no allowed voices enrolled\n");
        return 1;
    }
    proc_params_t pp;
    proc_params_default(&pp);
    pp.gate = 0;
    pp.speaker_gate = 0;
    processor_t* proc = processor_create(&pp, NULL);
    collector_t col;
    collector_init(&col, (double)n / rate + 2);
    processor_set_frame_cb(proc, collect_frame, &col);
    float* y;
    int yn;
    process_buffer(proc, x, n, rate, &y, &yn);
    mfcc_t* m = mfcc_create(PROC_N, PROC_RATE);
    float* feats = malloc(sizeof(float) * (size_t)(col.frames ? col.frames : 1) * FEAT_DIM);
    int nf = voice_features(col.spectra, col.voiced, col.f0, col.frames, PROC_BINS, m, feats);
    double sum = 0;
    int pos = 0, open = 0;
    float center = pp.threshold_offset - pp.hold, conf = center;
    for (int i = 0; i < nf; i++) {
        float sc = speakers_score(&spk, feats + (size_t)i * FEAT_DIM);
        if (sc < -50) sc = -50;
        if (sc > 50) sc = 50;
        sum += sc;
        pos += sc > 0;
        conf += ((sc < -10 ? -10 : sc > 10 ? 10 : sc) - conf) / (i < 47 ? i + 2 : 48);
        open += conf > center;
    }
    printf("%s: %.1f s voiced, mean score %+.2f, frames matching %.0f%%, passing %.0f%%\n", argv[0],
           nf * (double)PROC_HOP / PROC_RATE, nf ? sum / nf : 0.0, nf ? 100.0 * pos / nf : 0.0, nf ? 100.0 * open / nf : 0.0);
    mfcc_destroy(m);
    free(feats);
    free(x);
    free(y);
    collector_free(&col);
    processor_destroy(proc);
    free_speakers(&spk);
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
    printf("config:  %s\n", config_dir());
    return cmd_voices();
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
    if (!strcmp(cmd, "enroll")) return cmd_enroll(sub_argc, sub_argv);
    if (!strcmp(cmd, "voices")) return cmd_voices();
    if (!strcmp(cmd, "allow")) return cmd_allow(sub_argc, sub_argv);
    if (!strcmp(cmd, "forget")) return cmd_forget(sub_argc, sub_argv);
    if (!strcmp(cmd, "run")) return cmd_run(sub_argc, sub_argv);
    if (!strcmp(cmd, "process")) return cmd_process(sub_argc, sub_argv);
    if (!strcmp(cmd, "status")) return cmd_status();
    if (!strcmp(cmd, "score")) return cmd_score(sub_argc, sub_argv);
    if (!strcmp(cmd, "web")) return cmd_web(sub_argc, sub_argv);
    fprintf(stderr, "unknown command %s\n\n", cmd);
    usage();
    return 2;
}
