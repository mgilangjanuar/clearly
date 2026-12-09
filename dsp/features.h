#ifndef CLEARLY_FEATURES_H
#define CLEARLY_FEATURES_H

typedef struct voicing voicing_t;

voicing_t* voicing_create(double rate);
void voicing_destroy(voicing_t* v);
// Pushes denoised samples; returns pitch strength (0..1) of the latest window.
float voicing_push(voicing_t* v, const float* x, int n);
// Pitch (Hz) of the strongest lag in the last push.
float voicing_f0(const voicing_t* v);

#endif
