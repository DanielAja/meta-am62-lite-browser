/*
 * am62_congestion.h - Lyapunov Drift-Plus-Penalty + CoDel + GCC Trendline
 *                     + DPB-Safe H.264 NAL Shedder & UEP Controller
 *
 * Designed to run on TI AM64x (Cortex-A53 or Cortex-R5F) pacing video streams
 * across a bandwidth-constrained PPD/PPP bridge to the AM62x.
 *
 * Mathematical guarantees:
 *   1. Lyapunov closed-form pacing: R* = clip(V / (Q * dt) - 1/beta)
 *   2. CoDel sojourn-time AQM: prevents bufferbloat (target = 5 ms)
 *   3. GCC OLS trendline delay-gradient detector over N=20 samples
 *   4. DPB-safe priority shedding: drops H.264 nal_ref_idc == 0 units first
 *      (instant 35-50% rate cut with ZERO decoder reference corruption!)
 *   5. Unequal Error Protection (UEP): allocates higher SW-RLNC redundancy to
 *      SPS/PPS/IDR/T0 base reference frames than disposable temporal frames.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_CONGESTION_H
#define AM62_CONGESTION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AM62_NAL_PRIO_CRITICAL = 0, /* SPS, PPS, SEI recovery_point (never drop) */
    AM62_NAL_PRIO_IDR      = 1, /* IDR keyframe */
    AM62_NAL_PRIO_REF_BASE = 2, /* Reference P-frame (nal_ref_idc >= 2) */
    AM62_NAL_PRIO_REF_LOW  = 3, /* Lower-priority reference (nal_ref_idc == 1) */
    AM62_NAL_PRIO_DISPOSE  = 4  /* Disposable non-reference (nal_ref_idc == 0) */
} am62_nal_prio_t;

typedef enum {
    AM62_CC_NORMAL = 0,
    AM62_CC_OVERUSE = 1,
    AM62_CC_CONGESTED = 2
} am62_cc_state_t;

#define AM62_GCC_WIN 20u

typedef struct {
    /* Configuration */
    uint32_t min_bps;
    uint32_t max_bps;
    double   lyapunov_V;      /* Utility-vs-delay trade-off parameter */
    double   utility_beta;    /* Concave utility U(R) = log(1 + beta * R) */
    uint32_t codel_target_us; /* Default 5000 us (5 ms) */
    uint32_t codel_interval_us; /* Default 50000 us (50 ms) */

    /* Live pacing & queue state */
    uint32_t target_bps;
    uint32_t tx_queue_bytes;
    uint32_t am62_free_ram_mb;
    uint16_t am62_loss_permille;
    uint16_t am62_decode_ms_x10;

    /* CoDel sojourn tracker */
    bool     codel_dropping;
    uint64_t codel_first_above_us;
    uint64_t codel_drop_next_us;
    uint32_t codel_drop_count;

    /* GCC Trendline OLS estimator */
    double   acc_delay_ms;
    double   smooth_delay_ms;
    double   hist_t_ms[AM62_GCC_WIN];
    double   hist_d_ms[AM62_GCC_WIN];
    uint32_t hist_count;
    uint32_t hist_idx;
    double   trend_slope;
    double   overuse_thresh;

    am62_cc_state_t state;
    uint64_t shed_disposable_count;
    uint64_t shed_low_ref_count;
} am62_cc_t;

void am62_cc_init(am62_cc_t *cc, uint32_t min_bps, uint32_t max_bps);

/* Classify a raw H.264 Annex-B NAL unit (first byte after 00 00 01 start code). */
am62_nal_prio_t am62_h264_classify_nal(uint8_t nal_hdr);

/* Update GCC trendline with inter-arrival delay delta (ms) at timestamp now_ms. */
void am62_cc_on_delay_sample(am62_cc_t *cc, double now_ms, double inter_arrival_delta_ms);

/* Update from AM62 reverse telemetry packet. */
void am62_cc_on_telemetry(am62_cc_t *cc,
                          uint16_t loss_permille,
                          uint16_t decode_ms_x10,
                          uint16_t free_ram_mb);

/* Lyapunov Drift-Plus-Penalty closed-form bitrate update for queue depth Q (bytes)
 * and slot interval dt_sec (e.g., 1/30 s). Returns updated target_bps. */
uint32_t am62_cc_lyapunov_update(am62_cc_t *cc, uint32_t queue_bytes, double dt_sec);

/* Decide whether to enqueue or DPB-safely shed an incoming H.264 NAL unit,
 * given current TX queue sojourn time (us) and timestamp (us). */
bool am62_cc_should_send_nal(am62_cc_t *cc,
                             am62_nal_prio_t prio,
                             uint64_t now_us,
                             uint32_t sojourn_us);

/* Compute Unequal Error Protection (UEP) repair spacing k (emit 1 SW-RLNC repair
 * packet every k source packets; 0 means no repair for this priority class). */
uint32_t am62_cc_uep_repair_interval(const am62_cc_t *cc, am62_nal_prio_t prio);

/* Compute inter-packet pacing gap (microseconds) for a packet of pkt_bytes. */
uint32_t am62_cc_pace_delay_us(const am62_cc_t *cc, uint32_t pkt_bytes);

#ifdef __cplusplus
}
#endif

#endif /* AM62_CONGESTION_H */
