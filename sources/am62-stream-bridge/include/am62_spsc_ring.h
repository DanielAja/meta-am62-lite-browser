/*
 * am62_spsc_ring.h - Lock-free, 64-byte cache-line aligned SPSC ring buffer
 *
 * Tuned for ARMv8.0-A Cortex-A53 (TI AM62x / AM64x):
 *   - 64-byte cache line separation prevents false sharing between producer & consumer.
 *   - Shadow head/tail caching avoids cross-core SCU LDAR stalls on every push/pop.
 *   - Uses C11 memory_order_acquire (LDAR) / memory_order_release (STLR).
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_SPSC_RING_H
#define AM62_SPSC_RING_H

#include <stdalign.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#define AM62_CACHE_LINE 64

#define AM62_SPSC_DEFINE(NAME, ELEM_TYPE, CAPACITY_POW2)                         \
    typedef struct {                                                             \
        alignas(AM62_CACHE_LINE) _Atomic uint32_t tail;                          \
        uint32_t cached_head;                                                    \
        uint8_t _pad0[AM62_CACHE_LINE - sizeof(_Atomic uint32_t) -               \
                      sizeof(uint32_t)];                                         \
                                                                                 \
        alignas(AM62_CACHE_LINE) _Atomic uint32_t head;                          \
        uint32_t cached_tail;                                                    \
        uint8_t _pad1[AM62_CACHE_LINE - sizeof(_Atomic uint32_t) -               \
                      sizeof(uint32_t)];                                         \
                                                                                 \
        alignas(AM62_CACHE_LINE) ELEM_TYPE slots[CAPACITY_POW2];                 \
    } NAME;                                                                      \
                                                                                 \
    static inline void NAME##_init(NAME *r) {                                    \
        atomic_init(&r->head, 0);                                                \
        atomic_init(&r->tail, 0);                                                \
        r->cached_head = 0;                                                      \
        r->cached_tail = 0;                                                      \
    }                                                                            \
                                                                                 \
    static inline bool NAME##_push(NAME *r, ELEM_TYPE val) {                     \
        const uint32_t mask = (CAPACITY_POW2) - 1u;                              \
        uint32_t t = atomic_load_explicit(&r->tail, memory_order_relaxed);       \
        uint32_t next = (t + 1u) & mask;                                         \
        if (next == r->cached_head) {                                            \
            r->cached_head =                                                     \
                atomic_load_explicit(&r->head, memory_order_acquire);            \
            if (next == r->cached_head) {                                        \
                return false;                                                    \
            }                                                                    \
        }                                                                        \
        r->slots[t] = val;                                                       \
        atomic_store_explicit(&r->tail, next, memory_order_release);             \
        return true;                                                             \
    }                                                                            \
                                                                                 \
    static inline bool NAME##_pop(NAME *r, ELEM_TYPE *out) {                     \
        const uint32_t mask = (CAPACITY_POW2) - 1u;                              \
        uint32_t h = atomic_load_explicit(&r->head, memory_order_relaxed);       \
        if (h == r->cached_tail) {                                               \
            r->cached_tail =                                                     \
                atomic_load_explicit(&r->tail, memory_order_acquire);            \
            if (h == r->cached_tail) {                                           \
                return false;                                                    \
            }                                                                    \
        }                                                                        \
        *out = r->slots[h];                                                      \
        atomic_store_explicit(&r->head, (h + 1u) & mask, memory_order_release);  \
        return true;                                                             \
    }                                                                            \
                                                                                 \
    static inline __attribute__((unused)) uint32_t NAME##_approx_size(const NAME *r) {                   \
        const uint32_t mask = (CAPACITY_POW2) - 1u;                              \
        uint32_t t = atomic_load_explicit(&r->tail, memory_order_acquire);       \
        uint32_t h = atomic_load_explicit(&r->head, memory_order_acquire);       \
        return (t - h) & mask;                                                   \
    }

#endif /* AM62_SPSC_RING_H */
