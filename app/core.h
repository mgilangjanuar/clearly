// C engine headers for Objective-C files; import after Foundation, whose mach headers also define processor_t.
#import <Foundation/Foundation.h>

#define processor_t clearly_processor_t
#include "../cli/common.h"
#include "../cli/config.h"
#include "../cli/devices.h"
#include "../cli/engine.h"
#include "../shared/clearly_ids.h"
