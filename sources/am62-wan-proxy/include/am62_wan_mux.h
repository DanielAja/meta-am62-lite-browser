/*
 * SPDX-License-Identifier: MIT
 *
 * am62_wan_mux.h - Priority-Multiplexed Wire Framer + Hardware CRC32C + Optional Zstd
 */

#ifndef AM62_WAN_MUX_H
#define AM62_WAN_MUX_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AM62_MUX_MAGIC          0xA6U
#define AM62_MUX_HDR_SIZE       8U
#define AM62_MUX_CRC_SIZE       4U
#define AM62_MUX_OVERHEAD       (AM62_MUX_HDR_SIZE + AM62_MUX_CRC_SIZE)
#define AM62_MUX_MAX_PAYLOAD    65535U
#define AM62_MUX_QUEUE_CAP      128U

/* Priority flags encoded in wire header byte 1 (prio_flags) */
#define AM62_MUX_PRIO_MASK      0x03U
#define AM62_MUX_FLAG_ZSTD      0x04U
#define AM62_MUX_FLAG_CDC       0x08U
#define AM62_MUX_FLAG_FIN       0x10U
#define AM62_MUX_FLAG_HTTP_REQ  0x20U
#define AM62_MUX_FLAG_HTTP_RESP 0x40U
#define AM62_MUX_FLAG_WS        0x80U

/* DiffServ / IP_TOS values (DSCP << 2) */
#define AM62_DSCP_EF            0xB8 /* DSCP 46: Interactive Angular touch/REST/WS */
#define AM62_DSCP_AF21          0x48 /* DSCP 18: Asset cache fill */
#define AM62_DSCP_AF41          0x88 /* DSCP 34: Bulk / Video */

typedef enum {
    AM62_PRIO_INTERACTIVE = 0, /* Strict highest priority: Angular touch/REST/WS */
    AM62_PRIO_ASSET       = 1, /* Medium priority: static asset cache fill */
    AM62_PRIO_BULK        = 2, /* Lowest priority: video / background */
    AM62_PRIO_COUNT       = 3
} am62_prio_t;

typedef enum {
    AM62_MUX_OK          =  0,
    AM62_MUX_ERR_ARG     = -1,
    AM62_MUX_ERR_FULL    = -2,
    AM62_MUX_ERR_EMPTY   = -3,
    AM62_MUX_ERR_OVERFLOW= -4,
    AM62_MUX_ERR_MAGIC   = -5,
    AM62_MUX_ERR_CRC     = -6,
    AM62_MUX_ERR_TRUNC   = -7,
    AM62_MUX_ERR_ZSTD    = -8
} am62_mux_status_t;

typedef struct {
    uint8_t  magic;
    uint8_t  prio_flags;
    uint16_t stream_id;
    uint16_t payload_len;
    uint16_t seq;
} am62_mux_hdr_t;

typedef struct {
    am62_prio_t prio;
    uint8_t     flags;
    uint16_t    stream_id;
    uint16_t    seq;
    const uint8_t *payload;
    uint16_t    payload_len;
} am62_mux_frame_t;

typedef struct {
    am62_mux_frame_t slots[AM62_MUX_QUEUE_CAP];
    uint32_t         head;
    uint32_t         tail;
    uint32_t         count;
} am62_mux_ring_t;

typedef struct {
    am62_mux_ring_t queues[AM62_PRIO_COUNT];
    uint16_t        next_seq[AM62_PRIO_COUNT];
} am62_mux_scheduler_t;

/* Castagnoli CRC32C (ARMv8 hardware __crc32cd/__crc32cb when available, 256-entry table fallback). */
uint32_t am62_crc32c_update(uint32_t crc, const uint8_t *data, size_t len);
uint32_t am62_crc32c(const uint8_t *data, size_t len);

/* Initialize strict 3-level priority scheduler. */
void am62_mux_scheduler_init(am62_mux_scheduler_t *sched);

/* Enqueue a frame into its priority ring buffer (0 = highest, 2 = lowest). */
am62_mux_status_t am62_mux_enqueue(
    am62_mux_scheduler_t *sched,
    am62_prio_t           prio,
    uint8_t               flags,
    uint16_t              stream_id,
    const uint8_t        *payload,
    uint16_t              payload_len
);

/* Strict priority dequeue: Priority 0 always preempts Priority 1 and 2. */
am62_mux_status_t am62_mux_dequeue(
    am62_mux_scheduler_t *sched,
    am62_mux_frame_t     *out_frame
);

uint32_t am62_mux_pending(const am62_mux_scheduler_t *sched, am62_prio_t prio);

/*
 * Encode a frame to wire format:
 *   [8-byte compact header] [payload (optionally Zstd-compressed)] [4-byte CRC32C]
 */
am62_mux_status_t am62_mux_encode_frame(
    const am62_mux_frame_t *frame,
    uint8_t                *wire_buf,
    size_t                  wire_cap,
    size_t                 *wire_len
);

/*
 * Decode and verify a wire frame (magic + CRC32C + optional Zstd decompression).
 */
am62_mux_status_t am62_mux_decode_frame(
    const uint8_t  *wire_buf,
    size_t          wire_len,
    am62_mux_hdr_t *out_hdr,
    uint8_t        *payload_out,
    size_t          payload_cap,
    size_t         *payload_len,
    size_t         *wire_consumed
);

/* Return IP_TOS byte for a given priority class and apply via setsockopt(IP_TOS). */
int am62_mux_dscp_for_prio(am62_prio_t prio);
int am62_mux_set_socket_dscp(int sockfd, am62_prio_t prio);

#ifdef __cplusplus
}
#endif

#endif /* AM62_WAN_MUX_H */
