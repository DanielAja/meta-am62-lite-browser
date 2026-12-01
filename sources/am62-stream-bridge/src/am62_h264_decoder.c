/*
 * am62_h264_decoder.c - In-Process Slice-Threaded H.264 Decoder Implementation
 *
 * Compiled with -DHAVE_LIBAVCODEC on Linux targets where libavcodec + libavutil
 * are available; falls back to an allocation-free host mock decoder that still
 * parses Annex-B NALs, acquires CMA/aligned64 DMA-BUF slots, runs direct-Y +
 * NEON vst2q_u8 UV packing, and updates EWMA decode latency telemetry.
 *
 * SPDX-License-Identifier: MIT
 */

#define _POSIX_C_SOURCE 200809L
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include "am62_h264_decoder.h"

#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef HAVE_LIBAVCODEC
#include <libavcodec/avcodec.h>
#include <libavutil/buffer.h>
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
#endif

static uint64_t dec_now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

typedef struct {
    am62_dmabuf_pool_t *pool;
    am62_dmabuf_slot_t *slot;
} am62_slot_ref_t;

struct am62_h264_dec {
    am62_h264_dec_cfg_t cfg;

    /* Per-slot ref descriptors (zero malloc inside get_buffer2!) */
    am62_slot_ref_t     slot_refs[AM62_DMABUF_MAX_SLOTS];

    /* EWMA decode latency tracking (0.1 ms units for reverse telemetry) */
    bool                ewma_valid;
    double              decode_ewma_ms;
    _Atomic uint32_t    decode_ewma_x10;

    /* Threading state & single-slice auto-fallback tracking */
    am62_h264_thread_mode_t effective_thread_mode;
    uint32_t            effective_threads;
    uint32_t            consecutive_single_slice_aus;
    uint32_t            last_au_slices;
    uint64_t            single_slice_fallbacks;
    _Atomic uint32_t    effective_mode_atomic;
    _Atomic uint32_t    effective_threads_atomic;
    _Atomic uint64_t    single_slice_fallbacks_atomic;

    /* Statistics */
    uint64_t            frames_decoded;
    uint64_t            direct_y_frames;
    uint64_t            fallback_frames;
    uint64_t            decode_errors;
    uint64_t            pool_drops;

#ifdef HAVE_LIBAVCODEC
    const AVCodec       *codec;
    AVCodecContext      *avctx;
    AVCodecParserContext *parser;
    AVPacket            *pkt;
    AVFrame             *frame;
#else
    /* Host mock decoder scratch planes (pre-allocated once at create) */
    uint8_t             *mock_y;
    uint8_t             *mock_u;
    uint8_t             *mock_v;
    uint32_t             mock_y_stride;
    uint32_t             mock_uv_stride;
    uint32_t             mock_seq;
#endif
};

static void record_decode_latency(am62_h264_dec_t *dec, uint32_t decode_us) {
    double ms = (double)decode_us * 1e-3;
    dec->decode_ewma_ms = dec->ewma_valid
                              ? (0.8 * dec->decode_ewma_ms + 0.2 * ms)
                              : ms;
    dec->ewma_valid = true;

    uint32_t x10 = (uint32_t)(dec->decode_ewma_ms * 10.0 + 0.5);
    if (x10 > 65535u) x10 = 65535u;
    atomic_store_explicit(&dec->decode_ewma_x10, x10, memory_order_relaxed);
}

#ifdef HAVE_LIBAVCODEC

static void am62_dmabuf_avbuf_free(void *opaque, uint8_t *data) {
    (void)data;
    am62_slot_ref_t *ref = (am62_slot_ref_t *)opaque;
    if (ref && ref->pool && ref->slot) {
        am62_dmabuf_pool_release(ref->pool, ref->slot);
    }
}

/*
 * Custom libavcodec get_buffer2 callback:
 * Binds AVFrame plane 0 (Y) directly into a pre-allocated CMA DMA-BUF slot so
 * libavcodec decodes luma straight into tidss scanout memory (4.0 B/px mode).
 * Falls back transparently to avcodec_default_get_buffer2 if all CMA slots are
 * currently pinned in the H.264 DPB or dimensions/format do not match.
 */
static int am62_h264_get_buffer2(AVCodecContext *avctx, AVFrame *frame, int flags) {
    am62_h264_dec_t *dec = (am62_h264_dec_t *)avctx->opaque;
    am62_dmabuf_pool_t *pool = dec ? dec->cfg.dmabuf_pool : NULL;

    if (!pool || pool->num_slots == 0 ||
        frame->format != AV_PIX_FMT_YUV420P ||
        frame->width <= 0 || frame->height <= 0 ||
        (uint32_t)frame->width > pool->slots[0].y_stride ||
        (uint32_t)frame->height > pool->slots[0].padded_height) {
        return avcodec_default_get_buffer2(avctx, frame, flags);
    }

    am62_dmabuf_slot_t *slot = am62_dmabuf_pool_acquire(pool);
    if (!slot) {
        /* All CMA slots are pinned by DPB/display: degrade cleanly to heap */
        return avcodec_default_get_buffer2(avctx, frame, flags);
    }

    const size_t uv_plane_stride = (size_t)(slot->y_stride / 2u);
    const size_t uv_plane_bytes  = uv_plane_stride * (size_t)(slot->padded_height / 2u) + 64u;

    AVBufferRef *y_ref = av_buffer_create(slot->y_plane,
                                          slot->y_size,
                                          am62_dmabuf_avbuf_free,
                                          &dec->slot_refs[slot->index],
                                          0);
    if (!y_ref) {
        am62_dmabuf_pool_release(pool, slot);
        return avcodec_default_get_buffer2(avctx, frame, flags);
    }

    AVBufferRef *u_ref = av_buffer_alloc(uv_plane_bytes);
    AVBufferRef *v_ref = av_buffer_alloc(uv_plane_bytes);
    if (!u_ref || !v_ref) {
        av_buffer_unref(&u_ref);
        av_buffer_unref(&v_ref);
        av_buffer_unref(&y_ref); /* Automatically releases CMA slot via callback */
        return avcodec_default_get_buffer2(avctx, frame, flags);
    }

    frame->buf[0] = y_ref;
    frame->buf[1] = u_ref;
    frame->buf[2] = v_ref;

    frame->data[0]     = slot->y_plane;
    frame->linesize[0] = (int)slot->y_stride;
    frame->data[1]     = u_ref->data;
    frame->linesize[1] = (int)uv_plane_stride;
    frame->data[2]     = v_ref->data;
    frame->linesize[2] = (int)uv_plane_stride;
    frame->extended_data = frame->data;
    frame->opaque        = slot;
    slot->direct_y_bound = true;
    return 0;
}

static bool is_pool_slot(const am62_dmabuf_pool_t *pool, const void *ptr) {
    if (!pool || !ptr) return false;
    const am62_dmabuf_slot_t *s = (const am62_dmabuf_slot_t *)ptr;
    return (s >= &pool->slots[0] && s < &pool->slots[pool->num_slots]);
}

static int drain_avcodec_frames(am62_h264_dec_t *dec, uint64_t t0_us, uint64_t pts_us) {
    am62_dmabuf_pool_t *pool = dec->cfg.dmabuf_pool;
    int emitted = 0;

    for (;;) {
        int rc = avcodec_receive_frame(dec->avctx, dec->frame);
        if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) {
            break;
        }
        if (rc < 0) {
            dec->decode_errors++;
            break;
        }

        am62_dmabuf_slot_t *slot = NULL;
        bool direct_y = false;

        if (is_pool_slot(pool, dec->frame->opaque)) {
            am62_dmabuf_slot_t *bound = (am62_dmabuf_slot_t *)dec->frame->opaque;
            if (dec->frame->data[0] == bound->y_plane &&
                dec->frame->linesize[0] == (int)bound->y_stride) {
                slot = bound;
                am62_dmabuf_slot_ref(slot); /* Hold display ref across callback */
                am62_dmabuf_pack_uv_direct_y(pool, slot,
                                             dec->frame->data[1], dec->frame->linesize[1],
                                             dec->frame->data[2], dec->frame->linesize[2]);
                direct_y = true;
                dec->direct_y_frames++;
            }
        }

        if (!slot) {
            slot = am62_dmabuf_pool_acquire(pool);
            if (!slot) {
                dec->pool_drops++;
                av_frame_unref(dec->frame);
                continue;
            }
            am62_dmabuf_pack_yuv420p(pool, slot,
                                     dec->frame->data[0], dec->frame->linesize[0],
                                     dec->frame->data[1], dec->frame->linesize[1],
                                     dec->frame->data[2], dec->frame->linesize[2]);
            dec->fallback_frames++;
        }

        am62_dmabuf_pool_finish_write(pool, slot);

        uint64_t t1_us = dec_now_us();
        uint32_t decode_us = (t1_us >= t0_us) ? (uint32_t)(t1_us - t0_us) : 0u;
        record_decode_latency(dec, decode_us);
        dec->frames_decoded++;
        emitted++;

        uint64_t out_pts = (dec->frame->pts != AV_NOPTS_VALUE)
                               ? (uint64_t)dec->frame->pts
                               : pts_us;
        if (dec->cfg.on_frame) {
            dec->cfg.on_frame(slot, out_pts, decode_us, direct_y, dec->cfg.user_ctx);
        }

        am62_dmabuf_pool_release(pool, slot);
        av_frame_unref(dec->frame);
        t0_us = dec_now_us();
    }

    return emitted;
}

static bool open_avcodec_ctx(am62_h264_dec_t *dec,
                             am62_h264_thread_mode_t mode,
                             uint32_t threads) {
    AVCodecContext *ctx = avcodec_alloc_context3(dec->codec);
    if (!ctx) {
        return false;
    }

    ctx->thread_type      = (mode == AM62_THREAD_FRAME) ? FF_THREAD_FRAME : FF_THREAD_SLICE;
    ctx->thread_count     = (int)threads;
    ctx->flags           |= AV_CODEC_FLAG_LOW_DELAY;
    ctx->flags2          |= AV_CODEC_FLAG2_FAST;
    ctx->skip_loop_filter = dec->cfg.skip_loop_filter_nonref
                                ? AVDISCARD_NONREF
                                : AVDISCARD_DEFAULT;
    ctx->opaque           = dec;
    if (dec->cfg.enable_direct_y) {
        ctx->get_buffer2 = am62_h264_get_buffer2;
    }

    if (avcodec_open2(ctx, dec->codec, NULL) < 0) {
        avcodec_free_context(&ctx);
        return false;
    }

    if (dec->avctx) {
        avcodec_free_context(&dec->avctx);
    }
    dec->avctx = ctx;
    return true;
}

#endif /* HAVE_LIBAVCODEC */

uint32_t am62_h264_count_vcl_slices(const uint8_t *annexb_data, size_t len) {
    if (!annexb_data || len < 4u) {
        return 0u;
    }
    uint32_t slices = 0u;
    size_t i = 0u;
    while (i + 3u < len) {
        if (annexb_data[i] == 0x00u && annexb_data[i + 1u] == 0x00u) {
            size_t sc = 0u;
            if (annexb_data[i + 2u] == 0x01u) {
                sc = 3u;
            } else if (i + 4u < len && annexb_data[i + 2u] == 0x00u && annexb_data[i + 3u] == 0x01u) {
                sc = 4u;
            }
            if (sc > 0u && i + sc < len) {
                uint8_t nal_type = annexb_data[i + sc] & 0x1Fu;
                if (nal_type == 1u || nal_type == 5u) {
                    slices++;
                }
                i += sc + 1u;
                continue;
            }
        }
        i++;
    }
    return slices;
}

static void maybe_fallback_single_slice(am62_h264_dec_t *dec, uint32_t vcl_slices) {
    if (vcl_slices == 0u) {
        return;
    }
    dec->last_au_slices = vcl_slices;

    if (dec->cfg.thread_mode != AM62_THREAD_AUTO ||
        dec->effective_thread_mode != AM62_THREAD_SLICE ||
        dec->cfg.thread_count <= 1u) {
        return;
    }

    if (vcl_slices == 1u) {
        dec->consecutive_single_slice_aus++;
        if (dec->consecutive_single_slice_aus >= 3u) {
            uint32_t frame_threads = (dec->cfg.thread_count > 3u) ? 3u : dec->cfg.thread_count;
#ifdef HAVE_LIBAVCODEC
            /* Flush pending frames before re-opening context in FF_THREAD_FRAME mode */
            (void)am62_h264_dec_flush(dec);
            if (!open_avcodec_ctx(dec, AM62_THREAD_FRAME, frame_threads)) {
                return;
            }
#endif
            dec->effective_thread_mode = AM62_THREAD_FRAME;
            dec->effective_threads     = frame_threads;
            dec->single_slice_fallbacks++;
            atomic_store_explicit(&dec->effective_mode_atomic,
                                  (uint32_t)dec->effective_thread_mode,
                                  memory_order_relaxed);
            atomic_store_explicit(&dec->effective_threads_atomic,
                                  dec->effective_threads,
                                  memory_order_relaxed);
            atomic_store_explicit(&dec->single_slice_fallbacks_atomic,
                                  dec->single_slice_fallbacks,
                                  memory_order_relaxed);
        }
    } else {
        /* Multi-slice AU detected: reset single-slice streak and stay in FF_THREAD_SLICE */
        dec->consecutive_single_slice_aus = 0u;
    }
}

am62_h264_dec_t *am62_h264_dec_create(const am62_h264_dec_cfg_t *cfg) {
    if (!cfg || !cfg->dmabuf_pool || cfg->dmabuf_pool->num_slots == 0) {
        return NULL;
    }

    am62_h264_dec_t *dec = (am62_h264_dec_t *)calloc(1, sizeof(*dec));
    if (!dec) {
        return NULL;
    }

    dec->cfg = *cfg;
    if (dec->cfg.thread_count == 0u) {
        dec->cfg.thread_count = 4u;
    } else if (dec->cfg.thread_count > 4u) {
        dec->cfg.thread_count = 4u;
    }

    if (dec->cfg.thread_mode == AM62_THREAD_FRAME) {
        dec->effective_thread_mode = AM62_THREAD_FRAME;
        dec->effective_threads = (dec->cfg.thread_count > 3u) ? 3u : dec->cfg.thread_count;
    } else {
        dec->effective_thread_mode = AM62_THREAD_SLICE;
        dec->effective_threads = dec->cfg.thread_count;
    }

    atomic_init(&dec->decode_ewma_x10, 0u);
    atomic_init(&dec->effective_mode_atomic, (uint32_t)dec->effective_thread_mode);
    atomic_init(&dec->effective_threads_atomic, dec->effective_threads);
    atomic_init(&dec->single_slice_fallbacks_atomic, 0ull);

    for (uint32_t i = 0; i < dec->cfg.dmabuf_pool->num_slots; i++) {
        dec->slot_refs[i].pool = dec->cfg.dmabuf_pool;
        dec->slot_refs[i].slot = &dec->cfg.dmabuf_pool->slots[i];
    }

#ifdef HAVE_LIBAVCODEC
    dec->codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    if (!dec->codec) {
        free(dec);
        return NULL;
    }

    dec->parser = av_parser_init(AV_CODEC_ID_H264);
    dec->pkt = av_packet_alloc();
    dec->frame = av_frame_alloc();
    if (!dec->parser || !dec->pkt || !dec->frame ||
        !open_avcodec_ctx(dec, dec->effective_thread_mode, dec->effective_threads)) {
        am62_h264_dec_destroy(dec);
        return NULL;
    }
#else
    /* Pre-allocate 64-byte-aligned mock planar buffers once (zero hot-path malloc) */
    const am62_dmabuf_pool_t *pool = dec->cfg.dmabuf_pool;
    dec->mock_y_stride  = pool->slots[0].y_stride;
    dec->mock_uv_stride = pool->slots[0].y_stride / 2u;
    size_t y_bytes  = ((size_t)dec->mock_y_stride * (size_t)pool->slots[0].padded_height + 63u) & ~63u;
    size_t uv_bytes = ((size_t)dec->mock_uv_stride * (size_t)(pool->slots[0].padded_height / 2u) + 63u) & ~63u;

    dec->mock_y = (uint8_t *)aligned_alloc(64u, y_bytes);
    dec->mock_u = (uint8_t *)aligned_alloc(64u, uv_bytes);
    dec->mock_v = (uint8_t *)aligned_alloc(64u, uv_bytes);
    if (!dec->mock_y || !dec->mock_u || !dec->mock_v) {
        am62_h264_dec_destroy(dec);
        return NULL;
    }
    memset(dec->mock_y, 0x80, y_bytes);
    memset(dec->mock_u, 0x40, uv_bytes);
    memset(dec->mock_v, 0xC0, uv_bytes);
#endif

    return dec;
}

void am62_h264_dec_destroy(am62_h264_dec_t *dec) {
    if (!dec) return;
#ifdef HAVE_LIBAVCODEC
    if (dec->avctx) {
        avcodec_free_context(&dec->avctx);
    }
    if (dec->parser) {
        av_parser_close(dec->parser);
        dec->parser = NULL;
    }
    if (dec->pkt) {
        av_packet_free(&dec->pkt);
    }
    if (dec->frame) {
        av_frame_free(&dec->frame);
    }
#else
    free(dec->mock_y);
    free(dec->mock_u);
    free(dec->mock_v);
#endif
    free(dec);
}

#ifndef HAVE_LIBAVCODEC
/* Detect VCL H.264 slice NAL units (type 1 non-IDR or type 5 IDR) in Annex-B */
static bool annexb_has_vcl_slice(const uint8_t *buf, size_t len, uint8_t *out_seed) {
    size_t i = 0;
    while (i + 3u < len) {
        if (buf[i] == 0x00u && buf[i + 1u] == 0x00u) {
            size_t sc = 0;
            if (buf[i + 2u] == 0x01u) {
                sc = 3u;
            } else if (i + 4u < len && buf[i + 2u] == 0x00u && buf[i + 3u] == 0x01u) {
                sc = 4u;
            }
            if (sc > 0 && i + sc < len) {
                uint8_t hdr = buf[i + sc];
                uint8_t nal_type = hdr & 0x1Fu;
                if (nal_type == 1u || nal_type == 5u) {
                    if (out_seed) {
                        *out_seed = (i + sc + 1u < len) ? buf[i + sc + 1u] : hdr;
                    }
                    return true;
                }
                i += sc + 1u;
                continue;
            }
        }
        i++;
    }
    return false;
}
#endif

int am62_h264_dec_feed(am62_h264_dec_t *dec,
                       const uint8_t *annexb_data,
                       size_t len,
                       uint64_t pts_us) {
    if (!dec || !annexb_data || len == 0) {
        return 0;
    }

#ifdef HAVE_LIBAVCODEC
    int total_emitted = 0;
    const uint8_t *p = annexb_data;
    int remaining = (int)len;

    while (remaining > 0) {
        uint8_t *out_data = NULL;
        int out_size = 0;
        int consumed = av_parser_parse2(dec->parser, dec->avctx,
                                        &out_data, &out_size,
                                        p, remaining,
                                        (int64_t)pts_us, AV_NOPTS_VALUE, 0);
        if (consumed < 0) {
            dec->decode_errors++;
            return -1;
        }
        p += consumed;
        remaining -= consumed;

        if (out_size > 0) {
            uint32_t vcl_slices = am62_h264_count_vcl_slices(out_data, (size_t)out_size);
            maybe_fallback_single_slice(dec, vcl_slices);

            uint64_t t0 = dec_now_us();
            dec->pkt->data = out_data;
            dec->pkt->size = out_size;
            dec->pkt->pts  = (int64_t)pts_us;

            int rc = avcodec_send_packet(dec->avctx, dec->pkt);
            if (rc < 0 && rc != AVERROR(EAGAIN)) {
                dec->decode_errors++;
                continue;
            }
            total_emitted += drain_avcodec_frames(dec, t0, pts_us);
        }
    }

    return total_emitted;
#else
    uint8_t seed = 0;
    if (!annexb_has_vcl_slice(annexb_data, len, &seed)) {
        return 0; /* SPS/PPS/SEI-only chunk: wait for slice NAL */
    }
    uint32_t vcl_slices = am62_h264_count_vcl_slices(annexb_data, len);
    maybe_fallback_single_slice(dec, vcl_slices);

    uint64_t t0 = dec_now_us();
    am62_dmabuf_pool_t *pool = dec->cfg.dmabuf_pool;
    am62_dmabuf_slot_t *slot = am62_dmabuf_pool_acquire(pool);
    if (!slot) {
        dec->pool_drops++;
        return 0;
    }

    uint8_t luma_val = (uint8_t)((seed + dec->mock_seq) & 0xFFu);
    dec->mock_seq++;

    bool direct_y = dec->cfg.enable_direct_y;
    if (direct_y) {
        /* 4.0 B/px direct-luma simulation: write Y straight into slot->y_plane,
         * then run real NEON vst2q_u8 UV interleaving straight into slot->uv_plane. */
        memset(slot->y_plane, luma_val, (size_t)slot->y_stride * (size_t)slot->height);
        am62_dmabuf_pack_uv_direct_y(pool, slot,
                                     dec->mock_u, (int)dec->mock_uv_stride,
                                     dec->mock_v, (int)dec->mock_uv_stride);
        dec->direct_y_frames++;
    } else {
        memset(dec->mock_y, luma_val, (size_t)dec->mock_y_stride * (size_t)slot->height);
        am62_dmabuf_pack_yuv420p(pool, slot,
                                 dec->mock_y, (int)dec->mock_y_stride,
                                 dec->mock_u, (int)dec->mock_uv_stride,
                                 dec->mock_v, (int)dec->mock_uv_stride);
        dec->fallback_frames++;
    }

    am62_dmabuf_pool_finish_write(pool, slot);

    uint64_t t1 = dec_now_us();
    uint32_t decode_us = (t1 >= t0) ? (uint32_t)(t1 - t0) : 0u;
    record_decode_latency(dec, decode_us);
    dec->frames_decoded++;

    if (dec->cfg.on_frame) {
        dec->cfg.on_frame(slot, pts_us, decode_us, direct_y, dec->cfg.user_ctx);
    }

    am62_dmabuf_pool_release(pool, slot);
    return 1;
#endif
}

int am62_h264_dec_flush(am62_h264_dec_t *dec) {
    if (!dec) return 0;
#ifdef HAVE_LIBAVCODEC
    uint64_t t0 = dec_now_us();
    if (avcodec_send_packet(dec->avctx, NULL) < 0) {
        return 0;
    }
    return drain_avcodec_frames(dec, t0, 0ull);
#else
    return 0;
#endif
}

uint16_t am62_h264_dec_ewma_ms_x10(const am62_h264_dec_t *dec) {
    if (!dec) return 0u;
    return (uint16_t)atomic_load_explicit(&dec->decode_ewma_x10, memory_order_relaxed);
}

am62_h264_thread_mode_t am62_h264_dec_effective_thread_mode(const am62_h264_dec_t *dec) {
    if (!dec) return AM62_THREAD_SLICE;
    return (am62_h264_thread_mode_t)atomic_load_explicit(&dec->effective_mode_atomic,
                                                         memory_order_relaxed);
}

uint32_t am62_h264_dec_effective_threads(const am62_h264_dec_t *dec) {
    if (!dec) return 0u;
    return atomic_load_explicit(&dec->effective_threads_atomic, memory_order_relaxed);
}

uint64_t am62_h264_dec_single_slice_fallbacks(const am62_h264_dec_t *dec) {
    if (!dec) return 0ull;
    return atomic_load_explicit(&dec->single_slice_fallbacks_atomic, memory_order_relaxed);
}

const char *am62_h264_thread_mode_name(am62_h264_thread_mode_t mode) {
    switch (mode) {
    case AM62_THREAD_AUTO:  return "auto";
    case AM62_THREAD_SLICE: return "slice";
    case AM62_THREAD_FRAME: return "frame";
    default:                return "unknown";
    }
}

void am62_h264_dec_get_stats(const am62_h264_dec_t *dec, am62_h264_dec_stats_t *out) {
    if (!dec || !out) return;
    out->frames_decoded         = dec->frames_decoded;
    out->direct_y_frames        = dec->direct_y_frames;
    out->fallback_frames        = dec->fallback_frames;
    out->decode_errors          = dec->decode_errors;
    out->pool_drops             = dec->pool_drops;
    out->decode_ewma_ms         = dec->decode_ewma_ms;
    out->decode_ewma_x10        = am62_h264_dec_ewma_ms_x10(dec);
    out->effective_thread_mode  = dec->effective_thread_mode;
    out->effective_threads      = dec->effective_threads;
    out->single_slice_fallbacks = dec->single_slice_fallbacks;
    out->last_au_slices         = dec->last_au_slices;
}

const char *am62_h264_dec_backend_name(void) {
#ifdef HAVE_LIBAVCODEC
    return "libavcodec-slice";
#else
    return "mock-host-direct-y";
#endif
}
