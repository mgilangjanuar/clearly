#import "prefs.h"

#include <math.h>

#include "../dsp/extract.h"

NSString* const kPrefRunning = @"running";
NSString* const kPrefExtract = @"nearMask";
NSString* const kPrefAdvanced = @"showAdvanced";

static tuning_t kTuning[TUNING_COUNT];
static preset_t kPresets[PRESET_COUNT];

static NSString* str(const char* s) { return [NSString stringWithUTF8String:s]; }

static void load(void) {
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        for (int i = 0; i < TUNING_COUNT; i++) {
            const tuning_def_t* d = &kTunings[i];
            NSString* fmt = [NSString stringWithFormat:@"%%%@.%df%@%@", d->sign ? @"+" : @"", d->decimals,
                                                       d->unit[0] ? @" " : @"", str(d->unit)];
            kTuning[i] = (tuning_t){str(d->key), str(d->label), str(d->help), str(d->flag), fmt, d->min, d->max, d->step};
        }
    });
    for (int i = 0; i < PRESET_COUNT; i++) {
        const preset_def_t* p = tuning_preset(i);
        kPresets[i].name = str(p->name);
        kPresets[i].help = str(p->help);
        memcpy(kPresets[i].values, p->values, sizeof(kPresets[i].values));
    }
}

int prefs_tuning_count(void) { return TUNING_COUNT; }

const tuning_t* prefs_tuning(int i) {
    load();
    return &kTuning[i];
}

float prefs_tuning_default(int i) {
    float v[TUNING_COUNT];
    tuning_defaults(v);
    return v[i];
}

int prefs_preset_count(void) { return PRESET_COUNT; }

const preset_t* prefs_preset(int i) {
    load();
    return &kPresets[i];
}

void prefs_apply_preset(int i) {
    const preset_t* p = prefs_preset(i);
    for (int k = 0; k < TUNING_COUNT; k++)
        if (i == 0) [NSUserDefaults.standardUserDefaults removeObjectForKey:kTuning[k].key];
        else [NSUserDefaults.standardUserDefaults setFloat:p->values[k] forKey:kTuning[k].key];
}

int prefs_current_preset(void) {
    for (int i = 0; i < PRESET_COUNT; i++) {
        const preset_t* p = prefs_preset(i);
        int same = 1;
        for (int k = 0; k < TUNING_COUNT && same; k++)
            same = fabsf([NSUserDefaults.standardUserDefaults floatForKey:kTuning[k].key] - p->values[k]) < 1e-3f;
        if (same) return i;
    }
    return -1;
}

void prefs_register(void) {
    load();
    proc_params_t def;
    proc_params_default(&def);
    NSMutableDictionary* d = [@{kPrefRunning : @YES, kPrefExtract : @(def.extract != 0), kPrefAdvanced : @NO} mutableCopy];
    for (int i = 0; i < TUNING_COUNT; i++) d[kTuning[i].key] = @(prefs_tuning_default(i));
    [NSUserDefaults.standardUserDefaults registerDefaults:d];
}

static float pref(int i) { return [NSUserDefaults.standardUserDefaults floatForKey:prefs_tuning(i)->key]; }

proc_params_t prefs_params(void) {
    proc_params_t p;
    proc_params_default(&p);
    float v[TUNING_COUNT];
    for (int i = 0; i < TUNING_COUNT; i++) v[i] = pref(i);
    tuning_apply(v, &p);
    p.extract = EXTRACT_TRAINED && [NSUserDefaults.standardUserDefaults boolForKey:kPrefExtract];
    return p;
}

NSArray<NSString*>* prefs_cli_args(void) {
    NSMutableArray* a = [NSMutableArray array];
    for (int i = 0; i < TUNING_COUNT; i++)
        [a addObjectsFromArray:@[ prefs_tuning(i)->flag, [NSString stringWithFormat:@"%g", pref(i)] ]];
    [a addObject:EXTRACT_TRAINED && [NSUserDefaults.standardUserDefaults boolForKey:kPrefExtract] ? @"--extract" : @"--no-extract"];
    return a;
}
