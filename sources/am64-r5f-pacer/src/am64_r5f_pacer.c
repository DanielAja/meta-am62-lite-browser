/*
 * am64_r5f_pacer.c - Sub-microsecond TI AM64x Cortex-R5F / PRU-ICSSG Hardware Pacer
 *
 * Strictly integer fixed-point implementation (zero float/double instructions)
 * for hard real-time determinism on 800 MHz ARMv7-R Cortex-R5F.
 *
 * SPDX-License-Identifier: MIT
 */

#include "am64_r5f_pacer.h"

#include <string.h>

/* --------------------------------------------------------------------------
 * Precomputed 256-entry CRC16-CCITT table (poly 0x1021, MSB-first, 512 B)
 * -------------------------------------------------------------------------- */
static const uint16_t k_crc16_ccitt_tbl[256] = {
    0x0000u, 0x1021u, 0x2042u, 0x3063u, 0x4084u, 0x50A5u, 0x60C6u, 0x70E7u,
    0x8108u, 0x9129u, 0xA14Au, 0xB16Bu, 0xC18Cu, 0xD1ADu, 0xE1CEu, 0xF1EFu,
    0x1231u, 0x0210u, 0x3273u, 0x2252u, 0x52B5u, 0x4294u, 0x72F7u, 0x62D6u,
    0x9339u, 0x8318u, 0xB37Bu, 0xA35Au, 0xD3BDu, 0xC39Cu, 0xF3FFu, 0xE3DEu,
    0x2462u, 0x3443u, 0x0420u, 0x1401u, 0x64E6u, 0x74C7u, 0x44A4u, 0x5485u,
    0xA56Au, 0xB54Bu, 0x8528u, 0x9509u, 0xE5EEu, 0xF5CFu, 0xC5ACu, 0xD58Du,
    0x3653u, 0x2672u, 0x1611u, 0x0630u, 0x76D7u, 0x66F6u, 0x5695u, 0x46B4u,
    0xB75Bu, 0xA77Au, 0x9719u, 0x8738u, 0xF7DFu, 0xE7FEu, 0xD79Du, 0xC7BCu,
    0x48C4u, 0x58E5u, 0x6886u, 0x78A7u, 0x0840u, 0x1861u, 0x2802u, 0x3823u,
    0xC9CCu, 0xD9EDu, 0xE98Eu, 0xF9AFu, 0x8948u, 0x9969u, 0xA90Au, 0xB92Bu,
    0x5AF5u, 0x4AD4u, 0x7AB7u, 0x6A96u, 0x1A71u, 0x0A50u, 0x3A33u, 0x2A12u,
    0xDBFDu, 0xCBDCu, 0xFBBFu, 0xEB9Eu, 0x9B79u, 0x8B58u, 0xBB3Bu, 0xAB1Au,
    0x6CA6u, 0x7C87u, 0x4CE4u, 0x5CC5u, 0x2C22u, 0x3C03u, 0x0C60u, 0x1C41u,
    0xEDAEu, 0xFD8Fu, 0xCDECu, 0xDDCDu, 0xAD2Au, 0xBD0Bu, 0x8D68u, 0x9D49u,
    0x7E97u, 0x6EB6u, 0x5ED5u, 0x4EF4u, 0x3E13u, 0x2E32u, 0x1E51u, 0x0E70u,
    0xFF9Fu, 0xEFBEu, 0xDFDDu, 0xCFFCu, 0xBF1Bu, 0xAF3Au, 0x9F59u, 0x8F78u,
    0x9188u, 0x81A9u, 0xB1CAu, 0xA1EBu, 0xD10Cu, 0xC12Du, 0xF14Eu, 0xE16Fu,
    0x1080u, 0x00A1u, 0x30C2u, 0x20E3u, 0x5004u, 0x4025u, 0x7046u, 0x6067u,
    0x83B9u, 0x9398u, 0xA3FBu, 0xB3DAu, 0xC33Du, 0xD31Cu, 0xE37Fu, 0xF35Eu,
    0x02B1u, 0x1290u, 0x22F3u, 0x32D2u, 0x4235u, 0x5214u, 0x6277u, 0x7256u,
    0xB5EAu, 0xA5CBu, 0x95A8u, 0x8589u, 0xF56Eu, 0xE54Fu, 0xD52Cu, 0xC50Du,
    0x34E2u, 0x24C3u, 0x14A0u, 0x0481u, 0x7466u, 0x6447u, 0x5424u, 0x4405u,
    0xA7DBu, 0xB7FAu, 0x8799u, 0x97B8u, 0xE75Fu, 0xF77Eu, 0xC71Du, 0xD73Cu,
    0x26D3u, 0x36F2u, 0x0691u, 0x16B0u, 0x6657u, 0x7676u, 0x4615u, 0x5634u,
    0xD94Cu, 0xC96Du, 0xF90Eu, 0xE92Fu, 0x99C8u, 0x89E9u, 0xB98Au, 0xA9ABu,
    0x5844u, 0x4865u, 0x7806u, 0x6827u, 0x18C0u, 0x08E1u, 0x3882u, 0x28A3u,
    0xCB7Du, 0xDB5Cu, 0xEB3Fu, 0xFB1Eu, 0x8BF9u, 0x9BD8u, 0xABBBu, 0xBB9Au,
    0x4A75u, 0x5A54u, 0x6A37u, 0x7A16u, 0x0AF1u, 0x1AD0u, 0x2AB3u, 0x3A92u,
    0xFD2Eu, 0xED0Fu, 0xDD6Cu, 0xCD4Du, 0xBDAAu, 0xAD8Bu, 0x9DE8u, 0x8DC9u,
    0x7C26u, 0x6C07u, 0x5C64u, 0x4C45u, 0x3CA2u, 0x2C83u, 0x1CE0u, 0x0CC1u,
    0xEF1Fu, 0xFF3Eu, 0xCF5Du, 0xDF7Cu, 0xAF9Bu, 0xBFBAu, 0x8FD9u, 0x9FF8u,
    0x6E17u, 0x7E36u, 0x4E55u, 0x5E74u, 0x2E93u, 0x3EB2u, 0x0ED1u, 0x1EF0u,
};

/* --------------------------------------------------------------------------
 * Integer-only hardware counter conversions (no floating-point, no 64-bit overflow)
 * -------------------------------------------------------------------------- */
uint64_t am64_r5f_ticks_to_ns(uint64_t ticks, uint32_t freq_hz) {
    if (freq_hz == 200000000u) {
        return ticks * 5ull;
    }
    if (freq_hz == 250000000u) {
        return ticks << 2;
    }
    if (freq_hz == 0u) {
        return ticks;
    }
    uint64_t sec = ticks / (uint64_t)freq_hz;
    uint64_t rem = ticks % (uint64_t)freq_hz;
    return sec * 1000000000ull + (rem * 1000000000ull) / (uint64_t)freq_hz;
}

uint64_t am64_r5f_ns_to_ticks(uint64_t ns, uint32_t freq_hz) {
    if (freq_hz == 200000000u) {
        return (ns + 4ull) / 5ull; /* Ceil so we never wake up early */
    }
    if (freq_hz == 250000000u) {
        return (ns + 3ull) >> 2;
    }
    if (freq_hz == 0u) {
        return ns;
    }
    uint64_t sec = ns / 1000000000ull;
    uint64_t rem = ns % 1000000000ull;
    return sec * (uint64_t)freq_hz +
           (rem * (uint64_t)freq_hz + 999999999ull) / 1000000000ull;
}

/* --------------------------------------------------------------------------
 * Fast CRC16-CCITT (4x unrolled) + Single-Pass Zero-Alloc COBS Wire Framer
 * -------------------------------------------------------------------------- */
uint16_t am64_r5f_crc16_ccitt(const uint8_t *data, size_t len) {
    uint16_t crc = 0xFFFFu;
    size_t i = 0u;

    while (i + 4u <= len) {
        crc = (uint16_t)((crc << 8) ^ k_crc16_ccitt_tbl[((crc >> 8) ^ data[i]) & 0xFFu]);
        crc = (uint16_t)((crc << 8) ^ k_crc16_ccitt_tbl[((crc >> 8) ^ data[i + 1u]) & 0xFFu]);
        crc = (uint16_t)((crc << 8) ^ k_crc16_ccitt_tbl[((crc >> 8) ^ data[i + 2u]) & 0xFFu]);
        crc = (uint16_t)((crc << 8) ^ k_crc16_ccitt_tbl[((crc >> 8) ^ data[i + 3u]) & 0xFFu]);
        i += 4u;
    }
    while (i < len) {
        crc = (uint16_t)((crc << 8) ^ k_crc16_ccitt_tbl[((crc >> 8) ^ data[i]) & 0xFFu]);
        i++;
    }
    return crc;
}

#define COBS_EMIT_BYTE(byte_val, wp, code_p, code_var) \
    do {                                               \
        uint8_t _b = (byte_val);                       \
        if (_b == 0u) {                                \
            *(code_p) = (code_var);                    \
            (code_p) = (wp)++;                         \
            (code_var) = 1u;                           \
        } else {                                       \
            *(wp)++ = _b;                              \
            if (++(code_var) == 0xFFu) {               \
                *(code_p) = 0xFFu;                     \
                (code_p) = (wp)++;                     \
                (code_var) = 1u;                       \
            }                                          \
        }                                              \
    } while (0)

size_t am64_r5f_cobs_crc16_encode(const uint8_t *src, size_t src_len,
                                  uint8_t *dst, size_t dst_cap) {
    if (dst == NULL || (src_len > 0u && src == NULL)) {
        return 0u;
    }

    const size_t raw_len = src_len + 2u; /* payload + 2 B big-endian CRC16 */
    const size_t max_out = raw_len + (raw_len / 254u) + 2u; /* COBS overhead + 0x00 delim */
    if (dst_cap < max_out) {
        return 0u;
    }

    uint16_t crc = 0xFFFFu;
    uint8_t *code_p = dst;
    uint8_t *wp = dst + 1u;
    uint8_t code = 1u;

    /* Single-pass fused CRC16 update + register-resident COBS stuffing over payload */
    for (size_t i = 0u; i < src_len; i++) {
        uint8_t b = src[i];
        crc = (uint16_t)((crc << 8) ^ k_crc16_ccitt_tbl[((crc >> 8) ^ b) & 0xFFu]);
        COBS_EMIT_BYTE(b, wp, code_p, code);
    }

    /* Append big-endian CRC16-CCITT bytes directly into the same COBS stream */
    COBS_EMIT_BYTE((uint8_t)(crc >> 8), wp, code_p, code);
    COBS_EMIT_BYTE((uint8_t)(crc & 0xFFu), wp, code_p, code);

    /* Close final COBS code block and terminate wire frame with 0x00 delimiter */
    *code_p = code;
    *wp++ = 0x00u;

    return (size_t)(wp - dst);
}

#undef COBS_EMIT_BYTE

int am64_r5f_cobs_crc16_decode(const uint8_t *frame, size_t frame_len,
                               uint8_t *dst, size_t dst_cap) {
    if (frame == NULL || dst == NULL || frame_len < 3u) {
        return -1;
    }

    /* Strip trailing 0x00 frame delimiter if present */
    size_t body_len = frame_len;
    if (frame[body_len - 1u] == 0x00u) {
        body_len--;
    }
    if (body_len < 3u) {
        return -1;
    }

    /* Decode into scratch/dst; last 2 decoded bytes are CRC16-CCITT */
    uint8_t tmp[AM64_R5F_MAX_PKT_BYTES + 2u];
    size_t out_len = 0u;
    size_t read_idx = 0u;

    while (read_idx < body_len) {
        uint8_t code = frame[read_idx++];
        if (code == 0u) {
            return -1; /* Unexpected 0x00 inside COBS body */
        }
        size_t copy_len = (size_t)(code - 1u);
        if (read_idx + copy_len > body_len) {
            return -1; /* Truncated COBS block */
        }
        if (out_len + copy_len > sizeof(tmp)) {
            return -1;
        }
        for (size_t i = 0u; i < copy_len; i++) {
            uint8_t b = frame[read_idx++];
            if (b == 0u) {
                return -1;
            }
            tmp[out_len++] = b;
        }
        if (code < 0xFFu && read_idx < body_len) {
            if (out_len >= sizeof(tmp)) {
                return -1;
            }
            tmp[out_len++] = 0x00u;
        }
    }

    if (out_len < 2u) {
        return -1;
    }

    size_t payload_len = out_len - 2u;
    if (payload_len > dst_cap) {
        return -1;
    }

    uint16_t rx_crc = (uint16_t)(((uint16_t)tmp[payload_len] << 8) | tmp[payload_len + 1u]);
    uint16_t calc_crc = am64_r5f_crc16_ccitt(tmp, payload_len);
    if (rx_crc != calc_crc) {
        return -1;
    }

    if (payload_len > 0u) {
        memcpy(dst, tmp, payload_len);
    }
    return (int)payload_len;
}

/* --------------------------------------------------------------------------
 * Jitter histogram helpers (piecewise-linear, integer-only p99)
 *   Buckets  0..31:   0..310 ns   (10 ns steps)
 *   Buckets 32..47: 320..1920 ns  (100 ns steps)
 *   Buckets 48..62: 2000..32000 ns (2000 ns steps)
 *   Bucket  63:     >= 32000 ns
 * -------------------------------------------------------------------------- */
static uint32_t jitter_to_bucket(uint32_t jitter_ns) {
    if (jitter_ns < 320u) {
        return jitter_ns / 10u;
    }
    if (jitter_ns < 1920u) {
        return 32u + (jitter_ns - 320u) / 100u;
    }
    if (jitter_ns < 32000u) {
        return 48u + (jitter_ns - 1920u) / 2000u;
    }
    return AM64_R5F_JITTER_BUCKETS - 1u;
}

static uint32_t bucket_to_upper_ns(uint32_t b) {
    if (b < 32u) {
        return (b + 1u) * 10u;
    }
    if (b < 48u) {
        return 320u + (b - 31u) * 100u;
    }
    if (b < 63u) {
        return 1920u + (b - 47u) * 2000u;
    }
    return 32000u;
}

static void record_jitter(am64_r5f_pacer_t *p, uint32_t jitter_ns) {
    p->jitter_samples++;
    p->total_jitter_ns += (uint64_t)jitter_ns;
    if (jitter_ns > p->max_jitter_ns) {
        p->max_jitter_ns = jitter_ns;
    }
    uint32_t b = jitter_to_bucket(jitter_ns);
    if (p->jitter_hist[b] < UINT32_MAX) {
        p->jitter_hist[b]++;
    }
}

uint32_t am64_r5f_pacer_compute_p99_ns(const am64_r5f_pacer_t *p) {
    if (p->jitter_samples == 0ull) {
        return 0u;
    }
    /* Integer ceil(0.99 * N) without floating-point */
    uint64_t target = (p->jitter_samples * 99ull + 99ull) / 100ull;
    uint64_t acc = 0ull;
    for (uint32_t b = 0u; b < AM64_R5F_JITTER_BUCKETS; b++) {
        acc += (uint64_t)p->jitter_hist[b];
        if (acc >= target) {
            uint32_t upper = bucket_to_upper_ns(b);
            return (upper > p->max_jitter_ns) ? p->max_jitter_ns : upper;
        }
    }
    return p->max_jitter_ns;
}

/* --------------------------------------------------------------------------
 * TCM staging queue helpers
 * -------------------------------------------------------------------------- */
static inline bool is_keyframe_slot(const am64_r5f_slot_t *s) {
    return ((s->flags & AM62_FLAG_KEYFRAME) != 0u) ||
           (s->priority == AM64_R5F_PRIO_CRITICAL);
}

static inline bool is_disposable_slot(const am64_r5f_slot_t *s) {
    if ((s->flags & (AM62_FLAG_KEYFRAME | AM62_FLAG_REF_FRAME)) != 0u) {
        return false;
    }
    if ((s->flags & AM64_R5F_FLAG_DISPOSABLE) != 0u ||
        s->priority >= AM64_R5F_PRIO_DISPOSABLE) {
        return true;
    }
    /* Non-keyframe, non-ref packets with an explicit expiry budget are disposable */
    return (s->max_age_us > 0u);
}

static inline bool is_slot_stale(const am64_r5f_pacer_t *p,
                                 const am64_r5f_slot_t *s,
                                 uint64_t now_ns) {
    if (!is_disposable_slot(s)) {
        return false;
    }
    uint32_t budget_us = (s->max_age_us > 0u) ? s->max_age_us : p->default_max_age_us;
    if (budget_us == 0u || now_ns <= s->enqueue_ns) {
        return false;
    }
    uint64_t age_ns = now_ns - s->enqueue_ns;
    return age_ns > ((uint64_t)budget_us * 1000ull);
}

static inline uint32_t tcm_hi_count(const am64_r5f_pacer_t *p) {
    return (p->hi_tail - p->hi_head) & (AM64_R5F_TCM_HI_SLOTS - 1u);
}

static inline uint32_t tcm_lo_count(const am64_r5f_pacer_t *p) {
    return (p->lo_tail - p->lo_head) & (AM64_R5F_TCM_LO_SLOTS - 1u);
}

static inline bool tcm_hi_full(const am64_r5f_pacer_t *p) {
    return ((p->hi_tail + 1u) & (AM64_R5F_TCM_HI_SLOTS - 1u)) == p->hi_head;
}

static inline bool tcm_lo_full(const am64_r5f_pacer_t *p) {
    return ((p->lo_tail + 1u) & (AM64_R5F_TCM_LO_SLOTS - 1u)) == p->lo_head;
}

/* --------------------------------------------------------------------------
 * Pacer initialization, telemetry flush, and main deterministic step
 * -------------------------------------------------------------------------- */
void am64_r5f_pacer_reset_stats(am64_r5f_pacer_t *p) {
    p->pkts_paced         = 0ull;
    p->pkts_hi_preempt    = 0ull;
    p->pkts_stale_dropped = 0ull;
    p->bytes_framed       = 0ull;
    p->bytes_payload      = 0ull;
    p->crc_frames_emitted = 0ull;
    p->total_jitter_ns    = 0ull;
    p->jitter_samples     = 0ull;
    p->max_jitter_ns      = 0u;
    p->p99_jitter_ns      = 0u;
    p->tx_err_count       = 0u;
    memset(p->jitter_hist, 0, sizeof(p->jitter_hist));

    if (p->shm != NULL) {
        am64_r5f_pacer_flush_telemetry(p, 0ull);
    }
}

void am64_r5f_pacer_init(am64_r5f_pacer_t *p,
                         am64_r5f_ipc_shm_t *shm,
                         const am64_r5f_hw_ops_t *hw) {
    memset(p, 0, sizeof(*p));
    p->shm = shm;
    p->hw  = *hw;

    if (p->hw.counter_freq_hz == 0u) {
        p->hw.counter_freq_hz = 200000000u;
    }

    if (shm != NULL) {
        uint32_t bps = am64_ipc_load_acquire_u32(&shm->ctrl.target_bps);
        p->active_target_bps  = (bps >= 10000u) ? bps : 10000000u;
        p->max_burst_bytes    = am64_ipc_load_relaxed_u32(&shm->ctrl.max_burst_bytes);
        p->default_max_age_us = am64_ipc_load_relaxed_u32(&shm->ctrl.default_max_age_us);
        am64_ipc_store_release_u32(&shm->telem.r5f_state, AM64_R5F_STATE_RUNNING);
        am64_r5f_pacer_flush_telemetry(p, 0ull);
    } else {
        p->active_target_bps = 10000000u;
    }
}

void am64_r5f_pacer_flush_telemetry(am64_r5f_pacer_t *p, uint64_t now_ns) {
    am64_r5f_ipc_shm_t *shm = p->shm;
    if (shm == NULL) {
        return;
    }

    p->p99_jitter_ns = am64_r5f_pacer_compute_p99_ns(p);
    uint32_t mean_ns = (p->jitter_samples > 0ull)
                           ? (uint32_t)(p->total_jitter_ns / p->jitter_samples)
                           : 0u;

    am64_ipc_store_relaxed_u64(&shm->telem.pkts_paced, p->pkts_paced);
    am64_ipc_store_relaxed_u64(&shm->telem.pkts_hi_preempt, p->pkts_hi_preempt);
    am64_ipc_store_relaxed_u64(&shm->telem.pkts_stale_dropped, p->pkts_stale_dropped);
    am64_ipc_store_relaxed_u64(&shm->telem.bytes_framed, p->bytes_framed);
    am64_ipc_store_relaxed_u64(&shm->telem.bytes_payload, p->bytes_payload);
    am64_ipc_store_relaxed_u32(&shm->telem.p99_jitter_ns, p->p99_jitter_ns);
    am64_ipc_store_relaxed_u32(&shm->telem.max_jitter_ns, p->max_jitter_ns);
    am64_ipc_store_relaxed_u32(&shm->telem.mean_jitter_ns, mean_ns);
    am64_ipc_store_relaxed_u32(&shm->telem.active_target_bps, p->active_target_bps);

    am64_ipc_store_relaxed_u64(&shm->diag.last_tx_ns, now_ns);
    am64_ipc_store_relaxed_u64(&shm->diag.total_jitter_ns, p->total_jitter_ns);
    am64_ipc_store_relaxed_u64(&shm->diag.jitter_samples, p->jitter_samples);
    am64_ipc_store_relaxed_u64(&shm->diag.crc_frames_emitted, p->crc_frames_emitted);
    am64_ipc_store_relaxed_u32(&shm->diag.tcm_hi_depth, tcm_hi_count(p));
    am64_ipc_store_relaxed_u32(&shm->diag.tcm_lo_depth, tcm_lo_count(p));
    am64_ipc_store_relaxed_u32(&shm->diag.tx_err_count, p->tx_err_count);

    p->r5f_heartbeat++;
    am64_ipc_store_release_u32(&shm->telem.r5f_heartbeat, p->r5f_heartbeat);
}

uint32_t am64_r5f_pacer_drain_ipc(am64_r5f_pacer_t *p, uint64_t now_ns) {
    if (p->shm == NULL) {
        return 0u;
    }

    uint32_t drained = 0u;
    am64_r5f_slot_t tmp;

    /* 1. Drain express high-priority IPC ring first into TCM hi_q */
    while (!tcm_hi_full(p) && am64_r5f_ipc_pop_hi(p->shm, &tmp)) {
        p->hi_q[p->hi_tail] = tmp;
        p->hi_tail = (p->hi_tail + 1u) & (AM64_R5F_TCM_HI_SLOTS - 1u);
        drained++;
    }

    /* 2. Drain normal IPC ring into TCM lo_q, promoting any AM62_FLAG_KEYFRAME
     *    packets into hi_q and dropping already-stale disposable frames immediately. */
    while (!tcm_lo_full(p) && am64_r5f_ipc_pop_lo(p->shm, &tmp)) {
        if (is_keyframe_slot(&tmp) && !tcm_hi_full(p)) {
            p->hi_q[p->hi_tail] = tmp;
            p->hi_tail = (p->hi_tail + 1u) & (AM64_R5F_TCM_HI_SLOTS - 1u);
            drained++;
            continue;
        }
        if (is_slot_stale(p, &tmp, now_ns)) {
            p->pkts_stale_dropped++;
            continue;
        }
        p->lo_q[p->lo_tail] = tmp;
        p->lo_tail = (p->lo_tail + 1u) & (AM64_R5F_TCM_LO_SLOTS - 1u);
        drained++;
    }

    return drained;
}

static void sync_ctrl_from_a53(am64_r5f_pacer_t *p) {
    if (p->shm == NULL) {
        return;
    }

    uint32_t ctrl_flags = am64_ipc_load_acquire_u32(&p->shm->ctrl.control_flags);
    if ((ctrl_flags & AM64_R5F_CTRL_RESET_STATS) != 0u) {
        am64_r5f_pacer_reset_stats(p);
        am64_ipc_store_release_u32(&p->shm->ctrl.control_flags,
                                   ctrl_flags & ~AM64_R5F_CTRL_RESET_STATS);
    }

    uint32_t new_bps = am64_ipc_load_relaxed_u32(&p->shm->ctrl.target_bps);
    if (new_bps >= 10000u && new_bps != p->active_target_bps) {
        p->active_target_bps = new_bps;
        if (p->frac_rem >= (uint64_t)new_bps) {
            p->frac_rem = 0ull;
        }
    }

    p->max_burst_bytes    = am64_ipc_load_relaxed_u32(&p->shm->ctrl.max_burst_bytes);
    p->default_max_age_us = am64_ipc_load_relaxed_u32(&p->shm->ctrl.default_max_age_us);
}

am64_r5f_step_res_t am64_r5f_pacer_step(am64_r5f_pacer_t *p, bool blocking_wait) {
    sync_ctrl_from_a53(p);

    uint64_t now_ticks = p->hw.read_counter_ticks(p->hw.ctx);
    uint64_t now_ns    = am64_r5f_ticks_to_ns(now_ticks, p->hw.counter_freq_hz);

    uint64_t drops_before = p->pkts_stale_dropped;
    am64_r5f_pacer_drain_ipc(p, now_ns);

    /* Select next candidate packet: ALWAYS preempt lo_q if hi_q has a keyframe */
    am64_r5f_slot_t *slot = NULL;
    bool from_hi = false;

    if (p->hi_head != p->hi_tail) {
        slot = &p->hi_q[p->hi_head];
        from_hi = true;
    } else {
        /* Evict any stale disposable packets sitting at the head of lo_q */
        while (p->lo_head != p->lo_tail) {
            am64_r5f_slot_t *cand = &p->lo_q[p->lo_head];
            if (is_slot_stale(p, cand, now_ns)) {
                p->lo_head = (p->lo_head + 1u) & (AM64_R5F_TCM_LO_SLOTS - 1u);
                p->pkts_stale_dropped++;
                continue;
            }
            slot = cand;
            break;
        }
    }

    if (slot == NULL) {
        if (p->pkts_stale_dropped > drops_before) {
            am64_r5f_pacer_flush_telemetry(p, now_ns);
            return AM64_PACER_DROPPED;
        }
        return AM64_PACER_IDLE;
    }

    /* Frame packet in TCM BEFORE waiting for the exact hardware TX deadline so
     * COBS+CRC16 compute time is completely hidden behind the inter-packet gap! */
    uint32_t ctrl_flags = (p->shm != NULL)
                              ? am64_ipc_load_relaxed_u32(&p->shm->ctrl.control_flags)
                              : AM64_R5F_CTRL_COBS_FRAMING;
    const uint8_t *tx_ptr = slot->data;
    uint32_t tx_len = slot->payload_len;
    bool framed_cobs = false;

    if ((ctrl_flags & AM64_R5F_CTRL_COBS_FRAMING) != 0u) {
        size_t enc_len = am64_r5f_cobs_crc16_encode(slot->data, slot->payload_len,
                                                    p->wire_buf, sizeof(p->wire_buf));
        if (enc_len == 0u) {
            /* Invalid payload length; drop slot cleanly */
            if (from_hi) {
                p->hi_head = (p->hi_head + 1u) & (AM64_R5F_TCM_HI_SLOTS - 1u);
            } else {
                p->lo_head = (p->lo_head + 1u) & (AM64_R5F_TCM_LO_SLOTS - 1u);
            }
            p->tx_err_count++;
            return AM64_PACER_TX_ERR;
        }
        tx_ptr = p->wire_buf;
        tx_len = (uint32_t)enc_len;
        framed_cobs = true;
    }

    /* Refresh hardware clock after framing to compute exact remaining wait */
    now_ticks = p->hw.read_counter_ticks(p->hw.ctx);
    now_ns    = am64_r5f_ticks_to_ns(now_ticks, p->hw.counter_freq_hz);

    if (!p->pace_initialized) {
        p->next_tx_ns = now_ns;
        p->pace_initialized = true;
    }

    /* Token-bucket burst credit cap: prevent post-idle packet storms */
    uint64_t max_credit_ns = ((uint64_t)p->max_burst_bytes * 8000000000ull) /
                             (uint64_t)p->active_target_bps;
    if (now_ns > p->next_tx_ns + max_credit_ns) {
        p->next_tx_ns = now_ns - max_credit_ns;
    }

    /* Enforce exact hardware counter departure deadline */
    bool waited = false;
    uint64_t scheduled_ns = p->next_tx_ns;
    if (now_ns < scheduled_ns) {
        if (!blocking_wait) {
            return AM64_PACER_WAIT;
        }
        uint64_t target_ticks = am64_r5f_ns_to_ticks(scheduled_ns, p->hw.counter_freq_hz);
        now_ticks = p->hw.wait_until_ticks(p->hw.ctx, target_ticks);
        now_ns    = am64_r5f_ticks_to_ns(now_ticks, p->hw.counter_freq_hz);
        waited = true;

        /* Re-check stale expiry after waiting in case a disposable frame timed out */
        if (!from_hi && is_slot_stale(p, slot, now_ns)) {
            p->lo_head = (p->lo_head + 1u) & (AM64_R5F_TCM_LO_SLOTS - 1u);
            p->pkts_stale_dropped++;
            am64_r5f_pacer_flush_telemetry(p, now_ns);
            return AM64_PACER_DROPPED;
        }
    }

    /* Measure departure jitter relative to scheduled_ns */
    uint32_t jitter_ns = 0u;
    if (waited && now_ns > scheduled_ns) {
        uint64_t diff = now_ns - scheduled_ns;
        jitter_ns = (diff > UINT32_MAX) ? UINT32_MAX : (uint32_t)diff;
    }

    /* Emit wire frame via hardware DMA / UART / SPI hook */
    int rc = p->hw.tx_wire_frame(p->hw.ctx, tx_ptr, tx_len, slot->flags);
    if (rc < 0) {
        p->tx_err_count++;
        am64_r5f_pacer_flush_telemetry(p, now_ns);
        return AM64_PACER_TX_ERR;
    }

    /* Advance exact integer fixed-point departure deadline (zero rounding drift) */
    uint64_t num      = (uint64_t)tx_len * 8000000000ull + p->frac_rem;
    uint64_t delta_ns = num / (uint64_t)p->active_target_bps;
    p->frac_rem       = num % (uint64_t)p->active_target_bps;
    p->next_tx_ns    += delta_ns;

    /* Consume slot from TCM queue */
    uint16_t raw_len = slot->payload_len;
    if (from_hi) {
        p->hi_head = (p->hi_head + 1u) & (AM64_R5F_TCM_HI_SLOTS - 1u);
        p->pkts_hi_preempt++;
    } else {
        p->lo_head = (p->lo_head + 1u) & (AM64_R5F_TCM_LO_SLOTS - 1u);
    }

    /* Update telemetry counters */
    p->pkts_paced++;
    p->bytes_payload += (uint64_t)raw_len;
    p->bytes_framed  += (uint64_t)tx_len;
    if (framed_cobs) {
        p->crc_frames_emitted++;
    }
    record_jitter(p, jitter_ns);

    if (p->shm != NULL) {
        am64_ipc_store_relaxed_u32(&p->shm->diag.last_frame_bytes, tx_len);
        /* Flush full telemetry + p99 every 16 packets or on high-priority bypass */
        if (from_hi || (p->pkts_paced & 0x0Fu) == 0ull ||
            (p->hi_head == p->hi_tail && p->lo_head == p->lo_tail)) {
            am64_r5f_pacer_flush_telemetry(p, now_ns);
        }
    }

    return AM64_PACER_SENT;
}
