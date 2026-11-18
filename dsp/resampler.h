#ifndef CLEARLY_RESAMPLER_H
#define CLEARLY_RESAMPLER_H

typedef struct resampler resampler_t;

// Streaming polyphase windowed-sinc resampler. max_in bounds one process() call.
resampler_t* resampler_create(double in_rate, double out_rate, int max_in);
void resampler_destroy(resampler_t* r);
// adj > 1 consumes input faster (fewer outputs); used for clock-drift control.
void resampler_set_adjust(resampler_t* r, double adj);
int resampler_process(resampler_t* r, const float* in, int n_in, float* out, int max_out);
int resampler_max_out(const resampler_t* r, int n_in);

#endif
