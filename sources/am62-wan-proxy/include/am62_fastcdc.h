/*
 * SPDX-License-Identifier: MIT
 *
 * am62_fastcdc.h - Gear-Hash FastCDC Content-Defined Chunking &
 *                  Zero-Malloc Synchronized LRU Chunk Cache
 */

#ifndef AM62_FASTCDC_H
#define AM62_FASTCDC_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AM62_CDC_MIN_CHUNK      2048U
#define AM62_CDC_AVG_CHUNK      4096U
#define AM62_CDC_MAX_CHUNK      16384U
#define AM62_CDC_DEFAULT_SLOTS  256U   /* 256 * 16 KiB = 4 MiB in test; 1024-2048 on target */
#define AM62_CDC_REF_TOKEN_SIZE 16U    /* 16-byte hash-ref token => 256:1 on 4 KiB chunks */
#define AM62_CDC_LIT_HDR_SIZE   2U     /* 2-byte literal length header */

typedef enum {
    AM62_CDC_OK          =  0,
    AM62_CDC_ERR_ARG     = -1,
    AM62_CDC_ERR_NOMEM   = -2,
    AM62_CDC_ERR_OVERFLOW= -3,
    AM62_CDC_ERR_CORRUPT = -4,
    AM62_CDC_ERR_MISS    = -5
} am62_cdc_status_t;

typedef struct {
    uint64_t lo; /* Bit 0 is reserved as 0 in wire REF tokens (127-bit hash + 1-bit tag) */
    uint64_t hi;
} am62_cdc_hash_t;

typedef struct {
    uint64_t chunks_total;
    uint64_t chunks_hit;
    uint64_t chunks_miss;
    uint64_t bytes_in;
    uint64_t bytes_out;
} am62_cdc_stats_t;

typedef struct am62_cdc_store {
    uint32_t         slot_count;
    uint32_t         bucket_count;
    uint32_t         used_count;
    uint32_t         lru_head; /* MRU slot index, or UINT32_MAX if empty */
    uint32_t         lru_tail; /* LRU slot index, or UINT32_MAX if empty */

    /* Fixed-capacity preallocated arrays (zero malloc in hot path) */
    uint8_t         *data_pool;   /* slot_count * AM62_CDC_MAX_CHUNK */
    uint16_t        *chunk_len;   /* slot_count */
    am62_cdc_hash_t *hashes;      /* slot_count */
    uint8_t         *occupied;    /* slot_count */
    uint32_t        *lru_prev;    /* slot_count */
    uint32_t        *lru_next;    /* slot_count */
    uint32_t        *hash_head;   /* bucket_count */
    uint32_t        *hash_next;   /* slot_count */

    am62_cdc_stats_t stats;
} am62_cdc_store_t;

/* Find the next FastCDC chunk boundary in [data, data + len). */
size_t am62_fastcdc_cut(const uint8_t *data, size_t len);

/* Compute 128-bit chunk fingerprint (bit 0 of lo cleared for wire REF framing). */
am62_cdc_hash_t am62_cdc_hash128(const uint8_t *data, size_t len);

/* Initialize / destroy fixed-capacity synchronized LRU chunk store. */
am62_cdc_status_t am62_cdc_store_init(am62_cdc_store_t *store, uint32_t slot_count);
void              am62_cdc_store_destroy(am62_cdc_store_t *store);
void              am62_cdc_store_reset(am62_cdc_store_t *store);

/*
 * Encode a byte stream using FastCDC + synchronized LRU store.
 * Emits 16-byte hash-ref tokens on cache hits and 2-byte-prefixed literal chunks on misses.
 * Zero heap allocations occur in this function.
 */
am62_cdc_status_t am62_cdc_encode_stream(
    am62_cdc_store_t *store,
    const uint8_t    *in,
    size_t            in_len,
    uint8_t          *out,
    size_t            out_cap,
    size_t           *out_len
);

/*
 * Decode a FastCDC-encoded stream back into the exact original byte stream,
 * keeping the decoder's LRU store strictly synchronized with the encoder.
 * Zero heap allocations occur in this function.
 */
am62_cdc_status_t am62_cdc_decode_stream(
    am62_cdc_store_t *store,
    const uint8_t    *in,
    size_t            in_len,
    uint8_t          *out,
    size_t            out_cap,
    size_t           *out_len
);

#ifdef __cplusplus
}
#endif

#endif /* AM62_FASTCDC_H */
