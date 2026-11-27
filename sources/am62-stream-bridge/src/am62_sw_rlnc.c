/*
 * am62_sw_rlnc.c - Systematic Sliding-Window RLNC with Early Eviction & History Cancel
 *
 * Optimizations:
 *   - Power-of-2 ring indexing in encoder (no integer division, uint32 wrap-safe)
 *   - Pre-prefixed 2-byte length in encoder window -> zero-copy repair synthesis
 *     (skips per-symbol memcpy, trailing-zero memset, and zero-tail GF ops)
 *   - 33-slot physical buffer indirection in decoder -> O(1) zero-copy pivot
 *     insertion and O(1) zero-copy window shifting (eliminates up to 42 KB memcpy)
 *   - Bitmask-accelerated RREF elimination, unit-row checks, and accurate
 *     sys_rx_mask accounting (recovered_symbols counts only truly lost packets)
 *   - RFC 1982 signed modular sequence comparisons (uint32_t wrap-around safe)
 *
 * SPDX-License-Identifier: MIT
 */

#include "am62_sw_rlnc.h"
#include "am62_gf256.h"

#include <string.h>

uint8_t am62_rlnc_coeff(uint16_t seed, uint32_t sym_id) {
    uint32_t z = ((uint32_t)seed * 0x9E3779B9u) ^ (sym_id * 0x85EBCA6Bu) ^ 0xC2B2AE35u;
    z ^= z >> 16;
    z *= 0x7FEB352Du;
    z ^= z >> 15;
    z *= 0x846CA68Bu;
    z ^= z >> 16;
    uint8_t c = (uint8_t)(z & 0xFFu);
    return c ? c : 1u;
}

void am62_rlnc_enc_init(am62_rlnc_enc_t *enc, uint32_t win_max) {
    am62_gf256_init();
    memset(enc, 0, sizeof(*enc));
    if (win_max == 0 || win_max > AM62_RLNC_MAX_WIN) {
        win_max = AM62_RLNC_MAX_WIN;
    }
    enc->win_max = win_max;
    enc->repair_seed_ctr = 1u;
}

uint32_t am62_rlnc_enc_push(am62_rlnc_enc_t *enc, const uint8_t *data, uint16_t len) {
    if (len > AM62_RLNC_MAX_SYM) {
        len = AM62_RLNC_MAX_SYM;
    }
    uint32_t id = enc->next_sym_id++;
    uint32_t slot = id & (AM62_RLNC_MAX_WIN - 1u);
    enc->sym_ids[slot] = id;
    enc->sym_lens[slot] = len;
    enc->sym_data[slot][0] = (uint8_t)(len & 0xFFu);
    enc->sym_data[slot][1] = (uint8_t)((len >> 8) & 0xFFu);
    if (len > 0) {
        memcpy(enc->sym_data[slot] + 2u, data, len);
    }
    if (enc->count < enc->win_max) {
        enc->count++;
    }
    return id;
}

bool am62_rlnc_enc_make_repair(am62_rlnc_enc_t *enc,
                               uint32_t max_span,
                               uint8_t *out_data,
                               uint16_t *out_len,
                               uint32_t *out_win_end,
                               uint16_t *out_win_len,
                               uint16_t *out_seed) {
    if (enc->count == 0) {
        return false;
    }

    uint32_t win_len = enc->count;
    if (max_span > 0 && max_span < win_len) {
        win_len = max_span;
    }
    uint32_t win_end = enc->next_sym_id - 1u;
    uint32_t win_start = win_end - win_len + 1u;

    uint16_t max_payload = 0;
    for (uint32_t k = 0; k < win_len; k++) {
        uint32_t slot = (win_start + k) & (AM62_RLNC_MAX_WIN - 1u);
        if (enc->sym_lens[slot] > max_payload) {
            max_payload = enc->sym_lens[slot];
        }
    }

    uint16_t coded_len = (uint16_t)(max_payload + 2u);
    memset(out_data, 0, coded_len);

    uint16_t seed = enc->repair_seed_ctr++;
    if (seed == 0) {
        seed = enc->repair_seed_ctr++;
    }

    /* Zero-copy GF(2^8) linear combination directly over pre-prefixed symbols.
     * Trailing zeros beyond slen+2 contribute 0 in GF(2^8), so skip them! */
    for (uint32_t k = 0; k < win_len; k++) {
        uint32_t id = win_start + k;
        uint32_t slot = id & (AM62_RLNC_MAX_WIN - 1u);
        uint8_t c = am62_rlnc_coeff(seed, id);
        am62_gf256_mul_acc(out_data, enc->sym_data[slot], (size_t)enc->sym_lens[slot] + 2u, c);
    }

    *out_len = coded_len;
    *out_win_end = win_end;
    *out_win_len = (uint16_t)win_len;
    *out_seed = seed;
    return true;
}

/* ---------------- Decoder internals ---------------- */

static inline uint32_t vec_nz_mask(const uint8_t *v, uint32_t W) {
    uint32_t m = 0;
    for (uint32_t c = 0; c < W; c++) {
        if (v[c] != 0) {
            m |= (1u << c);
        }
    }
    return m;
}

static inline void hist_store(am62_rlnc_dec_t *dec, uint32_t sym_id,
                              const uint8_t *row_with_len, uint16_t rlen) {
    uint32_t idx = sym_id & (AM62_RLNC_HIST_CAP - 1u);
    dec->hist_valid[idx] = true;
    dec->hist_id[idx] = sym_id;
    dec->hist_len[idx] = rlen;
    memcpy(dec->hist_data[idx], row_with_len, rlen);
}

static inline void hist_store_raw(am62_rlnc_dec_t *dec, uint32_t sym_id,
                                  const uint8_t *data, uint16_t len) {
    uint32_t idx = sym_id & (AM62_RLNC_HIST_CAP - 1u);
    dec->hist_valid[idx] = true;
    dec->hist_id[idx] = sym_id;
    dec->hist_len[idx] = (uint16_t)(len + 2u);
    dec->hist_data[idx][0] = (uint8_t)(len & 0xFFu);
    dec->hist_data[idx][1] = (uint8_t)((len >> 8) & 0xFFu);
    if (len > 0) {
        memcpy(dec->hist_data[idx] + 2u, data, len);
    }
}

static inline bool hist_lookup(const am62_rlnc_dec_t *dec, uint32_t sym_id,
                               const uint8_t **out_data, uint16_t *out_len) {
    uint32_t idx = sym_id & (AM62_RLNC_HIST_CAP - 1u);
    if (!dec->hist_valid[idx] || dec->hist_id[idx] != sym_id) {
        return false;
    }
    *out_data = dec->hist_data[idx];
    *out_len = dec->hist_len[idx];
    return true;
}

static void dec_shift_window(am62_rlnc_dec_t *dec, uint32_t shift) {
    if (shift == 0) {
        return;
    }
    const uint32_t W = dec->win_size;
    if (shift >= W) {
        uint32_t full_mask = (W == 32u) ? 0xFFFFFFFFu : ((1u << W) - 1u);
        uint32_t missing_in_win = (uint32_t)__builtin_popcount(full_mask & ~dec->delivered_mask);
        dec->unrecoverable_drops += (uint64_t)missing_in_win + (uint64_t)(shift - W);

        dec->pivot_mask = 0;
        dec->delivered_mask = 0;
        dec->sys_rx_mask = 0;
        memset(dec->has_pivot, 0, sizeof(dec->has_pivot));
        memset(dec->coeffs, 0, sizeof(dec->coeffs));
        memset(dec->coeff_nz_mask, 0, sizeof(dec->coeff_nz_mask));
        memset(dec->row_len, 0, sizeof(dec->row_len));
        memset(dec->delivered, 0, sizeof(dec->delivered));
        dec->win_base += shift;
        return;
    }

    uint32_t evict_mask = (1u << shift) - 1u;
    dec->unrecoverable_drops += (uint64_t)__builtin_popcount(evict_mask & ~dec->delivered_mask);

    /* Fast path: no active pivots in the remaining window */
    uint32_t rem_pivots = dec->pivot_mask >> shift;
    if (rem_pivots == 0) {
        dec->pivot_mask = 0;
        dec->delivered_mask >>= shift;
        dec->sys_rx_mask >>= shift;
        memset(dec->has_pivot, 0, W);
        memset(dec->delivered, 0, W);
        uint32_t dm = dec->delivered_mask;
        while (dm) {
            uint32_t r = (uint32_t)__builtin_ctz(dm);
            dec->delivered[r] = true;
            dm &= dm - 1u;
        }
        dec->win_base += shift;
        return;
    }

    /* Drop any remaining coded row that still depends on an evicted unrecovered symbol */
    uint32_t pm = dec->pivot_mask & ~evict_mask;
    while (pm) {
        uint32_t r = (uint32_t)__builtin_ctz(pm);
        pm &= pm - 1u;
        if (dec->coeff_nz_mask[r] & evict_mask) {
            dec->has_pivot[r] = false;
            dec->pivot_mask &= ~(1u << r);
            dec->coeff_nz_mask[r] = 0;
            dec->row_len[r] = 0;
        }
    }

    /* Zero-copy physical row_slot rotation (avoids copying up to 42 KB of row_data!) */
    uint32_t rem = W - shift;
    uint8_t saved_slots[AM62_RLNC_MAX_WIN];
    memcpy(saved_slots, dec->row_slot, shift);
    memmove(dec->row_slot, dec->row_slot + shift, rem);
    memcpy(dec->row_slot + rem, saved_slots, shift);

    dec->pivot_mask >>= shift;
    dec->delivered_mask >>= shift;
    dec->sys_rx_mask >>= shift;

    for (uint32_t dst_r = 0; dst_r < rem; dst_r++) {
        uint32_t src_r = dst_r + shift;
        bool hp = (dec->pivot_mask & (1u << dst_r)) != 0;
        dec->has_pivot[dst_r] = hp;
        dec->delivered[dst_r] = (dec->delivered_mask & (1u << dst_r)) != 0;
        if (hp) {
            dec->row_len[dst_r] = dec->row_len[src_r];
            dec->coeff_nz_mask[dst_r] = dec->coeff_nz_mask[src_r] >> shift;
            memmove(dec->coeffs[dst_r], dec->coeffs[src_r] + shift, rem);
            memset(dec->coeffs[dst_r] + rem, 0, shift);
        } else {
            dec->row_len[dst_r] = 0;
            dec->coeff_nz_mask[dst_r] = 0;
        }
    }
    for (uint32_t r = rem; r < W; r++) {
        dec->has_pivot[r] = false;
        dec->delivered[r] = false;
        dec->row_len[r]   = 0;
        dec->coeff_nz_mask[r] = 0;
    }

    dec->win_base += shift;
}

static inline bool row_is_solved_unit(const am62_rlnc_dec_t *dec, uint32_t r) {
    return (dec->pivot_mask & (1u << r)) != 0 &&
           dec->coeff_nz_mask[r] == (1u << r) &&
           dec->coeffs[r][r] == 1u;
}

static void dec_try_deliver(am62_rlnc_dec_t *dec) {
    const uint32_t W = dec->win_size;
    uint32_t advance = 0;
    while (advance < W) {
        if (dec->delivered_mask & (1u << advance)) {
            advance++;
            continue;
        }
        if (!row_is_solved_unit(dec, advance)) {
            break;
        }
        const uint8_t *rdata = dec->row_data[dec->row_slot[advance]];
        uint16_t orig_len = (uint16_t)rdata[0] | ((uint16_t)rdata[1] << 8);
        if (orig_len > AM62_RLNC_MAX_SYM) {
            orig_len = AM62_RLNC_MAX_SYM;
        }
        uint32_t sym_id = dec->win_base + advance;
        /* Store exact solved symbol (2B len + payload) in history ring for
         * future sliding-window repair cancellation! */
        hist_store(dec, sym_id, rdata, (uint16_t)(orig_len + 2u));

        dec->delivered[advance] = true;
        dec->delivered_mask |= (1u << advance);
        /* Count ONLY truly missing symbols recovered via RLNC (never overcount
         * out-of-order systematic arrivals that were merely waiting on a gap!) */
        if (!(dec->sys_rx_mask & (1u << advance))) {
            dec->recovered_symbols++;
        }
        if (dec->deliver_cb) {
            dec->deliver_cb(sym_id, rdata + 2u, orig_len, dec->user_ctx);
        }
        advance++;
    }

    if (advance > 0) {
        dec_shift_window(dec, advance);
    }
}

/* Eliminates & inserts equation whose payload is already staged in
 * dec->row_data[dec->scratch_slot] (length plen). Zero-copy pivot install! */
static void dec_insert_equation(am62_rlnc_dec_t *dec,
                                uint8_t *vec,
                                uint16_t plen,
                                bool is_unit_sys,
                                uint32_t unit_col) {
    const uint32_t W = dec->win_size;
    uint8_t *payload = dec->row_data[dec->scratch_slot];
    uint32_t pivot_col = W;

    if (is_unit_sys && !(dec->pivot_mask & (1u << unit_col))) {
        /* Direct O(1) unit pivot insertion: skip forward elimination & scaling! */
        pivot_col = unit_col;
        dec->has_pivot[pivot_col] = true;
        dec->pivot_mask |= (1u << pivot_col);
        memset(dec->coeffs[pivot_col], 0, W);
        dec->coeffs[pivot_col][pivot_col] = 1u;
        dec->coeff_nz_mask[pivot_col] = (1u << pivot_col);
    } else {
        for (uint32_t c = 0; c < W; c++) {
            uint8_t f = vec[c];
            if (f == 0) {
                continue;
            }
            if (dec->pivot_mask & (1u << c)) {
                uint16_t rlen = dec->row_len[c];
                if (rlen > plen) {
                    memset(payload + plen, 0, (size_t)(rlen - plen));
                    plen = rlen;
                }
                am62_gf256_mul_acc(vec, dec->coeffs[c], W, f);
                am62_gf256_mul_acc(payload, dec->row_data[dec->row_slot[c]], rlen, f);
            } else if (pivot_col == W) {
                pivot_col = c;
                break;
            }
        }

        if (pivot_col == W) {
            return; /* Linearly dependent */
        }

        /* Eliminate any remaining known pivots right of pivot_col */
        uint32_t right_pivots = dec->pivot_mask & ~((pivot_col + 1u >= 32u)
                                                    ? 0xFFFFFFFFu
                                                    : ((1u << (pivot_col + 1u)) - 1u));
        while (right_pivots) {
            uint32_t c = (uint32_t)__builtin_ctz(right_pivots);
            right_pivots &= right_pivots - 1u;
            uint8_t f = vec[c];
            if (f != 0) {
                uint16_t rlen = dec->row_len[c];
                if (rlen > plen) {
                    memset(payload + plen, 0, (size_t)(rlen - plen));
                    plen = rlen;
                }
                am62_gf256_mul_acc(vec, dec->coeffs[c], W, f);
                am62_gf256_mul_acc(payload, dec->row_data[dec->row_slot[c]], rlen, f);
            }
        }

        uint8_t pval = vec[pivot_col];
        if (pval != 1u) {
            uint8_t inv = am62_gf256_inv(pval);
            am62_gf256_scale(vec, W, inv);
            am62_gf256_scale(payload, plen, inv);
        }

        dec->has_pivot[pivot_col] = true;
        dec->pivot_mask |= (1u << pivot_col);
        memcpy(dec->coeffs[pivot_col], vec, W);
        dec->coeff_nz_mask[pivot_col] = vec_nz_mask(vec, W);
    }

    /* O(1) zero-copy swap of scratch buffer into pivot_col's physical slot */
    uint8_t old_slot = dec->row_slot[pivot_col];
    dec->row_slot[pivot_col] = dec->scratch_slot;
    dec->scratch_slot = old_slot;
    dec->row_len[pivot_col] = plen;

    const uint8_t *pivot_data = dec->row_data[dec->row_slot[pivot_col]];
    const uint8_t *pivot_coeffs = dec->coeffs[pivot_col];
    const uint32_t pivot_bit = 1u << pivot_col;

    /* Back-substitute only over active pivot rows (O(popcount) via ctz) */
    uint32_t active = dec->pivot_mask & ~pivot_bit;
    while (active) {
        uint32_t r = (uint32_t)__builtin_ctz(active);
        active &= active - 1u;
        if (!(dec->coeff_nz_mask[r] & pivot_bit)) {
            continue;
        }
        uint8_t f = dec->coeffs[r][pivot_col];
        uint8_t *dst_data = dec->row_data[dec->row_slot[r]];
        if (plen > dec->row_len[r]) {
            memset(dst_data + dec->row_len[r], 0, (size_t)(plen - dec->row_len[r]));
            dec->row_len[r] = plen;
        }
        if (is_unit_sys) {
            /* Pivot coeff row has only 1 at pivot_col: zero that single entry directly! */
            dec->coeffs[r][pivot_col] = 0;
            dec->coeff_nz_mask[r] &= ~pivot_bit;
        } else {
            am62_gf256_mul_acc(dec->coeffs[r], pivot_coeffs, W, f);
            dec->coeff_nz_mask[r] = vec_nz_mask(dec->coeffs[r], W);
        }
        am62_gf256_mul_acc(dst_data, pivot_data, plen, f);
    }

    dec_try_deliver(dec);
}

void am62_rlnc_dec_init(am62_rlnc_dec_t *dec,
                        uint32_t win_size,
                        am62_rlnc_deliver_cb cb,
                        void *user_ctx) {
    am62_gf256_init();
    memset(dec, 0, sizeof(*dec));
    if (win_size == 0 || win_size > AM62_RLNC_MAX_WIN) {
        win_size = AM62_RLNC_MAX_WIN;
    }
    dec->win_size = win_size;
    dec->deliver_cb = cb;
    dec->user_ctx = user_ctx;
    for (uint32_t i = 0; i < AM62_RLNC_MAX_WIN; i++) {
        dec->row_slot[i] = (uint8_t)i;
    }
    dec->scratch_slot = (uint8_t)AM62_RLNC_MAX_WIN;
}

void am62_rlnc_dec_feed_systematic(am62_rlnc_dec_t *dec,
                                   uint32_t sym_id,
                                   const uint8_t *data,
                                   uint16_t len) {
    dec->rx_systematic++;
    if (len > AM62_RLNC_MAX_SYM) {
        len = AM62_RLNC_MAX_SYM;
    }
    int32_t diff = (int32_t)(sym_id - dec->win_base);
    if (diff < 0) {
        return;
    }
    uint32_t col = (uint32_t)diff;
    if (col >= dec->win_size) {
        dec_shift_window(dec, col - dec->win_size + 1u);
        col = dec->win_size - 1u;
    }
    if (dec->delivered_mask & (1u << col)) {
        return;
    }

    /* Ultra-fast path: strictly in-order arrival with zero active backlog!
     * O(1), 0 GF ops, 0 matrix shifts, 1 single memcpy into history cache. */
    if (col == 0 && dec->pivot_mask == 0) {
        hist_store_raw(dec, sym_id, data, len);
        if (dec->deliver_cb) {
            dec->deliver_cb(sym_id, data, len, dec->user_ctx);
        }
        dec->win_base++;
        return;
    }

    /* Secondary fast path: col == 0 arrives with buffered out-of-order pivots,
     * none of which depend on column 0. */
    if (col == 0 && !(dec->pivot_mask & 1u)) {
        bool any_depends = false;
        uint32_t pm = dec->pivot_mask;
        while (pm) {
            uint32_t r = (uint32_t)__builtin_ctz(pm);
            if (dec->coeff_nz_mask[r] & 1u) {
                any_depends = true;
                break;
            }
            pm &= pm - 1u;
        }
        if (!any_depends) {
            hist_store_raw(dec, sym_id, data, len);
            dec->delivered[0] = true;
            dec->delivered_mask |= 1u;
            if (dec->deliver_cb) {
                dec->deliver_cb(sym_id, data, len, dec->user_ctx);
            }
            dec_shift_window(dec, 1u);
            dec_try_deliver(dec);
            return;
        }
    }

    dec->sys_rx_mask |= (1u << col);

    uint8_t *payload = dec->row_data[dec->scratch_slot];
    payload[0] = (uint8_t)(len & 0xFFu);
    payload[1] = (uint8_t)((len >> 8) & 0xFFu);
    if (len > 0) {
        memcpy(payload + 2u, data, len);
    }

    uint8_t vec[AM62_RLNC_MAX_WIN];
    if (dec->pivot_mask & (1u << col)) {
        memset(vec, 0, dec->win_size);
        vec[col] = 1u;
        dec_insert_equation(dec, vec, (uint16_t)(len + 2u), false, col);
    } else {
        dec_insert_equation(dec, vec, (uint16_t)(len + 2u), true, col);
    }
}

void am62_rlnc_dec_feed_repair(am62_rlnc_dec_t *dec,
                               uint32_t win_end,
                               uint16_t win_len,
                               uint16_t seed,
                               const uint8_t *coded_data,
                               uint16_t coded_len) {
    dec->rx_repair++;
    if (win_len == 0 || win_len > AM62_RLNC_MAX_WIN ||
        coded_len < 2u || coded_len > AM62_RLNC_MAX_SYM + 2u) {
        return;
    }

    int32_t end_diff = (int32_t)(win_end - dec->win_base);
    if (end_diff < 0) {
        return;
    }
    if ((uint32_t)end_diff >= dec->win_size) {
        dec_shift_window(dec, (uint32_t)end_diff - dec->win_size + 1u);
    }

    uint32_t win_start = win_end - (uint32_t)win_len + 1u;

    uint8_t vec[AM62_RLNC_MAX_WIN];
    memset(vec, 0, dec->win_size);
    uint8_t *payload = dec->row_data[dec->scratch_slot];
    memcpy(payload, coded_data, coded_len);
    uint16_t plen = coded_len;

    for (uint32_t k = 0; k < (uint32_t)win_len; k++) {
        uint32_t id = win_start + k;
        uint8_t c = am62_rlnc_coeff(seed, id);
        int32_t id_diff = (int32_t)(id - dec->win_base);
        if (id_diff < 0) {
            /* Cancel already-delivered symbol from history cache! */
            const uint8_t *hdata = NULL;
            uint16_t hlen = 0;
            if (!hist_lookup(dec, id, &hdata, &hlen)) {
                /* Unknown expired symbol -> equation cannot be resolved */
                return;
            }
            if (hlen > plen) {
                memset(payload + plen, 0, (size_t)(hlen - plen));
                plen = hlen;
            }
            am62_gf256_mul_acc(payload, hdata, hlen, c);
            dec->hist_cancellations++;
        } else {
            uint32_t col = (uint32_t)id_diff;
            if (col < dec->win_size) {
                vec[col] = c;
            }
        }
    }

    dec_insert_equation(dec, vec, plen, false, 0);
}
