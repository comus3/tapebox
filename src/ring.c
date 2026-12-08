#include "ring.h"

#include <stdlib.h>
#include <string.h>

bool tb_ring_init(tb_ring *r, uint32_t size_pow2)
{
    memset(r, 0, sizeof *r);
    if (size_pow2 == 0 || (size_pow2 & (size_pow2 - 1)) != 0) return false;
    r->buf = calloc(size_pow2, sizeof(float));
    if (!r->buf) return false;
    r->size = size_pow2;
    atomic_init(&r->w, 0);
    atomic_init(&r->r, 0);
    return true;
}

void tb_ring_free(tb_ring *r)
{
    free(r->buf);
    r->buf = NULL;
    r->size = 0;
}

void tb_ring_reset(tb_ring *r)
{
    atomic_store(&r->w, 0);
    atomic_store(&r->r, 0);
}

uint32_t tb_ring_avail(const tb_ring *r)
{
    return atomic_load_explicit(&r->w, memory_order_acquire) - atomic_load_explicit(&r->r, memory_order_acquire);
}

uint32_t tb_ring_space(const tb_ring *r)
{
    return r->size - tb_ring_avail(r);
}

bool tb_ring_push(tb_ring *r, const float *src, uint32_t n)
{
    if (!r->buf) return false;
    uint32_t w = atomic_load_explicit(&r->w, memory_order_relaxed);
    uint32_t rd = atomic_load_explicit(&r->r, memory_order_acquire);
    if (n > r->size - (w - rd)) return false;
    uint32_t at = w & (r->size - 1);
    uint32_t first = r->size - at < n ? r->size - at : n;
    if (src) {
        memcpy(r->buf + at, src, (size_t)first * sizeof(float));
        memcpy(r->buf, src + first, (size_t)(n - first) * sizeof(float));
    } else {
        memset(r->buf + at, 0, (size_t)first * sizeof(float));
        memset(r->buf, 0, (size_t)(n - first) * sizeof(float));
    }
    atomic_store_explicit(&r->w, w + n, memory_order_release);
    return true;
}

uint32_t tb_ring_pop(tb_ring *r, float *dst, uint32_t max)
{
    if (!r->buf) return 0;
    uint32_t rd = atomic_load_explicit(&r->r, memory_order_relaxed);
    uint32_t w = atomic_load_explicit(&r->w, memory_order_acquire);
    uint32_t n = w - rd;
    if (n > max) n = max;
    uint32_t at = rd & (r->size - 1);
    uint32_t first = r->size - at < n ? r->size - at : n;
    memcpy(dst, r->buf + at, (size_t)first * sizeof(float));
    memcpy(dst + first, r->buf, (size_t)(n - first) * sizeof(float));
    atomic_store_explicit(&r->r, rd + n, memory_order_release);
    return n;
}
