#ifndef CLEARLY_VOICEPRINT_H
#define CLEARLY_VOICEPRINT_H

#include "extract.h"
#include "features.h"
#include "gmm.h"

#define VOICE_NAME_MAX 64
#define VOICE_MAX 16

typedef struct {
    char name[VOICE_NAME_MAX];
    char device[128];
    gmm_t user;
    gmm_t imp;
    float thr;
    float level_db;
    float speech_seconds;
} voice_t;

typedef struct {
    float speech_seconds;
    float user_mean, imp_mean, eer;
} voice_report_t;

typedef struct {
    voice_t voices[VOICE_MAX];
    int allowed[VOICE_MAX];
    int n;
    float emb[VOICE_MAX][EXTRACT_EMB];
    int has_emb[VOICE_MAX];
} speakers_t;

// spectra: T frames of `bins` denoised power values; voiced: frames to learn from; held: 1 = calibration frame.
int voice_train(voice_t* v, const char* name, const float* spectra, const unsigned char* voiced,
                const float* f0, const float* level_db, const unsigned char* held, int frames, int bins,
                double frames_per_sec, mfcc_t* m, voice_report_t* report, char* err, int errlen);
// Features (statics + deltas) of voiced frames; out holds frames * FEAT_DIM floats. Returns count.
int voice_features(const float* spectra, const unsigned char* voiced, const float* f0, int frames, int bins, mfcc_t* m,
                   float* out);
int voice_save(const voice_t* v, const char* path);
int voice_load(voice_t* v, const char* path);
void voice_free(voice_t* v);

int speakers_any_allowed(const speakers_t* s);
// Normalised score: > 0 means an allowed voice beats the impostor and every other enrolled voice.
float speakers_score(const speakers_t* s, const float* feat);
float speakers_level_db(const speakers_t* s);

#endif
