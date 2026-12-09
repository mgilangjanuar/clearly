#ifndef CLEARLY_COMMON_H
#define CLEARLY_COMMON_H

#include <CoreAudio/CoreAudio.h>

#include "../dsp/processor.h"
#include "config.h"

// Text to read aloud in a live test, about 60 s.
extern const char* const kTestPassage;

AudioObjectID resolve_input(const char* sel, const config_t* cfg, char* err, int errlen);
int process_buffer(processor_t* p, const float* x, int n, double rate, float** out, int* out_n);

// Seeds p->start_level_db with the level saved for this mic (device UID).
void level_load(proc_params_t* p, const char* uid);
// Saves the level a processor tracked on this mic; does nothing while it is unknown.
void level_save(const char* uid, float primary_db);

// Voice profiles left by versions that enrolled voices. Clearly no longer reads them.
int voices_data_exists(void);
int voices_data_delete(void);

#endif
