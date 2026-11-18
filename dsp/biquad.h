#ifndef CLEARLY_BIQUAD_H
#define CLEARLY_BIQUAD_H

#include <math.h>

typedef struct {
    float b0, b1, b2, a1, a2;
    float z1, z2;
} biquad_t;

static inline void biquad_butter(biquad_t* q, double rate, double hz, int highpass) {
    double w = 2.0 * M_PI * hz / rate;
    double c = cos(w), alpha = sin(w) / (2.0 * M_SQRT1_2);
    double a0 = 1.0 + alpha;
    double b0 = highpass ? (1.0 + c) / 2.0 : (1.0 - c) / 2.0;
    double b1 = highpass ? -(1.0 + c) : 1.0 - c;
    q->b0 = (float)(b0 / a0);
    q->b1 = (float)(b1 / a0);
    q->b2 = (float)(b0 / a0);
    q->a1 = (float)(-2.0 * c / a0);
    q->a2 = (float)((1.0 - alpha) / a0);
    q->z1 = q->z2 = 0.0f;
}

static inline float biquad_run(biquad_t* q, float x) {
    float y = q->b0 * x + q->z1;
    q->z1 = q->b1 * x - q->a1 * y + q->z2;
    q->z2 = q->b2 * x - q->a2 * y;
    return y;
}

#endif
