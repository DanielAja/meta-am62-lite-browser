/*
 * am62_h264_decoder.h - In-Process Slice-Threaded H.264 Decoder + Direct-Y CMA Binding
 *
 * Designed for TI AM62x (quad Cortex-A53, 512 MB RAM, no hardware H.264 VPU):
 *   - Configures FFmpeg libavcodec with:
 *       * FF_THREAD_SLICE + thread_count = 4 (sub-frame latency across all 4 A53 cores)
 *       * AV_CODEC_FLAG_LOW_DELAY + AV_CODEC_FLAG2_FAST
 *       * Optional AVDISCARD_NONREF loop-filter skip during CPU pressure
 *       * Custom avctx->get_buffer2 binding Y directly into a CMA DMA-BUF slot
 *         (4.0 B/px DDR traffic: zero Y memcpy + NEON vst2q_u8 UV interleave)
 *   - Tracks EWMA per-frame decode latency in 0.1 ms units (decode_ms_x10),
 *     feeding directly into am62_rx_bridge reverse telemetry to the AM64 shaper.
 *   - Guarded by #ifdef HAVE_LIBAVCODEC with a deterministic host mock decoder
 *     path so unit tests, benchmarks, and bridge integration compile and run
 *     identically on macOS / hosts without FFmpeg installed.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_H264_DECODER_H
#define AM62_H264_DECODER_H

#include "am62_dmabuf_pool.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Callback invoked for each decoded NV12 frame residing in a CMA DMA-BUF slot.
 * The slot is valid and cache-synced (DMA_BUF_IOCTL_SYNC END|WRITE already run)
 * for the duration of the callback. To retain ownership asynchronously (e.g.,
 * pending a DRM/KMS atomic page flip), call am62_dmabuf_slot_ref(slot) inside
 * the callback and am62_dmabuf_pool_release(pool, slot) once flipped.
 */
typedef void (*am62_h264_frame_cb)(am62_dmabuf_slot_t *slot,
                                   uint64_t pts_us,
                                   uint32_t decode_us,
                                   bool direct_y,
                                   void *user_ctx);

typedef enum {
    AM62_THREAD_AUTO  = 0, /* Start FF_THREAD_SLICE; switch to FF_THREAD_FRAME after 3 single-slice AUs */
    AM62_THREAD_SLICE = 1, /* Force FF_THREAD_SLICE */
    AM62_THREAD_FRAME = 2  /* Force FF_THREAD_FRAME (capped to min(thread_count, 3)) */
} am62_h264_thread_mode_t;

typedef struct {
    uint32_t                thread_count;            /* Default 4, clamped 1..4 */
    am62_h264_thread_mode_t thread_mode;             /* Default AM62_THREAD_AUTO */
    bool                    skip_loop_filter_nonref; /* Optional AVDISCARD_NONREF */
    bool                    enable_direct_y;         /* Default true: 4.0 B/px get_buffer2 */
    am62_dmabuf_pool_t     *dmabuf_pool;             /* Required pre-allocated NV12 pool */
    am62_h264_frame_cb      on_frame;                /* Optional decoded frame sink */
    void                   *user_ctx;
} am62_h264_dec_cfg_t;

typedef struct am62_h264_dec am62_h264_dec_t;

typedef struct {
    uint64_t                frames_decoded;
    uint64_t                direct_y_frames;
    uint64_t                fallback_frames;
    uint64_t                decode_errors;
    uint64_t                pool_drops;
    double                  decode_ewma_ms;
    uint16_t                decode_ewma_x10;
    am62_h264_thread_mode_t effective_thread_mode;
    uint32_t                effective_threads;
    uint64_t                single_slice_fallbacks;
    uint32_t                last_au_slices;
} am62_h264_dec_stats_t;

/* Create and configure the slice-threaded H.264 decoder (returns NULL on failure). */
am62_h264_dec_t *am62_h264_dec_create(const am62_h264_dec_cfg_t *cfg);

/* Flush and destroy decoder, releasing all held CMA DMA-BUF references cleanly. */
void am62_h264_dec_destroy(am62_h264_dec_t *dec);

/*
 * Feed H.264 Annex-B bytes (arbitrary chunking / NAL fragments supported).
 * Returns number of decoded frames emitted during this call, or -1 on fatal error.
 */
int am62_h264_dec_feed(am62_h264_dec_t *dec,
                       const uint8_t *annexb_data,
                       size_t len,
                       uint64_t pts_us);

/* Flush any buffered frames at end-of-stream. Returns frames emitted. */
int am62_h264_dec_flush(am62_h264_dec_t *dec);

/* Lock-free read of EWMA frame decode latency in 0.1 ms units (for am62_telemetry_t). */
uint16_t am62_h264_dec_ewma_ms_x10(const am62_h264_dec_t *dec);

/* Count VCL H.264 slice NAL units (types 1 and 5) in an Annex-B Access Unit. */
uint32_t am62_h264_count_vcl_slices(const uint8_t *annexb_data, size_t len);

/* Lock-free getters for active threading mode, thread count, and fallback counter. */
am62_h264_thread_mode_t am62_h264_dec_effective_thread_mode(const am62_h264_dec_t *dec);
uint32_t am62_h264_dec_effective_threads(const am62_h264_dec_t *dec);
uint64_t am62_h264_dec_single_slice_fallbacks(const am62_h264_dec_t *dec);
const char *am62_h264_thread_mode_name(am62_h264_thread_mode_t mode);

/* Snapshot decoder counters and EWMA latency. */
void am62_h264_dec_get_stats(const am62_h264_dec_t *dec, am62_h264_dec_stats_t *out);

/* Returns "libavcodec-slice" when compiled with HAVE_LIBAVCODEC, else "mock-host-direct-y". */
const char *am62_h264_dec_backend_name(void);

#ifdef __cplusplus
}
#endif

#endif /* AM62_H264_DECODER_H */
