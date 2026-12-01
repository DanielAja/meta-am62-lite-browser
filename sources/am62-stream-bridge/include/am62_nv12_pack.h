/*
 * am62_nv12_pack.h - Fast ARM64 NEON YUV420p -> NV12 chroma interleaver
 *
 * Packs planar U/V (from FFmpeg software H.264 decode) into interleaved NV12
 * inside a pre-allocated /dev/dma_heap/linux,cma buffer for zero-GPU tidss scanout.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_NV12_PACK_H
#define AM62_NV12_PACK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void am62_yuv420p_to_nv12(const uint8_t *restrict src_y, int src_y_stride,
                          const uint8_t *restrict src_u, int src_u_stride,
                          const uint8_t *restrict src_v, int src_v_stride,
                          uint8_t *restrict dst_y, int dst_y_stride,
                          uint8_t *restrict dst_uv, int dst_uv_stride,
                          int width, int height);

/*
 * 4.0 B/px direct-luma mode: Y plane was decoded directly into the CMA DMA-BUF
 * slot via avctx->get_buffer2, so only planar U/V need NEON vst2q_u8 interleaving.
 */
void am62_pack_uv_to_nv12(const uint8_t *restrict src_u, int src_u_stride,
                          const uint8_t *restrict src_v, int src_v_stride,
                          uint8_t *restrict dst_uv, int dst_uv_stride,
                          int width, int height);

/* Fast ARM64 NEON 180-degree pre-rotation during YUV420p -> NV12 packing.
 * Unlocks zero-compositing tidss hardware scanout under Sway `transform 180`
 * (since TI AM62x tidss DSS7-UL has no hardware rotation engine) when paired
 * with wl_surface_set_buffer_transform(WL_OUTPUT_TRANSFORM_180). */
void am62_yuv420p_to_nv12_rot180(const uint8_t *restrict src_y, int src_y_stride,
                                 const uint8_t *restrict src_u, int src_u_stride,
                                 const uint8_t *restrict src_v, int src_v_stride,
                                 uint8_t *restrict dst_y, int dst_y_stride,
                                 uint8_t *restrict dst_uv, int dst_uv_stride,
                                 int width, int height);

#ifdef __cplusplus
}
#endif

#endif /* AM62_NV12_PACK_H */
