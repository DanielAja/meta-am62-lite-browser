/*
 * am62_sw_rlnc.h - Systematic Sliding-Window RLNC (RFC 9407 / CRLNC style)
 *
 * Cuts in-order recovery latency by 3x-5x vs block Reed-Solomon on burst-lossy
 * constrained links (AM64 -> PPD -> AM62):
 *   - Source symbols are emitted immediately (zero block-accumulation delay).
 *   - Repair symbols combine the active sliding window [win_start .. win_end]
 *     using deterministic PRNG GF(2^8) coefficients from a 16-bit wire seed
 *     (zero coefficient-vector wire overhead).
 *   - Receiver runs on-the-fly Gauss-Jordan elimination using 4x-unrolled ARM64
 *     NEON vqtbl1q_u8 kernels, evicts solved symbols immediately, and maintains
 *     a 64-symbol delivered-history cache so incoming repairs referencing
 *     already-delivered symbols cancel cleanly instead of being discarded!
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_SW_RLNC_H
#define AM62_SW_RLNC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AM62_RLNC_MAX_WIN     32u   /* Active coding window (symbols) */
#define AM62_RLNC_HIST_CAP    64u   /* Power-of-2 delivered history ring */
#define AM62_RLNC_MAX_SYM     1360u /* Max payload bytes per symbol */

/* Deterministic non-zero GF(2^8) coefficient generator from (seed, sym_id). */
uint8_t am62_rlnc_coeff(uint16_t seed, uint32_t sym_id);

/* ---------------- Encoder (runs on AM64) ---------------- */
typedef struct {
    uint32_t next_sym_id;
    uint32_t win_max; /* <= AM62_RLNC_MAX_WIN */
    uint32_t count;   /* Currently buffered symbols in window */
    uint16_t repair_seed_ctr;

    /* Circular window storage (zero malloc, power-of-2 indexed; first 2 bytes
     * store original LE length so repair generation runs zero-copy NEON!) */
    uint32_t sym_ids[AM62_RLNC_MAX_WIN];
    uint16_t sym_lens[AM62_RLNC_MAX_WIN];
    uint8_t  sym_data[AM62_RLNC_MAX_WIN][AM62_RLNC_MAX_SYM + 2u];
} am62_rlnc_enc_t;

void am62_rlnc_enc_init(am62_rlnc_enc_t *enc, uint32_t win_max);

/* Push a new source symbol into the sliding window; returns assigned sym_id. */
uint32_t am62_rlnc_enc_push(am62_rlnc_enc_t *enc, const uint8_t *data, uint16_t len);

/* Emit a coded repair packet covering the current sliding window (or subset).
 * max_span == 0 uses the entire active window; otherwise encodes the newest
 * min(count, max_span) symbols (useful for Unequal Error Protection). */
bool am62_rlnc_enc_make_repair(am62_rlnc_enc_t *enc,
                               uint32_t max_span,
                               uint8_t *out_data,
                               uint16_t *out_len,
                               uint32_t *out_win_end,
                               uint16_t *out_win_len,
                               uint16_t *out_seed);

/* ---------------- Decoder (runs on AM62) ---------------- */
typedef void (*am62_rlnc_deliver_cb)(uint32_t sym_id,
                                     const uint8_t *data,
                                     uint16_t len,
                                     void *user_ctx);

typedef struct {
    uint32_t win_base; /* Oldest undelivered symbol ID */
    uint32_t win_size; /* <= AM62_RLNC_MAX_WIN */

    /* O(1) bitmasks for active pivots, delivered slots, and systematic arrivals */
    uint32_t pivot_mask;
    uint32_t delivered_mask;
    uint32_t sys_rx_mask;

    /* RREF active decoding matrix indexed by logical slot = sym_id - win_base */
    bool     has_pivot[AM62_RLNC_MAX_WIN];
    uint8_t  coeffs[AM62_RLNC_MAX_WIN][AM62_RLNC_MAX_WIN];
    uint32_t coeff_nz_mask[AM62_RLNC_MAX_WIN];
    uint16_t row_len[AM62_RLNC_MAX_WIN];
    bool     delivered[AM62_RLNC_MAX_WIN];

    /* Zero-copy physical buffer indirection (+1 spare scratch slot for O(1) swap) */
    uint8_t  row_slot[AM62_RLNC_MAX_WIN];
    uint8_t  scratch_slot;
    /* First 2 bytes store encoded original length (LE), followed by payload */
    uint8_t  row_data[AM62_RLNC_MAX_WIN + 1u][AM62_RLNC_MAX_SYM + 2u];

    /* Delivered-symbol history ring (allows cancelling already-evicted symbols
     * referenced by in-flight sliding-window repair packets!) */
    bool     hist_valid[AM62_RLNC_HIST_CAP];
    uint32_t hist_id[AM62_RLNC_HIST_CAP];
    uint16_t hist_len[AM62_RLNC_HIST_CAP];
    uint8_t  hist_data[AM62_RLNC_HIST_CAP][AM62_RLNC_MAX_SYM + 2u];

    /* Metrics */
    uint64_t rx_systematic;
    uint64_t rx_repair;
    uint64_t recovered_symbols;
    uint64_t unrecoverable_drops;
    uint64_t hist_cancellations;

    am62_rlnc_deliver_cb deliver_cb;
    void *user_ctx;
} am62_rlnc_dec_t;

void am62_rlnc_dec_init(am62_rlnc_dec_t *dec,
                        uint32_t win_size,
                        am62_rlnc_deliver_cb cb,
                        void *user_ctx);

void am62_rlnc_dec_feed_systematic(am62_rlnc_dec_t *dec,
                                   uint32_t sym_id,
                                   const uint8_t *data,
                                   uint16_t len);

void am62_rlnc_dec_feed_repair(am62_rlnc_dec_t *dec,
                               uint32_t win_end,
                               uint16_t win_len,
                               uint16_t seed,
                               const uint8_t *coded_data,
                               uint16_t coded_len);

#ifdef __cplusplus
}
#endif

#endif /* AM62_SW_RLNC_H */
