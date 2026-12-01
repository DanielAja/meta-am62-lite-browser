/*
 * am62_nv12_pack.c - ARM64 NEON vst2q_u8 YUV420p -> NV12 packer
 *
 * Uses single-instruction ST2 {v0.16b, v1.16b} chroma interleaving on AArch64.
 * At 720p60 (~27.6 MB/s chroma), packing takes <0.3 ms/frame on Cortex-A53.
 *
 * SPDX-License-Identifier: MIT
 */

#include "am62_nv12_pack.h"

#include <stddef.h>
#include <string.h>

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#define AM62_HAVE_NEON 1
#else
#define AM62_HAVE_NEON 0
#endif

static inline void pack_uv_row(const uint8_t *restrict u,
                               const uint8_t *restrict v,
                               uint8_t *restrict uv_dst,
                               int uv_width) {
    int x = 0;
#if AM62_HAVE_NEON
    for (; x + 32 <= uv_width; x += 32) {
        uint8x16x2_t p0 = { .val = { vld1q_u8(u + x),      vld1q_u8(v + x)      } };
        uint8x16x2_t p1 = { .val = { vld1q_u8(u + x + 16), vld1q_u8(v + x + 16) } };
        vst2q_u8(uv_dst + (x * 2),      p0);
        vst2q_u8(uv_dst + (x * 2) + 32, p1);
    }
    for (; x + 16 <= uv_width; x += 16) {
        uint8x16x2_t pair = { .val = { vld1q_u8(u + x), vld1q_u8(v + x) } };
        vst2q_u8(uv_dst + (x * 2), pair);
    }
#endif
    for (; x < uv_width; x++) {
        uv_dst[x * 2]     = u[x];
        uv_dst[x * 2 + 1] = v[x];
    }
}

void am62_pack_uv_to_nv12(const uint8_t *restrict src_u, int src_u_stride,
                          const uint8_t *restrict src_v, int src_v_stride,
                          uint8_t *restrict dst_uv, int dst_uv_stride,
                          int width, int height) {
    const int uv_w = width / 2;
    const int uv_h = height / 2;
    for (int y = 0; y < uv_h; y++) {
        pack_uv_row(src_u + (size_t)y * (size_t)src_u_stride,
                    src_v + (size_t)y * (size_t)src_v_stride,
                    dst_uv + (size_t)y * (size_t)dst_uv_stride,
                    uv_w);
    }
}

void am62_yuv420p_to_nv12(const uint8_t *restrict src_y, int src_y_stride,
                          const uint8_t *restrict src_u, int src_u_stride,
                          const uint8_t *restrict src_v, int src_v_stride,
                          uint8_t *restrict dst_y, int dst_y_stride,
                          uint8_t *restrict dst_uv, int dst_uv_stride,
                          int width, int height) {
    /* Copy luma plane unless caller already decoded Y directly into dst_y */
    if (src_y != dst_y || src_y_stride != dst_y_stride) {
        if (src_y_stride == dst_y_stride && src_y_stride == width) {
            memcpy(dst_y, src_y, (size_t)width * (size_t)height);
        } else {
            for (int y = 0; y < height; y++) {
                memcpy(dst_y + (size_t)y * (size_t)dst_y_stride,
                       src_y + (size_t)y * (size_t)src_y_stride,
                       (size_t)width);
            }
        }
    }

    /* Interleave U and V planes into NV12 UV plane */
    am62_pack_uv_to_nv12(src_u, src_u_stride, src_v, src_v_stride,
                         dst_uv, dst_uv_stride, width, height);
}

static inline void reverse_row_u8(const uint8_t *restrict src,
                                  uint8_t *restrict dst,
                                  int width) {
    int x = 0;
#if AM62_HAVE_NEON
    for (; x + 16 <= width; x += 16) {
        uint8x16_t v = vld1q_u8(src + (width - x - 16));
        /* Reverse all 16 bytes: reverse each 64-bit lane then swap high/low halves */
        uint8x16_t r = vrev64q_u8(v);
        r = vextq_u8(r, r, 8);
        vst1q_u8(dst + x, r);
    }
#endif
    for (; x < width; x++) {
        dst[x] = src[width - 1 - x];
    }
}

static inline void reverse_pack_uv_row(const uint8_t *restrict u,
                                       const uint8_t *restrict v,
                                       uint8_t *restrict uv_dst,
                                       int uv_width) {
    int x = 0;
#if AM62_HAVE_NEON
    for (; x + 16 <= uv_width; x += 16) {
        uint8x16_t vu = vrev64q_u8(vld1q_u8(u + (uv_width - x - 16)));
        uint8x16_t vv = vrev64q_u8(vld1q_u8(v + (uv_width - x - 16)));
        vu = vextq_u8(vu, vu, 8);
        vv = vextq_u8(vv, vv, 8);
        uint8x16x2_t pair = { .val = { vu, vv } };
        vst2q_u8(uv_dst + (x * 2), pair);
    }
#endif
    for (; x < uv_width; x++) {
        int sx = uv_width - 1 - x;
        uv_dst[x * 2]     = u[sx];
        uv_dst[x * 2 + 1] = v[sx];
    }
}

void am62_yuv420p_to_nv12_rot180(const uint8_t *restrict src_y, int src_y_stride,
                                 const uint8_t *restrict src_u, int src_u_stride,
                                 const uint8_t *restrict src_v, int src_v_stride,
                                 uint8_t *restrict dst_y, int dst_y_stride,
                                 uint8_t *restrict dst_uv, int dst_uv_stride,
                                 int width, int height) {
    for (int y = 0; y < height; y++) {
        reverse_row_u8(src_y + (size_t)(height - 1 - y) * (size_t)src_y_stride,
                       dst_y + (size_t)y * (size_t)dst_y_stride,
                       width);
    }
    const int uv_w = width / 2;
    const int uv_h = height / 2;
    for (int y = 0; y < uv_h; y++) {
        int sy = uv_h - 1 - y;
        reverse_pack_uv_row(src_u + (size_t)sy * (size_t)src_u_stride,
                            src_v + (size_t)sy * (size_t)src_v_stride,
                            dst_uv + (size_t)y * (size_t)dst_uv_stride,
                            uv_w);
    }
}
