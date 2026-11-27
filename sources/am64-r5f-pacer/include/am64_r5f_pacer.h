/*
 * am64_r5f_pacer.h - Sub-microsecond TI AM64x Cortex-R5F / PRU-ICSSG Hardware Pacer
 *
 * Real-time deterministic pacing engine designed for Cortex-R5F (800 MHz, 64 KiB TCM):
 *   - 100% integer fixed-point arithmetic (zero floating-point instructions)
 *   - Exact sub-nanosecond fractional remainder accumulation (< 0.01% bitrate drift)
 *   - Hardware GTC / PRU-ICSSG IEP0 64-bit counter polling (< 1 us departure jitter)
 *   - Priority bypass: AM62_FLAG_KEYFRAME packets preempt queued normal/disposable packets
 *   - Deterministic in-TCM expiry of stale disposable frames exceeding max_age_us
 *   - Zero-alloc single-pass COBS + CRC16-CCITT wire framer (< 2 us / 1360 B on 800 MHz R5F)
 *   - Live telemetry & p99 jitter histogram exported to shared A53/R5F IPC header
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM64_R5F_PACER_H
#define AM64_R5F_PACER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "am64_r5f_ipc.h"

#ifdef __cplusplus
extern "C" {
#endif

/* TCM-resident staging pool capacities (powers of 2).
 * 8 hi slots + 16 lo slots = 24 * 1536 B = 36 KiB, leaving ~28 KiB of 64 KiB BTCM
 * for COBS TX scratch buffer, jitter histogram, state, and R5F stack. */
#define AM64_R5F_TCM_HI_SLOTS       8u
#define AM64_R5F_TCM_LO_SLOTS       16u

/* Max COBS-encoded frame with 2-byte CRC16-CCITT + 1-byte 0x00 delimiter:
 * 1472 + 2 = 1474 raw -> 1474 + (1474/254) + 1 + 1 = 1482 B -> 1536 B aligned. */
#define AM64_R5F_MAX_WIRE_FRAME     1536u

/* Piecewise-linear jitter histogram buckets (64 * 4 B = 256 B in TCM) */
#define AM64_R5F_JITTER_BUCKETS     64u

/* Step return codes */
typedef enum {
    AM64_PACER_IDLE        = 0, /* No packets queued */
    AM64_PACER_SENT        = 1, /* Framed and transmitted one packet */
    AM64_PACER_DROPPED     = 2, /* Dropped one or more stale disposable packets */
    AM64_PACER_WAIT        = 3, /* Waiting for next_tx_ns (non-blocking step) */
    AM64_PACER_TX_ERR      = -1 /* Hardware TX backend returned error */
} am64_r5f_step_res_t;

/* Hardware abstraction callbacks (wired to GTC/IEP + DMA on R5F, or virtual clock on host) */
typedef struct {
    void     *ctx;
    uint32_t  counter_freq_hz; /* 200000000 (200 MHz) or 250000000 (250 MHz) */
    uint64_t (*read_counter_ticks)(void *ctx);
    uint64_t (*wait_until_ticks)(void *ctx, uint64_t target_ticks);
    int      (*tx_wire_frame)(void *ctx, const uint8_t *frame, uint32_t len, uint8_t flags);
} am64_r5f_hw_ops_t;

/* TCM-resident pacer runtime state (zero heap allocations) */
typedef struct {
    am64_r5f_ipc_shm_t *shm;
    am64_r5f_hw_ops_t   hw;

    /* Fixed-point token-bucket / EDF pacing state (zero floating-point) */
    uint64_t next_tx_ns;       /* Scheduled exact nanosecond departure deadline */
    uint64_t frac_rem;         /* Sub-ns remainder numerator mod active_target_bps */
    uint32_t active_target_bps;
    uint32_t max_burst_bytes;
    uint32_t default_max_age_us;
    bool     pace_initialized;

    /* TCM two-tier priority staging queues (hi preempts lo) */
    am64_r5f_slot_t hi_q[AM64_R5F_TCM_HI_SLOTS];
    uint32_t        hi_head;
    uint32_t        hi_tail;

    am64_r5f_slot_t lo_q[AM64_R5F_TCM_LO_SLOTS];
    uint32_t        lo_head;
    uint32_t        lo_tail;

    /* Zero-alloc COBS + CRC16-CCITT scratch TX buffer in TCM */
    alignas(AM64_R5F_CACHE_LINE) uint8_t wire_buf[AM64_R5F_MAX_WIRE_FRAME];

    /* Local telemetry mirrors (flushed to shared IPC memory) */
    uint64_t pkts_paced;
    uint64_t pkts_hi_preempt;
    uint64_t pkts_stale_dropped;
    uint64_t bytes_framed;
    uint64_t bytes_payload;
    uint64_t crc_frames_emitted;
    uint64_t total_jitter_ns;
    uint64_t jitter_samples;
    uint32_t max_jitter_ns;
    uint32_t p99_jitter_ns;
    uint32_t tx_err_count;
    uint32_t r5f_heartbeat;

    /* Fixed-size jitter histogram for O(1) insert and O(64) integer p99 */
    uint32_t jitter_hist[AM64_R5F_JITTER_BUCKETS];
} am64_r5f_pacer_t;

/* --------------------------------------------------------------------------
 * Integer-only hardware counter conversion helpers
 * -------------------------------------------------------------------------- */
uint64_t am64_r5f_ticks_to_ns(uint64_t ticks, uint32_t freq_hz);
uint64_t am64_r5f_ns_to_ticks(uint64_t ns, uint32_t freq_hz);

/* --------------------------------------------------------------------------
 * Zero-alloc CRC16-CCITT (poly 0x1021, init 0xFFFF) + COBS wire framing
 * -------------------------------------------------------------------------- */
uint16_t am64_r5f_crc16_ccitt(const uint8_t *data, size_t len);

/* Single-pass zero-alloc COBS + big-endian CRC16-CCITT + 0x00 delimiter encoder.
 * Returns total wire frame length (> 0) or 0 on invalid/insufficient buffer. */
size_t am64_r5f_cobs_crc16_encode(const uint8_t *src, size_t src_len,
                                  uint8_t *dst, size_t dst_cap);

/* COBS + CRC16-CCITT wire frame decoder & integrity verifier.
 * Expects frame ending in 0x00 delimiter (or without trailing 0x00 if stripped).
 * Returns decoded payload length (>= 0) or -1 on framing/CRC error. */
int am64_r5f_cobs_crc16_decode(const uint8_t *frame, size_t frame_len,
                               uint8_t *dst, size_t dst_cap);

/* --------------------------------------------------------------------------
 * Pacer lifecycle & execution API
 * -------------------------------------------------------------------------- */
void am64_r5f_pacer_init(am64_r5f_pacer_t *p,
                         am64_r5f_ipc_shm_t *shm,
                         const am64_r5f_hw_ops_t *hw);

/* Reset telemetry counters and jitter histogram (both TCM and shared IPC). */
void am64_r5f_pacer_reset_stats(am64_r5f_pacer_t *p);

/* Drain pending packets from shared IPC rings into TCM staging queues,
 * immediately promoting AM62_FLAG_KEYFRAME packets and expiring stale disposables. */
uint32_t am64_r5f_pacer_drain_ipc(am64_r5f_pacer_t *p, uint64_t now_ns);

/* Execute one pacing iteration:
 *   - Syncs live bitrate/control settings from A53 IPC header
 *   - Drains IPC rings into TCM staging
 *   - Drops stale disposable frames exceeding max_age_us
 *   - Preempts normal/disposable packets whenever hi-priority keyframes are queued
 *   - Waits (if blocking_wait=true) until hardware GTC/IEP reaches next_tx_ns
 *   - Encodes COBS + CRC16 wire frame (zero-alloc) and invokes hw.tx_wire_frame()
 *   - Updates live telemetry + p99 jitter in shared IPC header */
am64_r5f_step_res_t am64_r5f_pacer_step(am64_r5f_pacer_t *p, bool blocking_wait);

/* Flush TCM telemetry & p99 jitter summary into shared IPC header. */
void am64_r5f_pacer_flush_telemetry(am64_r5f_pacer_t *p, uint64_t now_ns);

/* Compute integer p99 jitter (ns) from histogram (zero floating-point). */
uint32_t am64_r5f_pacer_compute_p99_ns(const am64_r5f_pacer_t *p);

#ifdef __cplusplus
}
#endif

#endif /* AM64_R5F_PACER_H */
