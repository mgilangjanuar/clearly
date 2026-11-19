#import <Foundation/Foundation.h>

#import "core.h"

typedef struct {
    NSString* key;
    NSString* label;
    NSString* help;
    NSString* flag;
    NSString* format;
    float min, max;
} tuning_t;

extern NSString* const kPrefRunning;
extern NSString* const kPrefExtract;

void prefs_register(void);
int prefs_tuning_count(void);
const tuning_t* prefs_tuning(int i);
float prefs_tuning_default(int i);
proc_params_t prefs_params(void);
// The same settings as `clearly run`/`process` flags, for the bundled CLI.
NSArray<NSString*>* prefs_cli_args(void);
