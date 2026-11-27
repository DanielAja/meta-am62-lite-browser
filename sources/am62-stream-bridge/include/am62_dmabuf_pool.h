/*
 * am62_dmabuf_pool.h - Pre-allocated Direct CMA DMA-BUF NV12 Pool
 *
 * Allocates N (default 4) 64-byte-stride-aligned linear NV12 buffers
 * (DRM_FORMAT_NV12, DRM_FORMAT_MOD_LINEAR) from Linux /dev/dma_heap/linux,cma
 * via DMA_HEAP_IOCTL_ALLOC + DMA_BUF_IOCTL_SYNC, with automatic
 * aligned_alloc(64, ...) host fallback on macOS / non-CMA Linux hosts.
 *
 * Key optimizations for TI AM62x (Cortex-A53 + tidss + 512 MB LPDDR4):
 *   - Lock-free free-slot index ring (AM62_SPSC_DEFINE): zero malloc/free
 *     in the hot path.
 *   - 4.0 B/px Direct-Luma Mode: exposes direct writable y_plane pointer for
 *     libavcodec avctx->get_buffer2 zero-copy luma decode + ARM64 NEON
 *     vst2q_u8 UV interleaving directly into uv_plane (33% lower DDR traffic
 *     than the 6.0 B/px full-copy path).
 *   - Explicit cache coherency via DMA_BUF_IOCTL_SYNC START/END WRITE before
 *     handing dmabuf_fd to tidss DRM/KMS atomic plane scanout.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_DMABUF_POOL_H
#define AM62_DMABUF_POOL_H

#include "am62_spsc_ring.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* DRM FourCC & modifier constants (matches <drm/drm_fourcc.h> without requiring libdrm) */
#define AM62_DRM_FORMAT_NV12        0x3231564Eu /* fourcc_code('N', 'V', '1', '2') */
#define AM62_DRM_FORMAT_MOD_LINEAR  0ULL

#define AM62_DMABUF_DEFAULT_SLOTS   4u
#define AM62_DMABUF_MAX_SLOTS       15u /* Fits in 16-entry SPSC ring (15 usable) */
#define AM62_DMABUF_RING_CAP        16u
#define AM62_DMABUF_STRIDE_ALIGN    64u /* Cortex-A53 cache line & tidss burst align */

AM62_SPSC_DEFINE(am62_dmabuf_ring_t, uint32_t, AM62_DMABUF_RING_CAP)

typedef enum {
    AM62_DMABUF_BACKEND_HOST_ALIGNED = 0,
    AM62_DMABUF_BACKEND_LINUX_CMA    = 1,
} am62_dmabuf_backend_t;

typedef struct {
    uint32_t          index;
    int               dmabuf_fd;      /* Valid CMA fd on Linux CMA; -1 on host fallback */
    uint32_t          drm_format;     /* AM62_DRM_FORMAT_NV12 */
    uint64_t          drm_modifier;   /* AM62_DRM_FORMAT_MOD_LINEAR */

    uint32_t          width;
    uint32_t          height;
    uint32_t          padded_height;  /* 16-pixel macroblock aligned height for H.264 */
    uint32_t          y_stride;       /* 64-byte aligned luma stride */
    uint32_t          uv_stride;      /* 64-byte aligned interleaved UV stride */
    uint32_t          y_offset;       /* Always 0 */
    uint32_t          uv_offset;      /* y_stride * padded_height (64-byte aligned) */
    size_t            y_size;         /* y_stride * padded_height */
    size_t            uv_size;        /* uv_stride * (padded_height / 2) */
    size_t            total_size;     /* Page-aligned allocation size */

    uint8_t          *base_ptr;       /* mmap() or aligned_alloc(64) base pointer */
    uint8_t          *y_plane;        /* Direct writable Y plane (for get_buffer2) */
    uint8_t          *uv_plane;       /* Interleaved NV12 UV plane */

    _Atomic uint32_t  refcount;       /* Supports shared DPB + display ownership */
    bool              cpu_write_open; /* True between sync START and END WRITE */
    bool              direct_y_bound; /* True when decoder wrote Y directly in-place */
} am62_dmabuf_slot_t;

typedef struct {
    am62_dmabuf_backend_t backend;
    int                   heap_fd;    /* /dev/dma_heap/linux,cma fd or -1 */
    uint32_t              num_slots;
    uint32_t              width;
    uint32_t              height;

    am62_dmabuf_slot_t    slots[AM62_DMABUF_MAX_SLOTS];
    am62_dmabuf_ring_t    free_ring;

    /* Telemetry counters */
    uint64_t              acquires;
    uint64_t              releases;
    uint64_t              pool_exhausted;
    uint64_t              direct_y_packs;
    uint64_t              full_copy_packs;
} am62_dmabuf_pool_t;

/*
 * Initialize a pre-allocated pool of `num_slots` (0 => default 4, max 15)
 * 64-byte-stride-aligned linear NV12 buffers.
 * `heap_path` may be NULL to use "/dev/dma_heap/linux,cma".
 * Returns true on success (using Linux CMA if available, else aligned_alloc fallback).
 */
bool am62_dmabuf_pool_init(am62_dmabuf_pool_t *pool,
                           uint32_t width,
                           uint32_t height,
                           uint32_t num_slots,
                           const char *heap_path);

void am62_dmabuf_pool_destroy(am62_dmabuf_pool_t *pool);

/*
 * Hot-path lock-free slot acquisition (zero malloc).
 * Automatically begins CPU write sync (DMA_BUF_IOCTL_SYNC START|WRITE on CMA)
 * and initializes refcount = 1. Returns NULL if all slots are in use.
 */
am62_dmabuf_slot_t *am62_dmabuf_pool_acquire(am62_dmabuf_pool_t *pool);

/* Increment reference count (e.g. when sharing a direct-Y slot between DPB and display). */
void am62_dmabuf_slot_ref(am62_dmabuf_slot_t *slot);

/*
 * Flush CPU caches for tidss scanout (DMA_BUF_IOCTL_SYNC END|WRITE on CMA).
 * Safe to call multiple times (idempotent if already ended).
 */
bool am62_dmabuf_pool_finish_write(am62_dmabuf_pool_t *pool, am62_dmabuf_slot_t *slot);

/*
 * Decrement refcount; when it reaches 0, ends any open CPU write sync and
 * returns the slot index to the lock-free free_ring (zero free).
 */
void am62_dmabuf_pool_release(am62_dmabuf_pool_t *pool, am62_dmabuf_slot_t *slot);

/*
 * 4.0 B/px Direct-Luma NV12 pack:
 * Y was decoded directly into slot->y_plane (zero Y memcpy!); interleaves
 * planar U/V straight into slot->uv_plane via NEON vst2q_u8.
 */
void am62_dmabuf_pack_uv_direct_y(am62_dmabuf_pool_t *pool,
                                  am62_dmabuf_slot_t *slot,
                                  const uint8_t *restrict src_u, int src_u_stride,
                                  const uint8_t *restrict src_v, int src_v_stride);

/*
 * 6.0 B/px fallback pack (auto-skips Y copy if src_y == slot->y_plane &&
 * src_y_stride == (int)slot->y_stride).
 */
void am62_dmabuf_pack_yuv420p(am62_dmabuf_pool_t *pool,
                              am62_dmabuf_slot_t *slot,
                              const uint8_t *restrict src_y, int src_y_stride,
                              const uint8_t *restrict src_u, int src_u_stride,
                              const uint8_t *restrict src_v, int src_v_stride);

uint32_t am62_dmabuf_pool_free_count(const am62_dmabuf_pool_t *pool);
const char *am62_dmabuf_pool_backend_name(const am62_dmabuf_pool_t *pool);

#ifdef __cplusplus
}
#endif

#endif /* AM62_DMABUF_POOL_H */
