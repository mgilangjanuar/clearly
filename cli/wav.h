#ifndef CLEARLY_WAV_H
#define CLEARLY_WAV_H

// Reads PCM16/24/32 or float32 WAV, downmixed to mono. Caller frees *out.
int wav_read_mono(const char* path, float** out, int* frames, double* rate, char* err, int errlen);
int wav_write_mono16(const char* path, const float* x, int frames, int rate);

#endif
