#ifndef CLEARLY_RING_H
#define CLEARLY_RING_H

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

// Single-producer single-consumer float ring; capacity must be a power of two.
typedef struct {
    float* buf;
    size_t cap;
    _Atomic size_t head;
    _Atomic size_t tail;
} ring_t;

static inline int ring_init(ring_t* r, size_t cap) {
    if (cap == 0 || (cap & (cap - 1))) return -1;
    r->buf = calloc(cap, sizeof(float));
    r->cap = cap;
    atomic_store(&r->head, 0);
    atomic_store(&r->tail, 0);
    return r->buf ? 0 : -1;
}

static inline void ring_free(ring_t* r) {
    free(r->buf);
    r->buf = NULL;
}

static inline size_t ring_count(ring_t* r) {
    return atomic_load_explicit(&r->head, memory_order_acquire) - atomic_load_explicit(&r->tail, memory_order_acquire);
}

static inline size_t ring_write(ring_t* r, const float* src, size_t n) {
    size_t head = atomic_load_explicit(&r->head, memory_order_relaxed);
    size_t tail = atomic_load_explicit(&r->tail, memory_order_acquire);
    size_t space = r->cap - (head - tail);
    if (n > space) n = space;
    for (size_t i = 0; i < n; i++) r->buf[(head + i) & (r->cap - 1)] = src[i];
    atomic_store_explicit(&r->head, head + n, memory_order_release);
    return n;
}

static inline size_t ring_read(ring_t* r, float* dst, size_t n) {
    size_t tail = atomic_load_explicit(&r->tail, memory_order_relaxed);
    size_t head = atomic_load_explicit(&r->head, memory_order_acquire);
    size_t avail = head - tail;
    if (n > avail) n = avail;
    if (dst)
        for (size_t i = 0; i < n; i++) dst[i] = r->buf[(tail + i) & (r->cap - 1)];
    atomic_store_explicit(&r->tail, tail + n, memory_order_release);
    return n;
}

#endif
