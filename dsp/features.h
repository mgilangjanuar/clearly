#ifndef CLEARLY_FEATURES_H
#define CLEARLY_FEATURES_H

#define FEAT_CEPS 24
#define FEAT_DIM (2 * FEAT_CEPS + 1)
#define FEAT_F0 (2 * FEAT_CEPS)

typedef struct mfcc mfcc_t;
typedef struct voicing voicing_t;

mfcc_t* mfcc_create(int n_fft, double rate);
void mfcc_destroy(mfcc_t* m);
// warp > 1 shifts formants up (shorter vocal tract); 1 = identity.
void mfcc_compute(mfcc_t* m, const float* power, float warp, float* ceps);
// Causal delta: d[t] = (c[t] - c[t-2]) / 2, packed after the statics.
void feat_stack(const float* c_t, const float* c_t2, float f0, float* out);

voicing_t* voicing_create(double rate);
void voicing_destroy(voicing_t* v);
// Pushes denoised samples; returns pitch strength (0..1) of the latest window.
float voicing_push(voicing_t* v, const float* x, int n);
// Pitch (Hz) of the strongest lag in the last push.
float voicing_f0(const voicing_t* v);

#endif
