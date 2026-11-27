/*
 * am62_congestion.c - Lyapunov + CoDel + GCC Trendline + DPB-Safe NAL Shedder
 *
 * SPDX-License-Identifier: MIT
 */

#include "am62_congestion.h"

#include <math.h>
#include <string.h>

void am62_cc_init(am62_cc_t *cc, uint32_t min_bps, uint32_t max_bps) {
    memset(cc, 0, sizeof(*cc));
    cc->min_bps = min_bps ? min_bps : 500000u;    /* 500 kbps floor */
    cc->max_bps = max_bps ? max_bps : 6000000u;   /* 6 Mbps ceiling */
    if (cc->min_bps > cc->max_bps) {
        cc->min_bps = cc->max_bps;
    }
    cc->target_bps = (cc->min_bps + cc->max_bps) / 2u;

    /* Auto-calibrate Lyapunov V and utility beta to link capacity so:
     *   Q <= Q_target (10 ms @ max_bps) -> R* = max_bps (full utilization)
     *   Q = 2 * Q_target (20 ms)        -> R* ~ 0.43 * max_bps (smooth backoff)
     *   Q >= 4 * Q_target (40 ms)       -> R* = min_bps (hard anti-bufferbloat) */
    double r_max_Bps = (double)cc->max_bps / 8.0;
    double q_target_bytes = r_max_Bps * 0.010; /* 10 ms queue target */
    if (q_target_bytes < 2048.0) q_target_bytes = 2048.0;
    double dt_ref = 1.0 / 30.0;
    cc->utility_beta = 1.0 / (0.15 * r_max_Bps);
    cc->lyapunov_V   = q_target_bytes * dt_ref * (1.15 * r_max_Bps);
    cc->codel_target_us = 5000u;    /* 5 ms target sojourn */
    cc->codel_interval_us = 50000u; /* 50 ms observation window */
    cc->overuse_thresh = 12.5;
    cc->am62_free_ram_mb = 256u;
}

am62_nal_prio_t am62_h264_classify_nal(uint8_t nal_hdr) {
    uint8_t nal_ref_idc = (uint8_t)((nal_hdr >> 5) & 0x03u);
    uint8_t nal_type    = (uint8_t)(nal_hdr & 0x1Fu);

    /* SPS (7), PPS (8), SEI (6), AUD (9) */
    if (nal_type == 7u || nal_type == 8u || nal_type == 6u || nal_type == 9u) {
        return AM62_NAL_PRIO_CRITICAL;
    }
    /* IDR slice (5) */
    if (nal_type == 5u) {
        return AM62_NAL_PRIO_IDR;
    }
    /* Non-reference slice -> strictly DPB-safe to drop */
    if (nal_ref_idc == 0u) {
        return AM62_NAL_PRIO_DISPOSE;
    }
    if (nal_ref_idc == 1u) {
        return AM62_NAL_PRIO_REF_LOW;
    }
    return AM62_NAL_PRIO_REF_BASE;
}

void am62_cc_on_delay_sample(am62_cc_t *cc, double now_ms, double inter_arrival_delta_ms) {
    const double alpha = 0.9;
    cc->acc_delay_ms += inter_arrival_delta_ms;
    cc->smooth_delay_ms = alpha * cc->smooth_delay_ms + (1.0 - alpha) * cc->acc_delay_ms;

    cc->hist_t_ms[cc->hist_idx] = now_ms;
    cc->hist_d_ms[cc->hist_idx] = cc->smooth_delay_ms;
    cc->hist_idx = (cc->hist_idx + 1u) % AM62_GCC_WIN;
    if (cc->hist_count < AM62_GCC_WIN) {
        cc->hist_count++;
    }

    if (cc->hist_count < 6u) {
        return;
    }

    /* Ordinary Least Squares slope over sliding window */
    double mean_t = 0.0, mean_d = 0.0;
    for (uint32_t i = 0; i < cc->hist_count; i++) {
        mean_t += cc->hist_t_ms[i];
        mean_d += cc->hist_d_ms[i];
    }
    mean_t /= (double)cc->hist_count;
    mean_d /= (double)cc->hist_count;

    double num = 0.0, den = 0.0;
    for (uint32_t i = 0; i < cc->hist_count; i++) {
        double dt = cc->hist_t_ms[i] - mean_t;
        num += dt * (cc->hist_d_ms[i] - mean_d);
        den += dt * dt;
    }
    cc->trend_slope = (den > 1e-9) ? (num / den) * 1000.0 : 0.0; /* scaled */

    /* Adaptive overuse threshold (GCC draft): guard against giant single-sample
     * spikes blowing out overuse_thresh before overuse is sustained */
    double abs_m = fabs(cc->trend_slope);
    if (abs_m - cc->overuse_thresh <= 15.0) {
        double k_gamma = (abs_m < cc->overuse_thresh) ? 0.00018 : 0.01;
        cc->overuse_thresh += 10.0 * k_gamma * (abs_m - cc->overuse_thresh);
        if (cc->overuse_thresh < 6.0) cc->overuse_thresh = 6.0;
        if (cc->overuse_thresh > 60.0) cc->overuse_thresh = 60.0;
    }

    if (cc->trend_slope > cc->overuse_thresh) {
        cc->state = AM62_CC_OVERUSE;
        uint32_t cut = (uint32_t)((double)cc->target_bps * 0.85);
        cc->target_bps = cut < cc->min_bps ? cc->min_bps : cut;
    } else if (!cc->codel_dropping &&
               cc->am62_decode_ms_x10 <= 280u &&
               cc->am62_free_ram_mb >= 64u &&
               cc->trend_slope < cc->overuse_thresh * 0.5) {
        cc->state = AM62_CC_NORMAL;
    }
}

void am62_cc_on_telemetry(am62_cc_t *cc,
                          uint16_t loss_permille,
                          uint16_t decode_ms_x10,
                          uint16_t free_ram_mb) {
    cc->am62_loss_permille = loss_permille;
    cc->am62_decode_ms_x10 = decode_ms_x10;
    cc->am62_free_ram_mb = free_ram_mb;

    /* If AM62 decoder is falling behind (>28 ms/frame for 30 fps) or RAM < 64 MB,
     * back off target rate proactively before the AM62 drops frames. */
    if (decode_ms_x10 > 280u || free_ram_mb < 64u) {
        cc->state = AM62_CC_CONGESTED;
        uint32_t cut = (uint32_t)((double)cc->target_bps * 0.80);
        cc->target_bps = cut < cc->min_bps ? cc->min_bps : cut;
    } else if (!cc->codel_dropping && cc->state == AM62_CC_CONGESTED) {
        cc->state = AM62_CC_NORMAL;
    }
}

uint32_t am62_cc_lyapunov_update(am62_cc_t *cc, uint32_t queue_bytes, double dt_sec) {
    cc->tx_queue_bytes = queue_bytes;
    if (dt_sec <= 1e-6) {
        dt_sec = 1.0 / 30.0;
    }

    /* Closed-form Drift-Plus-Penalty optimum:
     *   min_{R} Q * R * dt - V * log(1 + beta * R)
     *   => R* = V / (Q * dt) - 1 / beta
     * Use a small queue floor (2048 B) to avoid division by zero on empty queue. */
    double q_eff = (queue_bytes > 2048u) ? (double)queue_bytes : 2048.0;
    double r_bytes_per_sec = (cc->lyapunov_V / (q_eff * dt_sec)) - (1.0 / cc->utility_beta);
    double r_bps = r_bytes_per_sec * 8.0;

    if (r_bps < (double)cc->min_bps) r_bps = (double)cc->min_bps;
    if (r_bps > (double)cc->max_bps) r_bps = (double)cc->max_bps;

    /* Never ramp bitrate UP while AM62 telemetry signals decode/RAM pressure or GCC overuse */
    bool rx_under_pressure = (cc->am62_decode_ms_x10 > 280u ||
                              cc->am62_free_ram_mb < 64u ||
                              cc->state == AM62_CC_OVERUSE);
    if (rx_under_pressure && r_bps > (double)cc->target_bps) {
        r_bps = (double)cc->target_bps;
    }

    /* Blend smoothly (75% previous / 25% Lyapunov target) to prevent oscillation */
    double blended = 0.75 * (double)cc->target_bps + 0.25 * r_bps;
    if (blended < (double)cc->min_bps) blended = (double)cc->min_bps;
    if (blended > (double)cc->max_bps) blended = (double)cc->max_bps;
    cc->target_bps = (uint32_t)blended;
    return cc->target_bps;
}

bool am62_cc_should_send_nal(am62_cc_t *cc,
                             am62_nal_prio_t prio,
                             uint64_t now_us,
                             uint32_t sojourn_us) {
    bool rx_under_pressure = (cc->am62_decode_ms_x10 > 280u || cc->am62_free_ram_mb < 64u);

    /* Update CoDel sojourn-time state machine */
    if (sojourn_us < cc->codel_target_us) {
        cc->codel_first_above_us = 0;
        cc->codel_dropping = false;
        cc->codel_drop_count = 0;
        if (cc->state == AM62_CC_CONGESTED && !rx_under_pressure) {
            cc->state = AM62_CC_NORMAL;
        }
    } else {
        if (cc->codel_first_above_us == 0) {
            cc->codel_first_above_us = now_us + cc->codel_interval_us;
        } else if (now_us >= cc->codel_first_above_us) {
            cc->codel_dropping = true;
            cc->state = AM62_CC_CONGESTED;
        }
    }

    /* Never drop SPS/PPS/SEI or IDR keyframes */
    if (prio <= AM62_NAL_PRIO_IDR) {
        return true;
    }

    /* Under CoDel congestion or GCC overuse, DPB-safely shed disposable frames first */
    if (prio == AM62_NAL_PRIO_DISPOSE) {
        if (cc->codel_dropping || cc->state == AM62_CC_OVERUSE ||
            cc->am62_decode_ms_x10 > 260u) {
            if (now_us >= cc->codel_drop_next_us) {
                cc->codel_drop_count++;
                double step = (double)cc->codel_interval_us /
                              sqrt((double)cc->codel_drop_count);
                cc->codel_drop_next_us = now_us + (uint64_t)step;
                cc->shed_disposable_count++;
                return false;
            }
        }
        return true;
    }

    /* Severe persistent congestion (>4x CoDel target): shed low-priority ref frames */
    if (prio == AM62_NAL_PRIO_REF_LOW &&
        cc->codel_dropping &&
        sojourn_us > (cc->codel_target_us * 4u)) {
        cc->shed_low_ref_count++;
        return false;
    }

    return true;
}

uint32_t am62_cc_uep_repair_interval(const am62_cc_t *cc, am62_nal_prio_t prio) {
    /* Adaptive baseline redundancy driven by measured AM62 packet loss */
    uint32_t loss = cc->am62_loss_permille;

    if (prio <= AM62_NAL_PRIO_IDR) {
        /* Highest protection: 1 repair per 2-3 source packets */
        return (loss > 50u) ? 2u : 3u;
    }
    if (prio == AM62_NAL_PRIO_REF_BASE) {
        /* Base reference layer: ~12-25% FEC depending on loss */
        if (loss > 80u) return 3u;
        if (loss > 20u) return 5u;
        return 8u;
    }
    if (prio == AM62_NAL_PRIO_REF_LOW) {
        return (loss > 30u) ? 8u : 12u;
    }
    /* Disposable non-reference frames: zero FEC overhead! */
    return 0u;
}

uint32_t am62_cc_pace_delay_us(const am62_cc_t *cc, uint32_t pkt_bytes) {
    /* Pace at 1.15x target_bps to absorb small jitter without micro-bursts */
    double pace_bps = (double)cc->target_bps * 1.15;
    if (pace_bps < 100000.0) {
        pace_bps = 100000.0;
    }
    double sec = ((double)pkt_bytes * 8.0) / pace_bps;
    return (uint32_t)(sec * 1e6);
}
