/*
 * SPDX-License-Identifier: MIT
 *
 * am62_tile_delta.c - ARM64 NEON 64x64 Tile-Delta Engine with Motion Physics Guard
 */

#include "am62_tile_delta.h"

#include <string.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#include <arm_neon.h>
#define AM62_HAVE_NEON 1
#else
#define AM62_HAVE_NEON 0
#endif

#define AM62_TILE_MODE_RAW_XOR 0U
#define AM62_TILE_MODE_RLE_XOR 1U

static inline void store_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8) & 0xFFU);
}

static inline uint16_t load_le16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

/*
 * Fast 64x64 tile change detector using ARM64 NEON veorq_u8 + vmaxvq_u8
 * (with portable C11 fallback for non-ARM64 hosts).
 */
static int tile_differs(
    const uint8_t *prev,
    const uint8_t *cur,
    uint32_t       tw,
    uint32_t       th,
    uint32_t       stride
) {
#if AM62_HAVE_NEON
    if (tw == AM62_TILE_SIZE) {
        for (uint32_t y = 0; y < th; ++y) {
            const uint8_t *p = prev + (size_t)y * stride;
            const uint8_t *c = cur + (size_t)y * stride;

            uint8x16_t d0 = veorq_u8(vld1q_u8(p +  0), vld1q_u8(c +  0));
            uint8x16_t d1 = veorq_u8(vld1q_u8(p + 16), vld1q_u8(c + 16));
            uint8x16_t d2 = veorq_u8(vld1q_u8(p + 32), vld1q_u8(c + 32));
            uint8x16_t d3 = veorq_u8(vld1q_u8(p + 48), vld1q_u8(c + 48));

            uint8x16_t acc = vorrq_u8(vorrq_u8(d0, d1), vorrq_u8(d2, d3));
            if (vmaxvq_u8(acc) != 0U) {
                return 1;
            }
        }
        return 0;
    }
#endif

    for (uint32_t y = 0; y < th; ++y) {
        const uint8_t *p = prev + (size_t)y * stride;
        const uint8_t *c = cur + (size_t)y * stride;
        uint32_t x = 0U;

#if AM62_HAVE_NEON
        for (; x + 16U <= tw; x += 16U) {
            uint8x16_t d = veorq_u8(vld1q_u8(p + x), vld1q_u8(c + x));
            if (vmaxvq_u8(d) != 0U) {
                return 1;
            }
        }
#else
        for (; x + 8U <= tw; x += 8U) {
            uint64_t vp = 0, vc = 0;
            memcpy(&vp, p + x, 8U);
            memcpy(&vc, c + x, 8U);
            if ((vp ^ vc) != 0ULL) {
                return 1;
            }
        }
#endif
        for (; x < tw; ++x) {
            if (p[x] != c[x]) {
                return 1;
            }
        }
    }
    return 0;
}

static void compute_tile_xor(
    const uint8_t *prev,
    const uint8_t *cur,
    uint32_t       tw,
    uint32_t       th,
    uint32_t       stride,
    uint8_t       *xor_out
) {
    for (uint32_t y = 0; y < th; ++y) {
        const uint8_t *p = prev + (size_t)y * stride;
        const uint8_t *c = cur + (size_t)y * stride;
        uint8_t *dst = xor_out + (size_t)y * tw;
        uint32_t x = 0U;

#if AM62_HAVE_NEON
        for (; x + 16U <= tw; x += 16U) {
            uint8x16_t d = veorq_u8(vld1q_u8(p + x), vld1q_u8(c + x));
            vst1q_u8(dst + x, d);
        }
#endif
        for (; x < tw; ++x) {
            dst[x] = (uint8_t)(p[x] ^ c[x]);
        }
    }
}

/*
 * Compact Zero-RLE for XOR deltas:
 *   0x00 <count: 1..255> -> <count> zero bytes
 *   <non-zero byte>      -> literal non-zero XOR byte
 * Returns encoded length, or > max_out if it wouldn't beat raw XOR.
 */
static size_t rle_encode_xor(const uint8_t *src, size_t len, uint8_t *dst, size_t max_out) {
    size_t i = 0U;
    size_t w = 0U;

    while (i < len) {
        if (src[i] == 0U) {
            size_t run = 1U;
            while (i + run < len && src[i + run] == 0U && run < 255U) {
                run++;
            }
            if (w + 2U > max_out) {
                return max_out + 1U;
            }
            dst[w++] = 0x00U;
            dst[w++] = (uint8_t)run;
            i += run;
        } else {
            if (w + 1U > max_out) {
                return max_out + 1U;
            }
            dst[w++] = src[i++];
        }
    }
    return w;
}

static int rle_decode_xor(const uint8_t *src, size_t src_len, uint8_t *dst, size_t expected_len) {
    size_t i = 0U;
    size_t w = 0U;

    while (i < src_len) {
        uint8_t b = src[i++];
        if (b == 0x00U) {
            if (i >= src_len) {
                return -1;
            }
            uint8_t run = src[i++];
            if (run == 0U || w + run > expected_len) {
                return -1;
            }
            memset(dst + w, 0, run);
            w += run;
        } else {
            if (w >= expected_len) {
                return -1;
            }
            dst[w++] = b;
        }
    }

    return (w == expected_len) ? 0 : -1;
}

static void apply_tile_xor(
    uint8_t       *frame_tile,
    uint32_t       tw,
    uint32_t       th,
    uint32_t       stride,
    const uint8_t *xor_in
) {
    for (uint32_t y = 0; y < th; ++y) {
        uint8_t *f = frame_tile + (size_t)y * stride;
        const uint8_t *d = xor_in + (size_t)y * tw;
        uint32_t x = 0U;

#if AM62_HAVE_NEON
        for (; x + 16U <= tw; x += 16U) {
            uint8x16_t v = veorq_u8(vld1q_u8(f + x), vld1q_u8(d + x));
            vst1q_u8(f + x, v);
        }
#endif
        for (; x < tw; ++x) {
            f[x] ^= d[x];
        }
    }
}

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
) {
    if (!prev_frame || !cur_frame || !out_buf || !out_len ||
        width == 0U || height == 0U || stride < width ||
        width > 65535U || height > 65535U) {
        return AM62_TILE_ERR_ARG;
    }

    float max_ratio = (cfg && cfg->max_motion_ratio > 0.0f)
        ? cfg->max_motion_ratio
        : AM62_TILE_DEFAULT_MAX_RATIO;

    uint32_t tiles_x = (width + AM62_TILE_SIZE - 1U) / AM62_TILE_SIZE;
    uint32_t tiles_y = (height + AM62_TILE_SIZE - 1U) / AM62_TILE_SIZE;
    uint32_t total_tiles = tiles_x * tiles_y;
    if (total_tiles > 65535U) {
        return AM62_TILE_ERR_ARG;
    }

    /* Pass 1: Fast NEON scan to count changed tiles and enforce motion physics guard. */
    uint32_t changed_tiles = 0U;
    uint32_t max_allowed = (uint32_t)(max_ratio * (float)total_tiles);

    /* Stack bitmap for up to 4096 tiles (supports up to 4K frames with zero malloc) */
    uint8_t changed_map[512];
    int use_bitmap = (total_tiles <= sizeof(changed_map) * 8U);
    if (use_bitmap) {
        memset(changed_map, 0, (total_tiles + 7U) / 8U);
    }

    for (uint32_t ty = 0; ty < tiles_y; ++ty) {
        uint32_t y0 = ty * AM62_TILE_SIZE;
        uint32_t th = (y0 + AM62_TILE_SIZE <= height) ? AM62_TILE_SIZE : (height - y0);

        for (uint32_t tx = 0; tx < tiles_x; ++tx) {
            uint32_t x0 = tx * AM62_TILE_SIZE;
            uint32_t tw = (x0 + AM62_TILE_SIZE <= width) ? AM62_TILE_SIZE : (width - x0);

            size_t off = (size_t)y0 * stride + x0;
            if (tile_differs(prev_frame + off, cur_frame + off, tw, th, stride)) {
                uint32_t idx = ty * tiles_x + tx;
                if (use_bitmap) {
                    changed_map[idx >> 3] |= (uint8_t)(1U << (idx & 7U));
                }
                changed_tiles++;
                if (changed_tiles > max_allowed) {
                    /* Early-exit motion physics guard: switch to H.264 passthrough */
                    if (stats) {
                        stats->total_tiles = total_tiles;
                        stats->changed_tiles = changed_tiles;
                        stats->changed_ratio = (float)changed_tiles / (float)total_tiles;
                        stats->raw_bytes = (size_t)width * height;
                        stats->delta_bytes = 0U;
                    }
                    *out_len = 0U;
                    return AM62_TILE_USE_H264_PASSTHROUGH;
                }
            }
        }
    }

    if (out_cap < AM62_TILE_PKT_HDR_SIZE) {
        return AM62_TILE_ERR_OVERFLOW;
    }

    /* Write 12-byte packet header */
    store_le16(out_buf +  0, AM62_TILE_MAGIC);
    out_buf[2] = 0U; /* flags */
    out_buf[3] = 0U; /* reserved */
    store_le16(out_buf +  4, (uint16_t)width);
    store_le16(out_buf +  6, (uint16_t)height);
    store_le16(out_buf +  8, (uint16_t)changed_tiles);
    store_le16(out_buf + 10, (uint16_t)total_tiles);

    size_t wpos = AM62_TILE_PKT_HDR_SIZE;
    uint8_t xor_scratch[AM62_TILE_SIZE * AM62_TILE_SIZE];
    uint8_t rle_scratch[AM62_TILE_SIZE * AM62_TILE_SIZE];

    /* Pass 2: Pack only changed tile indices + XOR (RLE or raw, whichever is smaller) */
    for (uint32_t ty = 0; ty < tiles_y; ++ty) {
        uint32_t y0 = ty * AM62_TILE_SIZE;
        uint32_t th = (y0 + AM62_TILE_SIZE <= height) ? AM62_TILE_SIZE : (height - y0);

        for (uint32_t tx = 0; tx < tiles_x; ++tx) {
            uint32_t idx = ty * tiles_x + tx;
            int is_changed = 0;
            uint32_t x0 = tx * AM62_TILE_SIZE;
            uint32_t tw = (x0 + AM62_TILE_SIZE <= width) ? AM62_TILE_SIZE : (width - x0);
            size_t off = (size_t)y0 * stride + x0;

            if (use_bitmap) {
                is_changed = (changed_map[idx >> 3] & (uint8_t)(1U << (idx & 7U))) != 0U;
            } else {
                is_changed = tile_differs(prev_frame + off, cur_frame + off, tw, th, stride);
            }

            if (!is_changed) {
                continue;
            }

            size_t raw_tile_bytes = (size_t)tw * th;
            compute_tile_xor(prev_frame + off, cur_frame + off, tw, th, stride, xor_scratch);

            size_t rle_len = rle_encode_xor(xor_scratch, raw_tile_bytes, rle_scratch, raw_tile_bytes - 1U);
            uint8_t mode;
            const uint8_t *payload;
            size_t payload_len;

            if (rle_len < raw_tile_bytes) {
                mode = AM62_TILE_MODE_RLE_XOR;
                payload = rle_scratch;
                payload_len = rle_len;
            } else {
                mode = AM62_TILE_MODE_RAW_XOR;
                payload = xor_scratch;
                payload_len = raw_tile_bytes;
            }

            /* Tile record header: tile_idx (2B) + mode (1B) + payload_len (2B) */
            if (wpos + 5U + payload_len > out_cap) {
                return AM62_TILE_ERR_OVERFLOW;
            }

            store_le16(out_buf + wpos, (uint16_t)idx);
            out_buf[wpos + 2U] = mode;
            store_le16(out_buf + wpos + 3U, (uint16_t)payload_len);
            wpos += 5U;

            memcpy(out_buf + wpos, payload, payload_len);
            wpos += payload_len;
        }
    }

    *out_len = wpos;
    if (stats) {
        stats->total_tiles = total_tiles;
        stats->changed_tiles = changed_tiles;
        stats->changed_ratio = (float)changed_tiles / (float)total_tiles;
        stats->raw_bytes = (size_t)width * height;
        stats->delta_bytes = wpos;
    }

    return AM62_TILE_OK;
}

am62_tile_status_t am62_tile_delta_apply(
    uint8_t       *frame_buf,
    uint32_t       width,
    uint32_t       height,
    uint32_t       stride,
    const uint8_t *delta_buf,
    size_t         delta_len
) {
    if (!frame_buf || !delta_buf || delta_len < AM62_TILE_PKT_HDR_SIZE ||
        width == 0U || height == 0U || stride < width) {
        return AM62_TILE_ERR_ARG;
    }

    uint16_t magic = load_le16(delta_buf + 0);
    uint16_t pkt_w = load_le16(delta_buf + 4);
    uint16_t pkt_h = load_le16(delta_buf + 6);
    uint16_t changed_count = load_le16(delta_buf + 8);
    uint16_t pkt_total = load_le16(delta_buf + 10);

    uint32_t tiles_x = (width + AM62_TILE_SIZE - 1U) / AM62_TILE_SIZE;
    uint32_t tiles_y = (height + AM62_TILE_SIZE - 1U) / AM62_TILE_SIZE;
    uint32_t total_tiles = tiles_x * tiles_y;

    if (magic != AM62_TILE_MAGIC || pkt_w != width || pkt_h != height || pkt_total != total_tiles) {
        return AM62_TILE_ERR_CORRUPT;
    }

    size_t rpos = AM62_TILE_PKT_HDR_SIZE;
    uint8_t xor_scratch[AM62_TILE_SIZE * AM62_TILE_SIZE];

    for (uint16_t i = 0; i < changed_count; ++i) {
        if (rpos + 5U > delta_len) {
            return AM62_TILE_ERR_CORRUPT;
        }
        uint16_t idx = load_le16(delta_buf + rpos);
        uint8_t mode = delta_buf[rpos + 2U];
        uint16_t plen = load_le16(delta_buf + rpos + 3U);
        rpos += 5U;

        if (idx >= total_tiles || rpos + plen > delta_len) {
            return AM62_TILE_ERR_CORRUPT;
        }

        uint32_t ty = idx / tiles_x;
        uint32_t tx = idx % tiles_x;
        uint32_t y0 = ty * AM62_TILE_SIZE;
        uint32_t x0 = tx * AM62_TILE_SIZE;
        uint32_t th = (y0 + AM62_TILE_SIZE <= height) ? AM62_TILE_SIZE : (height - y0);
        uint32_t tw = (x0 + AM62_TILE_SIZE <= width) ? AM62_TILE_SIZE : (width - x0);
        size_t expected = (size_t)tw * th;

        const uint8_t *xor_src = NULL;
        if (mode == AM62_TILE_MODE_RAW_XOR) {
            if (plen != expected) {
                return AM62_TILE_ERR_CORRUPT;
            }
            xor_src = delta_buf + rpos;
        } else if (mode == AM62_TILE_MODE_RLE_XOR) {
            if (rle_decode_xor(delta_buf + rpos, plen, xor_scratch, expected) != 0) {
                return AM62_TILE_ERR_CORRUPT;
            }
            xor_src = xor_scratch;
        } else {
            return AM62_TILE_ERR_CORRUPT;
        }

        rpos += plen;
        apply_tile_xor(frame_buf + (size_t)y0 * stride + x0, tw, th, stride, xor_src);
    }

    return (rpos == delta_len) ? AM62_TILE_OK : AM62_TILE_ERR_CORRUPT;
}
