#ifndef CLEARLY_COMMON_H
#define CLEARLY_COMMON_H

#include <CoreAudio/CoreAudio.h>
#include <stdatomic.h>

#include "../dsp/processor.h"
#include "config.h"

typedef struct {
    float* spectra;
    unsigned char* voiced;
    float* level;
    float* f0;
    int frames;
    int cap;
    _Atomic int voiced_count;
} collector_t;

#define ENROLL_PASSAGES 5
extern const char* const kEnrollPassages[ENROLL_PASSAGES];
// Text to read for a voice's n-th recording (0-based); each recording gets a different passage.
const char* enroll_passage(int recording);
int voice_recordings(const char* name);
// Deletes a voice profile and its recordings; 0 if anything was removed.
int voice_forget(const char* name);

int valid_name(const char* s);
void voice_path(const char* name, char* out, size_t len);
// Loads every enrolled voice; `allow` decides which pass, the rest act as negatives.
int load_speakers(speakers_t* s, const char* allow_override, int verbose);
void free_speakers(speakers_t* s);
// Extractor embeddings for allowed voices, from their enrollment recordings. Returns how many.
int speakers_embed(speakers_t* s);
AudioObjectID resolve_input(const char* sel, const config_t* cfg, char* err, int errlen);

void collect_frame(void* ctx, const proc_frame_t* f);
int collector_init(collector_t* c, double seconds);
void collector_free(collector_t* c);
double collector_speech_seconds(collector_t* c);
// Processor with gate, speaker check and ceiling off: the front end used for enrollment and scoring.
processor_t* enroll_processor_create(void);
int process_buffer(processor_t* p, const float* x, int n, double rate, float** out, int* out_n);
// Stores the collected frames as a recording of `name` (replacing earlier ones unless add), then retrains the
// profile on every recording of that voice.
int enroll_train_save(collector_t* c, const char* name, const char* device, int add, voice_report_t* rep,
                      int* recordings, char* path, size_t path_len, char* err, int errlen);

#endif
