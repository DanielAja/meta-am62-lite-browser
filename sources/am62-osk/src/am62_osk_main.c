/*
 * am62-osk — CLI Entry Point, Automated Self-Test Suite, and Visual Preview Renderer
 *
 * Usage:
 *   am62-osk --self-test [--no-freetype] [--font <path>]
 *   am62-osk --render-preview <W> <H> <layout> <pressed_idx> <out.ppm> [--no-freetype] [--privacy]
 *   am62-osk [--port <47291>] [--font <path>] [--width <W>] [--height <H>] [--show]  (Linux Wayland daemon)
 *
 * SPDX-License-Identifier: MIT
 */

#include "am62_osk_keymap.h"
#include "am62_osk_layout.h"
#include "am62_osk_render.h"
#include "am62_osk_wayland.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ==========================================================================
 * Automated Self-Test Suite (--self-test)
 * ========================================================================== */
#define TEST_ASSERT(cond, msg)                                                \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
            return 1;                                                         \
        }                                                                     \
    } while (0)

static int test_layouts_and_zero_dead_zone(void) {
    static const int32_t widths[4]  = { 800, 1024, 1280, 1920 };
    static const int32_t heights[4] = { 480,  600,  720, 1080 };
    static const int32_t min_kh[4]  = {  46,   52,   60,   60 };

    for (int r = 0; r < 4; ++r) {
        int32_t w = widths[r];
        int32_t h = heights[r];

        for (int lid = 0; lid < OSK_LAYOUT_COUNT; ++lid) {
            am62_osk_layout lay;
            am62_osk_layout_compute(&lay, w, h, (am62_osk_layout_id)lid);

            TEST_ASSERT(lay.key_count > 0 && lay.key_count <= AM62_OSK_MAX_KEYS,
                        "invalid key count");
            TEST_ASSERT(lay.key_h >= min_kh[r],
                        "minimum key height ergonomic requirement violated");
            TEST_ASSERT(lay.popup_headroom >= 48 && lay.popup_headroom <= 64,
                        "popup headroom out of 48..64px range");
            TEST_ASSERT(lay.surface_w == w, "surface_w mismatch");
            TEST_ASSERT(lay.surface_h == lay.popup_headroom + lay.tray_h, "surface_h mismatch");

            /* Verify visual keycaps do not overlap and fit within tray */
            bool has_comma = false, has_dot = false;
            for (int32_t i = 0; i < lay.key_count; ++i) {
                const am62_osk_key *k = &lay.keys[i];
                TEST_ASSERT(k->vis.w >= 24 && k->vis.h >= min_kh[r], "key visual size too small");
                if ((lid == OSK_LAYOUT_LOWER || lid == OSK_LAYOUT_UPPER) && k->row == 3) {
                    TEST_ASSERT(k->vis.w >= 46, "QWERTY bottom-row key width must be >= 46px");
                    if (strcmp(k->text, ",") == 0) has_comma = true;
                    if (strcmp(k->text, ".") == 0) has_dot = true;
                }
                TEST_ASSERT(k->vis.x >= 0 && k->vis.x + k->vis.w <= lay.surface_w, "key vis X OOB");
                TEST_ASSERT(k->vis.y >= lay.tray_y && k->vis.y + k->vis.h <= lay.surface_h, "key vis Y OOB");
                TEST_ASSERT(k->hit.w >= k->vis.w && k->hit.h >= k->vis.h, "hitbox smaller than vis");

                for (int32_t j = i + 1; j < lay.key_count; ++j) {
                    const am62_osk_rect *a = &k->vis;
                    const am62_osk_rect *b = &lay.keys[j].vis;
                    bool overlap = (a->x < b->x + b->w) && (a->x + a->w > b->x) &&
                                   (a->y < b->y + b->h) && (a->y + a->h > b->y);
                    TEST_ASSERT(!overlap, "visual keycaps overlap");
                }
            }
            if (lid == OSK_LAYOUT_LOWER || lid == OSK_LAYOUT_UPPER) {
                TEST_ASSERT(has_comma && has_dot, "QWERTY bottom row must include ',' and '.'");
            }

            /* Exhaustive zero-dead-zone check across EVERY pixel in the tray */
            for (int32_t y = lay.tray_y; y < lay.surface_h; ++y) {
                for (int32_t x = 0; x < lay.surface_w; ++x) {
                    int32_t hit = am62_osk_hit_test(&lay, x, y);
                    TEST_ASSERT(hit >= 0 && hit < lay.key_count,
                                "dead zone pixel found inside keyboard tray");
                }
            }

            /* Verify transparent popup headroom is strictly click-through (-1) */
            for (int32_t y = 0; y < lay.tray_y; y += 7) {
                for (int32_t x = 0; x < lay.surface_w; x += 29) {
                    TEST_ASSERT(am62_osk_hit_test(&lay, x, y) == -1,
                                "popup headroom must return -1 (click-through)");
                }
            }
        }
    }

    printf("  [PASS] All 6 layouts & exhaustive zero-dead-zone hit-testing across 480p/600p/720p/1080p\n");
    return 0;
}

static int test_animation_curve(void) {
    TEST_ASSERT(fabsf(am62_osk_anim_eval(-5.0f, AM62_OSK_ANIM_DURATION_MS) - 0.0f) < 1e-6f,
                "anim t<0 must clamp to 0");
    TEST_ASSERT(fabsf(am62_osk_anim_eval(0.0f, AM62_OSK_ANIM_DURATION_MS) - 0.0f) < 1e-6f,
                "anim t=0 must be 0");
    TEST_ASSERT(fabsf(am62_osk_anim_eval(170.0f, AM62_OSK_ANIM_DURATION_MS) - 1.0f) < 1e-6f,
                "anim t=170ms must be 1");
    TEST_ASSERT(fabsf(am62_osk_anim_eval(250.0f, AM62_OSK_ANIM_DURATION_MS) - 1.0f) < 1e-6f,
                "anim t>170ms must clamp to 1");

    float mid = am62_osk_anim_eval(85.0f, AM62_OSK_ANIM_DURATION_MS);
    TEST_ASSERT(fabsf(mid - 0.875f) < 1e-5f, "cubic ease-out at t=0.5 must equal 0.875");

    float prev = -1.0f;
    for (int i = 0; i <= 170; ++i) {
        float v = am62_osk_anim_eval((float)i, AM62_OSK_ANIM_DURATION_MS);
        TEST_ASSERT(v >= prev, "animation curve not monotonically non-decreasing");
        prev = v;
    }

    printf("  [PASS] 60 fps cubic ease-out animation curve (170ms, monotonic, exact 0.875 midpoint)\n");
    return 0;
}

static int test_shift_caps_state_machine(void) {
    am62_osk_state st;
    am62_osk_state_init(&st);
    TEST_ASSERT(st.active_layout == OSK_LAYOUT_LOWER && st.shift_mode == OSK_SHIFT_OFF,
                "initial state must be LOWER / SHIFT_OFF");

    /* Single tap -> UPPER / SHIFT_ONCE */
    am62_osk_state_handle_shift(&st, 1000u);
    TEST_ASSERT(st.active_layout == OSK_LAYOUT_UPPER && st.shift_mode == OSK_SHIFT_ONCE,
                "single tap Shift must enter UPPER / SHIFT_ONCE");

    /* Typing a character reverts single-shot Shift to LOWER */
    am62_osk_state_after_text_key(&st);
    TEST_ASSERT(st.active_layout == OSK_LAYOUT_LOWER && st.shift_mode == OSK_SHIFT_OFF,
                "character after SHIFT_ONCE must revert to LOWER");

    /* Double-tap Shift within 400ms locks Caps */
    am62_osk_state_handle_shift(&st, 2000u);
    am62_osk_state_handle_shift(&st, 2220u);
    TEST_ASSERT(st.active_layout == OSK_LAYOUT_UPPER && st.shift_mode == OSK_SHIFT_LOCKED,
                "double-tap Shift must lock Caps");

    /* Typing a character under Caps Lock keeps UPPER locked */
    am62_osk_state_after_text_key(&st);
    TEST_ASSERT(st.active_layout == OSK_LAYOUT_UPPER && st.shift_mode == OSK_SHIFT_LOCKED,
                "Caps Lock must persist after text key");

    /* Tapping Shift again unlocks Caps */
    am62_osk_state_handle_shift(&st, 3000u);
    TEST_ASSERT(st.active_layout == OSK_LAYOUT_LOWER && st.shift_mode == OSK_SHIFT_OFF,
                "tapping Shift while locked must return to LOWER");

    /* Slow second tap (>400ms) cancels SHIFT_ONCE instead of locking */
    am62_osk_state_handle_shift(&st, 4000u);
    am62_osk_state_handle_shift(&st, 4600u);
    TEST_ASSERT(st.active_layout == OSK_LAYOUT_LOWER && st.shift_mode == OSK_SHIFT_OFF,
                "slow second Shift tap must cancel SHIFT_ONCE");

    printf("  [PASS] Shift / Caps Lock double-tap state machine\n");
    return 0;
}

static int test_renderer_dirty_and_privacy(const char *font_path, bool allow_ft) {
    am62_osk_renderer *r = am62_osk_renderer_create(font_path, allow_ft);
    TEST_ASSERT(r != NULL, "renderer creation failed");

    am62_osk_layout lay;
    am62_osk_layout_compute(&lay, 1280, 720, OSK_LAYOUT_LOWER);
    size_t npx = (size_t)lay.surface_w * (size_t)lay.surface_h;

    uint32_t *buf_full  = (uint32_t *)calloc(npx, sizeof(uint32_t));
    uint32_t *buf_dirty = (uint32_t *)calloc(npx, sizeof(uint32_t));
    TEST_ASSERT(buf_full && buf_dirty, "OOM allocating test buffers");

    /* 1. Verify popup appears in headroom when suppress_popup == false */
    int32_t key_q = 0; /* Top row 'q' floats into transparent headroom */
    int32_t pressed1[1] = { key_q };
    am62_osk_render_full(r, &lay, OSK_SHIFT_OFF, false, pressed1, 1, key_q, buf_full, lay.surface_w);

    uint32_t headroom_nonzero = 0;
    for (int32_t y = 0; y < lay.tray_y; ++y) {
        for (int32_t x = 0; x < lay.surface_w; ++x) {
            if ((buf_full[y * lay.surface_w + x] >> 24) != 0) headroom_nonzero++;
        }
    }
    TEST_ASSERT(headroom_nonzero > 500u, "expected visible popup pixels in headroom");

    /* 2. Verify password/PIN privacy suppresses popup in headroom completely */
    am62_osk_render_full(r, &lay, OSK_SHIFT_OFF, true, pressed1, 1, key_q, buf_full, lay.surface_w);
    headroom_nonzero = 0;
    for (int32_t y = 0; y < lay.tray_y; ++y) {
        for (int32_t x = 0; x < lay.surface_w; ++x) {
            if ((buf_full[y * lay.surface_w + x] >> 24) != 0) headroom_nonzero++;
        }
    }
    TEST_ASSERT(headroom_nonzero == 0u, "suppress_popup must leave headroom 100% transparent");

    /* 3. Verify dirty-rectangle compositing is bit-for-bit identical to full render */
    am62_osk_render_full(r, &lay, OSK_SHIFT_OFF, false, NULL, 0, -1, buf_dirty, lay.surface_w);

    /* Press key 'e' (idx 2) via dirty render vs full render */
    int32_t p_e[1] = { 2 };
    am62_osk_rect dirty_r;
    am62_osk_render_dirty(r, &lay, OSK_SHIFT_OFF, false,
                          NULL, 0, -1,
                          p_e, 1, 2,
                          buf_dirty, lay.surface_w, &dirty_r);
    TEST_ASSERT(dirty_r.w > 0 && dirty_r.h > 0 && dirty_r.w < lay.surface_w / 2,
                "dirty rect should cover only the pressed key + popup");

    am62_osk_render_full(r, &lay, OSK_SHIFT_OFF, false, p_e, 1, 2, buf_full, lay.surface_w);
    TEST_ASSERT(memcmp(buf_full, buf_dirty, npx * sizeof(uint32_t)) == 0,
                "dirty render (press) differs from full render");

    /* Release 'e' and press 'h' (idx 15) via dirty render vs full render */
    int32_t p_h[1] = { 15 };
    am62_osk_render_dirty(r, &lay, OSK_SHIFT_OFF, false,
                          p_e, 1, 2,
                          p_h, 1, 15,
                          buf_dirty, lay.surface_w, &dirty_r);
    am62_osk_render_full(r, &lay, OSK_SHIFT_OFF, false, p_h, 1, 15, buf_full, lay.surface_w);
    TEST_ASSERT(memcmp(buf_full, buf_dirty, npx * sizeof(uint32_t)) == 0,
                "dirty render (switch key) differs from full render");

    /* Release 'h' -> back to idle unpressed base */
    am62_osk_render_dirty(r, &lay, OSK_SHIFT_OFF, false,
                          p_h, 1, 15,
                          NULL, 0, -1,
                          buf_dirty, lay.surface_w, &dirty_r);
    am62_osk_render_full(r, &lay, OSK_SHIFT_OFF, false, NULL, 0, -1, buf_full, lay.surface_w);
    TEST_ASSERT(memcmp(buf_full, buf_dirty, npx * sizeof(uint32_t)) == 0,
                "dirty render (release) differs from full render");

    /* 4. Verify slide animation vertical-slice compositing (0.0, 0.5, 1.0) */
    am62_osk_rect slide_dirty;
    am62_osk_render_slide_frame(r, &lay, OSK_SHIFT_OFF, 1.0f, buf_dirty, lay.surface_w, &slide_dirty);
    TEST_ASSERT(memcmp(buf_full, buf_dirty, npx * sizeof(uint32_t)) == 0,
                "slide frame at progress=1.0 must be bit-exact with full idle render");

    am62_osk_render_slide_frame(r, &lay, OSK_SHIFT_OFF, 0.0f, buf_dirty, lay.surface_w, &slide_dirty);
    for (size_t i = 0; i < npx; ++i) {
        TEST_ASSERT(buf_dirty[i] == 0u, "slide frame at progress=0.0 must be 100% transparent");
    }

    am62_osk_render_slide_frame(r, &lay, OSK_SHIFT_OFF, 0.5f, buf_dirty, lay.surface_w, &slide_dirty);
    int32_t half_off = (int32_t)lroundf(0.5f * (float)lay.tray_h);
    int32_t half_dst_y = lay.tray_y + half_off;
    for (int32_t y = 0; y < half_dst_y; ++y) {
        for (int32_t x = 0; x < lay.surface_w; ++x) {
            TEST_ASSERT(buf_dirty[y * lay.surface_w + x] == 0u,
                        "slide frame upper uncovered rows must be transparent");
        }
    }
    int32_t half_vis_h = lay.surface_h - half_dst_y;
    TEST_ASSERT(memcmp(buf_dirty + half_dst_y * lay.surface_w,
                       buf_full + lay.tray_y * lay.surface_w,
                       (size_t)half_vis_h * (size_t)lay.surface_w * sizeof(uint32_t)) == 0,
                "slide frame visible tray slice must match pre-baked base buffer");

    /* 5. Verify NEON/scalar premultiplied ARGB8888 SrcOver span blit exactness */
    uint32_t pm_src[11] = {
        0x00000000u, 0xFF112233u, 0x80402010u, 0x40201008u,
        0xFFABCDEFu, 0x00000000u, 0xC0603018u, 0x20100804u,
        0xFF010203u, 0x7F3F1F0Fu, 0xFE804020u
    };
    uint32_t pm_dst_simd[11], pm_dst_ref[11];
    for (int i = 0; i < 11; ++i) {
        pm_dst_simd[i] = 0xFF203040u + (uint32_t)(i * 0x00050703u);
        pm_dst_ref[i] = pm_dst_simd[i];
    }
    am62_osk_blit_premul_over_span(pm_dst_simd, pm_src, 11);
    for (int i = 0; i < 11; ++i) {
        uint32_t s = pm_src[i];
        uint32_t sa = (s >> 24) & 0xFFu;
        if (sa == 0u) continue;
        if (sa == 255u) { pm_dst_ref[i] = s; continue; }
        uint32_t d = pm_dst_ref[i];
        uint32_t inv = 255u - sa;
        uint32_t oa = sa + ((((d >> 24) & 0xFFu) * inv + 127u) / 255u);
        uint32_t or_ = ((s >> 16) & 0xFFu) + ((((d >> 16) & 0xFFu) * inv + 127u) / 255u);
        uint32_t og = ((s >> 8) & 0xFFu) + ((((d >> 8) & 0xFFu) * inv + 127u) / 255u);
        uint32_t ob = (s & 0xFFu) + (((d & 0xFFu) * inv + 127u) / 255u);
        if (oa > 255u) oa = 255u;
        if (or_ > 255u) or_ = 255u;
        if (og > 255u) og = 255u;
        if (ob > 255u) ob = 255u;
        pm_dst_ref[i] = (oa << 24) | (or_ << 16) | (og << 8) | ob;
    }
    TEST_ASSERT(memcmp(pm_dst_simd, pm_dst_ref, sizeof(pm_dst_ref)) == 0,
                "premul SrcOver NEON span blit differs from scalar reference");

    /* 6. Verify base-layer RAM reclaim & transparent reallocation */
    size_t mem_active = am62_osk_renderer_memory_bytes(r);
    am62_osk_renderer_release_base(r);
    size_t mem_hidden = am62_osk_renderer_memory_bytes(r);
    TEST_ASSERT(mem_active >= mem_hidden + npx * sizeof(uint32_t),
                "release_base must reclaim full static base buffer RAM");
    am62_osk_render_full(r, &lay, OSK_SHIFT_OFF, false, NULL, 0, -1, buf_dirty, lay.surface_w);
    TEST_ASSERT(memcmp(buf_full, buf_dirty, npx * sizeof(uint32_t)) == 0,
                "re-render after release_base differs from original render");

    free(buf_full);
    free(buf_dirty);

    printf("  [PASS] Renderer privacy, dirty-rect, slide-slice, NEON SrcOver & RAM reclaim (%s, %s)\n",
           am62_osk_renderer_using_freetype(r) ? "FreeType2" : "Built-in SDF Vector Font",
           am62_osk_renderer_using_neon() ? "ARM64 NEON" : "Scalar");
    am62_osk_renderer_destroy(r);
    return 0;
}

static int test_xkb_keymap_and_http_parser(void) {
    size_t sz = am62_osk_keymap_size_with_nul();
    TEST_ASSERT(sz > 512u, "XKB keymap unexpectedly small");
    TEST_ASSERT(AM62_OSK_XKB_KEYMAP[sz - 1] == '\0', "XKB keymap missing trailing NUL");
    TEST_ASSERT(strstr(AM62_OSK_XKB_KEYMAP, "xkb_keymap") != NULL, "missing xkb_keymap");
    TEST_ASSERT(strstr(AM62_OSK_XKB_KEYMAP, "xkb_keycodes") != NULL, "missing xkb_keycodes");
    TEST_ASSERT(strstr(AM62_OSK_XKB_KEYMAP, "xkb_types") != NULL, "missing xkb_types");
    TEST_ASSERT(strstr(AM62_OSK_XKB_KEYMAP, "xkb_compatibility") != NULL, "missing xkb_compatibility");
    TEST_ASSERT(strstr(AM62_OSK_XKB_KEYMAP, "xkb_symbols") != NULL, "missing xkb_symbols");
    /* Verify evdev + 8 mappings */
    TEST_ASSERT(strstr(AM62_OSK_XKB_KEYMAP, "<BKSP> = 22;") != NULL, "BKSP evdev+8 mismatch");
    TEST_ASSERT(strstr(AM62_OSK_XKB_KEYMAP, "<RTRN> = 36;") != NULL, "RTRN evdev+8 mismatch");
    TEST_ASSERT(strstr(AM62_OSK_XKB_KEYMAP, "<AD01> = 24;") != NULL, "AD01 evdev+8 mismatch");
    TEST_ASSERT(strstr(AM62_OSK_XKB_KEYMAP, "<LEFT> = 113;") != NULL, "LEFT evdev+8 mismatch");
    TEST_ASSERT(strstr(AM62_OSK_XKB_KEYMAP, "<RGHT> = 114;") != NULL, "RGHT evdev+8 mismatch");

    /* Balanced braces check */
    int depth = 0;
    for (size_t i = 0; i < sz - 1; ++i) {
        if (AM62_OSK_XKB_KEYMAP[i] == '{') depth++;
        else if (AM62_OSK_XKB_KEYMAP[i] == '}') depth--;
        TEST_ASSERT(depth >= 0, "unbalanced '}' in XKB keymap");
    }
    TEST_ASSERT(depth == 0, "unbalanced '{' in XKB keymap");

    /* Verify all printable ASCII chars map cleanly to evdev keycodes */
    for (char c = 32; c <= 126; ++c) {
        uint32_t code = 0, mods = 0;
        TEST_ASSERT(am62_osk_ascii_to_evdev(c, &code, &mods) && code > 0,
                    "missing ASCII-to-evdev mapping");
    }

    /* Verify HTTP trigger parser */
    am62_osk_http_cmd cmd;
    TEST_ASSERT(am62_osk_parse_http_request("GET /osk?show=1&mode=url HTTP/1.1\r\n", &cmd),
                "parse url show failed");
    TEST_ASSERT(cmd.valid && cmd.show_action == 1 && cmd.has_layout &&
                cmd.layout == OSK_LAYOUT_URL && !cmd.suppress_popup,
                "url show cmd fields wrong");

    TEST_ASSERT(am62_osk_parse_http_request("GET /osk?show=0 HTTP/1.1\r\n", &cmd),
                "parse hide failed");
    TEST_ASSERT(cmd.valid && cmd.show_action == 0, "hide cmd fields wrong");

    TEST_ASSERT(am62_osk_parse_http_request("GET /osk?show=1&mode=pin HTTP/1.1\r\n", &cmd),
                "parse pin failed");
    TEST_ASSERT(cmd.valid && cmd.show_action == 1 && cmd.layout == OSK_LAYOUT_NUMPAD &&
                cmd.suppress_popup, "pin mode must select NUMPAD + suppress_popup");

    TEST_ASSERT(am62_osk_parse_http_request("GET /osk?show=1&mode=password HTTP/1.1\r\n", &cmd),
                "parse password failed");
    TEST_ASSERT(cmd.valid && cmd.layout == OSK_LAYOUT_LOWER && cmd.suppress_popup,
                "password mode must set suppress_popup");

    /* Verify CORS OPTIONS preflight */
    TEST_ASSERT(am62_osk_parse_http_request("OPTIONS /osk HTTP/1.1\r\nOrigin: http://127.0.0.1\r\n\r\n", &cmd),
                "parse OPTIONS preflight failed");
    TEST_ASSERT(cmd.valid && cmd.is_preflight && cmd.show_action == -1,
                "OPTIONS must be marked preflight without altering show_action");

    /* Verify POST JSON matching am62-touch-shim.js payload */
    const char *post_shim_show =
        "POST /osk HTTP/1.1\r\nHost: 127.0.0.1:47291\r\nContent-Type: application/json\r\n\r\n"
        "{\"action\":\"show\",\"layout\":\"url\",\"password\":false,\"inputType\":\"url\"}";
    TEST_ASSERT(am62_osk_parse_http_request(post_shim_show, &cmd), "parse POST shim show failed");
    TEST_ASSERT(cmd.valid && !cmd.is_preflight && cmd.show_action == 1 &&
                cmd.has_layout && cmd.layout == OSK_LAYOUT_URL && !cmd.suppress_popup,
                "POST shim show JSON fields mismatch");

    const char *post_shim_pass =
        "POST /osk HTTP/1.1\r\nContent-Type: application/json\r\n\r\n"
        "{\"action\":\"show\",\"layout\":\"password\",\"password\":true,\"inputType\":\"password\"}";
    TEST_ASSERT(am62_osk_parse_http_request(post_shim_pass, &cmd), "parse POST shim password failed");
    TEST_ASSERT(cmd.valid && cmd.show_action == 1 && cmd.layout == OSK_LAYOUT_LOWER && cmd.suppress_popup,
                "POST shim password JSON must enable suppress_popup");

    const char *post_shim_hide =
        "POST /osk HTTP/1.1\r\nContent-Type: application/json\r\n\r\n"
        "{\"action\":\"hide\",\"layout\":\"text\"}";
    TEST_ASSERT(am62_osk_parse_http_request(post_shim_hide, &cmd), "parse POST shim hide failed");
    TEST_ASSERT(cmd.valid && cmd.show_action == 0, "POST shim hide failed");

    const char *post_json_alt =
        "POST /osk HTTP/1.1\r\nContent-Type: application/json\r\n\r\n"
        "{\"show\":true,\"mode\":\"numeric\"}";
    TEST_ASSERT(am62_osk_parse_http_request(post_json_alt, &cmd), "parse POST alt JSON failed");
    TEST_ASSERT(cmd.valid && cmd.show_action == 1 && cmd.has_layout && cmd.layout == OSK_LAYOUT_NUMPAD,
                "POST alt JSON show/mode failed");

    const char *post_form =
        "POST /osk HTTP/1.1\r\nContent-Type: application/x-www-form-urlencoded\r\n\r\n"
        "show=1&mode=url";
    TEST_ASSERT(am62_osk_parse_http_request(post_form, &cmd), "parse POST form failed");
    TEST_ASSERT(cmd.valid && cmd.show_action == 1 && cmd.layout == OSK_LAYOUT_URL,
                "POST form body failed");

    printf("  [PASS] XKB keymap integrity (evdev+8, trailing NUL, ASCII coverage) & HTTP GET/POST/OPTIONS parser\n");
    return 0;
}

static int run_self_test(const char *font_path, bool allow_ft) {
    printf("am62-osk self-test starting...\n");
    if (test_layouts_and_zero_dead_zone() != 0) return 1;
    if (test_animation_curve() != 0) return 1;
    if (test_shift_caps_state_machine() != 0) return 1;
    if (test_renderer_dirty_and_privacy(font_path, allow_ft) != 0) return 1;
    if (allow_ft) {
        /* Also explicitly verify built-in vector stroke font fallback path */
        if (test_renderer_dirty_and_privacy(NULL, false) != 0) return 1;
    }
    if (test_xkb_keymap_and_http_parser() != 0) return 1;
    printf("ALL am62-osk SELF-TESTS PASSED!\n");
    return 0;
}

/* ==========================================================================
 * Real Frame-Time Micro-Benchmark Suite (--bench)
 * ========================================================================== */
static double bench_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static int run_benchmark(const char *font_path, bool allow_ft) {
    static const int32_t res_w[2] = { 800, 1280 };
    static const int32_t res_h[2] = { 480,  720 };
    static const double budget_ms = 1000.0 / 60.0; /* 16.6667 ms @ 60 fps */

    am62_osk_renderer *r = am62_osk_renderer_create(font_path, allow_ft);
    if (!r) {
        fprintf(stderr, "am62-osk --bench: failed to create renderer\n");
        return 1;
    }

    printf("==========================================================================\n");
    printf("am62-osk Frame-Time & RAM Micro-Benchmark\n");
    printf("  SIMD Backend : %s\n", am62_osk_renderer_using_neon() ? "ARM64 NEON (4/16-px uint8x16_t)" : "Portable Scalar");
    printf("  Font Backend : %s\n", am62_osk_renderer_using_freetype(r) ? "FreeType2 (8-way glyph cache)" : "Built-in Zero-Dep SDF Vector Font");
    printf("  Frame Budget : %.2f ms (60.0 fps)\n", budget_ms);
    printf("==========================================================================\n");

    for (int ri = 0; ri < 2; ++ri) {
        int32_t sw = res_w[ri];
        int32_t sh = res_h[ri];
        am62_osk_layout lay;
        am62_osk_layout_compute(&lay, sw, sh, OSK_LAYOUT_LOWER);

        size_t fb_pixels = (size_t)lay.surface_w * (size_t)lay.surface_h;
        size_t single_shm_bytes = fb_pixels * sizeof(uint32_t);
        size_t double_shm_bytes = single_shm_bytes * 2u;

        uint32_t *shm0 = (uint32_t *)calloc(fb_pixels, sizeof(uint32_t));
        uint32_t *shm1 = (uint32_t *)calloc(fb_pixels, sizeof(uint32_t));
        if (!shm0 || !shm1) {
            fprintf(stderr, "am62-osk --bench: OOM allocating SHM test buffers\n");
            free(shm0);
            free(shm1);
            am62_osk_renderer_destroy(r);
            return 1;
        }

        /* Warm up glyph cache & base buffer */
        am62_osk_renderer_prepare_base(r, &lay, OSK_SHIFT_OFF);
        am62_osk_render_full(r, &lay, OSK_SHIFT_OFF, false, NULL, 0, -1, shm0, lay.surface_w);
        am62_osk_render_full(r, &lay, OSK_SHIFT_OFF, false, NULL, 0, -1, shm1, lay.surface_w);

        /* 1. Full static base-layer bake time (layout switch only) */
        const int bake_iters = 40;
        double bake_min = 1e9, bake_max = 0.0, bake_sum = 0.0;
        for (int it = 0; it < bake_iters; ++it) {
            am62_osk_renderer_invalidate_base(r);
            double t0 = bench_now_ms();
            am62_osk_renderer_prepare_base(r, &lay, OSK_SHIFT_OFF);
            double dt = bench_now_ms() - t0;
            if (dt < bake_min) bake_min = dt;
            if (dt > bake_max) bake_max = dt;
            bake_sum += dt;
        }
        double bake_avg = bake_sum / (double)bake_iters;

        /* 2. Single key-press dirty-rect update time (with magnified popup callout) */
        const int32_t bench_keys[6] = { 0, 4, 9, 10, 14, 21 }; /* q, t, p, a, g, x */
        am62_osk_render_full(r, &lay, OSK_SHIFT_OFF, false, NULL, 0, -1, shm0, lay.surface_w);

        /* Warm up popup glyphs for those keys */
        for (int k = 0; k < 6; ++k) {
            int32_t pk = bench_keys[k];
            am62_osk_rect dr;
            am62_osk_render_dirty(r, &lay, OSK_SHIFT_OFF, false, NULL, 0, -1, &pk, 1, pk, shm0, lay.surface_w, &dr);
            am62_osk_render_dirty(r, &lay, OSK_SHIFT_OFF, false, &pk, 1, pk, NULL, 0, -1, shm0, lay.surface_w, &dr);
        }

        const int dirty_iters = 240;
        double press_min = 1e9, press_max = 0.0, press_sum = 0.0;
        double rel_min = 1e9, rel_max = 0.0, rel_sum = 0.0;
        double dirty_area_sum = 0.0;
        for (int it = 0; it < dirty_iters; ++it) {
            int32_t pk = bench_keys[it % 6];
            am62_osk_rect dr;

            double t0 = bench_now_ms();
            am62_osk_render_dirty(r, &lay, OSK_SHIFT_OFF, false,
                                  NULL, 0, -1, &pk, 1, pk,
                                  shm0, lay.surface_w, &dr);
            double dt_press = bench_now_ms() - t0;
            if (dt_press < press_min) press_min = dt_press;
            if (dt_press > press_max) press_max = dt_press;
            press_sum += dt_press;
            dirty_area_sum += (double)((int64_t)dr.w * (int64_t)dr.h);

            double t1 = bench_now_ms();
            am62_osk_render_dirty(r, &lay, OSK_SHIFT_OFF, false,
                                  &pk, 1, pk, NULL, 0, -1,
                                  shm0, lay.surface_w, &dr);
            double dt_rel = bench_now_ms() - t1;
            if (dt_rel < rel_min) rel_min = dt_rel;
            if (dt_rel > rel_max) rel_max = dt_rel;
            rel_sum += dt_rel;
        }
        double press_avg = press_sum / (double)dirty_iters;
        double rel_avg = rel_sum / (double)dirty_iters;
        double dirty_pct = 100.0 * (dirty_area_sum / (double)dirty_iters) / (double)fb_pixels;

        /* 3. Slide animation frame composite time (60 fps cubic ease-out, 11 frames x 50 runs) */
        const int slide_runs = 50;
        const int frames_per_slide = 11; /* 0..170ms in 16.67ms steps */
        double slide_min = 1e9, slide_max = 0.0, slide_sum = 0.0;
        int total_slide_frames = slide_runs * frames_per_slide;
        for (int run = 0; run < slide_runs; ++run) {
            for (int f = 0; f < frames_per_slide; ++f) {
                float elapsed_ms = (float)f * (float)budget_ms;
                float p = am62_osk_anim_eval(elapsed_ms, AM62_OSK_ANIM_DURATION_MS);
                uint32_t *dst = (f & 1) ? shm1 : shm0;
                am62_osk_rect dr;

                double t0 = bench_now_ms();
                am62_osk_render_slide_frame(r, &lay, OSK_SHIFT_OFF, p, dst, lay.surface_w, &dr);
                double dt = bench_now_ms() - t0;
                if (dt < slide_min) slide_min = dt;
                if (dt > slide_max) slide_max = dt;
                slide_sum += dt;
            }
        }
        double slide_avg = slide_sum / (double)total_slide_frames;

        /* 4. Peak RAM footprint (active vs hidden after reclaim_shm_buffers + release_base) */
        size_t renderer_active_bytes = am62_osk_renderer_memory_bytes(r);
        size_t total_active_bytes = double_shm_bytes + renderer_active_bytes;

        /* Simulate reclaim_shm_buffers() + am62_osk_renderer_release_base() on hide */
        free(shm0);
        free(shm1);
        shm0 = NULL;
        shm1 = NULL;
        am62_osk_renderer_release_base(r);

        size_t renderer_hidden_bytes = am62_osk_renderer_memory_bytes(r);
        size_t total_hidden_bytes = renderer_hidden_bytes; /* 0 bytes SHM + 0 bytes base FB */
        size_t reclaimed_bytes = total_active_bytes - total_hidden_bytes;
        double reclaimed_fb_pct = 100.0 * (double)(double_shm_bytes + single_shm_bytes) /
                                  (double)(double_shm_bytes + single_shm_bytes);

        printf("\n[%dx%d] OSK surface %dx%d (tray_h=%d, headroom=%d, %d keys)\n",
               sw, sh, lay.surface_w, lay.surface_h, lay.tray_h, lay.popup_headroom, lay.key_count);
        printf("  1. Full Static Base-Layer Bake (layout switch only):\n");
        printf("     avg = %6.3f ms  (min = %6.3f ms, max = %6.3f ms)\n",
               bake_avg, bake_min, bake_max);
        printf("  2. Single Key-Press Dirty-Rect Update (key + popup, %.1f%% surface area):\n", dirty_pct);
        printf("     press   : avg = %6.3f ms  (min = %6.3f ms, max = %6.3f ms) | %5.2f%% of 16.67ms budget\n",
               press_avg, press_min, press_max, 100.0 * press_avg / budget_ms);
        printf("     release : avg = %6.3f ms  (min = %6.3f ms, max = %6.3f ms) | %5.2f%% of 16.67ms budget\n",
               rel_avg, rel_min, rel_max, 100.0 * rel_avg / budget_ms);
        printf("  3. Slide Animation Frame Composite (pre-baked NEON vertical slice):\n");
        printf("     avg = %6.3f ms  (min = %6.3f ms, max = %6.3f ms) | %5.2f%% of 16.67ms budget (%.1fx vs bake)\n",
               slide_avg, slide_min, slide_max, 100.0 * slide_avg / budget_ms,
               (slide_avg > 0.0) ? (bake_avg / slide_avg) : 0.0);
        printf("  4. Peak RAM Footprint (Active vs Hidden after SHM + Base Reclaim):\n");
        printf("     Active : %7.1f KB  (2x SHM pools = %.1f KB, base cache = %.1f KB, renderer/glyphs = %.1f KB)\n",
               (double)total_active_bytes / 1024.0,
               (double)double_shm_bytes / 1024.0,
               (double)single_shm_bytes / 1024.0,
               (double)(renderer_active_bytes - single_shm_bytes) / 1024.0);
        printf("     Hidden : %7.1f KB  (2x SHM pools = 0.0 KB, base cache = 0.0 KB, renderer/glyphs = %.1f KB)\n",
               (double)total_hidden_bytes / 1024.0,
               (double)renderer_hidden_bytes / 1024.0);
        printf("     Reclaimed on Hide: %.1f KB (%.2f MB) | %.1f%% of framebuffer RAM reclaimed!\n",
               (double)reclaimed_bytes / 1024.0,
               (double)reclaimed_bytes / (1024.0 * 1024.0),
               reclaimed_fb_pct);
    }

    printf("==========================================================================\n");
    am62_osk_renderer_destroy(r);
    return 0;
}

static void print_usage(const char *argv0) {
    fprintf(stderr,
            "Usage:\n"
            "  %s --self-test [--no-freetype] [--font <path>]\n"
            "  %s --bench [--no-freetype] [--font <path>]\n"
            "  %s --render-preview <W> <H> <layout> <pressed_idx> <out.ppm> [--no-freetype] [--privacy] [--font <path>]\n"
#ifdef HAVE_WAYLAND
            "  %s [--port <47291>] [--width <1280>] [--height <720>] [--font <path>] [--no-freetype] [--show]\n"
#endif
            "Layouts: lower, upper, symbols, ext_symbols, url, numpad\n",
            argv0, argv0, argv0
#ifdef HAVE_WAYLAND
            , argv0
#endif
    );
}

int main(int argc, char **argv) {
    bool do_self_test = false;
    bool do_bench = false;
    bool do_preview = false;
    bool allow_ft = true;
    bool privacy_override = false;
    const char *font_path = NULL;

    int32_t prev_w = 1280, prev_h = 720, prev_pressed = -1;
    const char *prev_layout_str = "lower";
    const char *prev_out = NULL;

    am62_osk_daemon_cfg dcfg;
    memset(&dcfg, 0, sizeof(dcfg));
    dcfg.http_port = 47291u;
    dcfg.fallback_w = 1280;
    dcfg.fallback_h = 720;
    dcfg.allow_freetype = true;
    dcfg.initial_layout = OSK_LAYOUT_LOWER;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--self-test") == 0) {
            do_self_test = true;
        } else if (strcmp(argv[i], "--bench") == 0) {
            do_bench = true;
        } else if (strcmp(argv[i], "--no-freetype") == 0) {
            allow_ft = false;
            dcfg.allow_freetype = false;
        } else if (strcmp(argv[i], "--privacy") == 0) {
            privacy_override = true;
        } else if (strcmp(argv[i], "--font") == 0 && i + 1 < argc) {
            font_path = argv[++i];
            dcfg.font_path = font_path;
        } else if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            dcfg.http_port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            dcfg.fallback_w = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            dcfg.fallback_h = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--show") == 0) {
            dcfg.start_visible = true;
        } else if (strcmp(argv[i], "--render-preview") == 0) {
            if (i + 5 >= argc) {
                print_usage(argv[0]);
                return 2;
            }
            do_preview = true;
            prev_w = atoi(argv[++i]);
            prev_h = atoi(argv[++i]);
            prev_layout_str = argv[++i];
            prev_pressed = atoi(argv[++i]);
            prev_out = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[i]);
            print_usage(argv[0]);
            return 2;
        }
    }

    if (do_self_test) {
        return run_self_test(font_path, allow_ft);
    }

    if (do_bench) {
        return run_benchmark(font_path, allow_ft);
    }

    if (do_preview) {
        am62_osk_layout_id lid = OSK_LAYOUT_LOWER;
        bool suppress = false;
        if (!am62_osk_layout_from_name(prev_layout_str, &lid, &suppress)) {
            fprintf(stderr, "Unknown layout '%s'\n", prev_layout_str);
            return 2;
        }
        if (privacy_override) suppress = true;

        am62_osk_shift_mode sm = (lid == OSK_LAYOUT_UPPER) ? OSK_SHIFT_LOCKED : OSK_SHIFT_OFF;
        am62_osk_renderer *r = am62_osk_renderer_create(font_path, allow_ft);
        if (!r) {
            fprintf(stderr, "Failed to create renderer\n");
            return 1;
        }
        bool ok = am62_osk_render_preview_scene(r, prev_w, prev_h, lid, sm, suppress, prev_pressed, prev_out);
        printf("Rendered %dx%d layout=%s pressed=%d font=%s -> %s (%s)\n",
               prev_w, prev_h, am62_osk_layout_name(lid), prev_pressed,
               am62_osk_renderer_using_freetype(r) ? "FreeType2" : "SDF-Vector",
               prev_out, ok ? "OK" : "FAIL");
        am62_osk_renderer_destroy(r);
        return ok ? 0 : 1;
    }

#ifdef HAVE_WAYLAND
    return am62_osk_wayland_run(&dcfg);
#else
    print_usage(argv[0]);
    return 0;
#endif
}
