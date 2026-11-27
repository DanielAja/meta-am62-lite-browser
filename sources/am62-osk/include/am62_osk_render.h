/*
 * am62-osk — Ultra-Lightweight C11 Wayland On-Screen Keyboard
 * High-contrast anti-aliased ARGB8888 renderer with SDF keycaps,
 * linear-space alpha blending, FreeType2 + built-in vector font,
 * vector icons, and dirty-rectangle compositing.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_OSK_RENDER_H
#define AM62_OSK_RENDER_H

#include "am62_osk_layout.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AM62_OSK_MAX_PRESSED 10

typedef struct am62_osk_renderer am62_osk_renderer;

/* Create/destroy renderer. font_path may be NULL for auto-discovery;
 * allow_freetype=false forces the built-in anti-aliased vector font. */
am62_osk_renderer *am62_osk_renderer_create(const char *font_path, bool allow_freetype);
void am62_osk_renderer_destroy(am62_osk_renderer *r);

/* Returns true if FreeType2 font face was successfully loaded. */
bool am62_osk_renderer_using_freetype(const am62_osk_renderer *r);

/* Returns true if compiled with ARM64 NEON SIMD acceleration enabled. */
bool am62_osk_renderer_using_neon(void);

/* Render or update the static base layer cache (tray + unpressed keycaps).
 * Automatically skips redundant work if layout + shift_mode are unchanged. */
bool am62_osk_renderer_prepare_base(am62_osk_renderer *r,
                                    const am62_osk_layout *layout,
                                    am62_osk_shift_mode shift_mode);

/* Mark the cached static base layer invalid without freeing its backing buffer. */
void am62_osk_renderer_invalidate_base(am62_osk_renderer *r);

/* Free the cached static base layer pixel buffer (zero framebuffer RAM while hidden).
 * Transparently reallocated on the next render call. */
void am62_osk_renderer_release_base(am62_osk_renderer *r);

/* Return exact heap memory (bytes) currently retained by the renderer
 * (struct + cached base buffer + FreeType2 glyph cache bitmaps). */
size_t am62_osk_renderer_memory_bytes(const am62_osk_renderer *r);

/* Composite a 60 fps slide-up/slide-down animation frame directly from the
 * pre-baked static base layer via a single NEON vertical-slice copy
 * (zero per-frame SDF or glyph rasterization).
 *
 * progress in [0.0f, 1.0f]: 0.0 = hidden below bottom edge, 1.0 = fully visible. */
void am62_osk_render_slide_frame(am62_osk_renderer *r,
                                 const am62_osk_layout *layout,
                                 am62_osk_shift_mode shift_mode,
                                 float progress,
                                 uint32_t *dst_argb,
                                 int32_t dst_stride_px,
                                 am62_osk_rect *out_dirty);

/* Premultiplied ARGB8888 SrcOver horizontal span blit (ARM64 NEON accelerated). */
void am62_osk_blit_premul_over_span(uint32_t *dst,
                                    const uint32_t *src,
                                    int32_t count);

/* Full render into dst_argb (premultiplied ARGB8888, size surface_w * surface_h). */
void am62_osk_render_full(am62_osk_renderer *r,
                          const am62_osk_layout *layout,
                          am62_osk_shift_mode shift_mode,
                          bool suppress_popup,
                          const int32_t *pressed_keys,
                          int32_t pressed_count,
                          int32_t popup_key_idx,
                          uint32_t *dst_argb,
                          int32_t dst_stride_px);

/* Dirty-rectangle update from cached base layer.
 * Only repaints the union of previously and currently active keycaps + popups.
 * Writes the updated bounding box into *out_dirty (w==0 if nothing changed). */
void am62_osk_render_dirty(am62_osk_renderer *r,
                           const am62_osk_layout *layout,
                           am62_osk_shift_mode shift_mode,
                           bool suppress_popup,
                           const int32_t *prev_pressed,
                           int32_t prev_pressed_count,
                           int32_t prev_popup_key,
                           const int32_t *curr_pressed,
                           int32_t curr_pressed_count,
                           int32_t curr_popup_key,
                           uint32_t *dst_argb,
                           int32_t dst_stride_px,
                           am62_osk_rect *out_dirty);

/* Write premultiplied ARGB8888 image composited over black (or opaque buffer) as binary P6 PPM. */
bool am62_osk_write_ppm(const char *path,
                        const uint32_t *argb,
                        int32_t width,
                        int32_t height,
                        int32_t stride_px);

/* Render a full-screen mock browser viewport (video + address/input bar) with
 * the OSK docked at the bottom and optional pressed key + popup, writing to out_ppm. */
bool am62_osk_render_preview_scene(am62_osk_renderer *r,
                                   int32_t screen_w,
                                   int32_t screen_h,
                                   am62_osk_layout_id layout_id,
                                   am62_osk_shift_mode shift_mode,
                                   bool suppress_popup,
                                   int32_t pressed_idx,
                                   const char *out_ppm);

#ifdef __cplusplus
}
#endif

#endif /* AM62_OSK_RENDER_H */
