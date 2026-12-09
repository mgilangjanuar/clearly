#import <Foundation/Foundation.h>

#import "core.h"
#include "../cli/tuning.h"

typedef struct {
    NSString* key;
    NSString* label;
    NSString* help;
    NSString* flag;
    NSString* format;
    float min, max, step;
} tuning_t;

typedef struct {
    NSString* name;
    NSString* help;
    float values[TUNING_COUNT];
} preset_t;

extern NSString* const kPrefRunning;
extern NSString* const kPrefAdvanced;
extern NSString* const kPrefExtract;

void prefs_register(void);
int prefs_tuning_count(void);
const tuning_t* prefs_tuning(int i);
float prefs_tuning_default(int i);
proc_params_t prefs_params(void);
int prefs_preset_count(void);
const preset_t* prefs_preset(int i);
void prefs_apply_preset(int i);
// The preset that matches every current tuning value, or -1 for custom.
int prefs_current_preset(void);
// The same settings as `clearly run`/`process` flags, for the bundled CLI.
NSArray<NSString*>* prefs_cli_args(void);
