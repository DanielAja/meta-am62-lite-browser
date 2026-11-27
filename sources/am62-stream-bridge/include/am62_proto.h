/*
 * am62_proto.h - Ultra-compact 12-byte binary framing & telemetry protocol
 *
 * Replaces 40-60+ byte IP/UDP/RTP/SRTP/WebRTC/HTTP framing over the constrained
 * AM64 <-> AM62 PPD bridge with a 12-byte packed header:
 *   - Supports systematic (uncoded) source packets + SW-RLNC coded repair packets
 *   - Carries H.264 NAL priority/reference flags for rate-distortion frame shedding
 *   - Includes a 12-byte reverse telemetry packet (AM62 -> AM64) for closed-loop
 *     congestion & memory-pressure adaptation.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_PROTO_H
#define AM62_PROTO_H

#include <stdint.h>

#define AM62_PROTO_MAGIC       0xA6u
#define AM62_PROTO_VERSION     1u
#define AM62_MAX_PAYLOAD       1360u /* Fits cleanly inside PPP/PPD 1492/1500 MTU */

/* Packet type bits in flags */
#define AM62_PKT_SYSTEMATIC    0x00u /* Uncoded source symbol */
#define AM62_PKT_REPAIR        0x01u /* SW-RLNC GF(2^8) linear combination */
#define AM62_PKT_TELEMETRY     0x02u /* Reverse AM62 -> AM64 health feedback */

/* Video priority bits in flags (for AM64 adaptive shedding) */
#define AM62_FLAG_KEYFRAME     0x04u /* IDR / SPS / PPS (highest priority) */
#define AM62_FLAG_REF_FRAME    0x08u /* Reference P-frame (nal_ref_idc > 0) */
#define AM62_FLAG_FRAME_START  0x10u /* First packet of an Access Unit */
#define AM62_FLAG_FRAME_END    0x20u /* Last packet of an Access Unit */

/* 12-byte forward data/repair header (network byte order on wire) */
typedef struct __attribute__((packed)) {
    uint8_t  magic_ver;     /* High nibble: 0xA, Low nibble: version (1) */
    uint8_t  flags;         /* PKT type + KEYFRAME / REF / START / END */
    uint16_t payload_len;   /* Valid bytes in payload (<= AM62_MAX_PAYLOAD) */
    uint32_t sym_id;        /* Systematic symbol ID (or window_end for repair) */
    uint16_t win_base_off;  /* Repair: window_len = win_base_off; Sys: frame_id_lo */
    uint16_t seed_or_ts;    /* Repair: PRNG coeff seed (GF(2^8)); Sys: pts_ms_lo */
} am62_pkt_hdr_t;

/* 12-byte reverse telemetry packet (AM62 -> AM64, sent every ~100 ms) */
typedef struct __attribute__((packed)) {
    uint8_t  magic_ver;     /* (AM62_PROTO_MAGIC & 0xF0) | AM62_PROTO_VERSION */
    uint8_t  flags;         /* AM62_PKT_TELEMETRY */
    uint16_t loss_permille; /* Measured packet loss (0..1000) */
    uint32_t last_ack_sym;  /* Highest contiguous in-order symbol delivered */
    uint16_t decode_ms_x10; /* EWMA frame decode time in 0.1 ms units */
    uint16_t free_ram_mb;   /* Available RAM on AM62 (MB) */
} am62_telemetry_t;

#define AM62_HDR_MAKE_MAGIC() ((uint8_t)((AM62_PROTO_MAGIC & 0xF0u) | (AM62_PROTO_VERSION & 0x0Fu)))

#endif /* AM62_PROTO_H */
