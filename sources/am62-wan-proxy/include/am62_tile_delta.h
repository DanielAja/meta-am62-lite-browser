/*
 * SPDX-License-Identifier: MIT
 *
 * am62_tile_delta.h - ARM64 NEON 64x64 Tile-Delta Engine with Motion Physics Guard
 */

#ifndef AM62_TILE_DELTA_H
#define AM62_TILE_DELTA_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AM62_TILE_SIZE              64U
#define AM62_TILE_DEFAULT_MAX_RATIO 0.15f
#define AM62_TILE_MAGIC             0x5444U /* 'T', 'D' */
#define AM62_TILE_PKT_HDR_SIZE      12U

typedef enum {
    AM62_TILE_OK                   =  0,
    AM62_TILE_USE_H264_PASSTHROUGH =  1, /* Motion > max_motion_ratio; bypass tile delta */
    AM62_TILE_ERR_ARG              = -1,
    AM62_TILE_ERR_OVERFLOW         = -2,
    AM62_TILE_ERR_CORRUPT          = -3
} am62_tile_status_t;

typedef struct {
    float max_motion_ratio; /* Default 0.15f (15% changed tiles) */
} am62_tile_config_t;

typedef struct {
    uint32_t total_tiles;
    uint32_t changed_tiles;
    float    changed_ratio;
    size_t   raw_bytes;
    size_t   delta_bytes;
} am62_tile_stats_t;

/*
 * Compare cur_frame against prev_frame in 64x64 tiles (ARM64 NEON accelerated).
 *
 * If changed_tiles / total_tiles > cfg->max_motion_ratio (default 0.15),
 * immediately returns AM62_TILE_USE_H264_PASSTHROUGH so the caller falls back
 * to H.264 instead of saturating the 3 Mbaud UART link.
 *
 * Otherwise packs changed tile indices + XOR deltas into out_buf and returns AM62_TILE_OK.
 */
am62_tile_status_t am62_tile_delta_encode(
    const uint8_t            *prev_frame,
    const uint8_t            *cur_frame,
    uint32_t                  width,
    uint32_t                  height,
    uint32_t                  stride,
    const am62_tile_config_t *cfg,
    uint8_t                  *out_buf,
    size_t                    out_cap,
    size_t                   *out_len,
    am62_tile_stats_t        *stats
);

/*
 * Apply a packed tile-delta packet in-place onto frame_buf (containing prev_frame),
 * reconstructing the bit-exact current frame on the AM62 side.
 */
am62_tile_status_t am62_tile_delta_apply(
    uint8_t       *frame_buf,
    uint32_t       width,
    uint32_t       height,
    uint32_t       stride,
    const uint8_t *delta_buf,
    size_t         delta_len
);

#ifdef __cplusplus
}
#endif

#endif /* AM62_TILE_DELTA_H */
