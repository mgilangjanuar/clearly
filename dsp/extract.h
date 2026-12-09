#ifndef CLEARLY_EXTRACT_H
#define CLEARLY_EXTRACT_H

// Near-voice mask: a gain per bin that keeps the speech nearest the mic. See docs/EXTRACT.md.

#define EXTRACT_BINS 171

typedef struct extractor extractor_t;

// Returns NULL if the embedded weights are missing or do not match the layer shapes.
// 0 until trained weights are measured and shipped: the apps then do not offer the mask.
#define EXTRACT_TRAINED 0

extractor_t* extract_create(void);
void extract_destroy(extractor_t* x);
void extract_reset(extractor_t* x);
// Real-time safe. power: noisy power of one hop (at least EXTRACT_BINS bins). mask: EXTRACT_BINS gains.
void extract_step(extractor_t* x, const float* power, float* mask);

#endif
