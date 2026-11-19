#ifndef CLEARLY_EXTRACT_H
#define CLEARLY_EXTRACT_H

// Target-voice extraction: a per-bin mask that keeps only the enrolled voices. See docs/EXTRACT.md.

#define EXTRACT_BINS 171
#define EXTRACT_EMB 128
#define EXTRACT_MAX_SPK 4

typedef struct extractor extractor_t;

// Returns NULL if the embedded weights are missing or do not match the layer shapes.
extractor_t* extract_create(void);
void extract_destroy(extractor_t* x);
// Speaker embedding from enrollment frames of denoised power (stride floats apart). Returns 0 on success.
int extract_embed(const extractor_t* x, const float* power, int frames, int stride, float* emb);
// Up to EXTRACT_MAX_SPK embeddings; the mask keeps the loudest match of any of them. Resets the state.
void extract_set_speakers(extractor_t* x, const float* embs, int n);
int extract_speakers(const extractor_t* x);
// Real-time safe. power: noisy power of one hop (at least EXTRACT_BINS bins). mask: EXTRACT_BINS gains.
void extract_step(extractor_t* x, const float* power, float* mask);

#endif
