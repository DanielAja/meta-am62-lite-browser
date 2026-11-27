/*
 * am62_gf256.c - ARM64 NEON vqtbl1q_u8 Split-Nibble GF(2^8) Kernel
 *
 * Mathematical basis:
 *   For b = b_lo ^ (b_hi << 4), a * b = T_lo[a][b_lo] ^ T_hi[a][b_hi].
 *   Each subtable is 16 bytes -> fits in a single 128-bit NEON register.
 *   Total LUT = 8 KB (fits in 25% of Cortex-A53 32 KB L1D cache).
 *   4x unrolling (64 B/iter = 1 cache line) hides A53 in-order TBL latency.
 *
 * SPDX-License-Identifier: MIT
 */

#include "am62_gf256.h"

#include <stdalign.h>
#include <stdbool.h>
#include <string.h>

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#define AM62_HAVE_NEON 1
#else
#define AM62_HAVE_NEON 0
#endif

#define GF256_POLY 0x11Du

alignas(64) static uint8_t g_tbl_lo[256][16];
alignas(64) static uint8_t g_tbl_hi[256][16];
alignas(64) static uint8_t g_inv[256];
static bool g_initialized = false;

static uint8_t gf_mul_slow(uint8_t a, uint8_t b) {
    uint8_t p = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1u) {
            p ^= a;
        }
        uint8_t hi = a & 0x80u;
        a <<= 1;
        if (hi) {
            a ^= (uint8_t)(GF256_POLY & 0xFFu);
        }
        b >>= 1;
    }
    return p;
}

static uint8_t gf_pow(uint8_t a, int exp) {
    uint8_t res = 1;
    while (exp > 0) {
        if (exp & 1) {
            res = gf_mul_slow(res, a);
        }
        a = gf_mul_slow(a, a);
        exp >>= 1;
    }
    return res;
}

void am62_gf256_init(void) {
    if (g_initialized) {
        return;
    }
    g_inv[0] = 0;
    for (int a = 0; a < 256; a++) {
        if (a > 0) {
            /* Fermat's Little Theorem in GF(2^8): a^(-1) = a^(254) */
            g_inv[a] = gf_pow((uint8_t)a, 254);
        }
        for (int nib = 0; nib < 16; nib++) {
            g_tbl_lo[a][nib] = gf_mul_slow((uint8_t)a, (uint8_t)nib);
            g_tbl_hi[a][nib] = gf_mul_slow((uint8_t)a, (uint8_t)(nib << 4));
        }
    }
    g_initialized = true;
}

uint8_t am62_gf256_mul(uint8_t a, uint8_t b) {
    return (uint8_t)(g_tbl_lo[a][b & 0x0Fu] ^ g_tbl_hi[a][b >> 4]);
}

uint8_t am62_gf256_inv(uint8_t a) {
    return g_inv[a];
}

const char *am62_gf256_backend_name(void) {
#if AM62_HAVE_NEON
    return "neon-vqtbl1q-4x";
#else
    return "scalar-nibble";
#endif
}

void am62_gf256_mul_acc(uint8_t *restrict dst,
                        const uint8_t *restrict src,
                        size_t len,
                        uint8_t coeff) {
    if (coeff == 0 || len == 0) {
        return;
    }

    size_t i = 0;

    if (coeff == 1) {
#if AM62_HAVE_NEON
        for (; i + 64 <= len; i += 64) {
            if (i + 256 < len) {
                __builtin_prefetch(src + i + 256, 0, 0);
                __builtin_prefetch(dst + i + 256, 1, 0);
            }
            uint8x16_t d0 = veorq_u8(vld1q_u8(dst + i +  0), vld1q_u8(src + i +  0));
            uint8x16_t d1 = veorq_u8(vld1q_u8(dst + i + 16), vld1q_u8(src + i + 16));
            uint8x16_t d2 = veorq_u8(vld1q_u8(dst + i + 32), vld1q_u8(src + i + 32));
            uint8x16_t d3 = veorq_u8(vld1q_u8(dst + i + 48), vld1q_u8(src + i + 48));
            vst1q_u8(dst + i +  0, d0);
            vst1q_u8(dst + i + 16, d1);
            vst1q_u8(dst + i + 32, d2);
            vst1q_u8(dst + i + 48, d3);
        }
        for (; i + 16 <= len; i += 16) {
            vst1q_u8(dst + i, veorq_u8(vld1q_u8(dst + i), vld1q_u8(src + i)));
        }
#endif
        for (; i < len; i++) {
            dst[i] ^= src[i];
        }
        return;
    }

    const uint8_t *lo = g_tbl_lo[coeff];
    const uint8_t *hi = g_tbl_hi[coeff];

#if AM62_HAVE_NEON
    const uint8x16_t t_lo = vld1q_u8(lo);
    const uint8x16_t t_hi = vld1q_u8(hi);
    const uint8x16_t mask = vdupq_n_u8(0x0F);

    for (; i + 64 <= len; i += 64) {
        if (i + 256 < len) {
            __builtin_prefetch(src + i + 256, 0, 0);
            __builtin_prefetch(dst + i + 256, 1, 0);
        }

        uint8x16_t s0 = vld1q_u8(src + i +  0);
        uint8x16_t s1 = vld1q_u8(src + i + 16);
        uint8x16_t s2 = vld1q_u8(src + i + 32);
        uint8x16_t s3 = vld1q_u8(src + i + 48);

        uint8x16_t d0 = vld1q_u8(dst + i +  0);
        uint8x16_t d1 = vld1q_u8(dst + i + 16);
        uint8x16_t d2 = vld1q_u8(dst + i + 32);
        uint8x16_t d3 = vld1q_u8(dst + i + 48);

        uint8x16_t lo0 = vandq_u8(s0, mask); uint8x16_t hi0 = vshrq_n_u8(s0, 4);
        uint8x16_t lo1 = vandq_u8(s1, mask); uint8x16_t hi1 = vshrq_n_u8(s1, 4);
        uint8x16_t lo2 = vandq_u8(s2, mask); uint8x16_t hi2 = vshrq_n_u8(s2, 4);
        uint8x16_t lo3 = vandq_u8(s3, mask); uint8x16_t hi3 = vshrq_n_u8(s3, 4);

        uint8x16_t p0l = vqtbl1q_u8(t_lo, lo0); uint8x16_t p0h = vqtbl1q_u8(t_hi, hi0);
        uint8x16_t p1l = vqtbl1q_u8(t_lo, lo1); uint8x16_t p1h = vqtbl1q_u8(t_hi, hi1);
        uint8x16_t p2l = vqtbl1q_u8(t_lo, lo2); uint8x16_t p2h = vqtbl1q_u8(t_hi, hi2);
        uint8x16_t p3l = vqtbl1q_u8(t_lo, lo3); uint8x16_t p3h = vqtbl1q_u8(t_hi, hi3);

        d0 = veorq_u8(d0, veorq_u8(p0l, p0h));
        d1 = veorq_u8(d1, veorq_u8(p1l, p1h));
        d2 = veorq_u8(d2, veorq_u8(p2l, p2h));
        d3 = veorq_u8(d3, veorq_u8(p3l, p3h));

        vst1q_u8(dst + i +  0, d0);
        vst1q_u8(dst + i + 16, d1);
        vst1q_u8(dst + i + 32, d2);
        vst1q_u8(dst + i + 48, d3);
    }

    for (; i + 16 <= len; i += 16) {
        uint8x16_t s = vld1q_u8(src + i);
        uint8x16_t d = vld1q_u8(dst + i);
        uint8x16_t pl = vqtbl1q_u8(t_lo, vandq_u8(s, mask));
        uint8x16_t ph = vqtbl1q_u8(t_hi, vshrq_n_u8(s, 4));
        vst1q_u8(dst + i, veorq_u8(d, veorq_u8(pl, ph)));
    }
#endif

    for (; i < len; i++) {
        uint8_t b = src[i];
        dst[i] ^= (uint8_t)(lo[b & 0x0Fu] ^ hi[b >> 4]);
    }
}

void am62_gf256_scale(uint8_t *restrict dst, size_t len, uint8_t coeff) {
    if (coeff == 1 || len == 0) {
        return;
    }
    if (coeff == 0) {
        memset(dst, 0, len);
        return;
    }

    const uint8_t *lo = g_tbl_lo[coeff];
    const uint8_t *hi = g_tbl_hi[coeff];
    size_t i = 0;

#if AM62_HAVE_NEON
    const uint8x16_t t_lo = vld1q_u8(lo);
    const uint8x16_t t_hi = vld1q_u8(hi);
    const uint8x16_t mask = vdupq_n_u8(0x0F);

    for (; i + 64 <= len; i += 64) {
        uint8x16_t s0 = vld1q_u8(dst + i +  0);
        uint8x16_t s1 = vld1q_u8(dst + i + 16);
        uint8x16_t s2 = vld1q_u8(dst + i + 32);
        uint8x16_t s3 = vld1q_u8(dst + i + 48);

        uint8x16_t r0 = veorq_u8(vqtbl1q_u8(t_lo, vandq_u8(s0, mask)),
                                 vqtbl1q_u8(t_hi, vshrq_n_u8(s0, 4)));
        uint8x16_t r1 = veorq_u8(vqtbl1q_u8(t_lo, vandq_u8(s1, mask)),
                                 vqtbl1q_u8(t_hi, vshrq_n_u8(s1, 4)));
        uint8x16_t r2 = veorq_u8(vqtbl1q_u8(t_lo, vandq_u8(s2, mask)),
                                 vqtbl1q_u8(t_hi, vshrq_n_u8(s2, 4)));
        uint8x16_t r3 = veorq_u8(vqtbl1q_u8(t_lo, vandq_u8(s3, mask)),
                                 vqtbl1q_u8(t_hi, vshrq_n_u8(s3, 4)));

        vst1q_u8(dst + i +  0, r0);
        vst1q_u8(dst + i + 16, r1);
        vst1q_u8(dst + i + 32, r2);
        vst1q_u8(dst + i + 48, r3);
    }

    for (; i + 16 <= len; i += 16) {
        uint8x16_t s = vld1q_u8(dst + i);
        uint8x16_t r = veorq_u8(vqtbl1q_u8(t_lo, vandq_u8(s, mask)),
                                vqtbl1q_u8(t_hi, vshrq_n_u8(s, 4)));
        vst1q_u8(dst + i, r);
    }
#endif

    for (; i < len; i++) {
        uint8_t b = dst[i];
        dst[i] = (uint8_t)(lo[b & 0x0Fu] ^ hi[b >> 4]);
    }
}
