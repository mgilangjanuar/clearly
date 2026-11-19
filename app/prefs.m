#import "prefs.h"

#include <math.h>

NSString* const kPrefRunning = @"running";
NSString* const kPrefExtract = @"extract";

static const tuning_t kTuning[] = {
    {@"strictness", @"Strictness", @"Raise to reject lookalike voices harder; lower if your own voice gets cut.", @"--strictness", @"%+.1f", -3, 3},
    {@"hold", @"Match tolerance", @"How far below your enrolled match your voice still passes. Raise if your voice gets cut in a noisy room.", @"--hold", @"%.1f", 0, 5},
    {@"near", @"Background distance", @"Voices this many dB below your level count as background. 0 turns it off.", @"--near", @"%.0f dB", 0, 30},
    {@"suppress", @"Noise suppression", @"How deep steady noise (fans, hum, room tone) is cut.", @"--suppress", @"%.0f dB", 0, 45},
    {@"floor", @"Muted level", @"Attenuation of sound that is not an allowed voice.", @"--floor", @"%.0f dB", 10, 80},
    {@"lookahead", @"Lookahead", @"How early your voice starts passing before detected speech.", @"--lookahead", @"%.0f ms", 0, 85},
    {@"hangover", @"Hangover", @"How long your voice keeps passing after speech.", @"--hangover", @"%.0f ms", 0, 1000},
    {@"voicing", @"Speech detection", @"Voicing threshold. Lower catches soft speech, higher ignores hums.", @"--voicing", @"%.2f", 0.2f, 0.9f},
    {@"gain", @"Output gain", @"Makeup gain on the processed voice.", @"--gain", @"%+.0f dB", -12, 12},
};

int prefs_tuning_count(void) { return (int)(sizeof(kTuning) / sizeof(kTuning[0])); }
const tuning_t* prefs_tuning(int i) { return &kTuning[i]; }

float prefs_tuning_default(int i) {
    proc_params_t p;
    proc_params_default(&p);
    float v[] = {p.threshold_offset, p.hold, p.near_db, p.suppress_db, p.floor_db,
                 roundf(p.lookahead_hops * (float)PROC_HOP / PROC_RATE * 1000.0f), p.hangover_ms, p.voicing_min, p.gain_db};
    return v[i];
}

void prefs_register(void) {
    proc_params_t def;
    proc_params_default(&def);
    NSMutableDictionary* d = [@{kPrefRunning : @YES, kPrefExtract : @(def.extract != 0)} mutableCopy];
    for (int i = 0; i < prefs_tuning_count(); i++) d[kTuning[i].key] = @(prefs_tuning_default(i));
    [NSUserDefaults.standardUserDefaults registerDefaults:d];
}

static float pref(int i) { return [NSUserDefaults.standardUserDefaults floatForKey:kTuning[i].key]; }

proc_params_t prefs_params(void) {
    proc_params_t p;
    proc_params_default(&p);
    p.threshold_offset = pref(0);
    p.hold = pref(1);
    p.near_db = pref(2);
    p.suppress_db = pref(3);
    p.floor_db = pref(4);
    p.lookahead_hops = (int)lroundf(pref(5) / 1000.0f * PROC_RATE / PROC_HOP);
    p.hangover_ms = pref(6);
    p.voicing_min = pref(7);
    p.gain_db = pref(8);
    p.extract = [NSUserDefaults.standardUserDefaults boolForKey:kPrefExtract];
    return p;
}

NSArray<NSString*>* prefs_cli_args(void) {
    NSMutableArray* a = [NSMutableArray array];
    for (int i = 0; i < prefs_tuning_count(); i++) [a addObjectsFromArray:@[ kTuning[i].flag, [NSString stringWithFormat:@"%g", pref(i)] ]];
    [a addObject:[NSUserDefaults.standardUserDefaults boolForKey:kPrefExtract] ? @"--extract" : @"--no-extract"];
    return a;
}
