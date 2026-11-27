/*
 * am64_r5f_ipc.h - Cache-line aligned (64 B) lock-free A53 <-> R5F shared-memory IPC
 *
 * Resides in the TI AM64x DDR/MSRAM carved-out IPC region:
 *   Physical Base: 0xA5000000
 *   Region Size:   2 MiB (0x00200000)
 *
 * Links Linux Cortex-A53 (`am64-ppd-shaper`) -> Bare-metal/MCU+ SDK Cortex-R5F
 * (`main_r5fss0_core0`, 800 MHz, 64 KiB TCM) using two lock-free SPSC rings:
 *   - High-priority express ring (128 slots): AM62_FLAG_KEYFRAME / critical NALs
 *     so keyframes never experience head-of-line blocking behind normal frames.
 *   - Normal/disposable ring (1024 slots): P-frames, B/disposable frames, RLNC repair.
 *
 * Memory Ordering:
 *   - ARMv7-R (Cortex-R5F): explicit __DMB() ("dmb sy") release/acquire barriers
 *     (IPC region mapped non-cacheable shareable in R5F MPU).
 *   - Host simulation & Linux Cortex-A53: C11 <stdatomic.h> acquire/release ops.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM64_R5F_IPC_H
#define AM64_R5F_IPC_H

#include <stdalign.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Physical carveout coordinates matching k3-am642-r5f-ppd-pacer.dtso */
#define AM64_R5F_IPC_PHYS_ADDR      0xA5000000u
#define AM64_R5F_IPC_SIZE           0x00200000u /* 2 MiB */
#define AM64_R5F_IPC_MAGIC          0x41363452u /* "A64R" */
#define AM64_R5F_IPC_VERSION        1u

#define AM64_R5F_CACHE_LINE         64u

/* Ring capacities (must be powers of two) */
#define AM64_R5F_HI_RING_SLOTS      128u  /* 128  * 1536 B =  192 KiB */
#define AM64_R5F_LO_RING_SLOTS      1024u /* 1024 * 1536 B = 1536 KiB */

/* Slot sizing: 64 B descriptor header + 1472 B payload = 1536 B (24 cache lines).
 * Accommodates 12 B am62_pkt_hdr_t + 1360 B AM62_MAX_PAYLOAD = 1372 B with headroom. */
#define AM64_R5F_SLOT_HDR_BYTES     64u
#define AM64_R5F_MAX_PKT_BYTES      1472u
#define AM64_R5F_SLOT_BYTES         (AM64_R5F_SLOT_HDR_BYTES + AM64_R5F_MAX_PKT_BYTES)

/* Protocol flags compatible with am62_proto.h */
#ifndef AM62_PKT_SYSTEMATIC
#define AM62_PKT_SYSTEMATIC         0x00u
#define AM62_PKT_REPAIR             0x01u
#define AM62_PKT_TELEMETRY          0x02u
#define AM62_FLAG_KEYFRAME          0x04u /* IDR / SPS / PPS (highest priority) */
#define AM62_FLAG_REF_FRAME         0x08u /* Reference P-frame (nal_ref_idc > 0) */
#define AM62_FLAG_FRAME_START       0x10u
#define AM62_FLAG_FRAME_END         0x20u
#endif

/* Explicit disposable marker (also implied when neither KEYFRAME nor REF_FRAME is set) */
#define AM64_R5F_FLAG_DISPOSABLE    0x40u

/* Packet priority levels */
#define AM64_R5F_PRIO_CRITICAL      0u /* SPS/PPS/IDR keyframe - express bypass */
#define AM64_R5F_PRIO_REF           1u /* Reference P-frame */
#define AM64_R5F_PRIO_NORMAL        2u /* Repair / standard packet */
#define AM64_R5F_PRIO_DISPOSABLE    3u /* Non-reference frame (sheddable on expiry) */

/* A53 -> R5F control_flags bitmask */
#define AM64_R5F_CTRL_ENABLE        (1u << 0)
#define AM64_R5F_CTRL_COBS_FRAMING  (1u << 1)
#define AM64_R5F_CTRL_RESET_STATS   (1u << 2)
#define AM64_R5F_CTRL_SHUTDOWN      (1u << 3)

/* R5F -> A53 lifecycle states */
#define AM64_R5F_STATE_OFFLINE      0u
#define AM64_R5F_STATE_INIT         1u
#define AM64_R5F_STATE_RUNNING      2u
#define AM64_R5F_STATE_ERROR        3u

/* --------------------------------------------------------------------------
 * Architecture-specific release/acquire barrier primitives
 * -------------------------------------------------------------------------- */
#if defined(__ARM_ARCH_7R__) || (defined(__arm__) && !defined(__APPLE__))

#ifndef __DMB
#define __DMB() __asm__ volatile("dmb sy" ::: "memory")
#endif
#ifndef __DSB
#define __DSB() __asm__ volatile("dsb sy" ::: "memory")
#endif

typedef volatile uint32_t am64_ipc_u32_t;
typedef volatile uint64_t am64_ipc_u64_t;

static inline uint32_t am64_ipc_load_relaxed_u32(const am64_ipc_u32_t *p) {
    return *p;
}

static inline uint32_t am64_ipc_load_acquire_u32(const am64_ipc_u32_t *p) {
    uint32_t v = *p;
    __DMB();
    return v;
}

static inline void am64_ipc_store_relaxed_u32(am64_ipc_u32_t *p, uint32_t v) {
    *p = v;
}

static inline void am64_ipc_store_release_u32(am64_ipc_u32_t *p, uint32_t v) {
    __DMB();
    *p = v;
}

static inline uint64_t am64_ipc_load_relaxed_u64(const am64_ipc_u64_t *p) {
    return *p;
}

static inline void am64_ipc_store_relaxed_u64(am64_ipc_u64_t *p, uint64_t v) {
    *p = v;
}

static inline void am64_ipc_store_release_u64(am64_ipc_u64_t *p, uint64_t v) {
    __DMB();
    *p = v;
}

#else /* Host simulation (x86_64 / arm64) & Linux Cortex-A53: C11 atomics */

#include <stdatomic.h>

typedef _Atomic uint32_t am64_ipc_u32_t;
typedef _Atomic uint64_t am64_ipc_u64_t;

static inline uint32_t am64_ipc_load_relaxed_u32(const am64_ipc_u32_t *p) {
    return atomic_load_explicit(p, memory_order_relaxed);
}

static inline uint32_t am64_ipc_load_acquire_u32(const am64_ipc_u32_t *p) {
    return atomic_load_explicit(p, memory_order_acquire);
}

static inline void am64_ipc_store_relaxed_u32(am64_ipc_u32_t *p, uint32_t v) {
    atomic_store_explicit(p, v, memory_order_relaxed);
}

static inline void am64_ipc_store_release_u32(am64_ipc_u32_t *p, uint32_t v) {
    atomic_store_explicit(p, v, memory_order_release);
}

static inline uint64_t am64_ipc_load_relaxed_u64(const am64_ipc_u64_t *p) {
    return atomic_load_explicit(p, memory_order_relaxed);
}

static inline void am64_ipc_store_relaxed_u64(am64_ipc_u64_t *p, uint64_t v) {
    atomic_store_explicit(p, v, memory_order_relaxed);
}

static inline void am64_ipc_store_release_u64(am64_ipc_u64_t *p, uint64_t v) {
    atomic_store_explicit(p, v, memory_order_release);
}

#endif /* ARMv7-R vs C11 atomics */

/* --------------------------------------------------------------------------
 * Shared-memory packet descriptor slot (1536 B = 24 x 64 B cache lines)
 * -------------------------------------------------------------------------- */
typedef struct {
    alignas(AM64_R5F_CACHE_LINE) uint64_t enqueue_ns; /* Monotonic/GTC enqueue time (ns) */
    uint32_t max_age_us;                              /* Expiry budget for disposable pkts (0=default) */
    uint32_t seq;                                     /* Producer sequence number */
    uint16_t payload_len;                             /* Valid bytes in data[] (<= 1472) */
    uint8_t  flags;                                   /* AM62_FLAG_* / AM64_R5F_FLAG_* */
    uint8_t  priority;                                /* AM64_R5F_PRIO_* */
    uint32_t _hdr_pad[11];                            /* Pad header to exact 64 B */
    uint8_t  data[AM64_R5F_MAX_PKT_BYTES];            /* Raw packet bytes (e.g. 12 B hdr + 1360 B payload) */
} am64_r5f_slot_t;

/* Cache-line 0: A53 -> R5F Control Block (64 B, written by A53, read by R5F) */
typedef struct {
    uint32_t       magic;              /* Offset 0x00: AM64_R5F_IPC_MAGIC */
    uint32_t       version;            /* Offset 0x04: AM64_R5F_IPC_VERSION */
    am64_ipc_u32_t target_bps;         /* Offset 0x08: Target wire bitrate (bits/sec) */
    am64_ipc_u32_t max_burst_bytes;    /* Offset 0x0C: Token-bucket max burst credit (bytes) */
    am64_ipc_u32_t default_max_age_us; /* Offset 0x10: Default stale drop age for disposable pkts (us) */
    am64_ipc_u32_t control_flags;      /* Offset 0x14: AM64_R5F_CTRL_* */
    am64_ipc_u32_t gtc_freq_hz;        /* Offset 0x18: Hardware counter frequency (200 or 250 MHz) */
    am64_ipc_u32_t a53_heartbeat;      /* Offset 0x1C: Incremented by A53 watchdog */
    uint32_t       _pad[8];            /* Offset 0x20..0x3F */
} am64_r5f_ctrl_t;

/* Cache-line 1: R5F -> A53 Primary Live Telemetry (64 B, written by R5F, read by A53) */
typedef struct {
    am64_ipc_u32_t r5f_state;          /* Offset 0x40: AM64_R5F_STATE_* */
    am64_ipc_u32_t r5f_heartbeat;      /* Offset 0x44: Incremented by R5F main loop */
    am64_ipc_u64_t pkts_paced;         /* Offset 0x48: Total packets paced & transmitted */
    am64_ipc_u64_t pkts_hi_preempt;    /* Offset 0x50: Keyframe/critical packets sent via bypass */
    am64_ipc_u64_t pkts_stale_dropped; /* Offset 0x58: Stale disposable frames dropped in TCM */
    am64_ipc_u64_t bytes_framed;       /* Offset 0x60: Total COBS+CRC16 wire bytes framed */
    am64_ipc_u64_t bytes_payload;      /* Offset 0x68: Total raw payload bytes transmitted */
    am64_ipc_u32_t p99_jitter_ns;      /* Offset 0x70: Live p99 departure jitter (ns) */
    am64_ipc_u32_t max_jitter_ns;      /* Offset 0x74: Peak departure jitter (ns) */
    am64_ipc_u32_t mean_jitter_ns;     /* Offset 0x78: Mean departure jitter (ns) */
    am64_ipc_u32_t active_target_bps;  /* Offset 0x7C: Currently applied pacing rate (bps) */
} am64_r5f_telem_t;

/* Cache-line 2: R5F -> A53 Extended Diagnostics (64 B, written by R5F, read by A53) */
typedef struct {
    am64_ipc_u64_t last_tx_ns;         /* Offset 0x80: Timestamp of last TX (ns) */
    am64_ipc_u64_t total_jitter_ns;    /* Offset 0x88: Cumulative departure jitter (ns) */
    am64_ipc_u64_t jitter_samples;     /* Offset 0x90: Number of paced departure samples */
    am64_ipc_u64_t crc_frames_emitted; /* Offset 0x98: Total COBS+CRC16 wire frames emitted */
    am64_ipc_u32_t tcm_hi_depth;       /* Offset 0xA0: Instantaneous TCM high-prio queue depth */
    am64_ipc_u32_t tcm_lo_depth;       /* Offset 0xA4: Instantaneous TCM normal queue depth */
    am64_ipc_u32_t tx_err_count;       /* Offset 0xA8: Hardware TX/DMA error or busy retries */
    am64_ipc_u32_t last_frame_bytes;   /* Offset 0xAC: Wire length of last framed packet */
    uint32_t       _pad[4];            /* Offset 0xB0..0xBF */
} am64_r5f_diag_t;

/* Separate 64 B cache-line ring cursor blocks to eliminate false sharing */
typedef struct {
    am64_ipc_u32_t tail;               /* Producer write cursor (A53 only) */
    uint32_t       cached_head;        /* Producer's shadow copy of consumer head */
    am64_ipc_u64_t ring_full_drops;    /* Producer overflow drops */
    uint32_t       _pad[12];
} am64_r5f_ring_prod_t;

typedef struct {
    am64_ipc_u32_t head;               /* Consumer read cursor (R5F only) */
    uint32_t       cached_tail;        /* Consumer's shadow copy of producer tail */
    am64_ipc_u64_t ring_pops;          /* Consumer pop count */
    uint32_t       _pad[12];
} am64_r5f_ring_cons_t;

/* Master shared-memory IPC layout mapped at 0xA5000000 (2 MiB carveout) */
typedef struct {
    alignas(AM64_R5F_CACHE_LINE) am64_r5f_ctrl_t      ctrl;    /* +0x000 */
    alignas(AM64_R5F_CACHE_LINE) am64_r5f_telem_t     telem;   /* +0x040 */
    alignas(AM64_R5F_CACHE_LINE) am64_r5f_diag_t      diag;    /* +0x080 */

    alignas(AM64_R5F_CACHE_LINE) am64_r5f_ring_prod_t lo_prod; /* +0x0C0 */
    alignas(AM64_R5F_CACHE_LINE) am64_r5f_ring_cons_t lo_cons; /* +0x100 */
    alignas(AM64_R5F_CACHE_LINE) am64_r5f_ring_prod_t hi_prod; /* +0x140 */
    alignas(AM64_R5F_CACHE_LINE) am64_r5f_ring_cons_t hi_cons; /* +0x180 */

    alignas(AM64_R5F_CACHE_LINE) am64_r5f_slot_t hi_slots[AM64_R5F_HI_RING_SLOTS];
    alignas(AM64_R5F_CACHE_LINE) am64_r5f_slot_t lo_slots[AM64_R5F_LO_RING_SLOTS];
} am64_r5f_ipc_shm_t;

/* Compile-time ABI and carveout fit verification */
_Static_assert(sizeof(am64_ipc_u32_t) == 4, "am64_ipc_u32_t must be 4 bytes");
_Static_assert(sizeof(am64_ipc_u64_t) == 8, "am64_ipc_u64_t must be 8 bytes");
_Static_assert(sizeof(am64_r5f_ctrl_t) == AM64_R5F_CACHE_LINE, "ctrl must be 64 B");
_Static_assert(sizeof(am64_r5f_telem_t) == AM64_R5F_CACHE_LINE, "telem must be 64 B");
_Static_assert(sizeof(am64_r5f_diag_t) == AM64_R5F_CACHE_LINE, "diag must be 64 B");
_Static_assert(sizeof(am64_r5f_ring_prod_t) == AM64_R5F_CACHE_LINE, "ring_prod must be 64 B");
_Static_assert(sizeof(am64_r5f_ring_cons_t) == AM64_R5F_CACHE_LINE, "ring_cons must be 64 B");
_Static_assert(sizeof(am64_r5f_slot_t) == AM64_R5F_SLOT_BYTES, "slot must be 1536 B");
_Static_assert((sizeof(am64_r5f_slot_t) % AM64_R5F_CACHE_LINE) == 0, "slot must be 64 B aligned");
_Static_assert((offsetof(am64_r5f_ipc_shm_t, telem) % AM64_R5F_CACHE_LINE) == 0, "telem 64 B aligned");
_Static_assert((offsetof(am64_r5f_ipc_shm_t, lo_prod) % AM64_R5F_CACHE_LINE) == 0, "lo_prod 64 B aligned");
_Static_assert((offsetof(am64_r5f_ipc_shm_t, lo_cons) % AM64_R5F_CACHE_LINE) == 0, "lo_cons 64 B aligned");
_Static_assert((offsetof(am64_r5f_ipc_shm_t, hi_prod) % AM64_R5F_CACHE_LINE) == 0, "hi_prod 64 B aligned");
_Static_assert((offsetof(am64_r5f_ipc_shm_t, hi_cons) % AM64_R5F_CACHE_LINE) == 0, "hi_cons 64 B aligned");
_Static_assert((AM64_R5F_HI_RING_SLOTS & (AM64_R5F_HI_RING_SLOTS - 1u)) == 0, "hi ring pow2");
_Static_assert((AM64_R5F_LO_RING_SLOTS & (AM64_R5F_LO_RING_SLOTS - 1u)) == 0, "lo ring pow2");
_Static_assert(sizeof(am64_r5f_ipc_shm_t) <= AM64_R5F_IPC_SIZE, "IPC region must fit within 2 MiB carveout");

/* --------------------------------------------------------------------------
 * Lock-free IPC initialization & SPSC ring operations
 * -------------------------------------------------------------------------- */

static inline void am64_r5f_ipc_init(am64_r5f_ipc_shm_t *shm,
                                     uint32_t target_bps,
                                     uint32_t max_burst_bytes,
                                     uint32_t default_max_age_us,
                                     uint32_t gtc_freq_hz) {
    memset(shm, 0, sizeof(*shm));
    am64_ipc_store_relaxed_u32(&shm->ctrl.target_bps, target_bps);
    am64_ipc_store_relaxed_u32(&shm->ctrl.max_burst_bytes, max_burst_bytes);
    am64_ipc_store_relaxed_u32(&shm->ctrl.default_max_age_us, default_max_age_us);
    am64_ipc_store_relaxed_u32(&shm->ctrl.gtc_freq_hz, gtc_freq_hz ? gtc_freq_hz : 200000000u);
    am64_ipc_store_relaxed_u32(&shm->ctrl.control_flags,
                               AM64_R5F_CTRL_ENABLE | AM64_R5F_CTRL_COBS_FRAMING);
    am64_ipc_store_relaxed_u32(&shm->telem.r5f_state, AM64_R5F_STATE_OFFLINE);
    shm->ctrl.version = AM64_R5F_IPC_VERSION;
    /* Publish magic last with release barrier so R5F sees initialized fields */
    am64_ipc_store_release_u32((am64_ipc_u32_t *)&shm->ctrl.magic, AM64_R5F_IPC_MAGIC);
}

static inline bool am64_r5f_ipc_ring_push_raw(am64_r5f_ring_prod_t *prod,
                                              const am64_r5f_ring_cons_t *cons,
                                              am64_r5f_slot_t *slots,
                                              uint32_t cap_pow2,
                                              const uint8_t *payload,
                                              uint16_t payload_len,
                                              uint8_t flags,
                                              uint8_t priority,
                                              uint64_t enqueue_ns,
                                              uint32_t max_age_us,
                                              uint32_t seq) {
    if (payload_len > AM64_R5F_MAX_PKT_BYTES || (payload_len > 0u && payload == NULL)) {
        return false;
    }

    const uint32_t mask = cap_pow2 - 1u;
    uint32_t tail = am64_ipc_load_relaxed_u32(&prod->tail);
    uint32_t next = (tail + 1u) & mask;

    if (next == prod->cached_head) {
        prod->cached_head = am64_ipc_load_acquire_u32(&cons->head);
        if (next == prod->cached_head) {
            uint64_t drops = am64_ipc_load_relaxed_u64(&prod->ring_full_drops);
            am64_ipc_store_relaxed_u64(&prod->ring_full_drops, drops + 1ull);
            return false;
        }
    }

    am64_r5f_slot_t *slot = &slots[tail];
    slot->enqueue_ns  = enqueue_ns;
    slot->max_age_us  = max_age_us;
    slot->seq         = seq;
    slot->payload_len = payload_len;
    slot->flags       = flags;
    slot->priority    = priority;
    if (payload_len > 0u) {
        memcpy(slot->data, payload, payload_len);
    }

    am64_ipc_store_release_u32(&prod->tail, next);
    return true;
}

static inline bool am64_r5f_ipc_ring_pop_raw(const am64_r5f_ring_prod_t *prod,
                                             am64_r5f_ring_cons_t *cons,
                                             const am64_r5f_slot_t *slots,
                                             uint32_t cap_pow2,
                                             am64_r5f_slot_t *out) {
    const uint32_t mask = cap_pow2 - 1u;
    uint32_t head = am64_ipc_load_relaxed_u32(&cons->head);

    if (head == cons->cached_tail) {
        cons->cached_tail = am64_ipc_load_acquire_u32(&prod->tail);
        if (head == cons->cached_tail) {
            return false;
        }
    }

    const am64_r5f_slot_t *src = &slots[head];
    out->enqueue_ns  = src->enqueue_ns;
    out->max_age_us  = src->max_age_us;
    out->seq         = src->seq;
    out->payload_len = src->payload_len;
    out->flags       = src->flags;
    out->priority    = src->priority;
    if (src->payload_len > 0u && src->payload_len <= AM64_R5F_MAX_PKT_BYTES) {
        memcpy(out->data, src->data, src->payload_len);
    }

    am64_ipc_store_release_u32(&cons->head, (head + 1u) & mask);
    uint64_t pops = am64_ipc_load_relaxed_u64(&cons->ring_pops);
    am64_ipc_store_relaxed_u64(&cons->ring_pops, pops + 1ull);
    return true;
}

/* A53 producer push: automatically routes AM62_FLAG_KEYFRAME / CRITICAL packets
 * into the express high-priority ring; all others enter the normal ring. */
static inline bool am64_r5f_ipc_push(am64_r5f_ipc_shm_t *shm,
                                     const uint8_t *payload,
                                     uint16_t payload_len,
                                     uint8_t flags,
                                     uint8_t priority,
                                     uint64_t enqueue_ns,
                                     uint32_t max_age_us,
                                     uint32_t seq) {
    if ((flags & AM62_FLAG_KEYFRAME) != 0u || priority == AM64_R5F_PRIO_CRITICAL) {
        return am64_r5f_ipc_ring_push_raw(&shm->hi_prod, &shm->hi_cons,
                                          shm->hi_slots, AM64_R5F_HI_RING_SLOTS,
                                          payload, payload_len, flags,
                                          AM64_R5F_PRIO_CRITICAL,
                                          enqueue_ns, max_age_us, seq);
    }
    return am64_r5f_ipc_ring_push_raw(&shm->lo_prod, &shm->lo_cons,
                                      shm->lo_slots, AM64_R5F_LO_RING_SLOTS,
                                      payload, payload_len, flags, priority,
                                      enqueue_ns, max_age_us, seq);
}

/* Push explicitly into the normal ring (useful for testing in-TCM priority promotion). */
static inline bool am64_r5f_ipc_push_lo(am64_r5f_ipc_shm_t *shm,
                                        const uint8_t *payload,
                                        uint16_t payload_len,
                                        uint8_t flags,
                                        uint8_t priority,
                                        uint64_t enqueue_ns,
                                        uint32_t max_age_us,
                                        uint32_t seq) {
    return am64_r5f_ipc_ring_push_raw(&shm->lo_prod, &shm->lo_cons,
                                      shm->lo_slots, AM64_R5F_LO_RING_SLOTS,
                                      payload, payload_len, flags, priority,
                                      enqueue_ns, max_age_us, seq);
}

static inline bool am64_r5f_ipc_pop_hi(am64_r5f_ipc_shm_t *shm, am64_r5f_slot_t *out) {
    return am64_r5f_ipc_ring_pop_raw(&shm->hi_prod, &shm->hi_cons,
                                     shm->hi_slots, AM64_R5F_HI_RING_SLOTS, out);
}

static inline bool am64_r5f_ipc_pop_lo(am64_r5f_ipc_shm_t *shm, am64_r5f_slot_t *out) {
    return am64_r5f_ipc_ring_pop_raw(&shm->lo_prod, &shm->lo_cons,
                                     shm->lo_slots, AM64_R5F_LO_RING_SLOTS, out);
}

static inline uint32_t am64_r5f_ipc_lo_depth(const am64_r5f_ipc_shm_t *shm) {
    uint32_t t = am64_ipc_load_acquire_u32(&shm->lo_prod.tail);
    uint32_t h = am64_ipc_load_acquire_u32(&shm->lo_cons.head);
    return (t - h) & (AM64_R5F_LO_RING_SLOTS - 1u);
}

static inline uint32_t am64_r5f_ipc_hi_depth(const am64_r5f_ipc_shm_t *shm) {
    uint32_t t = am64_ipc_load_acquire_u32(&shm->hi_prod.tail);
    uint32_t h = am64_ipc_load_acquire_u32(&shm->hi_cons.head);
    return (t - h) & (AM64_R5F_HI_RING_SLOTS - 1u);
}

#ifdef __cplusplus
}
#endif

#endif /* AM64_R5F_IPC_H */
