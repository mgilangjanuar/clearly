#ifndef CLEARLY_FFT_H
#define CLEARLY_FFT_H

typedef struct fft fft_t;

fft_t* fft_create(int n);
void fft_destroy(fft_t* f);
int fft_size(const fft_t* f);
void fft_forward(const fft_t* f, float* re, float* im);
void fft_inverse(const fft_t* f, float* re, float* im);

#endif
