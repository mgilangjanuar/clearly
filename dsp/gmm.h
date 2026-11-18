#ifndef CLEARLY_GMM_H
#define CLEARLY_GMM_H

#include <stdio.h>

// Diagonal-covariance Gaussian mixture.
typedef struct {
    int k, d;
    float* w;
    float* mu;
    float* var;
    float* lconst;
} gmm_t;

int gmm_train(gmm_t* g, const float* x, int n, int d, int k, int iters, unsigned seed);
float gmm_loglik(const gmm_t* g, const float* x);
float gmm_avg_loglik(const gmm_t* g, const float* x, int n);
void gmm_free(gmm_t* g);
int gmm_write(const gmm_t* g, FILE* f);
int gmm_read(gmm_t* g, FILE* f);

#endif
