/*
 * am62_gf256.h - ARM64 NEON vqtbl1q_u8 Split-Nibble GF(2^8) Arithmetic
 *
 * Primitive polynomial: x^8 + x^4 + x^3 + x^2 + 1 (0x11D)
 * Uses 8 KB L1D-resident nibble tables (256 * 32 B) with 4x unrolled 64-byte
 * cache-line loops tuned for in-order Cortex-A53 pipelines.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_GF256_H
#define AM62_GF256_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize L1D-resident split-nibble multiplication and inverse tables.
 * Safe to call multiple times (idempotent). */
void am62_gf256_init(void);

/* Scalar GF(2^8) multiply and inverse (0x11D). */
uint8_t am62_gf256_mul(uint8_t a, uint8_t b);
uint8_t am62_gf256_inv(uint8_t a);

/* Vectorized dst[i] ^= coeff * src[i] for i in [0, len).
 * Automatically uses 4x-unrolled ARM64 NEON vqtbl1q_u8 on aarch64. */
void am62_gf256_mul_acc(uint8_t *restrict dst,
                        const uint8_t *restrict src,
                        size_t len,
                        uint8_t coeff);

/* Vectorized in-place scaling: dst[i] = coeff * dst[i] for i in [0, len). */
void am62_gf256_scale(uint8_t *restrict dst, size_t len, uint8_t coeff);

/* Returns "neon-vqtbl1q-4x" on aarch64 or "scalar-nibble" on fallback hosts. */
const char *am62_gf256_backend_name(void);

#ifdef __cplusplus
}
#endif

#endif /* AM62_GF256_H */
