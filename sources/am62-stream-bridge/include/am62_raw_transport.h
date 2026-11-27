/*
 * am62_raw_transport.h - Zero-IP Raw COBS + CRC16-CCITT PPD Wire Framing
 *
 * Eliminates 44-48 B UDP/IP/PPP kernel overhead over raw serial, SPI, or L2
 * AM64 <-> AM62 PPD links:
 *   - 12-byte am62_pkt_hdr_t + 2-byte CRC16-CCITT (poly 0x1021) = 14-byte
 *     total protocol overhead before COBS zero-delimiter framing.
 *   - Single 0x00 frame boundary delimiter gives instant O(1) resynchronization
 *     across corrupted, dropped, or truncated bytes with zero heap allocation.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_RAW_TRANSPORT_H
#define AM62_RAW_TRANSPORT_H

#include "am62_proto.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Framing sizing constants */
#define AM62_RAW_CRC_LEN        2u
#define AM62_RAW_HDR_OVERHEAD   (sizeof(am62_pkt_hdr_t) + AM62_RAW_CRC_LEN) /* 14 bytes */
#define AM62_RAW_MAX_PAYLOAD    1440u /* Comfortably covers 12+1360=1372 and 1374-byte frames */
#define AM62_RAW_MAX_FRAME      (AM62_RAW_MAX_PAYLOAD + AM62_RAW_CRC_LEN)
/* COBS worst-case expansion: N + N/254 + 1 encoded bytes + 1 trailing 0x00 delimiter */
#define AM62_RAW_COBS_MAX_ENC(n) ((size_t)(n) + ((size_t)(n) / 254u) + 2u)
#define AM62_RAW_MAX_WIRE       AM62_RAW_COBS_MAX_ENC(AM62_RAW_MAX_FRAME)

/* Fast 256-entry table CRC16-CCITT (poly 0x1021, init 0xFFFF, no final XOR) */
uint16_t am62_crc16_ccitt_update(uint16_t crc, const uint8_t *data, size_t len);
uint16_t am62_crc16_ccitt(const uint8_t *data, size_t len);

/*
 * Raw COBS encode/decode (without trailing 0x00 delimiter).
 * Encode returns encoded byte count (>0) on success, 0 on capacity error.
 * Decode returns decoded byte count (>=0) on success, -1 on malformed COBS input.
 */
size_t am62_cobs_encode(const uint8_t *src, size_t src_len,
                        uint8_t *dst, size_t dst_cap);
int    am62_cobs_decode(const uint8_t *src, size_t src_len,
                        uint8_t *dst, size_t dst_cap);

/*
 * High-level COBS + CRC16-CCITT framing (includes 2-byte big-endian CRC16 and
 * trailing 0x00 frame boundary delimiter).
 * Returns total wire bytes written (including trailing 0x00), or 0 on error.
 */
size_t am62_raw_frame_encode(const uint8_t *payload, size_t payload_len,
                             uint8_t *wire_out, size_t wire_cap);

/*
 * Decode a single COBS + CRC16-CCITT frame (with or without trailing 0x00).
 * Returns decoded payload length (>= 0) on valid CRC16 & COBS, or -1 on error.
 */
int am62_raw_frame_decode(const uint8_t *wire_in, size_t wire_len,
                          uint8_t *payload_out, size_t payload_cap);

/*
 * Typed PPD packet helpers:
 *   - Encodes host-order am62_pkt_hdr_t (converting to network byte order) +
 *     payload + 2-byte CRC16-CCITT + COBS + 0x00 delimiter (14-byte base overhead).
 *   - Encodes 12-byte am62_telemetry_t (already in network byte order) +
 *     2-byte CRC16-CCITT + COBS + 0x00 delimiter.
 */
size_t am62_raw_encode_pkt(const am62_pkt_hdr_t *host_hdr,
                           const uint8_t *payload,
                           uint16_t payload_len,
                           uint8_t *wire_out,
                           size_t wire_cap);

size_t am62_raw_encode_telemetry(const am62_telemetry_t *net_telem,
                                 uint8_t *wire_out,
                                 size_t wire_cap);

/* Zero-allocation streaming COBS + CRC16-CCITT receiver with auto-resync */
typedef void (*am62_raw_frame_cb)(const uint8_t *frame, size_t len, void *user_ctx);

typedef struct {
    uint8_t  rx_buf[AM62_RAW_MAX_WIRE];
    size_t   rx_len;
    bool     overflowed;

    uint64_t bytes_rx;
    uint64_t frames_ok;
    uint64_t cobs_errors;
    uint64_t crc_errors;
    uint64_t overflow_errors;
} am62_raw_rx_t;

void am62_raw_rx_init(am62_raw_rx_t *rx);
void am62_raw_rx_reset(am62_raw_rx_t *rx);

/*
 * Feed arbitrary byte chunks from UART/SPI/pipe/L2 into the streaming framer.
 * Invokes `cb` for every valid CRC16-verified frame. Returns count of valid
 * frames delivered during this call. Zero heap allocation.
 */
size_t am62_raw_rx_feed(am62_raw_rx_t *rx,
                        const uint8_t *bytes,
                        size_t len,
                        am62_raw_frame_cb cb,
                        void *user_ctx);

#ifdef __cplusplus
}
#endif

#endif /* AM62_RAW_TRANSPORT_H */
