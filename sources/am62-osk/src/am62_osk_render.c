/*
 * am62-osk — High-Contrast Anti-Aliased ARGB8888 Renderer
 *
 * Features:
 * - Premultiplied ARGB8888 output (Wayland WL_SHM_FORMAT_ARGB8888)
 * - WCAG AAA high-contrast dark theme (>12:1 contrast)
 * - Exact linear-space gamma-correct alpha blending (sRGB <-> Linear LUTs)
 * - Smooth SDF anti-aliased rounded keycaps with top bevel & bottom elevation
 * - Floating magnified key-press callout popup with soft drop shadow
 * - Optional FreeType2 cached 8-bit grayscale glyph atlas + auto font discovery
 * - Built-in anti-aliased 16x24 SDF vector stroke font covering ASCII 32..126 + symbols
 * - Pure-C anti-aliased SDF vector icons (Shift/Caps, Backspace, Enter, Arrows, Hide)
 * - Cached base layer with bit-exact dirty-rectangle compositing
 * - PPM export and full-screen mock browser preview scene
 *
 * SPDX-License-Identifier: MIT
 */

#include "am62_osk_render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef HAVE_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#endif

#if !defined(AM62_OSK_DISABLE_NEON) && (defined(__aarch64__) || defined(__ARM_NEON))
#include <arm_neon.h>
#define AM62_OSK_HAVE_NEON 1
#else
#define AM62_OSK_HAVE_NEON 0
#endif

/* ==========================================================================
 * Color Palette (WCAG AAA High-Contrast Dark Theme)
 * ========================================================================== */
typedef struct {
    uint8_t r, g, b;
} rgb8;

static const rgb8 COL_TRAY_BG         = { 0x16, 0x18, 0x1D }; /* #16181D */
static const rgb8 COL_TRAY_BORDER     = { 0x2B, 0x30, 0x3B }; /* #2B303B */

static const rgb8 COL_KEY_REG         = { 0x29, 0x2E, 0x38 }; /* #292E38 */
static const rgb8 COL_KEY_REG_HI      = { 0x3B, 0x42, 0x52 }; /* #3B4252 */
static const rgb8 COL_KEY_REG_SH      = { 0x0D, 0x0F, 0x14 }; /* #0D0F14 */

static const rgb8 COL_KEY_MOD         = { 0x1F, 0x24, 0x2D }; /* #1F242D */
static const rgb8 COL_KEY_MOD_HI      = { 0x2F, 0x36, 0x45 }; /* #2F3645 */
static const rgb8 COL_KEY_MOD_SH      = { 0x0B, 0x0D, 0x11 }; /* #0B0D11 */

static const rgb8 COL_KEY_SHIFT_ON    = { 0x1D, 0x4E, 0xD8 }; /* #1D4ED8 */
static const rgb8 COL_KEY_SHIFT_HI    = { 0x3B, 0x82, 0xF6 }; /* #3B82F6 */
static const rgb8 COL_KEY_SHIFT_SH    = { 0x12, 0x24, 0x59 }; /* #122459 */

static const rgb8 COL_KEY_ACCENT      = { 0x25, 0x63, 0xEB }; /* #2563EB */
static const rgb8 COL_KEY_ACCENT_HI   = { 0x60, 0xA5, 0xFA }; /* #60A5FA */
static const rgb8 COL_KEY_ACCENT_SH   = { 0x15, 0x2C, 0x6B }; /* #152C6B */

static const rgb8 COL_KEY_PRESSED     = { 0x47, 0x55, 0x69 }; /* #475569 */
static const rgb8 COL_KEY_PRESSED_HI  = { 0x64, 0x74, 0x8B }; /* #64748B */
static const rgb8 COL_KEY_PRESSED_SH  = { 0x1E, 0x29, 0x3B }; /* #1E293B */

static const rgb8 COL_POPUP_BG        = { 0x34, 0x3B, 0x4A }; /* #343B4A */
static const rgb8 COL_POPUP_BORDER    = { 0x52, 0x5D, 0x72 }; /* #525D72 */

static const rgb8 COL_TEXT_PRIMARY    = { 0xF8, 0xFA, 0xFC }; /* #F8FAFC */
static const rgb8 COL_TEXT_MUTED      = { 0xCB, 0xD5, 0xE1 }; /* #CBD5E1 */

/* ==========================================================================
 * Linear-Space Gamma-Correct Alpha Blending LUTs
 * ========================================================================== */
static uint16_t g_srgb_to_lin[256];
static uint8_t  g_lin_to_srgb[4096];
static bool     g_luts_ready = false;

static void ensure_luts(void) {
    if (g_luts_ready) return;
    for (int i = 0; i < 256; ++i) {
        double c = (double)i / 255.0;
        double lin = (c <= 0.04045) ? (c / 12.92) : pow((c + 0.055) / 1.055, 2.4);
        int v = (int)lround(lin * 4095.0);
        if (v < 0) v = 0;
        if (v > 4095) v = 4095;
        g_srgb_to_lin[i] = (uint16_t)v;
    }
    for (int i = 0; i < 4096; ++i) {
        double lin = (double)i / 4095.0;
        double s = (lin <= 0.0031308) ? (lin * 12.92) : (1.055 * pow(lin, 1.0 / 2.4) - 0.055);
        int v = (int)lround(s * 255.0);
        if (v < 0) v = 0;
        if (v > 255) v = 255;
        g_lin_to_srgb[i] = (uint8_t)v;
    }
    g_luts_ready = true;
}

static inline uint32_t pack_opaque(rgb8 c) {
    return (0xFFu << 24) | ((uint32_t)c.r << 16) | ((uint32_t)c.g << 8) | (uint32_t)c.b;
}

/* Blend straight-alpha (sr,sg,sb,sa) over premultiplied ARGB8888 dst in linear light. */
static inline uint32_t blend_over_premul(uint32_t dst, uint8_t sr, uint8_t sg, uint8_t sb, uint8_t sa) {
    if (sa == 0) return dst;
    if (sa == 255) {
        return (0xFFu << 24) | ((uint32_t)sr << 16) | ((uint32_t)sg << 8) | (uint32_t)sb;
    }

    uint32_t da = (dst >> 24) & 0xFFu;
    if (da == 0) {
        /* Over fully transparent headroom pixel -> output premultiplied sRGB */
        uint32_t pr = ((uint32_t)sr * sa + 127u) / 255u;
        uint32_t pg = ((uint32_t)sg * sa + 127u) / 255u;
        uint32_t pb = ((uint32_t)sb * sa + 127u) / 255u;
        return ((uint32_t)sa << 24) | (pr << 16) | (pg << 8) | pb;
    }

    if (da == 255) {
        /* Fast path for opaque destination (tray + keycaps): linear-light blend */
        uint32_t dr = (dst >> 16) & 0xFFu;
        uint32_t dg = (dst >> 8) & 0xFFu;
        uint32_t db = dst & 0xFFu;
        uint32_t inv = 255u - sa;

        uint32_t lr = ((uint32_t)g_srgb_to_lin[sr] * sa + (uint32_t)g_srgb_to_lin[dr] * inv + 127u) / 255u;
        uint32_t lg = ((uint32_t)g_srgb_to_lin[sg] * sa + (uint32_t)g_srgb_to_lin[dg] * inv + 127u) / 255u;
        uint32_t lb = ((uint32_t)g_srgb_to_lin[sb] * sa + (uint32_t)g_srgb_to_lin[db] * inv + 127u) / 255u;

        return (0xFFu << 24) |
               ((uint32_t)g_lin_to_srgb[lr] << 16) |
               ((uint32_t)g_lin_to_srgb[lg] << 8) |
               (uint32_t)g_lin_to_srgb[lb];
    }

    /* General translucent destination (e.g., popup over popup shadow in headroom) */
    uint32_t dr_pm = (dst >> 16) & 0xFFu;
    uint32_t dg_pm = (dst >> 8) & 0xFFu;
    uint32_t db_pm = dst & 0xFFu;
    uint32_t dr = (dr_pm * 255u + (da >> 1)) / da;
    uint32_t dg = (dg_pm * 255u + (da >> 1)) / da;
    uint32_t db = (db_pm * 255u + (da >> 1)) / da;
    if (dr > 255u) dr = 255u;
    if (dg > 255u) dg = 255u;
    if (db > 255u) db = 255u;

    uint32_t inv_sa = 255u - sa;
    uint32_t out_a = sa + (da * inv_sa + 127u) / 255u;
    if (out_a == 0) return 0;

    uint32_t w_src = sa * 255u;
    uint32_t w_dst = da * inv_sa;
    uint32_t w_tot = w_src + w_dst;
    if (w_tot == 0) return 0;

    uint32_t lr = ((uint32_t)g_srgb_to_lin[sr] * w_src + (uint32_t)g_srgb_to_lin[dr] * w_dst + (w_tot >> 1)) / w_tot;
    uint32_t lg = ((uint32_t)g_srgb_to_lin[sg] * w_src + (uint32_t)g_srgb_to_lin[dg] * w_dst + (w_tot >> 1)) / w_tot;
    uint32_t lb = ((uint32_t)g_srgb_to_lin[sb] * w_src + (uint32_t)g_srgb_to_lin[db] * w_dst + (w_tot >> 1)) / w_tot;
    if (lr > 4095u) lr = 4095u;
    if (lg > 4095u) lg = 4095u;
    if (lb > 4095u) lb = 4095u;

    uint32_t out_r = ((uint32_t)g_lin_to_srgb[lr] * out_a + 127u) / 255u;
    uint32_t out_g = ((uint32_t)g_lin_to_srgb[lg] * out_a + 127u) / 255u;
    uint32_t out_b = ((uint32_t)g_lin_to_srgb[lb] * out_a + 127u) / 255u;

    return (out_a << 24) | (out_r << 16) | (out_g << 8) | out_b;
}

static inline uint8_t fcov_to_u8(float cov) {
    if (cov <= 0.0f) return 0;
    if (cov >= 1.0f) return 255;
    return (uint8_t)(cov * 255.0f + 0.5f);
}

/* ==========================================================================
 * ARM64 NEON SIMD Fast Copy, Fill, Span-Blend & Premultiplied Alpha-Over
 * (4/16 pixels per iteration with exact portable scalar fallback)
 * ========================================================================== */
bool am62_osk_renderer_using_neon(void) {
    return AM62_OSK_HAVE_NEON != 0;
}

static inline void osk_copy_u32(uint32_t * restrict dst,
                                const uint32_t * restrict src,
                                int32_t count) {
    if (count <= 0) return;
#if AM62_OSK_HAVE_NEON
    const uint8_t *s8 = (const uint8_t *)src;
    uint8_t *d8 = (uint8_t *)dst;
    int32_t i = 0;
    for (; i + 16 <= count; i += 16) {
        size_t off = (size_t)i * 4u;
        uint8x16_t v0 = vld1q_u8(s8 + off + 0u);
        uint8x16_t v1 = vld1q_u8(s8 + off + 16u);
        uint8x16_t v2 = vld1q_u8(s8 + off + 32u);
        uint8x16_t v3 = vld1q_u8(s8 + off + 48u);
        vst1q_u8(d8 + off + 0u,  v0);
        vst1q_u8(d8 + off + 16u, v1);
        vst1q_u8(d8 + off + 32u, v2);
        vst1q_u8(d8 + off + 48u, v3);
    }
    for (; i + 4 <= count; i += 4) {
        size_t off = (size_t)i * 4u;
        vst1q_u8(d8 + off, vld1q_u8(s8 + off));
    }
    for (; i < count; ++i) {
        dst[i] = src[i];
    }
#else
    memcpy(dst, src, (size_t)count * sizeof(uint32_t));
#endif
}

static inline void osk_fill_u32(uint32_t *dst, uint32_t val, int32_t count) {
    if (count <= 0) return;
#if AM62_OSK_HAVE_NEON
    uint8x16_t v = vreinterpretq_u8_u32(vdupq_n_u32(val));
    uint8_t *d8 = (uint8_t *)dst;
    int32_t i = 0;
    for (; i + 16 <= count; i += 16) {
        size_t off = (size_t)i * 4u;
        vst1q_u8(d8 + off + 0u,  v);
        vst1q_u8(d8 + off + 16u, v);
        vst1q_u8(d8 + off + 32u, v);
        vst1q_u8(d8 + off + 48u, v);
    }
    for (; i + 4 <= count; i += 4) {
        vst1q_u8(d8 + (size_t)i * 4u, v);
    }
    for (; i < count; ++i) {
        dst[i] = val;
    }
#else
    for (int32_t i = 0; i < count; ++i) {
        dst[i] = val;
    }
#endif
}

static inline void osk_zero_u32(uint32_t *dst, int32_t count) {
    osk_fill_u32(dst, 0u, count);
}

/* Premultiplied ARGB8888 Porter-Duff SrcOver: out = src + ((dst * (255 - src_a) + 127) / 255)
 * Vectorized 4 pixels at a time in uint8x16_t on ARM64 NEON. */
void am62_osk_blit_premul_over_span(uint32_t *dst, const uint32_t *src, int32_t count) {
    if (!dst || !src || count <= 0) return;
#if AM62_OSK_HAVE_NEON
    static const uint8_t k_alpha_idx[16] = {
        3, 3, 3, 3, 7, 7, 7, 7, 11, 11, 11, 11, 15, 15, 15, 15
    };
    const uint8x16_t v_255 = vdupq_n_u8(255u);
    const uint16x8_t v_128 = vdupq_n_u16(128u);
#if defined(__aarch64__)
    const uint8x16_t v_aidx = vld1q_u8(k_alpha_idx);
#else
    (void)k_alpha_idx;
#endif
    int32_t i = 0;
    for (; i + 4 <= count; i += 4) {
        uint8x16_t s8 = vld1q_u8((const uint8_t *)(src + i));
#if defined(__aarch64__)
        uint32x4_t s32 = vreinterpretq_u32_u8(s8);
        if (vmaxvq_u32(s32) == 0u) continue;
        if (vminvq_u32(s32) >= 0xFF000000u) {
            vst1q_u8((uint8_t *)(dst + i), s8);
            continue;
        }
        uint8x16_t sa_splat = vqtbl1q_u8(s8, v_aidx);
#else
        uint8_t a0 = vgetq_lane_u8(s8, 3);
        uint8_t a1 = vgetq_lane_u8(s8, 7);
        uint8_t a2 = vgetq_lane_u8(s8, 11);
        uint8_t a3 = vgetq_lane_u8(s8, 15);
        if ((a0 | a1 | a2 | a3) == 0u) continue;
        if ((a0 & a1 & a2 & a3) == 255u) {
            vst1q_u8((uint8_t *)(dst + i), s8);
            continue;
        }
        uint8_t sa_arr[16] = {
            a0, a0, a0, a0, a1, a1, a1, a1, a2, a2, a2, a2, a3, a3, a3, a3
        };
        uint8x16_t sa_splat = vld1q_u8(sa_arr);
#endif
        uint8x16_t d8 = vld1q_u8((const uint8_t *)(dst + i));
        uint8x16_t inv_a = vsubq_u8(v_255, sa_splat);
        /* Exact (dst * (255 - sa) + 127) / 255 for all 8-bit inputs */
        uint16x8_t lo = vaddq_u16(vmull_u8(vget_low_u8(d8), vget_low_u8(inv_a)), v_128);
        uint16x8_t hi = vaddq_u16(vmull_u8(vget_high_u8(d8), vget_high_u8(inv_a)), v_128);
        lo = vshrq_n_u16(vaddq_u16(lo, vshrq_n_u16(lo, 8)), 8);
        hi = vshrq_n_u16(vaddq_u16(hi, vshrq_n_u16(hi, 8)), 8);
        uint8x16_t scaled_d = vcombine_u8(vmovn_u16(lo), vmovn_u16(hi));
        vst1q_u8((uint8_t *)(dst + i), vqaddq_u8(s8, scaled_d));
    }
    for (; i < count; ++i) {
#else
    for (int32_t i = 0; i < count; ++i) {
#endif
        uint32_t s = src[i];
        uint32_t sa = (s >> 24) & 0xFFu;
        if (sa == 0u) continue;
        if (sa == 255u) {
            dst[i] = s;
            continue;
        }
        uint32_t d = dst[i];
        uint32_t inv = 255u - sa;
        uint32_t oa = sa + ((((d >> 24) & 0xFFu) * inv + 127u) / 255u);
        uint32_t or_ = ((s >> 16) & 0xFFu) + ((((d >> 16) & 0xFFu) * inv + 127u) / 255u);
        uint32_t og = ((s >> 8) & 0xFFu) + ((((d >> 8) & 0xFFu) * inv + 127u) / 255u);
        uint32_t ob = (s & 0xFFu) + (((d & 0xFFu) * inv + 127u) / 255u);
        if (oa > 255u) oa = 255u;
        if (or_ > 255u) or_ = 255u;
        if (og > 255u) og = 255u;
        if (ob > 255u) ob = 255u;
        dst[i] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
    }
}

/* Blend constant straight-alpha color (col, sa) over a horizontal premultiplied ARGB8888 span.
 * Preserves bit-exact linear-space gamma-correct output while vectorizing 4 pixels at a time
 * on ARM64 NEON (uniform-run fast path + 4-wide NEON linear-light blend). */
static inline void osk_blend_solid_span(uint32_t *dst, int32_t count, rgb8 col, uint8_t sa) {
    if (count <= 0 || sa == 0u) return;
    if (sa == 255u) {
        osk_fill_u32(dst, pack_opaque(col), count);
        return;
    }

    uint32_t last_dst = 0u;
    uint32_t last_out = blend_over_premul(0u, col.r, col.g, col.b, sa);

#if AM62_OSK_HAVE_NEON
    const uint32_t inv = 255u - (uint32_t)sa;
    const uint32x4_t v_inv = vdupq_n_u32(inv);
    const uint32x4_t v_sr_bias = vdupq_n_u32((uint32_t)g_srgb_to_lin[col.r] * (uint32_t)sa + 127u);
    const uint32x4_t v_sg_bias = vdupq_n_u32((uint32_t)g_srgb_to_lin[col.g] * (uint32_t)sa + 127u);
    const uint32x4_t v_sb_bias = vdupq_n_u32((uint32_t)g_srgb_to_lin[col.b] * (uint32_t)sa + 127u);
    const uint32x2_t v_magic = vdup_n_u32(0x80808081u);
    uint8x16_t v_cached = vreinterpretq_u8_u32(vdupq_n_u32(last_out));

    int32_t i = 0;
    for (; i + 4 <= count; i += 4) {
        uint8x16_t d8 = vld1q_u8((const uint8_t *)(dst + i));
        uint32x4_t d32 = vreinterpretq_u32_u8(d8);
#if defined(__aarch64__)
        uint32_t dmin = vminvq_u32(d32);
        uint32_t dmax = vmaxvq_u32(d32);
#else
        uint32_t p0_t = vgetq_lane_u32(d32, 0);
        uint32_t p1_t = vgetq_lane_u32(d32, 1);
        uint32_t p2_t = vgetq_lane_u32(d32, 2);
        uint32_t p3_t = vgetq_lane_u32(d32, 3);
        uint32_t dmin = p0_t;
        uint32_t dmax = p0_t;
        if (p1_t < dmin) dmin = p1_t;
        if (p1_t > dmax) dmax = p1_t;
        if (p2_t < dmin) dmin = p2_t;
        if (p2_t > dmax) dmax = p2_t;
        if (p3_t < dmin) dmin = p3_t;
        if (p3_t > dmax) dmax = p3_t;
#endif
        if (dmin == dmax) {
            if (dmin != last_dst) {
                last_dst = dmin;
                last_out = blend_over_premul(dmin, col.r, col.g, col.b, sa);
                v_cached = vreinterpretq_u8_u32(vdupq_n_u32(last_out));
            }
            vst1q_u8((uint8_t *)(dst + i), v_cached);
        } else if (dmin >= 0xFF000000u) {
            /* All 4 pixels opaque (da == 255): 4-wide NEON linear-light blend */
            uint32_t p0 = vgetq_lane_u32(d32, 0);
            uint32_t p1 = vgetq_lane_u32(d32, 1);
            uint32_t p2 = vgetq_lane_u32(d32, 2);
            uint32_t p3 = vgetq_lane_u32(d32, 3);
            uint32_t lr_in[4] = {
                g_srgb_to_lin[(p0 >> 16) & 0xFFu], g_srgb_to_lin[(p1 >> 16) & 0xFFu],
                g_srgb_to_lin[(p2 >> 16) & 0xFFu], g_srgb_to_lin[(p3 >> 16) & 0xFFu]
            };
            uint32_t lg_in[4] = {
                g_srgb_to_lin[(p0 >> 8) & 0xFFu],  g_srgb_to_lin[(p1 >> 8) & 0xFFu],
                g_srgb_to_lin[(p2 >> 8) & 0xFFu],  g_srgb_to_lin[(p3 >> 8) & 0xFFu]
            };
            uint32_t lb_in[4] = {
                g_srgb_to_lin[p0 & 0xFFu],         g_srgb_to_lin[p1 & 0xFFu],
                g_srgb_to_lin[p2 & 0xFFu],         g_srgb_to_lin[p3 & 0xFFu]
            };
            uint32x4_t vr = vmlaq_u32(v_sr_bias, vld1q_u32(lr_in), v_inv);
            uint32x4_t vg = vmlaq_u32(v_sg_bias, vld1q_u32(lg_in), v_inv);
            uint32x4_t vb = vmlaq_u32(v_sb_bias, vld1q_u32(lb_in), v_inv);

            /* Exact unsigned division by 255: (v * 0x80808081ULL) >> 39 */
            uint32x4_t qr = vcombine_u32(
                vshrn_n_u64(vshrq_n_u64(vmull_u32(vget_low_u32(vr),  v_magic), 7), 32),
                vshrn_n_u64(vshrq_n_u64(vmull_u32(vget_high_u32(vr), v_magic), 7), 32));
            uint32x4_t qg = vcombine_u32(
                vshrn_n_u64(vshrq_n_u64(vmull_u32(vget_low_u32(vg),  v_magic), 7), 32),
                vshrn_n_u64(vshrq_n_u64(vmull_u32(vget_high_u32(vg), v_magic), 7), 32));
            uint32x4_t qb = vcombine_u32(
                vshrn_n_u64(vshrq_n_u64(vmull_u32(vget_low_u32(vb),  v_magic), 7), 32),
                vshrn_n_u64(vshrq_n_u64(vmull_u32(vget_high_u32(vb), v_magic), 7), 32));

            uint32_t out_px[4];
            out_px[0] = (0xFFu << 24) | ((uint32_t)g_lin_to_srgb[vgetq_lane_u32(qr, 0)] << 16) |
                        ((uint32_t)g_lin_to_srgb[vgetq_lane_u32(qg, 0)] << 8) |
                        (uint32_t)g_lin_to_srgb[vgetq_lane_u32(qb, 0)];
            out_px[1] = (0xFFu << 24) | ((uint32_t)g_lin_to_srgb[vgetq_lane_u32(qr, 1)] << 16) |
                        ((uint32_t)g_lin_to_srgb[vgetq_lane_u32(qg, 1)] << 8) |
                        (uint32_t)g_lin_to_srgb[vgetq_lane_u32(qb, 1)];
            out_px[2] = (0xFFu << 24) | ((uint32_t)g_lin_to_srgb[vgetq_lane_u32(qr, 2)] << 16) |
                        ((uint32_t)g_lin_to_srgb[vgetq_lane_u32(qg, 2)] << 8) |
                        (uint32_t)g_lin_to_srgb[vgetq_lane_u32(qb, 2)];
            out_px[3] = (0xFFu << 24) | ((uint32_t)g_lin_to_srgb[vgetq_lane_u32(qr, 3)] << 16) |
                        ((uint32_t)g_lin_to_srgb[vgetq_lane_u32(qg, 3)] << 8) |
                        (uint32_t)g_lin_to_srgb[vgetq_lane_u32(qb, 3)];
            vst1q_u8((uint8_t *)(dst + i), vreinterpretq_u8_u32(vld1q_u32(out_px)));
        } else {
            dst[i + 0] = blend_over_premul(dst[i + 0], col.r, col.g, col.b, sa);
            dst[i + 1] = blend_over_premul(dst[i + 1], col.r, col.g, col.b, sa);
            dst[i + 2] = blend_over_premul(dst[i + 2], col.r, col.g, col.b, sa);
            dst[i + 3] = blend_over_premul(dst[i + 3], col.r, col.g, col.b, sa);
        }
    }
    for (; i < count; ++i) {
#else
    for (int32_t i = 0; i < count; ++i) {
#endif
        uint32_t d = dst[i];
        if (d != last_dst) {
            last_dst = d;
            last_out = blend_over_premul(d, col.r, col.g, col.b, sa);
        }
        dst[i] = last_out;
    }
}

/* ==========================================================================
 * Geometry / SDF Primitives
 * ========================================================================== */
static inline float sd_rounded_box(float px, float py,
                                   float cx, float cy,
                                   float hx, float hy,
                                   float r) {
    float qx = fabsf(px - cx) - (hx - r);
    float qy = fabsf(py - cy) - (hy - r);
    float ox = qx > 0.0f ? qx : 0.0f;
    float oy = qy > 0.0f ? qy : 0.0f;
    float inner = qx > qy ? qx : qy;
    if (inner > 0.0f) inner = 0.0f;
    return sqrtf(ox * ox + oy * oy) + inner - r;
}

static inline float dist_point_seg(float px, float py,
                                   float ax, float ay,
                                   float bx, float by) {
    float vx = bx - ax;
    float vy = by - ay;
    float wx = px - ax;
    float wy = py - ay;
    float vv = vx * vx + vy * vy;
    float t = (vv > 1e-6f) ? ((wx * vx + wy * vy) / vv) : 0.0f;
    if (t < 0.0f) t = 0.0f;
    else if (t > 1.0f) t = 1.0f;
    float dx = wx - t * vx;
    float dy = wy - t * vy;
    return sqrtf(dx * dx + dy * dy);
}

static inline bool rect_intersect(am62_osk_rect a, am62_osk_rect b, am62_osk_rect *out) {
    int32_t x0 = a.x > b.x ? a.x : b.x;
    int32_t y0 = a.y > b.y ? a.y : b.y;
    int32_t x1 = (a.x + a.w) < (b.x + b.w) ? (a.x + a.w) : (b.x + b.w);
    int32_t y1 = (a.y + a.h) < (b.y + b.h) ? (a.y + a.h) : (b.y + b.h);
    if (x1 <= x0 || y1 <= y0) return false;
    if (out) {
        out->x = x0;
        out->y = y0;
        out->w = x1 - x0;
        out->h = y1 - y0;
    }
    return true;
}

static inline am62_osk_rect rect_union(am62_osk_rect a, am62_osk_rect b) {
    if (a.w <= 0 || a.h <= 0) return b;
    if (b.w <= 0 || b.h <= 0) return a;
    int32_t x0 = a.x < b.x ? a.x : b.x;
    int32_t y0 = a.y < b.y ? a.y : b.y;
    int32_t x1 = (a.x + a.w) > (b.x + b.w) ? (a.x + a.w) : (b.x + b.w);
    int32_t y1 = (a.y + a.h) > (b.y + b.h) ? (a.y + a.h) : (b.y + b.h);
    am62_osk_rect r = { x0, y0, x1 - x0, y1 - y0 };
    return r;
}

typedef struct {
    uint32_t *pixels;
    int32_t w;
    int32_t h;
    int32_t stride;
    am62_osk_rect clip;
} canvas_t;

static void draw_capsule(canvas_t *cv, float ax, float ay, float bx, float by,
                         float radius, rgb8 col, float alpha_scale) {
    float pad = radius + 1.5f;
    int32_t x0 = (int32_t)floorf((ax < bx ? ax : bx) - pad);
    int32_t y0 = (int32_t)floorf((ay < by ? ay : by) - pad);
    int32_t x1 = (int32_t)ceilf((ax > bx ? ax : bx) + pad);
    int32_t y1 = (int32_t)ceilf((ay > by ? ay : by) + pad);

    am62_osk_rect bb = { x0, y0, x1 - x0 + 1, y1 - y0 + 1 };
    am62_osk_rect r;
    if (!rect_intersect(bb, cv->clip, &r)) return;

    for (int32_t y = r.y; y < r.y + r.h; ++y) {
        float py = (float)y + 0.5f;
        uint32_t *row = cv->pixels + y * cv->stride;
        for (int32_t x = r.x; x < r.x + r.w; ++x) {
            float px = (float)x + 0.5f;
            float d = dist_point_seg(px, py, ax, ay, bx, by) - radius;
            float cov = 0.5f - d;
            if (cov > 0.0f) {
                if (cov > 1.0f) cov = 1.0f;
                uint8_t a = fcov_to_u8(cov * alpha_scale);
                if (a > 0) row[x] = blend_over_premul(row[x], col.r, col.g, col.b, a);
            }
        }
    }
}

static void draw_disc(canvas_t *cv, float cx, float cy, float radius, rgb8 col, float alpha_scale) {
    float pad = radius + 1.5f;
    int32_t x0 = (int32_t)floorf(cx - pad);
    int32_t y0 = (int32_t)floorf(cy - pad);
    int32_t x1 = (int32_t)ceilf(cx + pad);
    int32_t y1 = (int32_t)ceilf(cy + pad);

    am62_osk_rect bb = { x0, y0, x1 - x0 + 1, y1 - y0 + 1 };
    am62_osk_rect r;
    if (!rect_intersect(bb, cv->clip, &r)) return;

    for (int32_t y = r.y; y < r.y + r.h; ++y) {
        float py = (float)y + 0.5f;
        float dy = py - cy;
        uint32_t *row = cv->pixels + y * cv->stride;
        for (int32_t x = r.x; x < r.x + r.w; ++x) {
            float px = (float)x + 0.5f;
            float dx = px - cx;
            float d = sqrtf(dx * dx + dy * dy) - radius;
            float cov = 0.5f - d;
            if (cov > 0.0f) {
                if (cov > 1.0f) cov = 1.0f;
                uint8_t a = fcov_to_u8(cov * alpha_scale);
                if (a > 0) row[x] = blend_over_premul(row[x], col.r, col.g, col.b, a);
            }
        }
    }
}

/* ==========================================================================
 * UTF-8 Decoding
 * ========================================================================== */
static uint32_t utf8_next(const char **p) {
    const unsigned char *s = (const unsigned char *)(*p);
    if (!s || !*s) return 0;
    uint32_t cp = 0;
    if (s[0] < 0x80u) {
        cp = s[0];
        *p += 1;
    } else if ((s[0] & 0xE0u) == 0xC0u && s[1]) {
        cp = ((uint32_t)(s[0] & 0x1Fu) << 6) | (uint32_t)(s[1] & 0x3Fu);
        *p += 2;
    } else if ((s[0] & 0xF0u) == 0xE0u && s[1] && s[2]) {
        cp = ((uint32_t)(s[0] & 0x0Fu) << 12) |
             ((uint32_t)(s[1] & 0x3Fu) << 6) |
             (uint32_t)(s[2] & 0x3Fu);
        *p += 3;
    } else if ((s[0] & 0xF8u) == 0xF0u && s[1] && s[2] && s[3]) {
        cp = ((uint32_t)(s[0] & 0x07u) << 18) |
             ((uint32_t)(s[1] & 0x3Fu) << 12) |
             ((uint32_t)(s[2] & 0x3Fu) << 6) |
             (uint32_t)(s[3] & 0x3Fu);
        *p += 4;
    } else {
        cp = '?';
        *p += 1;
    }
    return cp;
}

/* ==========================================================================
 * Built-in Anti-Aliased 16x24 Geometric Sans SDF Vector Font
 * (ASCII 32..126 + Extended Unicode Symbols)
 *
 * Coordinate grid: x in [0..16], y in [0..24]
 *   Cap top = 4, x-height = 10, mid = 12, baseline = 20, descender = 24
 *
 * Compact binary stroke bytecode per glyph:
 *   OP_MOVE(x,y)  : move pen to (x,y)
 *   OP_LINE(x,y)  : draw anti-aliased capsule from pen to (x,y)
 *   OP_DOT(x,y)   : draw filled anti-aliased dot at (x,y)
 *   OP_END        : end of glyph
 * ========================================================================== */
#define OP_END        0xFFu
#define OP_MOVE       0xFEu
#define OP_DOT        0xFDu
#define OP_BULLET     0xFCu

#define M(x, y)       OP_MOVE, (uint8_t)(x), (uint8_t)(y)
#define L(x, y)       (uint8_t)(x), (uint8_t)(y)
#define D(x, y)       OP_DOT, (uint8_t)(x), (uint8_t)(y)
#define B(x, y)       OP_BULLET, (uint8_t)(x), (uint8_t)(y)
#define END           OP_END

typedef struct {
    uint32_t cp;
    uint8_t advance;
    const uint8_t *ops;
} vec_glyph_t;

#define DEF_G(name, ...) static const uint8_t name[] = { __VA_ARGS__, END }

/* Space */
DEF_G(g_sp,    END);

/* Digits 0-9 */
DEF_G(g_0,     M(5,4), L(11,4), L(13,6), L(13,18), L(11,20), L(5,20), L(3,18), L(3,6), L(5,4), M(5,17), L(11,7));
DEF_G(g_1,     M(5,7), L(8,4), L(8,20), M(4,20), L(12,20));
DEF_G(g_2,     M(3,8), L(5,5), L(7,4), L(10,4), L(12,5), L(13,7), L(13,10), L(11,12), L(3,20), L(13,20));
DEF_G(g_3,     M(4,6), L(6,4), L(10,4), L(12,5), L(13,7), L(13,9), L(11,11), L(7,12), L(11,12), L(13,14), L(13,17), L(12,19), L(10,20), L(6,20), L(4,18));
DEF_G(g_4,     M(11,20), L(11,4), L(3,15), L(14,15));
DEF_G(g_5,     M(12,4), L(4,4), L(4,11), L(6,10), L(10,10), L(12,11), L(13,13), L(13,17), L(12,19), L(10,20), L(6,20), L(4,18));
DEF_G(g_6,     M(12,6), L(10,4), L(6,4), L(4,6), L(3,9), L(3,17), L(5,19), L(7,20), L(10,20), L(12,19), L(13,17), L(13,14), L(12,12), L(10,11), L(6,11), L(4,12), L(3,14));
DEF_G(g_7,     M(3,4), L(13,4), L(7,20));
DEF_G(g_8,     M(6,11), L(4,10), L(4,6), L(6,4), L(10,4), L(12,6), L(12,10), L(10,11), L(6,11), L(4,13), L(3,15), L(3,17), L(5,19), L(7,20), L(9,20), L(11,19), L(13,17), L(13,15), L(12,13), L(10,11));
DEF_G(g_9,     M(4,18), L(6,20), L(10,20), L(12,18), L(13,15), L(13,7), L(11,5), L(9,4), L(6,4), L(4,5), L(3,7), L(3,10), L(4,12), L(6,13), L(10,13), L(12,12), L(13,10));

/* Uppercase A-Z */
DEF_G(g_A,     M(2,20), L(8,4), L(14,20), M(4,15), L(12,15));
DEF_G(g_B,     M(3,20), L(3,4), L(10,4), L(12,5), L(13,7), L(13,9), L(12,11), L(10,12), L(3,12), M(10,12), L(12,13), L(13,15), L(13,17), L(12,19), L(10,20), L(3,20));
DEF_G(g_C,     M(13,7), L(11,5), L(9,4), L(6,4), L(4,6), L(3,9), L(3,15), L(4,18), L(6,20), L(9,20), L(11,19), L(13,17));
DEF_G(g_D,     M(3,20), L(3,4), L(9,4), L(11,5), L(13,7), L(13,17), L(11,19), L(9,20), L(3,20));
DEF_G(g_E,     M(12,4), L(3,4), L(3,20), L(12,20), M(3,12), L(11,12));
DEF_G(g_F,     M(12,4), L(3,4), L(3,20), M(3,12), L(11,12));
DEF_G(g_G,     M(13,7), L(11,5), L(9,4), L(6,4), L(4,6), L(3,9), L(3,15), L(4,18), L(6,20), L(10,20), L(12,19), L(13,17), L(13,12), L(8,12));
DEF_G(g_H,     M(3,4), L(3,20), M(13,4), L(13,20), M(3,12), L(13,12));
DEF_G(g_I,     M(4,4), L(10,4), M(7,4), L(7,20), M(4,20), L(10,20));
DEF_G(g_J,     M(11,4), L(11,16), L(10,19), L(8,20), L(5,20), L(3,18));
DEF_G(g_K,     M(3,4), L(3,20), M(13,4), L(4,13), M(7,10), L(13,20));
DEF_G(g_L,     M(3,4), L(3,20), L(12,20));
DEF_G(g_M,     M(2,20), L(2,4), L(8,14), L(14,4), L(14,20));
DEF_G(g_N,     M(3,20), L(3,4), L(13,20), L(13,4));
DEF_G(g_O,     M(6,4), L(10,4), L(12,6), L(13,9), L(13,15), L(12,18), L(10,20), L(6,20), L(4,18), L(3,15), L(3,9), L(4,6), L(6,4));
DEF_G(g_P,     M(3,20), L(3,4), L(10,4), L(12,5), L(13,7), L(13,10), L(12,12), L(10,13), L(3,13));
DEF_G(g_Q,     M(6,4), L(10,4), L(12,6), L(13,9), L(13,15), L(12,18), L(10,20), L(6,20), L(4,18), L(3,15), L(3,9), L(4,6), L(6,4), M(9,16), L(14,21));
DEF_G(g_R,     M(3,20), L(3,4), L(10,4), L(12,5), L(13,7), L(13,10), L(12,12), L(10,13), L(3,13), M(9,13), L(13,20));
DEF_G(g_S,     M(12,6), L(10,4), L(6,4), L(4,5), L(3,7), L(3,9), L(5,11), L(11,13), L(13,15), L(13,17), L(11,19), L(9,20), L(5,20), L(3,18));
DEF_G(g_T,     M(2,4), L(14,4), M(8,4), L(8,20));
DEF_G(g_U,     M(3,4), L(3,16), L(4,18), L(6,20), L(10,20), L(12,18), L(13,16), L(13,4));
DEF_G(g_V,     M(2,4), L(8,20), L(14,4));
DEF_G(g_W,     M(1,4), L(4,20), L(8,10), L(12,20), L(15,4));
DEF_G(g_X,     M(3,4), L(13,20), M(13,4), L(3,20));
DEF_G(g_Y,     M(2,4), L(8,12), L(14,4), M(8,12), L(8,20));
DEF_G(g_Z,     M(3,4), L(13,4), L(3,20), L(13,20));

/* Lowercase a-z */
DEF_G(g_a,     M(4,11), L(6,10), L(10,10), L(12,11), L(12,20), M(12,15), L(6,15), L(4,16), L(3,18), L(4,19), L(6,20), L(10,20), L(12,18));
DEF_G(g_b,     M(3,4), L(3,20), M(3,13), L(5,11), L(7,10), L(10,10), L(12,11), L(13,14), L(13,16), L(12,19), L(10,20), L(7,20), L(5,19), L(3,17));
DEF_G(g_c,     M(12,12), L(10,10), L(6,10), L(4,12), L(3,15), L(4,18), L(6,20), L(10,20), L(12,18));
DEF_G(g_d,     M(13,4), L(13,20), M(13,13), L(11,11), L(9,10), L(6,10), L(4,11), L(3,14), L(3,16), L(4,19), L(6,20), L(9,20), L(11,19), L(13,17));
DEF_G(g_e,     M(3,15), L(13,15), L(13,13), L(11,11), L(9,10), L(6,10), L(4,12), L(3,15), L(4,18), L(6,20), L(10,20), L(12,19));
DEF_G(g_f,     M(11,5), L(9,4), L(7,5), L(6,7), L(6,20), M(3,10), L(10,10));
DEF_G(g_g,     M(13,10), L(13,21), L(12,23), L(9,24), L(5,24), L(4,23), M(13,13), L(11,11), L(9,10), L(6,10), L(4,11), L(3,14), L(3,16), L(4,19), L(6,20), L(9,20), L(11,19), L(13,17));
DEF_G(g_h,     M(3,4), L(3,20), M(3,13), L(5,11), L(8,10), L(11,11), L(12,13), L(12,20));
DEF_G(g_i,     M(6,10), L(6,20), D(6,6));
DEF_G(g_j,     M(8,10), L(8,21), L(7,23), L(5,24), L(3,23), D(8,6));
DEF_G(g_k,     M(3,4), L(3,20), M(12,10), L(4,16), M(7,14), L(12,20));
DEF_G(g_l,     M(6,4), L(6,18), L(7,20), L(9,20));
DEF_G(g_m,     M(2,10), L(2,20), M(2,13), L(4,11), L(6,10), L(8,11), L(8,20), M(8,13), L(10,11), L(12,10), L(14,11), L(14,20));
DEF_G(g_n,     M(3,10), L(3,20), M(3,13), L(5,11), L(8,10), L(11,11), L(12,13), L(12,20));
DEF_G(g_o,     M(6,10), L(10,10), L(12,12), L(13,15), L(12,18), L(10,20), L(6,20), L(4,18), L(3,15), L(4,12), L(6,10));
DEF_G(g_p,     M(3,10), L(3,24), M(3,13), L(5,11), L(7,10), L(10,10), L(12,11), L(13,14), L(13,16), L(12,19), L(10,20), L(7,20), L(5,19), L(3,17));
DEF_G(g_q,     M(13,10), L(13,24), M(13,13), L(11,11), L(9,10), L(6,10), L(4,11), L(3,14), L(3,16), L(4,19), L(6,20), L(9,20), L(11,19), L(13,17));
DEF_G(g_r,     M(4,10), L(4,20), M(4,13), L(6,11), L(9,10), L(11,11));
DEF_G(g_s,     M(11,12), L(9,10), L(6,10), L(4,11), L(3,13), L(5,14), L(10,15), L(12,17), L(11,19), L(9,20), L(5,20), L(3,18));
DEF_G(g_t,     M(6,6), L(6,18), L(7,20), L(10,20), M(3,10), L(10,10));
DEF_G(g_u,     M(3,10), L(3,17), L(4,19), L(7,20), L(10,19), L(12,17), M(12,10), L(12,20));
DEF_G(g_v,     M(3,10), L(8,20), L(13,10));
DEF_G(g_w,     M(1,10), L(4,20), L(8,12), L(12,20), L(15,10));
DEF_G(g_x,     M(3,10), L(12,20), M(12,10), L(3,20));
DEF_G(g_y,     M(3,10), L(8,20), M(13,10), L(6,24), L(4,24));
DEF_G(g_z,     M(3,10), L(12,10), L(3,20), L(12,20));

/* ASCII Punctuation & Symbols */
DEF_G(g_excl,  M(6,4), L(6,15), D(6,19));
DEF_G(g_dquot, M(4,4), L(4,9), M(9,4), L(9,9));
DEF_G(g_hash,  M(5,4), L(3,20), M(11,4), L(9,20), M(2,9), L(13,9), M(1,15), L(12,15));
DEF_G(g_dlr,   M(12,7), L(10,5), L(6,5), L(4,6), L(3,8), L(5,10), L(11,12), L(13,14), L(13,16), L(11,18), L(9,19), L(5,19), L(3,17), M(8,2), L(8,22));
DEF_G(g_pct,   M(3,20), L(13,4), M(4,5), L(6,5), L(6,7), L(4,7), L(4,5), M(10,17), L(12,17), L(12,19), L(10,19), L(10,17));
DEF_G(g_amp,   M(13,20), L(4,10), L(4,7), L(6,5), L(9,5), L(10,7), L(9,9), L(4,14), L(3,16), L(4,19), L(7,20), L(10,19), L(13,14));
DEF_G(g_squot, M(6,4), L(6,9));
DEF_G(g_lp,    M(9,3), L(6,7), L(5,12), L(6,17), L(9,21));
DEF_G(g_rp,    M(4,3), L(7,7), L(8,12), L(7,17), L(4,21));
DEF_G(g_star,  M(8,6), L(8,16), M(3,9), L(13,13), M(13,9), L(3,13));
DEF_G(g_plus,  M(3,12), L(13,12), M(8,7), L(8,17));
DEF_G(g_comma, M(6,19), L(6,20), L(4,23));
DEF_G(g_minus, M(3,12), L(13,12));
DEF_G(g_dot,   D(6,19));
DEF_G(g_slash, M(3,20), L(11,4));
DEF_G(g_colon, D(6,11), D(6,19));
DEF_G(g_semi,  D(6,11), M(6,19), L(6,20), L(4,23));
DEF_G(g_lt,    M(12,6), L(4,12), L(12,18));
DEF_G(g_eq,    M(3,9), L(13,9), M(3,15), L(13,15));
DEF_G(g_gt,    M(4,6), L(12,12), L(4,18));
DEF_G(g_quest, M(4,7), L(6,5), L(10,5), L(12,7), L(12,10), L(10,12), L(8,13), L(8,15), D(8,19));
DEF_G(g_at,    M(11,15), L(10,16), L(7,16), L(6,14), L(6,11), L(8,9), L(10,9), L(11,11), L(11,15), L(12,16), L(13,15), L(14,11), L(13,7), L(10,5), L(6,5), L(3,7), L(2,11), L(2,15), L(4,19), L(8,20), L(12,19));
DEF_G(g_lb,    M(9,4), L(5,4), L(5,20), L(9,20));
DEF_G(g_bsl,   M(3,4), L(11,20));
DEF_G(g_rb,    M(4,4), L(8,4), L(8,20), L(4,20));
DEF_G(g_caret, M(3,11), L(8,5), L(13,11));
DEF_G(g_under, M(2,21), L(13,21));
DEF_G(g_grave, M(5,4), L(8,8));
DEF_G(g_lbr,   M(10,4), L(7,5), L(6,7), L(6,10), L(4,12), L(6,14), L(6,17), L(7,19), L(10,20));
DEF_G(g_pipe,  M(6,3), L(6,21));
DEF_G(g_rbr,   M(4,4), L(7,5), L(8,7), L(8,10), L(10,12), L(8,14), L(8,17), L(7,19), L(4,20));
DEF_G(g_tilde, M(2,13), L(5,10), L(7,10), L(9,13), L(11,13), L(14,10));

/* Extended Symbols: • √ π ÷ × ¶ ∆ £ ¢ € ¥ ° © ® ™ ✓ */
DEF_G(g_bul,   B(8,12));
DEF_G(g_sqrt,  M(2,13), L(4,13), L(7,20), L(11,5), L(14,5));
DEF_G(g_pi,    M(2,9), L(14,9), M(5,9), L(5,20), M(11,9), L(11,18), L(13,20));
DEF_G(g_div,   M(3,12), L(13,12), D(8,7), D(8,17));
DEF_G(g_mul,   M(3,7), L(13,17), M(13,7), L(3,17));
DEF_G(g_pilc,  M(12,5), L(12,20), M(9,5), L(9,20), M(12,5), L(6,5), L(4,7), L(4,10), L(6,12), L(9,12));
DEF_G(g_delta, M(2,20), L(8,5), L(14,20), L(2,20));
DEF_G(g_pound, M(12,7), L(10,5), L(7,5), L(5,7), L(5,18), L(3,20), L(13,20), M(3,13), L(11,13));
DEF_G(g_cent,  M(12,11), L(10,9), L(6,9), L(4,11), L(3,14), L(4,17), L(6,19), L(10,19), L(12,17), M(8,5), L(8,22));
DEF_G(g_euro,  M(13,7), L(11,5), L(8,5), L(5,7), L(4,10), L(4,15), L(5,18), L(8,20), L(11,20), L(13,18), M(2,10), L(10,10), M(2,14), L(10,14));
DEF_G(g_yen,   M(3,4), L(8,12), L(13,4), M(8,12), L(8,20), M(4,13), L(12,13), M(4,17), L(12,17));
DEF_G(g_deg,   M(6,5), L(9,5), L(10,6), L(10,9), L(9,10), L(6,10), L(5,9), L(5,6), L(6,5));
DEF_G(g_copy,  M(6,4), L(10,4), L(13,6), L(14,10), L(14,14), L(13,18), L(10,20), L(6,20), L(3,18), L(2,14), L(2,10), L(3,6), L(6,4), M(11,9), L(9,8), L(7,8), L(5,10), L(5,14), L(7,16), L(9,16), L(11,15));
DEF_G(g_reg,   M(6,4), L(10,4), L(13,6), L(14,10), L(14,14), L(13,18), L(10,20), L(6,20), L(3,18), L(2,14), L(2,10), L(3,6), L(6,4), M(6,16), L(6,8), L(9,8), L(11,9), L(11,11), L(9,12), L(6,12), M(9,12), L(11,16));
DEF_G(g_tm,    M(1,6), L(7,6), M(4,6), L(4,14), M(9,14), L(9,6), L(12,10), L(15,6), L(15,14));
DEF_G(g_chk,   M(2,13), L(6,19), L(14,6));

static const vec_glyph_t g_vec_font[] = {
    { ' ',  8, g_sp },
    { '0', 16, g_0 }, { '1', 15, g_1 }, { '2', 16, g_2 }, { '3', 16, g_3 }, { '4', 16, g_4 },
    { '5', 16, g_5 }, { '6', 16, g_6 }, { '7', 16, g_7 }, { '8', 16, g_8 }, { '9', 16, g_9 },

    { 'A', 16, g_A }, { 'B', 16, g_B }, { 'C', 16, g_C }, { 'D', 16, g_D }, { 'E', 15, g_E },
    { 'F', 15, g_F }, { 'G', 16, g_G }, { 'H', 16, g_H }, { 'I', 13, g_I }, { 'J', 14, g_J },
    { 'K', 16, g_K }, { 'L', 14, g_L }, { 'M', 17, g_M }, { 'N', 16, g_N }, { 'O', 16, g_O },
    { 'P', 16, g_P }, { 'Q', 16, g_Q }, { 'R', 16, g_R }, { 'S', 16, g_S }, { 'T', 16, g_T },
    { 'U', 16, g_U }, { 'V', 16, g_V }, { 'W', 18, g_W }, { 'X', 16, g_X }, { 'Y', 16, g_Y },
    { 'Z', 16, g_Z },

    { 'a', 15, g_a }, { 'b', 16, g_b }, { 'c', 15, g_c }, { 'd', 16, g_d }, { 'e', 16, g_e },
    { 'f', 12, g_f }, { 'g', 16, g_g }, { 'h', 15, g_h }, { 'i', 11, g_i }, { 'j', 12, g_j },
    { 'k', 15, g_k }, { 'l', 11, g_l }, { 'm', 17, g_m }, { 'n', 15, g_n }, { 'o', 16, g_o },
    { 'p', 16, g_p }, { 'q', 16, g_q }, { 'r', 13, g_r }, { 's', 15, g_s }, { 't', 12, g_t },
    { 'u', 15, g_u }, { 'v', 15, g_v }, { 'w', 17, g_w }, { 'x', 15, g_x }, { 'y', 15, g_y },
    { 'z', 15, g_z },

    { '!', 11, g_excl },  { '"', 13, g_dquot }, { '#', 16, g_hash },  { '$', 16, g_dlr },
    { '%', 16, g_pct },   { '&', 16, g_amp },   { '\'',11, g_squot }, { '(', 12, g_lp },
    { ')', 12, g_rp },    { '*', 15, g_star },  { '+', 16, g_plus },  { ',', 11, g_comma },
    { '-', 15, g_minus }, { '.', 11, g_dot },   { '/', 14, g_slash }, { ':', 11, g_colon },
    { ';', 11, g_semi },  { '<', 15, g_lt },    { '=', 16, g_eq },    { '>', 15, g_gt },
    { '?', 15, g_quest }, { '@', 16, g_at },    { '[', 12, g_lb },    { '\\',14, g_bsl },
    { ']', 12, g_rb },    { '^', 16, g_caret }, { '_', 15, g_under }, { '`', 12, g_grave },
    { '{', 13, g_lbr },   { '|', 11, g_pipe },  { '}', 13, g_rbr },   { '~', 16, g_tilde },

    { 0x2022u, 16, g_bul },   { 0x221Au, 16, g_sqrt }, { 0x03C0u, 16, g_pi },    { 0x00F7u, 16, g_div },
    { 0x00D7u, 16, g_mul },   { 0x00B6u, 16, g_pilc }, { 0x2206u, 16, g_delta }, { 0x00A3u, 16, g_pound },
    { 0x00A2u, 16, g_cent },  { 0x20ACu, 16, g_euro }, { 0x00A5u, 16, g_yen },   { 0x00B0u, 15, g_deg },
    { 0x00A9u, 16, g_copy },  { 0x00AEu, 16, g_reg },  { 0x2122u, 17, g_tm },    { 0x2713u, 16, g_chk }
};

#undef M
#undef L
#undef D
#undef B
#undef END
#undef DEF_G

static const vec_glyph_t *find_vec_glyph(uint32_t cp) {
    size_t n = sizeof(g_vec_font) / sizeof(g_vec_font[0]);
    for (size_t i = 0; i < n; ++i) {
        if (g_vec_font[i].cp == cp) return &g_vec_font[i];
    }
    for (size_t i = 0; i < n; ++i) {
        if (g_vec_font[i].cp == '?') return &g_vec_font[i];
    }
    return &g_vec_font[0];
}

static float measure_vec_text(const char *utf8, float px_h) {
    float scale = px_h / 24.0f;
    float total = 0.0f;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        const vec_glyph_t *g = find_vec_glyph(cp);
        total += (float)g->advance * scale;
    }
    return total;
}

static void draw_vec_glyph(canvas_t *cv, const vec_glyph_t *g,
                           float ox, float oy, float px_h, rgb8 col) {
    float scale = px_h / 24.0f;
    float stroke_r = px_h * 0.048f;
    if (stroke_r < 0.75f) stroke_r = 0.75f;
    if (stroke_r > 2.35f) stroke_r = 2.35f;

    const uint8_t *op = g->ops;
    bool have_prev = false;
    float prev_x = 0.0f, prev_y = 0.0f;

    while (*op != OP_END) {
        if (*op == OP_MOVE) {
            prev_x = ox + (float)op[1] * scale;
            prev_y = oy + (float)op[2] * scale;
            have_prev = true;
            op += 3;
        } else if (*op == OP_DOT) {
            float dx = ox + (float)op[1] * scale;
            float dy = oy + (float)op[2] * scale;
            draw_disc(cv, dx, dy, stroke_r * 1.45f, col, 1.0f);
            have_prev = false;
            op += 3;
        } else if (*op == OP_BULLET) {
            float dx = ox + (float)op[1] * scale;
            float dy = oy + (float)op[2] * scale;
            float br = px_h * 0.145f;
            if (br < stroke_r * 2.4f) br = stroke_r * 2.4f;
            draw_disc(cv, dx, dy, br, col, 1.0f);
            have_prev = false;
            op += 3;
        } else {
            float x = ox + (float)op[0] * scale;
            float y = oy + (float)op[1] * scale;
            if (have_prev) {
                draw_capsule(cv, prev_x, prev_y, x, y, stroke_r, col, 1.0f);
            }
            prev_x = x;
            prev_y = y;
            have_prev = true;
            op += 2;
        }
    }
}

/* ==========================================================================
 * FreeType2 Glyph Cache (Optional)
 * ========================================================================== */
#ifdef HAVE_FREETYPE
#define FT_CACHE_CAP 256

typedef struct {
    bool valid;
    uint32_t cp;
    int32_t px_size;
    int32_t w;
    int32_t h;
    int32_t left;
    int32_t top;
    int32_t advance_x;
    uint8_t *bitmap;
} ft_glyph_entry;
#endif

struct am62_osk_renderer {
    bool use_freetype;
#ifdef HAVE_FREETYPE
    FT_Library ft_lib;
    FT_Face ft_face;
    int32_t ft_cur_px;
    ft_glyph_entry cache[FT_CACHE_CAP];
    uint32_t cache_next_evict;
#endif
    /* Cached static base layer (unpressed tray + keys) */
    uint32_t *base_pixels;
    int32_t base_w;
    int32_t base_h;
    am62_osk_layout_id base_layout_id;
    am62_osk_shift_mode base_shift_mode;
    bool base_valid;
};

#ifdef HAVE_FREETYPE
static const char *const g_default_font_paths[] = {
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
    "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
    "/usr/share/fonts/ttf/DejaVuSans.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
    "/usr/share/fonts/NotoSans-Regular.ttf",
    "/System/Library/Fonts/HelveticaNeue.ttc",
    "/System/Library/Fonts/Helvetica.ttc",
    "/System/Library/Fonts/Geneva.ttf",
    "/Library/Fonts/Arial Unicode.ttf",
    NULL
};

static ft_glyph_entry *ft_get_glyph(am62_osk_renderer *r, uint32_t cp, int32_t px_size) {
    if (!r || !r->use_freetype || !r->ft_face) return NULL;
    if (px_size < 8) px_size = 8;

    /* O(1) open-addressed probe (8-way associative) before fallback scan */
    uint32_t h = ((cp * 2654435761u) ^ ((uint32_t)px_size * 40503u)) & (FT_CACHE_CAP - 1u);
    uint32_t free_slot = FT_CACHE_CAP;
    for (uint32_t probe = 0; probe < 8u; ++probe) {
        uint32_t idx = (h + probe) & (FT_CACHE_CAP - 1u);
        if (r->cache[idx].valid) {
            if (r->cache[idx].cp == cp && r->cache[idx].px_size == px_size) {
                return &r->cache[idx];
            }
        } else if (free_slot == FT_CACHE_CAP) {
            free_slot = idx;
        }
    }

    if (r->ft_cur_px != px_size) {
        if (FT_Set_Pixel_Sizes(r->ft_face, 0, (FT_UInt)px_size) != 0) return NULL;
        r->ft_cur_px = px_size;
    }

    FT_UInt gidx = FT_Get_Char_Index(r->ft_face, (FT_ULong)cp);
    if (gidx == 0 && cp != ' ') {
        /* Font lacks this Unicode symbol -> let caller fall back to vector font */
        return NULL;
    }

    if (FT_Load_Glyph(r->ft_face, gidx, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) != 0) {
        return NULL;
    }

    FT_GlyphSlot slot = r->ft_face->glyph;
    uint32_t slot_idx;
    if (free_slot < FT_CACHE_CAP) {
        slot_idx = free_slot;
    } else {
        slot_idx = (h + (r->cache_next_evict & 7u)) & (FT_CACHE_CAP - 1u);
        r->cache_next_evict++;
    }

    ft_glyph_entry *e = &r->cache[slot_idx];
    free(e->bitmap);
    e->bitmap = NULL;
    e->valid = false;

    int32_t bw = (int32_t)slot->bitmap.width;
    int32_t bh = (int32_t)slot->bitmap.rows;
    if (bw > 0 && bh > 0 && slot->bitmap.buffer) {
        e->bitmap = (uint8_t *)malloc((size_t)bw * (size_t)bh);
        if (!e->bitmap) return NULL;
        int32_t pitch = slot->bitmap.pitch;
        for (int32_t y = 0; y < bh; ++y) {
            const uint8_t *src = (pitch >= 0)
                ? (slot->bitmap.buffer + y * pitch)
                : (slot->bitmap.buffer + (bh - 1 - y) * (-pitch));
            memcpy(e->bitmap + y * bw, src, (size_t)bw);
        }
    }

    e->valid = true;
    e->cp = cp;
    e->px_size = px_size;
    e->w = bw;
    e->h = bh;
    e->left = (int32_t)slot->bitmap_left;
    e->top = (int32_t)slot->bitmap_top;
    e->advance_x = (int32_t)((slot->advance.x + 32) >> 6);
    return e;
}
#endif

am62_osk_renderer *am62_osk_renderer_create(const char *font_path, bool allow_freetype) {
    ensure_luts();
    am62_osk_renderer *r = (am62_osk_renderer *)calloc(1, sizeof(*r));
    if (!r) return NULL;

    r->base_layout_id = OSK_LAYOUT_COUNT;
    r->use_freetype = false;

#ifdef HAVE_FREETYPE
    if (allow_freetype && FT_Init_FreeType(&r->ft_lib) == 0) {
        bool loaded = false;
        if (font_path && font_path[0] != '\0') {
            if (FT_New_Face(r->ft_lib, font_path, 0, &r->ft_face) == 0) {
                loaded = true;
            }
        }
        if (!loaded) {
            for (int i = 0; g_default_font_paths[i] != NULL; ++i) {
                if (FT_New_Face(r->ft_lib, g_default_font_paths[i], 0, &r->ft_face) == 0) {
                    loaded = true;
                    break;
                }
            }
        }
        if (loaded) {
            FT_Select_Charmap(r->ft_face, FT_ENCODING_UNICODE);
            r->use_freetype = true;
        } else {
            FT_Done_FreeType(r->ft_lib);
            r->ft_lib = NULL;
        }
    }
#else
    (void)font_path;
    (void)allow_freetype;
#endif

    return r;
}

void am62_osk_renderer_destroy(am62_osk_renderer *r) {
    if (!r) return;
#ifdef HAVE_FREETYPE
    for (uint32_t i = 0; i < FT_CACHE_CAP; ++i) {
        free(r->cache[i].bitmap);
    }
    if (r->ft_face) FT_Done_Face(r->ft_face);
    if (r->ft_lib) FT_Done_FreeType(r->ft_lib);
#endif
    free(r->base_pixels);
    free(r);
}

bool am62_osk_renderer_using_freetype(const am62_osk_renderer *r) {
    return r ? r->use_freetype : false;
}

void am62_osk_renderer_invalidate_base(am62_osk_renderer *r) {
    if (!r) return;
    r->base_valid = false;
}

void am62_osk_renderer_release_base(am62_osk_renderer *r) {
    if (!r) return;
    free(r->base_pixels);
    r->base_pixels = NULL;
    r->base_w = 0;
    r->base_h = 0;
    r->base_valid = false;
}

size_t am62_osk_renderer_memory_bytes(const am62_osk_renderer *r) {
    if (!r) return 0u;
    size_t total = sizeof(*r);
    if (r->base_pixels && r->base_w > 0 && r->base_h > 0) {
        total += (size_t)r->base_w * (size_t)r->base_h * sizeof(uint32_t);
    }
#ifdef HAVE_FREETYPE
    for (uint32_t i = 0; i < FT_CACHE_CAP; ++i) {
        if (r->cache[i].valid && r->cache[i].bitmap && r->cache[i].w > 0 && r->cache[i].h > 0) {
            total += (size_t)r->cache[i].w * (size_t)r->cache[i].h;
        }
    }
#endif
    return total;
}

/* Draw centered UTF-8 label inside target rect using FreeType2 (if available & all glyphs exist)
 * or seamlessly falling back to the built-in anti-aliased SDF vector stroke font. */
static void draw_centered_text(am62_osk_renderer *r, canvas_t *cv,
                               am62_osk_rect box, const char *utf8,
                               int32_t px_size, rgb8 col) {
    if (!utf8 || !utf8[0]) return;

#ifdef HAVE_FREETYPE
    if (r && r->use_freetype) {
        /* First pass: verify all glyphs exist in FreeType face & measure total width */
        uint32_t cps[128];
        ft_glyph_entry *glyphs[128];
        int32_t n = 0;
        bool all_ok = true;
        const char *p = utf8;
        int32_t total_adv = 0;
        int32_t min_x = 100000, max_x = -100000;
        int32_t max_top = -100000, max_bot = -100000;

        while (*p && n < 128) {
            cps[n] = utf8_next(&p);
            glyphs[n] = ft_get_glyph(r, cps[n], px_size);
            if (!glyphs[n]) {
                all_ok = false;
                break;
            }
            ft_glyph_entry *g = glyphs[n];
            if (g->w > 0 && g->h > 0) {
                int32_t gx0 = total_adv + g->left;
                int32_t gx1 = gx0 + g->w;
                if (gx0 < min_x) min_x = gx0;
                if (gx1 > max_x) max_x = gx1;
                if (g->top > max_top) max_top = g->top;
                int32_t bot = g->h - g->top;
                if (bot > max_bot) max_bot = bot;
            }
            total_adv += g->advance_x;
            ++n;
        }

        if (all_ok && n > 0) {
            int32_t ink_w = (max_x > min_x) ? (max_x - min_x) : total_adv;
            int32_t origin_x = box.x + (box.w - ink_w) / 2 - ((max_x > min_x) ? min_x : 0);

            /* Consistent optical baseline centering based on font cap height */
            int32_t cap_h = (int32_t)lroundf((float)px_size * 0.72f);
            int32_t baseline_y = box.y + (box.h + cap_h) / 2;
            if (max_top > -10000 && max_bot > -10000 && n == 1 && (max_top + max_bot) > 0) {
                /* Center standalone symbols vertically except baseline punctuation (. , _) */
                int32_t ink_h = max_top + max_bot;
                if ((cps[0] < 'a' || cps[0] > 'z') &&
                    cps[0] != '.' && cps[0] != ',' && cps[0] != '_') {
                    baseline_y = box.y + (box.h - ink_h) / 2 + max_top;
                }
            }

            int32_t pen_x = origin_x;
            uint32_t opaque_col = pack_opaque(col);
            for (int32_t i = 0; i < n; ++i) {
                ft_glyph_entry *g = glyphs[i];
                if (g->bitmap && g->w > 0 && g->h > 0) {
                    int32_t gx = pen_x + g->left;
                    int32_t gy = baseline_y - g->top;
                    am62_osk_rect gb = { gx, gy, g->w, g->h };
                    am62_osk_rect dr;
                    if (rect_intersect(gb, cv->clip, &dr)) {
                        for (int32_t y = dr.y; y < dr.y + dr.h; ++y) {
                            const uint8_t *src = g->bitmap + (y - gy) * g->w + (dr.x - gx);
                            uint32_t *dst = cv->pixels + y * cv->stride + dr.x;
                            int32_t x = 0;
                            while (x + 4 <= dr.w) {
                                uint32_t a4;
                                memcpy(&a4, src + x, 4u);
                                if (a4 == 0u) {
                                    x += 4;
                                    continue;
                                }
                                if (a4 == 0xFFFFFFFFu) {
                                    dst[x + 0] = opaque_col;
                                    dst[x + 1] = opaque_col;
                                    dst[x + 2] = opaque_col;
                                    dst[x + 3] = opaque_col;
                                    x += 4;
                                    continue;
                                }
                                for (int32_t k = 0; k < 4; ++k) {
                                    uint8_t a = src[x + k];
                                    if (a == 255u) {
                                        dst[x + k] = opaque_col;
                                    } else if (a > 0u) {
                                        dst[x + k] = blend_over_premul(dst[x + k], col.r, col.g, col.b, a);
                                    }
                                }
                                x += 4;
                            }
                            for (; x < dr.w; ++x) {
                                uint8_t a = src[x];
                                if (a == 255u) {
                                    dst[x] = opaque_col;
                                } else if (a > 0u) {
                                    dst[x] = blend_over_premul(dst[x], col.r, col.g, col.b, a);
                                }
                            }
                        }
                    }
                }
                pen_x += g->advance_x;
            }
            return;
        }
    }
#else
    (void)r;
#endif

    /* Built-in anti-aliased SDF vector stroke font */
    float vh = (float)px_size * 1.12f;
    float tw = measure_vec_text(utf8, vh);
    float max_tw = (float)box.w * 0.84f;
    if (tw > max_tw && tw > 1.0f) {
        vh *= (max_tw / tw);
        tw = max_tw;
    }

    float ox = (float)box.x + ((float)box.w - tw) * 0.5f;
    float oy = (float)box.y + ((float)box.h - vh) * 0.5f;
    float scale = vh / 24.0f;

    const char *p = utf8;
    while (*p) {
        uint32_t cp = utf8_next(&p);
        const vec_glyph_t *g = find_vec_glyph(cp);
        draw_vec_glyph(cv, g, ox, oy, vh, col);
        ox += (float)g->advance * scale;
    }
}

/* ==========================================================================
 * Pure-C Anti-Aliased Vector Icons
 * ========================================================================== */
static void draw_filled_polygon_aa(canvas_t *cv, const float *vx, const float *vy,
                                   int n, rgb8 col) {
    float minx = vx[0], maxx = vx[0], miny = vy[0], maxy = vy[0];
    for (int i = 1; i < n; ++i) {
        if (vx[i] < minx) minx = vx[i];
        if (vx[i] > maxx) maxx = vx[i];
        if (vy[i] < miny) miny = vy[i];
        if (vy[i] > maxy) maxy = vy[i];
    }
    am62_osk_rect bb = {
        (int32_t)floorf(minx - 1.5f), (int32_t)floorf(miny - 1.5f),
        (int32_t)ceilf(maxx - minx + 3.0f), (int32_t)ceilf(maxy - miny + 3.0f)
    };
    am62_osk_rect dr;
    if (!rect_intersect(bb, cv->clip, &dr)) return;

    for (int32_t y = dr.y; y < dr.y + dr.h; ++y) {
        float py = (float)y + 0.5f;
        uint32_t *row = cv->pixels + y * cv->stride;
        for (int32_t x = dr.x; x < dr.x + dr.w; ++x) {
            float px = (float)x + 0.5f;
            /* Signed distance to polygon via min edge dist + winding test */
            float min_d = 1e9f;
            bool inside = false;
            for (int i = 0, j = n - 1; i < n; j = i++) {
                float d = dist_point_seg(px, py, vx[j], vy[j], vx[i], vy[i]);
                if (d < min_d) min_d = d;
                if (((vy[i] > py) != (vy[j] > py)) &&
                    (px < (vx[j] - vx[i]) * (py - vy[i]) / (vy[j] - vy[i] + 1e-12f) + vx[i])) {
                    inside = !inside;
                }
            }
            float sd = inside ? -min_d : min_d;
            float cov = 0.5f - sd;
            if (cov > 0.0f) {
                if (cov > 1.0f) cov = 1.0f;
                uint8_t a = fcov_to_u8(cov);
                if (a > 0) row[x] = blend_over_premul(row[x], col.r, col.g, col.b, a);
            }
        }
    }
}

static void draw_icon(canvas_t *cv, am62_osk_rect box, am62_osk_icon icon,
                      am62_osk_shift_mode shift_mode, rgb8 col) {
    float cx = (float)box.x + (float)box.w * 0.5f;
    float cy = (float)box.y + (float)box.h * 0.5f;
    float s = (float)(box.h < box.w ? box.h : box.w) * 0.36f;
    float sw = s * 0.115f;
    if (sw < 1.1f) sw = 1.1f;
    if (sw > 2.4f) sw = 2.4f;

    switch (icon) {
        case OSK_ICON_SHIFT: {
            float y_off = (shift_mode == OSK_SHIFT_LOCKED) ? (-s * 0.14f) : 0.0f;
            float vx[7] = {
                cx,
                cx + s * 0.78f,
                cx + s * 0.34f,
                cx + s * 0.34f,
                cx - s * 0.34f,
                cx - s * 0.34f,
                cx - s * 0.78f
            };
            float vy[7] = {
                cy - s * 0.76f + y_off,
                cy + s * 0.02f + y_off,
                cy + s * 0.02f + y_off,
                cy + s * 0.68f + y_off,
                cy + s * 0.68f + y_off,
                cy + s * 0.02f + y_off,
                cy + s * 0.02f + y_off
            };
            if (shift_mode == OSK_SHIFT_OFF) {
                for (int i = 0; i < 7; ++i) {
                    int nxt = (i + 1) % 7;
                    draw_capsule(cv, vx[i], vy[i], vx[nxt], vy[nxt], sw, col, 1.0f);
                }
            } else {
                draw_filled_polygon_aa(cv, vx, vy, 7, col);
                if (shift_mode == OSK_SHIFT_LOCKED) {
                    float bar_y = cy + s * 0.88f;
                    draw_capsule(cv, cx - s * 0.45f, bar_y, cx + s * 0.45f, bar_y, sw * 1.15f, col, 1.0f);
                }
            }
            break;
        }
        case OSK_ICON_BACKSPACE: {
            /* Left-pointing pentagonal tag + crisp 'X' inside */
            float x_tip = cx - s * 0.92f;
            float x_mid = cx - s * 0.42f;
            float x_rgt = cx + s * 0.86f;
            float y_top = cy - s * 0.56f;
            float y_bot = cy + s * 0.56f;

            draw_capsule(cv, x_tip, cy, x_mid, y_top, sw, col, 1.0f);
            draw_capsule(cv, x_mid, y_top, x_rgt, y_top, sw, col, 1.0f);
            draw_capsule(cv, x_rgt, y_top, x_rgt, y_bot, sw, col, 1.0f);
            draw_capsule(cv, x_rgt, y_bot, x_mid, y_bot, sw, col, 1.0f);
            draw_capsule(cv, x_mid, y_bot, x_tip, cy, sw, col, 1.0f);

            float x_cx = cx + s * 0.22f;
            float x_rad = s * 0.25f;
            draw_capsule(cv, x_cx - x_rad, cy - x_rad, x_cx + x_rad, cy + x_rad, sw, col, 1.0f);
            draw_capsule(cv, x_cx - x_rad, cy + x_rad, x_cx + x_rad, cy - x_rad, sw, col, 1.0f);
            break;
        }
        case OSK_ICON_ENTER: {
            /* Return arrow: vertical stem on right, horizontal left arm, arrowhead */
            float x_r = cx + s * 0.72f;
            float x_l = cx - s * 0.68f;
            float y_t = cy - s * 0.46f;
            float y_m = cy + s * 0.14f;
            draw_capsule(cv, x_r, y_t, x_r, y_m, sw * 1.1f, col, 1.0f);
            draw_capsule(cv, x_r, y_m, x_l, y_m, sw * 1.1f, col, 1.0f);
            draw_capsule(cv, x_l, y_m, x_l + s * 0.36f, y_m - s * 0.36f, sw * 1.1f, col, 1.0f);
            draw_capsule(cv, x_l, y_m, x_l + s * 0.36f, y_m + s * 0.36f, sw * 1.1f, col, 1.0f);
            break;
        }
        case OSK_ICON_LEFT: {
            float x_l = cx - s * 0.32f;
            float x_r = cx + s * 0.26f;
            draw_capsule(cv, x_r, cy - s * 0.50f, x_l, cy, sw * 1.15f, col, 1.0f);
            draw_capsule(cv, x_l, cy, x_r, cy + s * 0.50f, sw * 1.15f, col, 1.0f);
            break;
        }
        case OSK_ICON_RIGHT: {
            float x_l = cx - s * 0.26f;
            float x_r = cx + s * 0.32f;
            draw_capsule(cv, x_l, cy - s * 0.50f, x_r, cy, sw * 1.15f, col, 1.0f);
            draw_capsule(cv, x_r, cy, x_l, cy + s * 0.50f, sw * 1.15f, col, 1.0f);
            break;
        }
        case OSK_ICON_HIDE: {
            /* Compact keyboard silhouette + downward chevron */
            float kw = s * 0.78f;
            float kh = s * 0.42f;
            float ky = cy - s * 0.28f;
            draw_capsule(cv, cx - kw, ky - kh, cx + kw, ky - kh, sw * 0.9f, col, 1.0f);
            draw_capsule(cv, cx + kw, ky - kh, cx + kw, ky + kh, sw * 0.9f, col, 1.0f);
            draw_capsule(cv, cx + kw, ky + kh, cx - kw, ky + kh, sw * 0.9f, col, 1.0f);
            draw_capsule(cv, cx - kw, ky + kh, cx - kw, ky - kh, sw * 0.9f, col, 1.0f);
            /* Tiny key dots inside */
            draw_disc(cv, cx - kw * 0.50f, ky - kh * 0.25f, sw * 0.85f, col, 1.0f);
            draw_disc(cv, cx,              ky - kh * 0.25f, sw * 0.85f, col, 1.0f);
            draw_disc(cv, cx + kw * 0.50f, ky - kh * 0.25f, sw * 0.85f, col, 1.0f);
            draw_capsule(cv, cx - kw * 0.38f, ky + kh * 0.35f, cx + kw * 0.38f, ky + kh * 0.35f, sw * 0.75f, col, 1.0f);
            /* Down chevron below */
            float ch_y = cy + s * 0.44f;
            draw_capsule(cv, cx - s * 0.36f, ch_y, cx, ch_y + s * 0.32f, sw * 1.1f, col, 1.0f);
            draw_capsule(cv, cx, ch_y + s * 0.32f, cx + s * 0.36f, ch_y, sw * 1.1f, col, 1.0f);
            break;
        }
        default:
            break;
    }
}

/* ==========================================================================
 * Keycap & Popup Rendering (Span-Accelerated + ARM64 NEON)
 * ========================================================================== */
static inline void draw_keycap_pixel(uint32_t *row, int32_t x,
                                     float px, float py,
                                     float cx, float cy,
                                     float hx, float hy, float rad,
                                     rgb8 fill, uint32_t fill_px,
                                     rgb8 hi, rgb8 sh) {
    float d = sd_rounded_box(px, py, cx, cy, hx, hy, rad);
    float cov = 0.5f - d;
    if (cov >= 1.0f) {
        row[x] = fill_px;
        if (py < cy) {
            float d_inner = sd_rounded_box(px, py - 1.15f, cx, cy, hx, hy, rad);
            float hi_cov = (0.5f - d) * (d_inner + 0.5f);
            if (hi_cov > 0.0f) {
                if (hi_cov > 1.0f) hi_cov = 1.0f;
                row[x] = blend_over_premul(row[x], hi.r, hi.g, hi.b, fcov_to_u8(hi_cov * 0.72f));
            }
        }
        return;
    }

    float d_sh = sd_rounded_box(px, py - 1.5f, cx, cy, hx, hy, rad);
    float cov_sh = 0.5f - d_sh;
    if (cov_sh > 0.0f) {
        if (cov_sh > 1.0f) cov_sh = 1.0f;
        row[x] = blend_over_premul(row[x], sh.r, sh.g, sh.b, fcov_to_u8(cov_sh * 0.85f));
    }

    if (cov > 0.0f) {
        row[x] = blend_over_premul(row[x], fill.r, fill.g, fill.b, fcov_to_u8(cov));
        if (py < cy) {
            float d_inner = sd_rounded_box(px, py - 1.15f, cx, cy, hx, hy, rad);
            float hi_cov = (0.5f - d) * (d_inner + 0.5f);
            if (hi_cov > 0.0f) {
                if (hi_cov > 1.0f) hi_cov = 1.0f;
                row[x] = blend_over_premul(row[x], hi.r, hi.g, hi.b, fcov_to_u8(hi_cov * 0.72f));
            }
        }
    }
}

static inline float rounded_box_solid_half_w(float dy, float hx, float hy,
                                             float rad, float inset) {
    if (dy > hy - inset) return -1.0f;
    if (dy <= hy - rad) return hx - inset;
    float oy = dy - (hy - rad);
    float r_eff = rad - inset;
    if (r_eff <= oy) return -1.0f;
    return (hx - rad) + sqrtf(r_eff * r_eff - oy * oy);
}

static void draw_keycap(am62_osk_renderer *r, canvas_t *cv,
                        const am62_osk_layout *layout,
                        const am62_osk_key *k,
                        am62_osk_shift_mode shift_mode,
                        bool pressed) {
    rgb8 fill = COL_KEY_REG;
    rgb8 hi   = COL_KEY_REG_HI;
    rgb8 sh   = COL_KEY_REG_SH;
    rgb8 txt  = COL_TEXT_PRIMARY;

    if (pressed) {
        fill = COL_KEY_PRESSED;
        hi   = COL_KEY_PRESSED_HI;
        sh   = COL_KEY_PRESSED_SH;
    } else if (k->action == OSK_KEY_SHIFT && shift_mode != OSK_SHIFT_OFF) {
        fill = COL_KEY_SHIFT_ON;
        hi   = COL_KEY_SHIFT_HI;
        sh   = COL_KEY_SHIFT_SH;
    } else if (k->style == OSK_STYLE_ACCENT) {
        fill = COL_KEY_ACCENT;
        hi   = COL_KEY_ACCENT_HI;
        sh   = COL_KEY_ACCENT_SH;
    } else if (k->style == OSK_STYLE_MODIFIER) {
        fill = COL_KEY_MOD;
        hi   = COL_KEY_MOD_HI;
        sh   = COL_KEY_MOD_SH;
    } else if (k->style == OSK_STYLE_SPACE) {
        txt  = COL_TEXT_MUTED;
    }

    am62_osk_rect v = k->vis;
    float cx = (float)v.x + (float)v.w * 0.5f;
    float cy = (float)v.y + (float)v.h * 0.5f;
    float hx = (float)v.w * 0.5f;
    float hy = (float)v.h * 0.5f;
    float rad = (float)layout->corner_radius;
    if (rad > hy) rad = hy;
    if (rad > hx) rad = hx;

    am62_osk_rect bb = { v.x - 1, v.y - 1, v.w + 2, v.h + 4 };
    am62_osk_rect dr;
    if (!rect_intersect(bb, cv->clip, &dr)) return;

    uint32_t fill_px = pack_opaque(fill);
    int32_t x_end = dr.x + dr.w;

    for (int32_t y = dr.y; y < dr.y + dr.h; ++y) {
        float py = (float)y + 0.5f;
        uint32_t *row = cv->pixels + y * cv->stride;

        /* 1. Check for strictly solid interior span (NEON fill, 0 SDF calls) */
        float dy = fabsf(py - cy);
        float solid_hw = rounded_box_solid_half_w(dy, hx, hy, rad, 0.52f);
        if (py < cy && solid_hw > 0.0f) {
            float hw_in = rounded_box_solid_half_w(fabsf((py - 1.15f) - cy), hx, hy, rad, 0.52f);
            if (hw_in < solid_hw) solid_hw = hw_in;
        }

        if (solid_hw > 1.0f) {
            int32_t mid_x0 = (int32_t)ceilf(cx - solid_hw - 0.5f);
            int32_t mid_x1 = (int32_t)floorf(cx + solid_hw - 0.5f) + 1;
            if (mid_x0 < dr.x) mid_x0 = dr.x;
            if (mid_x1 > x_end) mid_x1 = x_end;
            if (mid_x0 < mid_x1) {
                for (int32_t x = dr.x; x < mid_x0; ++x) {
                    draw_keycap_pixel(row, x, (float)x + 0.5f, py, cx, cy, hx, hy, rad, fill, fill_px, hi, sh);
                }
                osk_fill_u32(row + mid_x0, fill_px, mid_x1 - mid_x0);
                for (int32_t x = mid_x1; x < x_end; ++x) {
                    draw_keycap_pixel(row, x, (float)x + 0.5f, py, cx, cy, hx, hy, rad, fill, fill_px, hi, sh);
                }
                continue;
            }
        }

        /* 2. Check for flat horizontal edge/bevel/shadow span (NEON solid-alpha span blend) */
        float qy    = dy - (hy - rad);
        float qy_sh = fabsf((py - 1.5f) - cy) - (hy - rad);
        float qy_in = (py < cy) ? (fabsf((py - 1.15f) - cy) - (hy - rad)) : 0.0f;
        float qy_min = qy < qy_sh ? qy : qy_sh;
        if (qy_in < qy_min) qy_min = qy_in;
        if (qy_min > 0.0f) qy_min = 0.0f;
        float flat_hw = (hx - rad) + qy_min - 0.02f;

        if (flat_hw > 2.0f) {
            int32_t mid_x0 = (int32_t)ceilf(cx - flat_hw - 0.5f);
            int32_t mid_x1 = (int32_t)floorf(cx + flat_hw - 0.5f) + 1;
            if (mid_x0 < dr.x) mid_x0 = dr.x;
            if (mid_x1 > x_end) mid_x1 = x_end;
            if (mid_x0 < mid_x1) {
                for (int32_t x = dr.x; x < mid_x0; ++x) {
                    draw_keycap_pixel(row, x, (float)x + 0.5f, py, cx, cy, hx, hy, rad, fill, fill_px, hi, sh);
                }
                int32_t span_w = mid_x1 - mid_x0;
                float d = sd_rounded_box(cx, py, cx, cy, hx, hy, rad);
                float cov = 0.5f - d;
                if (cov >= 1.0f) {
                    osk_fill_u32(row + mid_x0, fill_px, span_w);
                } else {
                    float d_sh = sd_rounded_box(cx, py - 1.5f, cx, cy, hx, hy, rad);
                    float cov_sh = 0.5f - d_sh;
                    if (cov_sh > 0.0f) {
                        if (cov_sh > 1.0f) cov_sh = 1.0f;
                        osk_blend_solid_span(row + mid_x0, span_w, sh, fcov_to_u8(cov_sh * 0.85f));
                    }
                    if (cov > 0.0f) {
                        osk_blend_solid_span(row + mid_x0, span_w, fill, fcov_to_u8(cov));
                    }
                }
                if (cov > 0.0f && py < cy) {
                    float d_inner = sd_rounded_box(cx, py - 1.15f, cx, cy, hx, hy, rad);
                    float hi_cov = (0.5f - d) * (d_inner + 0.5f);
                    if (hi_cov > 0.0f) {
                        if (hi_cov > 1.0f) hi_cov = 1.0f;
                        osk_blend_solid_span(row + mid_x0, span_w, hi, fcov_to_u8(hi_cov * 0.72f));
                    }
                }
                for (int32_t x = mid_x1; x < x_end; ++x) {
                    draw_keycap_pixel(row, x, (float)x + 0.5f, py, cx, cy, hx, hy, rad, fill, fill_px, hi, sh);
                }
                continue;
            }
        }

        /* 3. General per-pixel SDF fallback */
        for (int32_t x = dr.x; x < x_end; ++x) {
            draw_keycap_pixel(row, x, (float)x + 0.5f, py, cx, cy, hx, hy, rad, fill, fill_px, hi, sh);
        }
    }

    /* Draw icon or text label */
    if (k->icon != OSK_ICON_NONE) {
        draw_icon(cv, v, k->icon, shift_mode, txt);
    } else if (k->label[0] != '\0') {
        size_t len = strlen(k->label);
        float scale = (len > 2) ? 0.34f : (len == 2 ? 0.40f : 0.48f);
        if (layout->id == OSK_LAYOUT_NUMPAD && len == 1) scale = 0.54f;
        int32_t px_sz = (int32_t)lroundf((float)layout->key_h * scale);
        if (px_sz < 14) px_sz = 14;
        draw_centered_text(r, cv, v, k->label, px_sz, txt);
    }
}

static inline void draw_popup_pixel(uint32_t *row, int32_t x,
                                    float px, float py,
                                    float cx, float cy,
                                    float hx, float hy, float rad,
                                    uint32_t bg_px) {
    float d = sd_rounded_box(px, py, cx, cy, hx, hy, rad);
    if (d <= -1.75f) {
        /* Strictly inside popup interior: completely overwrites drop shadow & border */
        row[x] = bg_px;
        return;
    }

    float d_sh = sd_rounded_box(px, py - 3.5f, cx, cy, hx, hy, rad);
    if (d_sh < 11.0f) {
        float s_val = (d_sh <= 0.0f) ? 1.0f : expf(-0.085f * d_sh * d_sh);
        uint8_t sa = fcov_to_u8(s_val * 0.55f);
        if (sa > 0) row[x] = blend_over_premul(row[x], 0x05, 0x07, 0x0B, sa);
    }

    float cov = 0.5f - d;
    if (cov > 0.0f) {
        if (cov > 1.0f) cov = 1.0f;
        float d_in = d + 1.25f;
        if (d_in > -0.5f) {
            row[x] = blend_over_premul(row[x], COL_POPUP_BORDER.r, COL_POPUP_BORDER.g, COL_POPUP_BORDER.b, fcov_to_u8(cov));
            float in_cov = 0.5f - d_in;
            if (in_cov > 0.0f) {
                if (in_cov > 1.0f) in_cov = 1.0f;
                row[x] = blend_over_premul(row[x], COL_POPUP_BG.r, COL_POPUP_BG.g, COL_POPUP_BG.b, fcov_to_u8(in_cov));
            }
        } else {
            row[x] = blend_over_premul(row[x], COL_POPUP_BG.r, COL_POPUP_BG.g, COL_POPUP_BG.b, fcov_to_u8(cov));
        }
    }
}

static void draw_popup(am62_osk_renderer *r, canvas_t *cv,
                       const am62_osk_layout *layout,
                       int32_t key_idx) {
    am62_osk_rect pr = am62_osk_popup_rect(layout, key_idx);
    if (pr.w <= 0 || pr.h <= 0) return;

    const am62_osk_key *k = &layout->keys[key_idx];
    float cx = (float)pr.x + (float)pr.w * 0.5f;
    float cy = (float)pr.y + (float)pr.h * 0.5f;
    float hx = (float)pr.w * 0.5f;
    float hy = (float)pr.h * 0.5f;
    float rad = (float)layout->corner_radius + 3.0f;
    if (rad > hy) rad = hy;
    if (rad > hx) rad = hx;

    const int32_t sh_pad = 12;
    am62_osk_rect bb = { pr.x - sh_pad, pr.y - sh_pad, pr.w + 2 * sh_pad, pr.h + 2 * sh_pad + 4 };
    am62_osk_rect dr;
    if (!rect_intersect(bb, cv->clip, &dr)) return;

    static const rgb8 col_shadow = { 0x05, 0x07, 0x0B };
    uint32_t bg_px = pack_opaque(COL_POPUP_BG);
    int32_t x_end = dr.x + dr.w;

    for (int32_t y = dr.y; y < dr.y + dr.h; ++y) {
        float py = (float)y + 0.5f;
        uint32_t *row = cv->pixels + y * cv->stride;
        float dy = fabsf(py - cy);

        /* 1. Strictly solid popup interior (NEON fill, 0 SDF/expf calls) */
        float solid_hw = rounded_box_solid_half_w(dy, hx, hy, rad, 1.77f);
        if (solid_hw > 1.0f) {
            int32_t mid_x0 = (int32_t)ceilf(cx - solid_hw - 0.5f);
            int32_t mid_x1 = (int32_t)floorf(cx + solid_hw - 0.5f) + 1;
            if (mid_x0 < dr.x) mid_x0 = dr.x;
            if (mid_x1 > x_end) mid_x1 = x_end;
            if (mid_x0 < mid_x1) {
                for (int32_t x = dr.x; x < mid_x0; ++x) {
                    draw_popup_pixel(row, x, (float)x + 0.5f, py, cx, cy, hx, hy, rad, bg_px);
                }
                osk_fill_u32(row + mid_x0, bg_px, mid_x1 - mid_x0);
                for (int32_t x = mid_x1; x < x_end; ++x) {
                    draw_popup_pixel(row, x, (float)x + 0.5f, py, cx, cy, hx, hy, rad, bg_px);
                }
                continue;
            }
        }

        /* 2. Flat horizontal drop-shadow + top/bottom border spans (NEON span blend) */
        float qy    = dy - (hy - rad);
        float qy_sh = fabsf((py - 3.5f) - cy) - (hy - rad);
        float qy_min = qy < qy_sh ? qy : qy_sh;
        if (qy_min > 0.0f) qy_min = 0.0f;
        float flat_hw = (hx - rad) + qy_min - 0.02f;

        if (flat_hw > 2.0f) {
            int32_t mid_x0 = (int32_t)ceilf(cx - flat_hw - 0.5f);
            int32_t mid_x1 = (int32_t)floorf(cx + flat_hw - 0.5f) + 1;
            if (mid_x0 < dr.x) mid_x0 = dr.x;
            if (mid_x1 > x_end) mid_x1 = x_end;
            if (mid_x0 < mid_x1) {
                for (int32_t x = dr.x; x < mid_x0; ++x) {
                    draw_popup_pixel(row, x, (float)x + 0.5f, py, cx, cy, hx, hy, rad, bg_px);
                }
                int32_t span_w = mid_x1 - mid_x0;
                float d = sd_rounded_box(cx, py, cx, cy, hx, hy, rad);
                if (d <= -1.75f) {
                    osk_fill_u32(row + mid_x0, bg_px, span_w);
                } else {
                    float d_sh = sd_rounded_box(cx, py - 3.5f, cx, cy, hx, hy, rad);
                    if (d_sh < 11.0f) {
                        float s_val = (d_sh <= 0.0f) ? 1.0f : expf(-0.085f * d_sh * d_sh);
                        uint8_t sa = fcov_to_u8(s_val * 0.55f);
                        if (sa > 0u) osk_blend_solid_span(row + mid_x0, span_w, col_shadow, sa);
                    }
                    float cov = 0.5f - d;
                    if (cov > 0.0f) {
                        if (cov > 1.0f) cov = 1.0f;
                        float d_in = d + 1.25f;
                        if (d_in > -0.5f) {
                            osk_blend_solid_span(row + mid_x0, span_w, COL_POPUP_BORDER, fcov_to_u8(cov));
                            float in_cov = 0.5f - d_in;
                            if (in_cov > 0.0f) {
                                if (in_cov > 1.0f) in_cov = 1.0f;
                                osk_blend_solid_span(row + mid_x0, span_w, COL_POPUP_BG, fcov_to_u8(in_cov));
                            }
                        } else {
                            osk_blend_solid_span(row + mid_x0, span_w, COL_POPUP_BG, fcov_to_u8(cov));
                        }
                    }
                }
                for (int32_t x = mid_x1; x < x_end; ++x) {
                    draw_popup_pixel(row, x, (float)x + 0.5f, py, cx, cy, hx, hy, rad, bg_px);
                }
                continue;
            }
        }

        /* 3. General per-pixel SDF fallback */
        for (int32_t x = dr.x; x < x_end; ++x) {
            draw_popup_pixel(row, x, (float)x + 0.5f, py, cx, cy, hx, hy, rad, bg_px);
        }
    }

    size_t len = strlen(k->label);
    float scale = (len > 2) ? 0.42f : 0.68f;
    int32_t px_sz = (int32_t)lroundf((float)layout->key_h * scale);
    if (px_sz < 18) px_sz = 18;
    draw_centered_text(r, cv, pr, k->label, px_sz, COL_TEXT_PRIMARY);
}

/* ==========================================================================
 * Base Layer Cache & Dirty-Rectangle Compositing
 * ========================================================================== */
bool am62_osk_renderer_prepare_base(am62_osk_renderer *r,
                                    const am62_osk_layout *layout,
                                    am62_osk_shift_mode shift_mode) {
    if (!r || !layout || layout->surface_w <= 0 || layout->surface_h <= 0) return false;

    if (r->base_valid &&
        r->base_w == layout->surface_w &&
        r->base_h == layout->surface_h &&
        r->base_layout_id == layout->id &&
        r->base_shift_mode == shift_mode) {
        return true;
    }

    size_t needed = (size_t)layout->surface_w * (size_t)layout->surface_h;
    if (!r->base_pixels || r->base_w != layout->surface_w || r->base_h != layout->surface_h) {
        uint32_t *nb = (uint32_t *)malloc(needed * sizeof(uint32_t));
        if (!nb) return false;
        free(r->base_pixels);
        r->base_pixels = nb;
        r->base_w = layout->surface_w;
        r->base_h = layout->surface_h;
    }

    /* Transparent popup headroom [0 .. tray_y) */
    if (layout->tray_y > 0) {
        osk_zero_u32(r->base_pixels, layout->tray_y * layout->surface_w);
    }

    /* Solid dark tray [tray_y .. surface_h) with 1px top hairline border */
    uint32_t col_border = pack_opaque(COL_TRAY_BORDER);
    uint32_t col_bg = pack_opaque(COL_TRAY_BG);
    if (layout->tray_y < layout->surface_h) {
        osk_fill_u32(r->base_pixels + layout->tray_y * layout->surface_w,
                     col_border, layout->surface_w);
        if (layout->tray_y + 1 < layout->surface_h) {
            osk_fill_u32(r->base_pixels + (layout->tray_y + 1) * layout->surface_w,
                         col_bg, (layout->surface_h - layout->tray_y - 1) * layout->surface_w);
        }
    }

    canvas_t cv;
    cv.pixels = r->base_pixels;
    cv.w = layout->surface_w;
    cv.h = layout->surface_h;
    cv.stride = layout->surface_w;
    cv.clip.x = 0;
    cv.clip.y = 0;
    cv.clip.w = layout->surface_w;
    cv.clip.h = layout->surface_h;

    for (int32_t i = 0; i < layout->key_count; ++i) {
        draw_keycap(r, &cv, layout, &layout->keys[i], shift_mode, false);
    }

    r->base_layout_id = layout->id;
    r->base_shift_mode = shift_mode;
    r->base_valid = true;
    return true;
}

static bool key_in_list(const int32_t *list, int32_t count, int32_t key_idx) {
    if (!list || count <= 0) return false;
    for (int32_t i = 0; i < count; ++i) {
        if (list[i] == key_idx) return true;
    }
    return false;
}

static am62_osk_rect key_visual_bounds(const am62_osk_layout *layout, int32_t key_idx) {
    am62_osk_rect r = {0, 0, 0, 0};
    if (key_idx < 0 || key_idx >= layout->key_count) return r;
    am62_osk_rect v = layout->keys[key_idx].vis;
    r.x = v.x - 2;
    r.y = v.y - 2;
    r.w = v.w + 4;
    r.h = v.h + 6;
    return r;
}

static am62_osk_rect popup_visual_bounds(const am62_osk_layout *layout, int32_t key_idx) {
    am62_osk_rect p = am62_osk_popup_rect(layout, key_idx);
    if (p.w <= 0 || p.h <= 0) return p;
    p.x -= 14;
    p.y -= 14;
    p.w += 28;
    p.h += 32;
    return p;
}

void am62_osk_render_full(am62_osk_renderer *r,
                          const am62_osk_layout *layout,
                          am62_osk_shift_mode shift_mode,
                          bool suppress_popup,
                          const int32_t *pressed_keys,
                          int32_t pressed_count,
                          int32_t popup_key_idx,
                          uint32_t *dst_argb,
                          int32_t dst_stride_px) {
    if (!r || !layout || !dst_argb) return;
    if (!am62_osk_renderer_prepare_base(r, layout, shift_mode)) return;

    if (dst_stride_px == layout->surface_w) {
        osk_copy_u32(dst_argb, r->base_pixels, layout->surface_w * layout->surface_h);
    } else {
        for (int32_t y = 0; y < layout->surface_h; ++y) {
            osk_copy_u32(dst_argb + y * dst_stride_px,
                         r->base_pixels + y * layout->surface_w,
                         layout->surface_w);
        }
    }

    canvas_t cv;
    cv.pixels = dst_argb;
    cv.w = layout->surface_w;
    cv.h = layout->surface_h;
    cv.stride = dst_stride_px;
    cv.clip.x = 0;
    cv.clip.y = 0;
    cv.clip.w = layout->surface_w;
    cv.clip.h = layout->surface_h;

    for (int32_t i = 0; i < layout->key_count; ++i) {
        if (key_in_list(pressed_keys, pressed_count, i)) {
            draw_keycap(r, &cv, layout, &layout->keys[i], shift_mode, true);
        }
    }

    if (!suppress_popup && popup_key_idx >= 0 && popup_key_idx < layout->key_count) {
        draw_popup(r, &cv, layout, popup_key_idx);
    }
}

void am62_osk_render_slide_frame(am62_osk_renderer *r,
                                 const am62_osk_layout *layout,
                                 am62_osk_shift_mode shift_mode,
                                 float progress,
                                 uint32_t *dst_argb,
                                 int32_t dst_stride_px,
                                 am62_osk_rect *out_dirty) {
    am62_osk_rect empty = {0, 0, 0, 0};
    if (out_dirty) *out_dirty = empty;
    if (!r || !layout || !dst_argb || layout->surface_w <= 0 || layout->surface_h <= 0) return;

    /* Pre-bake static base layer once per layout change (O(1) cache hit during slide) */
    if (!am62_osk_renderer_prepare_base(r, layout, shift_mode)) return;

    if (progress < 0.0f) progress = 0.0f;
    if (progress > 1.0f) progress = 1.0f;

    int32_t offset_y = (int32_t)lroundf((1.0f - progress) * (float)layout->tray_h);
    if (offset_y < 0) offset_y = 0;
    if (offset_y > layout->tray_h) offset_y = layout->tray_h;

    int32_t dst_tray_y = layout->tray_y + offset_y;
    int32_t visible_h = layout->surface_h - dst_tray_y;

    /* Clear transparent region above visible tray slice using NEON zero-fill */
    if (dst_tray_y > 0) {
        if (dst_stride_px == layout->surface_w) {
            osk_zero_u32(dst_argb, dst_tray_y * layout->surface_w);
        } else {
            for (int32_t y = 0; y < dst_tray_y; ++y) {
                osk_zero_u32(dst_argb + y * dst_stride_px, layout->surface_w);
            }
        }
    }

    /* Single NEON vertical-slice copy of pre-baked static keyboard tray */
    if (visible_h > 0) {
        const uint32_t *src_tray = r->base_pixels + layout->tray_y * layout->surface_w;
        uint32_t *dst_tray = dst_argb + dst_tray_y * dst_stride_px;
        if (dst_stride_px == layout->surface_w) {
            osk_copy_u32(dst_tray, src_tray, visible_h * layout->surface_w);
        } else {
            for (int32_t y = 0; y < visible_h; ++y) {
                osk_copy_u32(dst_tray + y * dst_stride_px,
                             src_tray + y * layout->surface_w,
                             layout->surface_w);
            }
        }
    }

    if (out_dirty) {
        out_dirty->x = 0;
        out_dirty->y = 0;
        out_dirty->w = layout->surface_w;
        out_dirty->h = layout->surface_h;
    }
}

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
                           am62_osk_rect *out_dirty) {
    am62_osk_rect empty = {0, 0, 0, 0};
    if (out_dirty) *out_dirty = empty;
    if (!r || !layout || !dst_argb) return;

    bool base_was_valid = r->base_valid &&
                          r->base_w == layout->surface_w &&
                          r->base_h == layout->surface_h &&
                          r->base_layout_id == layout->id &&
                          r->base_shift_mode == shift_mode;

    if (!base_was_valid) {
        am62_osk_render_full(r, layout, shift_mode, suppress_popup,
                             curr_pressed, curr_pressed_count, curr_popup_key,
                             dst_argb, dst_stride_px);
        if (out_dirty) {
            out_dirty->x = 0;
            out_dirty->y = 0;
            out_dirty->w = layout->surface_w;
            out_dirty->h = layout->surface_h;
        }
        return;
    }

    am62_osk_rect dirty = {0, 0, 0, 0};

    for (int32_t i = 0; i < prev_pressed_count; ++i) {
        int32_t k = prev_pressed[i];
        if (!key_in_list(curr_pressed, curr_pressed_count, k)) {
            dirty = rect_union(dirty, key_visual_bounds(layout, k));
        }
    }
    for (int32_t i = 0; i < curr_pressed_count; ++i) {
        int32_t k = curr_pressed[i];
        if (!key_in_list(prev_pressed, prev_pressed_count, k)) {
            dirty = rect_union(dirty, key_visual_bounds(layout, k));
        }
    }

    int32_t eff_prev_popup = suppress_popup ? -1 : prev_popup_key;
    int32_t eff_curr_popup = suppress_popup ? -1 : curr_popup_key;
    if (eff_prev_popup != eff_curr_popup) {
        if (eff_prev_popup >= 0) dirty = rect_union(dirty, popup_visual_bounds(layout, eff_prev_popup));
        if (eff_curr_popup >= 0) dirty = rect_union(dirty, popup_visual_bounds(layout, eff_curr_popup));
    }

    am62_osk_rect surf = { 0, 0, layout->surface_w, layout->surface_h };
    am62_osk_rect clipped;
    if (!rect_intersect(dirty, surf, &clipped)) {
        return;
    }

    /* Restore static base layer strictly inside dirty rectangle using ARM64 NEON copy */
    if (clipped.x == 0 && clipped.w == layout->surface_w && dst_stride_px == layout->surface_w) {
        osk_copy_u32(dst_argb + clipped.y * dst_stride_px,
                     r->base_pixels + clipped.y * layout->surface_w,
                     clipped.w * clipped.h);
    } else {
        for (int32_t y = clipped.y; y < clipped.y + clipped.h; ++y) {
            osk_copy_u32(dst_argb + y * dst_stride_px + clipped.x,
                         r->base_pixels + y * layout->surface_w + clipped.x,
                         clipped.w);
        }
    }

    canvas_t cv;
    cv.pixels = dst_argb;
    cv.w = layout->surface_w;
    cv.h = layout->surface_h;
    cv.stride = dst_stride_px;
    cv.clip = clipped;

    /* Redraw any currently pressed keys intersecting the dirty region */
    for (int32_t i = 0; i < layout->key_count; ++i) {
        if (key_in_list(curr_pressed, curr_pressed_count, i)) {
            am62_osk_rect kb = key_visual_bounds(layout, i);
            if (rect_intersect(kb, clipped, NULL)) {
                draw_keycap(r, &cv, layout, &layout->keys[i], shift_mode, true);
            }
        }
    }

    /* Redraw active callout popup if intersecting dirty region */
    if (eff_curr_popup >= 0) {
        am62_osk_rect pb = popup_visual_bounds(layout, eff_curr_popup);
        if (rect_intersect(pb, clipped, NULL)) {
            draw_popup(r, &cv, layout, eff_curr_popup);
        }
    }

    if (out_dirty) *out_dirty = clipped;
}

/* ==========================================================================
 * PPM Export & Full-Screen Mock Browser Preview Scene
 * ========================================================================== */
bool am62_osk_write_ppm(const char *path,
                        const uint32_t *argb,
                        int32_t width,
                        int32_t height,
                        int32_t stride_px) {
    if (!path || !argb || width <= 0 || height <= 0) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;

    fprintf(fp, "P6\n%d %d\n255\n", width, height);
    uint8_t *row_rgb = (uint8_t *)malloc((size_t)width * 3u);
    if (!row_rgb) {
        fclose(fp);
        return false;
    }

    for (int32_t y = 0; y < height; ++y) {
        const uint32_t *src = argb + y * stride_px;
        for (int32_t x = 0; x < width; ++x) {
            uint32_t px = src[x];
            row_rgb[x * 3 + 0] = (uint8_t)((px >> 16) & 0xFFu);
            row_rgb[x * 3 + 1] = (uint8_t)((px >> 8) & 0xFFu);
            row_rgb[x * 3 + 2] = (uint8_t)(px & 0xFFu);
        }
        if (fwrite(row_rgb, 1, (size_t)width * 3u, fp) != (size_t)width * 3u) {
            free(row_rgb);
            fclose(fp);
            return false;
        }
    }

    free(row_rgb);
    fclose(fp);
    return true;
}

static void fill_rounded_rect(canvas_t *cv, am62_osk_rect r, float rad, rgb8 fill, rgb8 border, bool has_border) {
    float cx = (float)r.x + (float)r.w * 0.5f;
    float cy = (float)r.y + (float)r.h * 0.5f;
    float hx = (float)r.w * 0.5f;
    float hy = (float)r.h * 0.5f;
    am62_osk_rect bb = { r.x - 1, r.y - 1, r.w + 2, r.h + 2 };
    am62_osk_rect dr;
    if (!rect_intersect(bb, cv->clip, &dr)) return;

    uint32_t fill_px = pack_opaque(fill);
    float solid_inset = has_border ? 1.72f : 0.52f;
    int32_t x_end = dr.x + dr.w;

    for (int32_t y = dr.y; y < dr.y + dr.h; ++y) {
        float py = (float)y + 0.5f;
        uint32_t *row = cv->pixels + y * cv->stride;
        float dy = fabsf(py - cy);

        float solid_hw = rounded_box_solid_half_w(dy, hx, hy, rad, solid_inset);
        if (solid_hw > 1.0f) {
            int32_t mid_x0 = (int32_t)ceilf(cx - solid_hw - 0.5f);
            int32_t mid_x1 = (int32_t)floorf(cx + solid_hw - 0.5f) + 1;
            if (mid_x0 < dr.x) mid_x0 = dr.x;
            if (mid_x1 > x_end) mid_x1 = x_end;
            if (mid_x0 < mid_x1) {
                for (int32_t x = dr.x; x < mid_x0; ++x) {
                    float d = sd_rounded_box((float)x + 0.5f, py, cx, cy, hx, hy, rad);
                    float cov = 0.5f - d;
                    if (cov > 0.0f) {
                        if (cov > 1.0f) cov = 1.0f;
                        if (has_border && d > -1.5f) {
                            row[x] = blend_over_premul(row[x], border.r, border.g, border.b, fcov_to_u8(cov));
                            float icov = 0.5f - (d + 1.2f);
                            if (icov > 0.0f) {
                                if (icov > 1.0f) icov = 1.0f;
                                row[x] = blend_over_premul(row[x], fill.r, fill.g, fill.b, fcov_to_u8(icov));
                            }
                        } else {
                            row[x] = blend_over_premul(row[x], fill.r, fill.g, fill.b, fcov_to_u8(cov));
                        }
                    }
                }
                osk_fill_u32(row + mid_x0, fill_px, mid_x1 - mid_x0);
                for (int32_t x = mid_x1; x < x_end; ++x) {
                    float d = sd_rounded_box((float)x + 0.5f, py, cx, cy, hx, hy, rad);
                    float cov = 0.5f - d;
                    if (cov > 0.0f) {
                        if (cov > 1.0f) cov = 1.0f;
                        if (has_border && d > -1.5f) {
                            row[x] = blend_over_premul(row[x], border.r, border.g, border.b, fcov_to_u8(cov));
                            float icov = 0.5f - (d + 1.2f);
                            if (icov > 0.0f) {
                                if (icov > 1.0f) icov = 1.0f;
                                row[x] = blend_over_premul(row[x], fill.r, fill.g, fill.b, fcov_to_u8(icov));
                            }
                        } else {
                            row[x] = blend_over_premul(row[x], fill.r, fill.g, fill.b, fcov_to_u8(cov));
                        }
                    }
                }
                continue;
            }
        }

        for (int32_t x = dr.x; x < x_end; ++x) {
            float px = (float)x + 0.5f;
            float d = sd_rounded_box(px, py, cx, cy, hx, hy, rad);
            float cov = 0.5f - d;
            if (cov > 0.0f) {
                if (cov > 1.0f) cov = 1.0f;
                if (has_border && d > -1.5f) {
                    row[x] = blend_over_premul(row[x], border.r, border.g, border.b, fcov_to_u8(cov));
                    float icov = 0.5f - (d + 1.2f);
                    if (icov > 0.0f) {
                        if (icov > 1.0f) icov = 1.0f;
                        row[x] = blend_over_premul(row[x], fill.r, fill.g, fill.b, fcov_to_u8(icov));
                    }
                } else {
                    row[x] = blend_over_premul(row[x], fill.r, fill.g, fill.b, fcov_to_u8(cov));
                }
            }
        }
    }
}

bool am62_osk_render_preview_scene(am62_osk_renderer *r,
                                   int32_t screen_w,
                                   int32_t screen_h,
                                   am62_osk_layout_id layout_id,
                                   am62_osk_shift_mode shift_mode,
                                   bool suppress_popup,
                                   int32_t pressed_idx,
                                   const char *out_ppm) {
    if (!r || screen_w < 320 || screen_h < 240 || !out_ppm) return false;

    am62_osk_layout layout;
    am62_osk_layout_compute(&layout, screen_w, screen_h, layout_id);

    size_t screen_px = (size_t)screen_w * (size_t)screen_h;
    uint32_t *fb = (uint32_t *)malloc(screen_px * sizeof(uint32_t));
    uint32_t *osk_buf = (uint32_t *)calloc((size_t)layout.surface_w * (size_t)layout.surface_h, sizeof(uint32_t));
    if (!fb || !osk_buf) {
        free(fb);
        free(osk_buf);
        return false;
    }

    /* 1. Draw realistic mock embedded browser viewport in top area */
    rgb8 page_bg = { 0x0B, 0x0F, 0x17 };
    uint32_t bg32 = pack_opaque(page_bg);
    for (size_t i = 0; i < screen_px; ++i) fb[i] = bg32;

    canvas_t cv;
    cv.pixels = fb;
    cv.w = screen_w;
    cv.h = screen_h;
    cv.stride = screen_w;
    cv.clip.x = 0;
    cv.clip.y = 0;
    cv.clip.w = screen_w;
    cv.clip.h = screen_h;

    int32_t visible_h = screen_h - layout.tray_h;
    int32_t bar_h = (screen_h >= 720) ? 52 : 40;

    /* Top browser toolbar */
    rgb8 toolbar_bg = { 0x13, 0x18, 0x24 };
    rgb8 toolbar_bd = { 0x23, 0x2B, 0x3E };
    for (int32_t y = 0; y < bar_h && y < screen_h; ++y) {
        uint32_t c = (y == bar_h - 1) ? pack_opaque(toolbar_bd) : pack_opaque(toolbar_bg);
        for (int32_t x = 0; x < screen_w; ++x) fb[y * screen_w + x] = c;
    }

    /* Address / URL input box */
    int32_t url_pad = 12;
    am62_osk_rect url_box = {
        url_pad + 68, 6,
        screen_w - 2 * url_pad - 136, bar_h - 12
    };
    rgb8 input_bg = { 0x1C, 0x23, 0x33 };
    rgb8 input_bd = (layout_id == OSK_LAYOUT_URL) ? COL_KEY_ACCENT : toolbar_bd;
    fill_rounded_rect(&cv, url_box, 8.0f, input_bg, input_bd, true);

    /* Traffic-light / nav indicators */
    rgb8 nav_col = { 0x64, 0x74, 0x8B };
    draw_disc(&cv, 24.0f, (float)bar_h * 0.5f, 5.0f, nav_col, 1.0f);
    draw_disc(&cv, 44.0f, (float)bar_h * 0.5f, 5.0f, nav_col, 1.0f);

    const char *url_str = (layout_id == OSK_LAYOUT_URL)
        ? "https://stream.am62.local/live|"
        : "https://dashboard.am62.local/cam-01";
    draw_centered_text(r, &cv, url_box, url_str, (screen_h >= 720) ? 16 : 13, COL_TEXT_PRIMARY);

    /* Main content area: live video frame on left + focused input panel on right */
    int32_t content_y = bar_h + 12;
    int32_t content_h = visible_h - bar_h - 24;
    if (content_h > 48) {
        int32_t left_w = (screen_w * 56) / 100;
        am62_osk_rect vid_box = { 16, content_y, left_w - 24, content_h };
        /* Subtle dark blue-slate gradient for mock 60fps video feed */
        for (int32_t y = vid_box.y; y < vid_box.y + vid_box.h && y < screen_h; ++y) {
            float fy = (float)(y - vid_box.y) / (float)(vid_box.h > 1 ? vid_box.h : 1);
            uint8_t vr = (uint8_t)(16 + fy * 14);
            uint8_t vg = (uint8_t)(30 + fy * 28);
            uint8_t vb = (uint8_t)(52 + fy * 40);
            uint32_t vc = (0xFFu << 24) | ((uint32_t)vr << 16) | ((uint32_t)vg << 8) | vb;
            for (int32_t x = vid_box.x; x < vid_box.x + vid_box.w && x < screen_w; ++x) {
                fb[y * screen_w + x] = vc;
            }
        }
        rgb8 badge_bg = { 0xDC, 0x26, 0x26 };
        am62_osk_rect live_badge = { vid_box.x + 12, vid_box.y + 12, 68, 24 };
        fill_rounded_rect(&cv, live_badge, 5.0f, badge_bg, badge_bg, false);
        draw_centered_text(r, &cv, live_badge, "LIVE", 13, COL_TEXT_PRIMARY);
        draw_centered_text(r, &cv, vid_box, "AM62X 720P ZERO-COPY STREAM", (screen_h >= 720) ? 20 : 15, COL_TEXT_MUTED);

        /* Right-hand focused form card */
        am62_osk_rect card = { left_w + 4, content_y, screen_w - left_w - 20, content_h };
        rgb8 card_bg = { 0x12, 0x17, 0x22 };
        fill_rounded_rect(&cv, card, 10.0f, card_bg, toolbar_bd, true);

        am62_osk_rect field_lbl = { card.x + 16, card.y + 12, card.w - 32, 24 };
        const char *lbl_txt = (layout_id == OSK_LAYOUT_NUMPAD) ? "PIN / CHANNEL" : "STREAM LABEL";
        draw_centered_text(r, &cv, field_lbl, lbl_txt, (screen_h >= 720) ? 15 : 12, COL_TEXT_MUTED);

        int32_t f_h = (screen_h >= 720) ? 44 : 34;
        am62_osk_rect field_box = { card.x + 16, card.y + 42, card.w - 32, f_h };
        if (field_box.y + field_box.h < card.y + card.h - 8) {
            fill_rounded_rect(&cv, field_box, 7.0f, input_bg, COL_KEY_ACCENT, true);
            const char *val_txt = suppress_popup ? "****|" :
                                  (layout_id == OSK_LAYOUT_NUMPAD ? "1042|" : "Cam-North-01|");
            draw_centered_text(r, &cv, field_box, val_txt, (screen_h >= 720) ? 18 : 14, COL_TEXT_PRIMARY);
        }
    }

    /* 2. Render OSK into its premultiplied ARGB8888 surface */
    int32_t pressed_list[1] = { pressed_idx };
    int32_t pressed_cnt = (pressed_idx >= 0 && pressed_idx < layout.key_count) ? 1 : 0;
    int32_t popup_k = (pressed_cnt > 0) ? pressed_idx : -1;

    am62_osk_render_full(r, &layout, shift_mode, suppress_popup,
                         pressed_list, pressed_cnt, popup_k,
                         osk_buf, layout.surface_w);

    /* 3. Alpha-composite premultiplied OSK surface at bottom of screen
     *    (note: top popup_headroom floats seamlessly over the browser viewport!) */
    int32_t dst_y0 = screen_h - layout.surface_h;
    for (int32_t sy = 0; sy < layout.surface_h; ++sy) {
        int32_t dy = dst_y0 + sy;
        if (dy < 0 || dy >= screen_h) continue;
        const uint32_t *srow = osk_buf + sy * layout.surface_w;
        uint32_t *drow = fb + dy * screen_w;
        for (int32_t sx = 0; sx < layout.surface_w && sx < screen_w; ++sx) {
            uint32_t spx = srow[sx];
            uint32_t sa = (spx >> 24) & 0xFFu;
            if (sa == 0) continue;
            if (sa == 255) {
                drow[sx] = spx;
            } else {
                /* Unpremultiply source & composite over opaque browser fb */
                uint32_t sr = (((spx >> 16) & 0xFFu) * 255u + (sa >> 1)) / sa;
                uint32_t sg = (((spx >> 8) & 0xFFu) * 255u + (sa >> 1)) / sa;
                uint32_t sb = ((spx & 0xFFu) * 255u + (sa >> 1)) / sa;
                if (sr > 255u) sr = 255u;
                if (sg > 255u) sg = 255u;
                if (sb > 255u) sb = 255u;
                drow[sx] = blend_over_premul(drow[sx], (uint8_t)sr, (uint8_t)sg, (uint8_t)sb, (uint8_t)sa);
            }
        }
    }

    bool ok = am62_osk_write_ppm(out_ppm, fb, screen_w, screen_h, screen_w);
    free(fb);
    free(osk_buf);
    return ok;
}
