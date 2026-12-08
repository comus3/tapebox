/* ring: a lock-free queue of samples, one writer thread (the real-time one), one reader thread. */
#ifndef TB_RING_H
#define TB_RING_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    float *buf;
    uint32_t size; /* a power of two */
    _Atomic uint32_t w, r; /* free-running positions */
} tb_ring;

bool tb_ring_init(tb_ring *r, uint32_t size_pow2);
void tb_ring_free(tb_ring *r);
void tb_ring_reset(tb_ring *r); /* only while neither side runs */
uint32_t tb_ring_avail(const tb_ring *r);
uint32_t tb_ring_space(const tb_ring *r);
/* all of it or nothing (false: full). src NULL pushes silence. */
bool tb_ring_push(tb_ring *r, const float *src, uint32_t n);
uint32_t tb_ring_pop(tb_ring *r, float *dst, uint32_t max);

#endif
