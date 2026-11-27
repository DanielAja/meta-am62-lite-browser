/*
 * am62_dmabuf_pool.c - Pre-allocated Direct CMA DMA-BUF NV12 Pool Implementation
 *
 * Linux target: allocates contiguous DMA-BUF memory from /dev/dma_heap/linux,cma
 * using DMA_HEAP_IOCTL_ALLOC and manages CPU/DMA cache coherency with
 * DMA_BUF_IOCTL_SYNC (START/END WRITE).
 *
 * Host fallback (macOS / x86_64 / non-CMA Linux): uses C11 aligned_alloc(64, ...)
 * with identical 64-byte-stride linear NV12 geometry and lock-free SPSC ring
 * management so benchmarks and unit tests exercise the exact same hot path.
 *
 * SPDX-License-Identifier: MIT
 */

#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include "am62_dmabuf_pool.h"
#include "am62_nv12_pack.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#ifdef __linux__
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#if defined(__has_include) && __has_include(<linux/dma-buf.h>)
#include <linux/dma-buf.h>
#else
struct dma_buf_sync {
    uint64_t flags;
};
#define DMA_BUF_SYNC_READ  (1u << 0)
#define DMA_BUF_SYNC_WRITE (2u << 0)
#define DMA_BUF_SYNC_RW    (DMA_BUF_SYNC_READ | DMA_BUF_SYNC_WRITE)
#define DMA_BUF_SYNC_START (0u << 2)
#define DMA_BUF_SYNC_END   (1u << 2)
#define DMA_BUF_BASE       'b'
#define DMA_BUF_IOCTL_SYNC _IOW(DMA_BUF_BASE, 0, struct dma_buf_sync)
#endif

#if defined(__has_include) && __has_include(<linux/dma-heap.h>)
#include <linux/dma-heap.h>
#else
struct dma_heap_allocation_data {
    uint64_t len;
    uint32_t fd;
    uint32_t fd_flags;
    uint64_t heap_flags;
};
#define DMA_HEAP_IOC_MAGIC   'H'
#define DMA_HEAP_IOCTL_ALLOC _IOWR(DMA_HEAP_IOC_MAGIC, 0x0, struct dma_heap_allocation_data)
#endif
#endif /* __linux__ */

static inline uint32_t align_up_u32(uint32_t v, uint32_t a) {
    return (v + (a - 1u)) & ~(a - 1u);
}

static inline size_t align_up_sz(size_t v, size_t a) {
    return (v + (a - 1u)) & ~(a - 1u);
}

static bool dmabuf_sync_write(int fd, bool start) {
#ifdef __linux__
    if (fd < 0) {
        return true;
    }
    struct dma_buf_sync sync;
    sync.flags = (start ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END) | DMA_BUF_SYNC_WRITE;
    int rc;
    do {
        rc = ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
    } while (rc < 0 && errno == EINTR);
    return (rc == 0);
#else
    (void)fd;
    (void)start;
    return true;
#endif
}

bool am62_dmabuf_pool_init(am62_dmabuf_pool_t *pool,
                           uint32_t width,
                           uint32_t height,
                           uint32_t num_slots,
                           const char *heap_path) {
    if (!pool || width == 0 || height == 0 || (width & 1u) != 0 || (height & 1u) != 0) {
        return false;
    }
    memset(pool, 0, sizeof(*pool));
    pool->heap_fd = -1;
    for (uint32_t i = 0; i < AM62_DMABUF_MAX_SLOTS; i++) {
        pool->slots[i].dmabuf_fd = -1;
    }

    if (num_slots == 0) {
        num_slots = AM62_DMABUF_DEFAULT_SLOTS;
    }
    if (num_slots > AM62_DMABUF_MAX_SLOTS) {
        num_slots = AM62_DMABUF_MAX_SLOTS;
    }

    const uint32_t y_stride      = align_up_u32(width, AM62_DMABUF_STRIDE_ALIGN);
    const uint32_t uv_stride     = y_stride;
    const uint32_t padded_height = align_up_u32(height, 16u);
    const size_t   y_size        = (size_t)y_stride * (size_t)padded_height;
    const size_t   uv_size       = (size_t)uv_stride * (size_t)(padded_height / 2u);
    const size_t   total_size    = align_up_sz(y_size + uv_size, 4096u);

    pool->width     = width;
    pool->height    = height;
    pool->num_slots = num_slots;
    pool->backend   = AM62_DMABUF_BACKEND_HOST_ALIGNED;
    am62_dmabuf_ring_t_init(&pool->free_ring);

#ifdef __linux__
    const char *path = (heap_path && *heap_path) ? heap_path : "/dev/dma_heap/linux,cma";
    pool->heap_fd = open(path, O_RDWR | O_CLOEXEC);
    if (pool->heap_fd >= 0) {
        bool cma_ok = true;
        for (uint32_t i = 0; i < num_slots; i++) {
            struct dma_heap_allocation_data alloc_req;
            memset(&alloc_req, 0, sizeof(alloc_req));
            alloc_req.len      = (uint64_t)total_size;
            alloc_req.fd_flags = O_RDWR | O_CLOEXEC;
            alloc_req.heap_flags = 0;

            if (ioctl(pool->heap_fd, DMA_HEAP_IOCTL_ALLOC, &alloc_req) < 0) {
                cma_ok = false;
                break;
            }

            void *ptr = mmap(NULL, total_size, PROT_READ | PROT_WRITE,
                             MAP_SHARED, (int)alloc_req.fd, 0);
            if (ptr == MAP_FAILED) {
                close((int)alloc_req.fd);
                cma_ok = false;
                break;
            }

            am62_dmabuf_slot_t *s = &pool->slots[i];
            s->index         = i;
            s->dmabuf_fd     = (int)alloc_req.fd;
            s->drm_format    = AM62_DRM_FORMAT_NV12;
            s->drm_modifier  = AM62_DRM_FORMAT_MOD_LINEAR;
            s->width         = width;
            s->height        = height;
            s->padded_height = padded_height;
            s->y_stride      = y_stride;
            s->uv_stride     = uv_stride;
            s->y_offset      = 0u;
            s->uv_offset     = (uint32_t)y_size;
            s->y_size        = y_size;
            s->uv_size       = uv_size;
            s->total_size    = total_size;
            s->base_ptr      = (uint8_t *)ptr;
            s->y_plane       = s->base_ptr;
            s->uv_plane      = s->base_ptr + y_size;
            atomic_init(&s->refcount, 0u);
            s->cpu_write_open = false;
            s->direct_y_bound = false;
        }

        if (cma_ok) {
            pool->backend = AM62_DMABUF_BACKEND_LINUX_CMA;
            for (uint32_t i = 0; i < num_slots; i++) {
                am62_dmabuf_ring_t_push(&pool->free_ring, i);
            }
            return true;
        }

        /* Partial CMA failure: unwind and fall back to host aligned_alloc */
        for (uint32_t i = 0; i < num_slots; i++) {
            am62_dmabuf_slot_t *s = &pool->slots[i];
            if (s->base_ptr) {
                munmap(s->base_ptr, s->total_size);
                s->base_ptr = NULL;
            }
            if (s->dmabuf_fd >= 0) {
                close(s->dmabuf_fd);
            }
            s->dmabuf_fd = -1;
        }
        close(pool->heap_fd);
        pool->heap_fd = -1;
    }
#else
    (void)heap_path;
#endif

    /* Portable host fallback: C11 aligned_alloc(64, total_size) */
    pool->backend = AM62_DMABUF_BACKEND_HOST_ALIGNED;
    for (uint32_t i = 0; i < num_slots; i++) {
        uint8_t *ptr = (uint8_t *)aligned_alloc(AM62_DMABUF_STRIDE_ALIGN, total_size);
        if (!ptr) {
            am62_dmabuf_pool_destroy(pool);
            return false;
        }
        memset(ptr, 0, total_size);

        am62_dmabuf_slot_t *s = &pool->slots[i];
        s->index         = i;
        s->dmabuf_fd     = -1;
        s->drm_format    = AM62_DRM_FORMAT_NV12;
        s->drm_modifier  = AM62_DRM_FORMAT_MOD_LINEAR;
        s->width         = width;
        s->height        = height;
        s->padded_height = padded_height;
        s->y_stride      = y_stride;
        s->uv_stride     = uv_stride;
        s->y_offset      = 0u;
        s->uv_offset     = (uint32_t)y_size;
        s->y_size        = y_size;
        s->uv_size       = uv_size;
        s->total_size    = total_size;
        s->base_ptr      = ptr;
        s->y_plane       = ptr;
        s->uv_plane      = ptr + y_size;
        atomic_init(&s->refcount, 0u);
        s->cpu_write_open = false;
        s->direct_y_bound = false;

        am62_dmabuf_ring_t_push(&pool->free_ring, i);
    }

    return true;
}

void am62_dmabuf_pool_destroy(am62_dmabuf_pool_t *pool) {
    if (!pool) return;
    for (uint32_t i = 0; i < pool->num_slots; i++) {
        am62_dmabuf_slot_t *s = &pool->slots[i];
        if (s->base_ptr) {
            if (pool->backend == AM62_DMABUF_BACKEND_LINUX_CMA) {
#ifdef __linux__
                if (s->cpu_write_open) {
                    (void)dmabuf_sync_write(s->dmabuf_fd, false);
                    s->cpu_write_open = false;
                }
                munmap(s->base_ptr, s->total_size);
#endif
            } else {
                free(s->base_ptr);
            }
            s->base_ptr = NULL;
            s->y_plane  = NULL;
            s->uv_plane = NULL;
        }
#ifdef __linux__
        if (s->dmabuf_fd >= 0) {
            close(s->dmabuf_fd);
            s->dmabuf_fd = -1;
        }
#endif
    }
#ifdef __linux__
    if (pool->heap_fd >= 0) {
        close(pool->heap_fd);
        pool->heap_fd = -1;
    }
#endif
    pool->num_slots = 0;
}

am62_dmabuf_slot_t *am62_dmabuf_pool_acquire(am62_dmabuf_pool_t *pool) {
    if (!pool) return NULL;
    uint32_t idx = 0;
    if (!am62_dmabuf_ring_t_pop(&pool->free_ring, &idx)) {
        pool->pool_exhausted++;
        return NULL;
    }
    am62_dmabuf_slot_t *slot = &pool->slots[idx];
    atomic_store_explicit(&slot->refcount, 1u, memory_order_release);
    slot->direct_y_bound = false;
    slot->cpu_write_open = dmabuf_sync_write(slot->dmabuf_fd, true);
    pool->acquires++;
    return slot;
}

void am62_dmabuf_slot_ref(am62_dmabuf_slot_t *slot) {
    if (!slot) return;
    atomic_fetch_add_explicit(&slot->refcount, 1u, memory_order_relaxed);
}

bool am62_dmabuf_pool_finish_write(am62_dmabuf_pool_t *pool, am62_dmabuf_slot_t *slot) {
    (void)pool;
    if (!slot) return false;
    if (!slot->cpu_write_open) {
        return true;
    }
    bool ok = dmabuf_sync_write(slot->dmabuf_fd, false);
    slot->cpu_write_open = false;
    return ok;
}

void am62_dmabuf_pool_release(am62_dmabuf_pool_t *pool, am62_dmabuf_slot_t *slot) {
    if (!pool || !slot) return;
    uint32_t prev = atomic_fetch_sub_explicit(&slot->refcount, 1u, memory_order_acq_rel);
    if (prev == 1u) {
        if (slot->cpu_write_open) {
            (void)dmabuf_sync_write(slot->dmabuf_fd, false);
            slot->cpu_write_open = false;
        }
        slot->direct_y_bound = false;
        pool->releases++;
        (void)am62_dmabuf_ring_t_push(&pool->free_ring, slot->index);
    }
}

void am62_dmabuf_pack_uv_direct_y(am62_dmabuf_pool_t *pool,
                                  am62_dmabuf_slot_t *slot,
                                  const uint8_t *restrict src_u, int src_u_stride,
                                  const uint8_t *restrict src_v, int src_v_stride) {
    if (!slot || !src_u || !src_v) return;
    am62_pack_uv_to_nv12(src_u, src_u_stride,
                         src_v, src_v_stride,
                         slot->uv_plane, (int)slot->uv_stride,
                         (int)slot->width, (int)slot->height);
    slot->direct_y_bound = true;
    if (pool) {
        pool->direct_y_packs++;
    }
}

void am62_dmabuf_pack_yuv420p(am62_dmabuf_pool_t *pool,
                              am62_dmabuf_slot_t *slot,
                              const uint8_t *restrict src_y, int src_y_stride,
                              const uint8_t *restrict src_u, int src_u_stride,
                              const uint8_t *restrict src_v, int src_v_stride) {
    if (!slot || !src_y || !src_u || !src_v) return;
    if (src_y == slot->y_plane && src_y_stride == (int)slot->y_stride) {
        am62_dmabuf_pack_uv_direct_y(pool, slot, src_u, src_u_stride, src_v, src_v_stride);
        return;
    }
    am62_yuv420p_to_nv12(src_y, src_y_stride,
                         src_u, src_u_stride,
                         src_v, src_v_stride,
                         slot->y_plane, (int)slot->y_stride,
                         slot->uv_plane, (int)slot->uv_stride,
                         (int)slot->width, (int)slot->height);
    slot->direct_y_bound = false;
    if (pool) {
        pool->full_copy_packs++;
    }
}

uint32_t am62_dmabuf_pool_free_count(const am62_dmabuf_pool_t *pool) {
    if (!pool) return 0u;
    return am62_dmabuf_ring_t_approx_size(&pool->free_ring);
}

const char *am62_dmabuf_pool_backend_name(const am62_dmabuf_pool_t *pool) {
    if (!pool) return "none";
    return (pool->backend == AM62_DMABUF_BACKEND_LINUX_CMA)
               ? "linux-cma-dmabuf"
               : "host-aligned64";
}
