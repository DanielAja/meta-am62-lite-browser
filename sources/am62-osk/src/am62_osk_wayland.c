/*
 * am62-osk — Production C11 Wayland On-Screen Keyboard Daemon
 *
 * Protocols:
 * - zwlr_layer_shell_v1 (OVERLAY, ANCHOR_BOTTOM|LEFT|RIGHT, KEYBOARD_INTERACTIVITY_NONE)
 * - zwp_input_method_v2 (strict double-buffered pending_* applied on done(), ++serial)
 * - zwp_virtual_keyboard_v1 (memfd_create + F_SEAL_* XKB evdev+8 keymap, raw keycodes)
 * - wl_touch (10-slot multi-touch rollover) + wl_pointer (desktop/Weston testing)
 * - Non-blocking loopback HTTP/1.1 trigger on 127.0.0.1:47291 polled alongside Wayland fd
 * - timerfd hold-to-repeat for Backspace and Left/Right cursor keys
 *
 * SPDX-License-Identifier: MIT
 */

#ifdef HAVE_WAYLAND

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "am62_osk_keymap.h"
#include "am62_osk_layout.h"
#include "am62_osk_render.h"
#include "am62_osk_wayland.h"

#include "input-method-unstable-v2-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

/* zwp_text_input_v3 content_purpose values mirrored by input-method-unstable-v2 */
enum {
    IM_PURPOSE_NORMAL   = 0,
    IM_PURPOSE_ALPHA    = 1,
    IM_PURPOSE_DIGITS   = 2,
    IM_PURPOSE_NUMBER   = 3,
    IM_PURPOSE_PHONE    = 4,
    IM_PURPOSE_URL      = 5,
    IM_PURPOSE_EMAIL    = 6,
    IM_PURPOSE_NAME     = 7,
    IM_PURPOSE_PASSWORD = 8,
    IM_PURPOSE_PIN      = 9,
    IM_PURPOSE_DATE     = 10,
    IM_PURPOSE_TIME     = 11,
    IM_PURPOSE_DATETIME = 12,
    IM_PURPOSE_TERMINAL = 13
};

#define OSK_NUM_SHM_BUFS      2
#define OSK_MAX_TOUCH_SLOTS  10
#define OSK_REPEAT_DELAY_MS 420
#define OSK_REPEAT_RATE_MS   55

typedef enum {
    ANIM_IDLE = 0,
    ANIM_SHOWING,
    ANIM_HIDING
} anim_phase;

typedef struct {
    struct wl_buffer *wl_buf;
    uint32_t *data;
    int32_t width;
    int32_t height;
    size_t size_bytes;
    bool busy;
    bool full_sync_needed;
    int32_t last_pressed[AM62_OSK_MAX_PRESSED];
    int32_t last_pressed_count;
    int32_t last_popup_key;
} shm_buf;

typedef struct {
    bool active;
    int32_t id;
    int32_t key_idx;
    int32_t x;
    int32_t y;
} touch_slot;

typedef struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct wl_seat *seat;
    struct wl_touch *touch;
    struct wl_pointer *pointer;
    struct wl_output *output;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct zwp_input_method_manager_v2 *im_mgr;
    struct zwp_input_method_v2 *im;
    struct zwp_virtual_keyboard_manager_v1 *vk_mgr;
    struct zwp_virtual_keyboard_v1 *vk;

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    struct wl_callback *frame_cb;

    shm_buf bufs[OSK_NUM_SHM_BUFS];
    int32_t out_w;
    int32_t out_h;
    bool surface_configured;
    bool surface_mapped;
    bool exclusive_zone_applied;

    /* Double-buffered input-method-v2 state (applied strictly on done()) */
    bool pending_active;
    uint32_t pending_hint;
    uint32_t pending_purpose;
    bool im_active;
    uint32_t im_serial;

    /* Keyboard logical state & renderer */
    am62_osk_state state;
    am62_osk_layout layout;
    am62_osk_renderer *renderer;

    /* Slide animation state */
    anim_phase anim;
    uint64_t anim_start_ms;

    /* Multi-touch & pointer tracking */
    touch_slot slots[OSK_MAX_TOUCH_SLOTS];
    bool ptr_down;
    int32_t ptr_x;
    int32_t ptr_y;
    int32_t ptr_key_idx;

    int32_t active_pressed[AM62_OSK_MAX_PRESSED];
    int32_t active_pressed_count;
    int32_t active_popup_key;

    /* Hold-to-repeat timerfd */
    int repeat_fd;
    uint32_t repeat_evdev_code;
    bool repeat_active;

    /* Non-blocking loopback HTTP trigger socket */
    int http_fd;

    bool needs_redraw;
    bool needs_full_redraw;
    bool running;
} osk_app;

static volatile sig_atomic_t g_stop_flag = 0;

static void handle_signal(int sig) {
    (void)sig;
    g_stop_flag = 1;
}

static uint64_t now_monotonic_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* ==========================================================================
 * Forward Declarations
 * ========================================================================== */
static void app_show(osk_app *app);
static void app_hide(osk_app *app);
static void app_render_frame(osk_app *app);
static void app_request_frame(osk_app *app);
static void app_update_input_region(osk_app *app);

/* ==========================================================================
 * Hold-to-Repeat Timer (timerfd)
 * ========================================================================== */
static void repeat_stop(osk_app *app) {
    if (!app->repeat_active || app->repeat_fd < 0) return;
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    timerfd_settime(app->repeat_fd, 0, &its, NULL);
    app->repeat_active = false;
    app->repeat_evdev_code = 0;
}

static void repeat_start(osk_app *app, uint32_t evdev_code) {
    if (app->repeat_fd < 0 || evdev_code == 0) return;
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = OSK_REPEAT_DELAY_MS / 1000;
    its.it_value.tv_nsec = (OSK_REPEAT_DELAY_MS % 1000) * 1000000L;
    its.it_interval.tv_sec = OSK_REPEAT_RATE_MS / 1000;
    its.it_interval.tv_nsec = (OSK_REPEAT_RATE_MS % 1000) * 1000000L;
    if (timerfd_settime(app->repeat_fd, 0, &its, NULL) == 0) {
        app->repeat_active = true;
        app->repeat_evdev_code = evdev_code;
    }
}

/* ==========================================================================
 * Virtual Keyboard & Input-Method Text Emission
 * ========================================================================== */
static void vk_upload_keymap(osk_app *app) {
    if (!app->vk) return;

    int fd = memfd_create("am62-osk-keymap", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0) {
        fprintf(stderr, "am62-osk: memfd_create failed: %s\n", strerror(errno));
        return;
    }

    size_t sz = am62_osk_keymap_size_with_nul();
    size_t off = 0;
    while (off < sz) {
        ssize_t w = write(fd, AM62_OSK_XKB_KEYMAP + off, sz - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            return;
        }
        off += (size_t)w;
    }

    (void)fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE | F_SEAL_SEAL);
    zwp_virtual_keyboard_v1_keymap(app->vk, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, (uint32_t)sz);
    close(fd);
}

static void emit_vk_key(osk_app *app, uint32_t evdev_code, uint32_t mods) {
    if (!app->vk || evdev_code == 0) return;
    uint32_t ts = (uint32_t)(now_monotonic_ms() & 0xFFFFFFFFu);

    if (mods != 0) {
        zwp_virtual_keyboard_v1_modifiers(app->vk, mods, 0, 0, 0);
    }
    zwp_virtual_keyboard_v1_key(app->vk, ts, evdev_code, WL_KEYBOARD_KEY_STATE_PRESSED);
    zwp_virtual_keyboard_v1_key(app->vk, ts + 1u, evdev_code, WL_KEYBOARD_KEY_STATE_RELEASED);
    if (mods != 0) {
        zwp_virtual_keyboard_v1_modifiers(app->vk, 0, 0, 0, 0);
    }
}

static void emit_text(osk_app *app, const char *utf8) {
    if (!utf8 || !utf8[0]) return;

    if (app->im && app->im_active) {
        zwp_input_method_v2_commit_string(app->im, utf8);
        zwp_input_method_v2_commit(app->im, app->im_serial);
        return;
    }

    /* Fallback via virtual-keyboard-unstable-v1 when compositor/client lacks text-input-v3 */
    if (app->vk) {
        for (const char *p = utf8; *p; ++p) {
            uint32_t code = 0, mods = 0;
            if (am62_osk_ascii_to_evdev(*p, &code, &mods)) {
                emit_vk_key(app, code, mods);
            }
        }
    }
}

/* ==========================================================================
 * SHM Double-Buffered Pool Management
 * ========================================================================== */
static void shm_buf_release(void *data, struct wl_buffer *wl_buffer) {
    (void)wl_buffer;
    shm_buf *b = (shm_buf *)data;
    b->busy = false;
}

static const struct wl_buffer_listener g_buf_listener = {
    .release = shm_buf_release,
};

static void destroy_shm_bufs(osk_app *app) {
    for (int i = 0; i < OSK_NUM_SHM_BUFS; ++i) {
        shm_buf *b = &app->bufs[i];
        if (b->wl_buf) {
            wl_buffer_destroy(b->wl_buf);
            b->wl_buf = NULL;
        }
        if (b->data && b->size_bytes > 0) {
            munmap(b->data, b->size_bytes);
        }
        b->data = NULL;
        b->width = 0;
        b->height = 0;
        b->size_bytes = 0;
        b->busy = false;
        b->full_sync_needed = true;
        b->last_pressed_count = 0;
        b->last_popup_key = -1;
    }
}

/* Zero-RAM-when-hidden reclaim:
 * Detaches any attached buffer from wl_surface, destroys both wl_buffers,
 * munmaps both double-buffered SHM pools, and releases the cached static
 * base-layer pixel buffer (reclaiming 100% of framebuffer RAM while hidden). */
static void reclaim_shm_buffers(osk_app *app) {
    if (app->surface) {
        wl_surface_attach(app->surface, NULL, 0, 0);
        wl_surface_commit(app->surface);
    }
    destroy_shm_bufs(app);
    if (app->renderer) {
        am62_osk_renderer_release_base(app->renderer);
    }
}

static bool create_shm_bufs(osk_app *app, int32_t w, int32_t h) {
    if (!app->shm || w <= 0 || h <= 0) return false;
    if (app->bufs[0].wl_buf && app->bufs[1].wl_buf &&
        app->bufs[0].width == w && app->bufs[0].height == h) {
        return true;
    }

    destroy_shm_bufs(app);

    int32_t stride = w * 4;
    size_t buf_sz = (size_t)stride * (size_t)h;

    for (int i = 0; i < OSK_NUM_SHM_BUFS; ++i) {
        shm_buf *b = &app->bufs[i];
        int fd = memfd_create("am62-osk-shm", MFD_CLOEXEC);
        if (fd < 0) {
            destroy_shm_bufs(app);
            return false;
        }
        if (ftruncate(fd, (off_t)buf_sz) < 0) {
            close(fd);
            destroy_shm_bufs(app);
            return false;
        }

        uint8_t *base = (uint8_t *)mmap(NULL, buf_sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (base == MAP_FAILED) {
            close(fd);
            destroy_shm_bufs(app);
            return false;
        }

        struct wl_shm_pool *pool = wl_shm_create_pool(app->shm, fd, (int32_t)buf_sz);
        close(fd);
        if (!pool) {
            munmap(base, buf_sz);
            destroy_shm_bufs(app);
            return false;
        }

        b->wl_buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        if (!b->wl_buf) {
            munmap(base, buf_sz);
            destroy_shm_bufs(app);
            return false;
        }

        b->data = (uint32_t *)base;
        b->width = w;
        b->height = h;
        b->size_bytes = buf_sz;
        b->busy = false;
        b->full_sync_needed = true;
        b->last_pressed_count = 0;
        b->last_popup_key = -1;
        wl_buffer_add_listener(b->wl_buf, &g_buf_listener, b);
    }

    return true;
}

static shm_buf *acquire_free_buf(osk_app *app) {
    for (int i = 0; i < OSK_NUM_SHM_BUFS; ++i) {
        if (app->bufs[i].wl_buf && !app->bufs[i].busy) {
            return &app->bufs[i];
        }
    }
    return NULL;
}

/* ==========================================================================
 * Layout Rebuild & Surface Management
 * ========================================================================== */
static void rebuild_layout(osk_app *app) {
    am62_osk_layout_compute(&app->layout, app->out_w, app->out_h, app->state.active_layout);
    for (int i = 0; i < OSK_NUM_SHM_BUFS; ++i) {
        app->bufs[i].full_sync_needed = true;
    }
    app->needs_full_redraw = true;
    app->needs_redraw = true;
    if (app->surface_mapped) {
        app_update_input_region(app);
    }
}

static void app_update_input_region(osk_app *app) {
    if (!app->compositor || !app->surface) return;
    /* Click-through input region: ONLY the solid tray [tray_y .. surface_h) receives input;
     * top popup headroom [0 .. tray_y) passes touches cleanly to the browser underneath! */
    struct wl_region *reg = wl_compositor_create_region(app->compositor);
    if (!reg) return;
    wl_region_add(reg, 0, app->layout.tray_y, app->layout.surface_w, app->layout.tray_h);
    wl_surface_set_input_region(app->surface, reg);
    wl_region_destroy(reg);
}

static void layer_surface_configure(void *data,
                                    struct zwlr_layer_surface_v1 *ls,
                                    uint32_t serial,
                                    uint32_t width,
                                    uint32_t height) {
    osk_app *app = (osk_app *)data;
    zwlr_layer_surface_v1_ack_configure(ls, serial);

    if (width > 0 && (int32_t)width != app->out_w) {
        int32_t old_h = app->layout.surface_h;
        app->out_w = (int32_t)width;
        rebuild_layout(app);
        if (app->layout.surface_h != old_h) {
            zwlr_layer_surface_v1_set_size(ls, 0, (uint32_t)app->layout.surface_h);
        }
    }
    (void)height;

    app->surface_configured = true;
    create_shm_bufs(app, app->layout.surface_w, app->layout.surface_h);
    app_update_input_region(app);
    app->needs_full_redraw = true;
    app->needs_redraw = true;
    app_render_frame(app);
}

static void layer_surface_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)ls;
    osk_app *app = (osk_app *)data;
    reclaim_shm_buffers(app);
    app->surface_mapped = false;
    app->surface_configured = false;
    app->state.visible = false;
    app->anim = ANIM_IDLE;
}

static const struct zwlr_layer_surface_v1_listener g_layer_surface_listener = {
    .configure = layer_surface_configure,
    .closed = layer_surface_closed,
};

static void unmap_surface(osk_app *app) {
    repeat_stop(app);
    if (app->frame_cb) {
        wl_callback_destroy(app->frame_cb);
        app->frame_cb = NULL;
    }
    if (app->layer_surface) {
        zwlr_layer_surface_v1_destroy(app->layer_surface);
        app->layer_surface = NULL;
    }
    if (app->surface) {
        wl_surface_destroy(app->surface);
        app->surface = NULL;
    }
    app->surface_mapped = false;
    app->surface_configured = false;
    app->exclusive_zone_applied = false;
    app->active_pressed_count = 0;
    app->active_popup_key = -1;
    for (int i = 0; i < OSK_MAX_TOUCH_SLOTS; ++i) app->slots[i].active = false;
    app->ptr_down = false;
    app->ptr_key_idx = -1;
}

static void map_surface(osk_app *app) {
    if (!app->compositor || !app->layer_shell) return;
    if (app->surface_mapped) return;

    rebuild_layout(app);
    /* Pre-bake static keycaps & labels once before slide-up animation begins */
    am62_osk_renderer_prepare_base(app->renderer, &app->layout, app->state.shift_mode);

    app->surface = wl_compositor_create_surface(app->compositor);
    if (!app->surface) return;

    app->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        app->layer_shell,
        app->surface,
        app->output,
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
        "am62-osk");
    if (!app->layer_surface) {
        wl_surface_destroy(app->surface);
        app->surface = NULL;
        return;
    }

    zwlr_layer_surface_v1_add_listener(app->layer_surface, &g_layer_surface_listener, app);
    zwlr_layer_surface_v1_set_anchor(app->layer_surface,
                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                                     ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_size(app->layer_surface, 0, (uint32_t)app->layout.surface_h);
    zwlr_layer_surface_v1_set_keyboard_interactivity(app->layer_surface,
                                                     ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);

    /* Never animate exclusive_zone per frame: keep 0 during slide-up, set once when done! */
    zwlr_layer_surface_v1_set_exclusive_zone(app->layer_surface, 0);
    app->exclusive_zone_applied = false;

    /* Slide animation composites vertical slices directly into the SHM buffer via NEON
     * (zero compositor configure storms during 60 fps animation). */
    zwlr_layer_surface_v1_set_margin(app->layer_surface, 0, 0, 0, 0);

    app_update_input_region(app);
    wl_surface_commit(app->surface);

    app->surface_mapped = true;
    app->surface_configured = false;
}

static void app_show(osk_app *app) {
    if (app->state.visible && app->anim != ANIM_HIDING && app->surface_mapped) {
        rebuild_layout(app);
        app_render_frame(app);
        return;
    }
    app->state.visible = true;
    app->anim = ANIM_SHOWING;
    app->anim_start_ms = now_monotonic_ms();
    if (!app->surface_mapped) {
        map_surface(app);
    } else {
        app_request_frame(app);
    }
}

static void app_hide(osk_app *app) {
    repeat_stop(app);
    if (!app->surface_mapped) {
        app->state.visible = false;
        app->anim = ANIM_IDLE;
        return;
    }
    app->state.visible = false;
    app->anim = ANIM_HIDING;
    app->anim_start_ms = now_monotonic_ms();
    /* Release exclusive zone immediately once before sliding down */
    if (app->layer_surface && app->exclusive_zone_applied) {
        zwlr_layer_surface_v1_set_exclusive_zone(app->layer_surface, 0);
        app->exclusive_zone_applied = false;
    }
    app_request_frame(app);
}

/* ==========================================================================
 * 60 fps Animation & Dirty-Rect Rendering
 * ========================================================================== */
static void frame_cb_done(void *data, struct wl_callback *cb, uint32_t time_ms) {
    (void)time_ms;
    osk_app *app = (osk_app *)data;
    wl_callback_destroy(cb);
    app->frame_cb = NULL;
    app_render_frame(app);
}

static const struct wl_callback_listener g_frame_listener = {
    .done = frame_cb_done,
};

static void app_request_frame(osk_app *app) {
    if (!app->surface || app->frame_cb) return;
    app->frame_cb = wl_surface_frame(app->surface);
    wl_callback_add_listener(app->frame_cb, &g_frame_listener, app);
    wl_surface_commit(app->surface);
}

static void app_render_frame(osk_app *app) {
    if (!app->surface_mapped || !app->surface_configured || !app->surface) return;

    /* Advance 170ms cubic ease-out slide animation */
    bool in_slide_anim = false;
    float slide_progress = 1.0f;

    if (app->anim != ANIM_IDLE) {
        float elapsed = (float)(now_monotonic_ms() - app->anim_start_ms);
        float p = am62_osk_anim_eval(elapsed, AM62_OSK_ANIM_DURATION_MS);

        if (app->anim == ANIM_SHOWING) {
            if (p >= 1.0f || app->active_pressed_count > 0) {
                app->anim = ANIM_IDLE;
                /* Apply exclusive zone ONCE after slide-up finishes */
                if (!app->exclusive_zone_applied) {
                    zwlr_layer_surface_v1_set_exclusive_zone(app->layer_surface, app->layout.tray_h);
                    app->exclusive_zone_applied = true;
                }
                for (int i = 0; i < OSK_NUM_SHM_BUFS; ++i) {
                    app->bufs[i].full_sync_needed = true;
                }
                app->needs_full_redraw = true;
                app->needs_redraw = true;
            } else {
                in_slide_anim = true;
                slide_progress = p;
            }
        } else if (app->anim == ANIM_HIDING) {
            if (p >= 1.0f) {
                app->anim = ANIM_IDLE;
                /* Zero-RAM-when-hidden: detach buffer, destroy wl_buffers, munmap SHM pools */
                reclaim_shm_buffers(app);
                unmap_surface(app);
                return;
            }
            in_slide_anim = true;
            slide_progress = 1.0f - p;
        }
    }

    if (!app->needs_redraw && !in_slide_anim) return;

    /* Transparently reallocate double-buffered SHM pools on show after hidden reclaim */
    if (!app->bufs[0].wl_buf || !app->bufs[1].wl_buf) {
        if (!create_shm_bufs(app, app->layout.surface_w, app->layout.surface_h)) {
            return;
        }
    }

    shm_buf *b = acquire_free_buf(app);
    if (!b) {
        app_request_frame(app);
        return;
    }

    am62_osk_rect dirty = { 0, 0, app->layout.surface_w, app->layout.surface_h };
    if (in_slide_anim) {
        /* Single NEON vertical-slice copy from pre-baked base buffer (zero SDF/glyph work) */
        am62_osk_render_slide_frame(app->renderer, &app->layout, app->state.shift_mode,
                                    slide_progress, b->data, b->width, &dirty);
        b->full_sync_needed = true;
        b->last_pressed_count = 0;
        b->last_popup_key = -1;
    } else if (b->full_sync_needed || app->needs_full_redraw) {
        am62_osk_render_full(app->renderer, &app->layout, app->state.shift_mode,
                             app->state.suppress_popup,
                             app->active_pressed, app->active_pressed_count,
                             app->active_popup_key,
                             b->data, b->width);
        b->full_sync_needed = false;
        app->needs_full_redraw = false;
        memcpy(b->last_pressed, app->active_pressed, (size_t)app->active_pressed_count * sizeof(int32_t));
        b->last_pressed_count = app->active_pressed_count;
        b->last_popup_key = app->active_popup_key;
    } else if (app->needs_redraw) {
        am62_osk_render_dirty(app->renderer, &app->layout, app->state.shift_mode,
                              app->state.suppress_popup,
                              b->last_pressed, b->last_pressed_count, b->last_popup_key,
                              app->active_pressed, app->active_pressed_count, app->active_popup_key,
                              b->data, b->width, &dirty);
        memcpy(b->last_pressed, app->active_pressed, (size_t)app->active_pressed_count * sizeof(int32_t));
        b->last_pressed_count = app->active_pressed_count;
        b->last_popup_key = app->active_popup_key;
    } else {
        dirty.w = 0;
        dirty.h = 0;
    }

    wl_surface_attach(app->surface, b->wl_buf, 0, 0);
    if (dirty.w > 0 && dirty.h > 0) {
        if (wl_surface_get_version(app->surface) >= 4) {
            wl_surface_damage_buffer(app->surface, dirty.x, dirty.y, dirty.w, dirty.h);
        } else {
            wl_surface_damage(app->surface, dirty.x, dirty.y, dirty.w, dirty.h);
        }
    }
    b->busy = true;
    app->needs_redraw = false;

    if (app->anim != ANIM_IDLE && !app->frame_cb) {
        app->frame_cb = wl_surface_frame(app->surface);
        wl_callback_add_listener(app->frame_cb, &g_frame_listener, app);
    }

    wl_surface_commit(app->surface);
}

/* ==========================================================================
 * Key Activation & Multi-Touch Rollover Logic
 * ========================================================================== */
static void recompute_pressed_state(osk_app *app, int32_t latest_key_idx) {
    int32_t cnt = 0;
    for (int i = 0; i < OSK_MAX_TOUCH_SLOTS && cnt < AM62_OSK_MAX_PRESSED; ++i) {
        if (app->slots[i].active && app->slots[i].key_idx >= 0) {
            app->active_pressed[cnt++] = app->slots[i].key_idx;
        }
    }
    if (app->ptr_down && app->ptr_key_idx >= 0 && cnt < AM62_OSK_MAX_PRESSED) {
        app->active_pressed[cnt++] = app->ptr_key_idx;
    }
    app->active_pressed_count = cnt;

    int32_t popup = -1;
    if (latest_key_idx >= 0 && latest_key_idx < app->layout.key_count &&
        app->layout.keys[latest_key_idx].show_popup) {
        popup = latest_key_idx;
    } else if (cnt > 0) {
        int32_t last = app->active_pressed[cnt - 1];
        if (last >= 0 && last < app->layout.key_count && app->layout.keys[last].show_popup) {
            popup = last;
        }
    }
    app->active_popup_key = popup;
    app->needs_redraw = true;
}

static void execute_key_commit(osk_app *app, int32_t key_idx) {
    if (key_idx < 0 || key_idx >= app->layout.key_count) return;
    const am62_osk_key *k = &app->layout.keys[key_idx];

    switch (k->action) {
        case OSK_KEY_TEXT:
            emit_text(app, k->text);
            if (app->state.shift_mode == OSK_SHIFT_ONCE) {
                am62_osk_state_after_text_key(&app->state);
                rebuild_layout(app);
            }
            break;
        case OSK_KEY_SPACE:
            emit_text(app, " ");
            break;
        case OSK_KEY_SHIFT:
            am62_osk_state_handle_shift(&app->state, now_monotonic_ms());
            rebuild_layout(app);
            break;
        case OSK_KEY_SWITCH_LAYOUT:
            am62_osk_state_switch_layout(&app->state, k->target_layout);
            rebuild_layout(app);
            break;
        case OSK_KEY_ENTER:
            emit_vk_key(app, k->evdev_code, 0);
            break;
        case OSK_KEY_HIDE:
            app_hide(app);
            break;
        case OSK_KEY_BACKSPACE:
        case OSK_KEY_LEFT:
        case OSK_KEY_RIGHT:
            /* Already emitted immediately on key-down + timerfd repeat */
            break;
    }
}

static void on_key_press_begin(osk_app *app, int32_t key_idx) {
    if (key_idx < 0 || key_idx >= app->layout.key_count) return;
    const am62_osk_key *k = &app->layout.keys[key_idx];
    if (k->repeatable && k->evdev_code != 0) {
        emit_vk_key(app, k->evdev_code, 0);
        repeat_start(app, k->evdev_code);
    }
}

/* wl_touch callbacks (10-slot multi-touch rollover) */
static void touch_down(void *data, struct wl_touch *wl_touch, uint32_t serial,
                       uint32_t time_ms, struct wl_surface *surface,
                       int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)wl_touch; (void)serial; (void)time_ms;
    osk_app *app = (osk_app *)data;
    if (surface != app->surface) return;

    int32_t px = wl_fixed_to_int(x);
    int32_t py = wl_fixed_to_int(y);
    int32_t key = am62_osk_hit_test(&app->layout, px, py);
    if (key < 0) return;

    for (int i = 0; i < OSK_MAX_TOUCH_SLOTS; ++i) {
        if (!app->slots[i].active) {
            app->slots[i].active = true;
            app->slots[i].id = id;
            app->slots[i].x = px;
            app->slots[i].y = py;
            app->slots[i].key_idx = key;
            on_key_press_begin(app, key);
            recompute_pressed_state(app, key);
            app_render_frame(app);
            break;
        }
    }
}

static void touch_up(void *data, struct wl_touch *wl_touch, uint32_t serial,
                     uint32_t time_ms, int32_t id) {
    (void)wl_touch; (void)serial; (void)time_ms;
    osk_app *app = (osk_app *)data;

    for (int i = 0; i < OSK_MAX_TOUCH_SLOTS; ++i) {
        if (app->slots[i].active && app->slots[i].id == id) {
            int32_t key = app->slots[i].key_idx;
            app->slots[i].active = false;
            app->slots[i].key_idx = -1;
            repeat_stop(app);
            execute_key_commit(app, key);
            recompute_pressed_state(app, -1);
            app_render_frame(app);
            break;
        }
    }
}

static void touch_motion(void *data, struct wl_touch *wl_touch, uint32_t time_ms,
                         int32_t id, wl_fixed_t x, wl_fixed_t y) {
    (void)wl_touch; (void)time_ms;
    osk_app *app = (osk_app *)data;
    int32_t px = wl_fixed_to_int(x);
    int32_t py = wl_fixed_to_int(y);

    for (int i = 0; i < OSK_MAX_TOUCH_SLOTS; ++i) {
        if (app->slots[i].active && app->slots[i].id == id) {
            int32_t key = am62_osk_hit_test(&app->layout, px, py);
            if (key != app->slots[i].key_idx) {
                repeat_stop(app);
                app->slots[i].key_idx = key;
                recompute_pressed_state(app, key);
                app_render_frame(app);
            }
            break;
        }
    }
}

static void touch_frame(void *data, struct wl_touch *wl_touch) {
    (void)data; (void)wl_touch;
}

static void touch_cancel(void *data, struct wl_touch *wl_touch) {
    (void)wl_touch;
    osk_app *app = (osk_app *)data;
    repeat_stop(app);
    for (int i = 0; i < OSK_MAX_TOUCH_SLOTS; ++i) {
        app->slots[i].active = false;
        app->slots[i].key_idx = -1;
    }
    recompute_pressed_state(app, -1);
    app_render_frame(app);
}

static void touch_shape(void *data, struct wl_touch *t, int32_t id, wl_fixed_t maj, wl_fixed_t min) {
    (void)data; (void)t; (void)id; (void)maj; (void)min;
}

static void touch_orientation(void *data, struct wl_touch *t, int32_t id, wl_fixed_t ori) {
    (void)data; (void)t; (void)id; (void)ori;
}

static const struct wl_touch_listener g_touch_listener = {
    .down = touch_down,
    .up = touch_up,
    .motion = touch_motion,
    .frame = touch_frame,
    .cancel = touch_cancel,
    .shape = touch_shape,
    .orientation = touch_orientation,
};

/* wl_pointer callbacks (desktop / Weston mouse testing) */
static void ptr_enter(void *data, struct wl_pointer *p, uint32_t serial,
                      struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    (void)p; (void)serial; (void)surface;
    osk_app *app = (osk_app *)data;
    app->ptr_x = wl_fixed_to_int(sx);
    app->ptr_y = wl_fixed_to_int(sy);
}

static void ptr_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    (void)p; (void)serial; (void)s;
    osk_app *app = (osk_app *)data;
    if (app->ptr_down) {
        app->ptr_down = false;
        app->ptr_key_idx = -1;
        repeat_stop(app);
        recompute_pressed_state(app, -1);
        app_render_frame(app);
    }
}

static void ptr_motion(void *data, struct wl_pointer *p, uint32_t time_ms,
                       wl_fixed_t sx, wl_fixed_t sy) {
    (void)p; (void)time_ms;
    osk_app *app = (osk_app *)data;
    app->ptr_x = wl_fixed_to_int(sx);
    app->ptr_y = wl_fixed_to_int(sy);
    if (app->ptr_down) {
        int32_t key = am62_osk_hit_test(&app->layout, app->ptr_x, app->ptr_y);
        if (key != app->ptr_key_idx) {
            repeat_stop(app);
            app->ptr_key_idx = key;
            recompute_pressed_state(app, key);
            app_render_frame(app);
        }
    }
}

static void ptr_button(void *data, struct wl_pointer *p, uint32_t serial,
                       uint32_t time_ms, uint32_t button, uint32_t state) {
    (void)p; (void)serial; (void)time_ms;
    osk_app *app = (osk_app *)data;
    if (button != 272u) return; /* BTN_LEFT */

    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        int32_t key = am62_osk_hit_test(&app->layout, app->ptr_x, app->ptr_y);
        if (key >= 0) {
            app->ptr_down = true;
            app->ptr_key_idx = key;
            on_key_press_begin(app, key);
            recompute_pressed_state(app, key);
            app_render_frame(app);
        }
    } else if (state == WL_POINTER_BUTTON_STATE_RELEASED && app->ptr_down) {
        int32_t key = app->ptr_key_idx;
        app->ptr_down = false;
        app->ptr_key_idx = -1;
        repeat_stop(app);
        execute_key_commit(app, key);
        recompute_pressed_state(app, -1);
        app_render_frame(app);
    }
}

static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)d; (void)p; (void)t; (void)a; (void)v;
}
static void ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void ptr_axis_src(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void ptr_axis_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t disc) { (void)d; (void)p; (void)a; (void)disc; }

static const struct wl_pointer_listener g_pointer_listener = {
    .enter = ptr_enter,
    .leave = ptr_leave,
    .motion = ptr_motion,
    .button = ptr_button,
    .axis = ptr_axis,
    .frame = ptr_frame,
    .axis_source = ptr_axis_src,
    .axis_stop = ptr_axis_stop,
    .axis_discrete = ptr_axis_disc,
};

/* ==========================================================================
 * input-method-unstable-v2 Listener (Strict Double-Buffered done())
 * ========================================================================== */
static void im_activate(void *data, struct zwp_input_method_v2 *im) {
    (void)im;
    osk_app *app = (osk_app *)data;
    app->pending_active = true;
}

static void im_deactivate(void *data, struct zwp_input_method_v2 *im) {
    (void)im;
    osk_app *app = (osk_app *)data;
    app->pending_active = false;
}

static void im_surrounding_text(void *data, struct zwp_input_method_v2 *im,
                                const char *text, uint32_t cursor, uint32_t anchor) {
    (void)data; (void)im; (void)text; (void)cursor; (void)anchor;
}

static void im_text_change_cause(void *data, struct zwp_input_method_v2 *im, uint32_t cause) {
    (void)data; (void)im; (void)cause;
}

static void im_content_type(void *data, struct zwp_input_method_v2 *im,
                            uint32_t hint, uint32_t purpose) {
    (void)im;
    osk_app *app = (osk_app *)data;
    app->pending_hint = hint;
    app->pending_purpose = purpose;
}

static void im_done(void *data, struct zwp_input_method_v2 *im) {
    (void)im;
    osk_app *app = (osk_app *)data;
    app->im_serial++;
    app->im_active = app->pending_active;

    if (app->im_active) {
        am62_osk_layout_id target = OSK_LAYOUT_LOWER;
        bool suppress = false;
        switch (app->pending_purpose) {
            case IM_PURPOSE_URL:
            case IM_PURPOSE_EMAIL:
                target = OSK_LAYOUT_URL;
                break;
            case IM_PURPOSE_DIGITS:
            case IM_PURPOSE_NUMBER:
            case IM_PURPOSE_PHONE:
                target = OSK_LAYOUT_NUMPAD;
                break;
            case IM_PURPOSE_PIN:
                target = OSK_LAYOUT_NUMPAD;
                suppress = true;
                break;
            case IM_PURPOSE_PASSWORD:
                target = OSK_LAYOUT_LOWER;
                suppress = true;
                break;
            default:
                target = OSK_LAYOUT_LOWER;
                break;
        }
        am62_osk_state_set_mode(&app->state, target, suppress);
        app_show(app);
    } else {
        app_hide(app);
    }
}

static void im_unavailable(void *data, struct zwp_input_method_v2 *im) {
    (void)im;
    osk_app *app = (osk_app *)data;
    app->im_active = false;
}

static const struct zwp_input_method_v2_listener g_im_listener = {
    .activate = im_activate,
    .deactivate = im_deactivate,
    .surrounding_text = im_surrounding_text,
    .text_change_cause = im_text_change_cause,
    .content_type = im_content_type,
    .done = im_done,
    .unavailable = im_unavailable,
};

/* ==========================================================================
 * Seat, Output & Registry Listeners
 * ========================================================================== */
static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    osk_app *app = (osk_app *)data;

    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !app->touch) {
        app->touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(app->touch, &g_touch_listener, app);
    } else if (!(caps & WL_SEAT_CAPABILITY_TOUCH) && app->touch) {
        wl_touch_destroy(app->touch);
        app->touch = NULL;
    }

    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !app->pointer) {
        app->pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(app->pointer, &g_pointer_listener, app);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && app->pointer) {
        wl_pointer_destroy(app->pointer);
        app->pointer = NULL;
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener g_seat_listener = {
    .capabilities = seat_capabilities,
    .name = seat_name,
};

static void output_geometry(void *d, struct wl_output *o, int32_t x, int32_t y,
                            int32_t pw, int32_t ph, int32_t sp,
                            const char *mk, const char *md, int32_t tr) {
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph;
    (void)sp; (void)mk; (void)md; (void)tr;
}

static void output_mode(void *data, struct wl_output *o, uint32_t flags,
                        int32_t width, int32_t height, int32_t refresh) {
    (void)o; (void)refresh;
    osk_app *app = (osk_app *)data;
    if ((flags & WL_OUTPUT_MODE_CURRENT) && width > 0 && height > 0) {
        app->out_w = width;
        app->out_h = height;
    }
}

static void output_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void output_scale(void *d, struct wl_output *o, int32_t factor) { (void)d; (void)o; (void)factor; }

static const struct wl_output_listener g_output_listener = {
    .geometry = output_geometry,
    .mode = output_mode,
    .done = output_done,
    .scale = output_scale,
};

static void reg_global(void *data, struct wl_registry *reg, uint32_t name,
                       const char *iface, uint32_t ver) {
    osk_app *app = (osk_app *)data;
    if (strcmp(iface, wl_compositor_interface.name) == 0) {
        uint32_t v = ver < 4 ? ver : 4;
        app->compositor = wl_registry_bind(reg, name, &wl_compositor_interface, v);
    } else if (strcmp(iface, wl_shm_interface.name) == 0) {
        app->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0 && !app->seat) {
        uint32_t v = ver < 5 ? ver : 5;
        app->seat = wl_registry_bind(reg, name, &wl_seat_interface, v);
        wl_seat_add_listener(app->seat, &g_seat_listener, app);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && !app->output) {
        uint32_t v = ver < 2 ? ver : 2;
        app->output = wl_registry_bind(reg, name, &wl_output_interface, v);
        wl_output_add_listener(app->output, &g_output_listener, app);
    } else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0) {
        uint32_t v = ver < 4 ? ver : 4;
        app->layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, v);
    } else if (strcmp(iface, zwp_input_method_manager_v2_interface.name) == 0) {
        app->im_mgr = wl_registry_bind(reg, name, &zwp_input_method_manager_v2_interface, 1);
    } else if (strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name) == 0) {
        app->vk_mgr = wl_registry_bind(reg, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
    }
}

static void reg_remove(void *d, struct wl_registry *r, uint32_t n) {
    (void)d; (void)r; (void)n;
}

static const struct wl_registry_listener g_reg_listener = {
    .global = reg_global,
    .global_remove = reg_remove,
};

/* ==========================================================================
 * Loopback HTTP/1.1 Trigger Server (127.0.0.1:47291)
 * ========================================================================== */
static int setup_http_server(uint16_t port) {
    if (port == 0) return -1;
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* Strictly 127.0.0.1 */
    addr.sin_port = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(fd, 8) < 0) {
        fprintf(stderr, "am62-osk: HTTP bind 127.0.0.1:%u failed: %s\n",
                (unsigned)port, strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static int find_content_length(const char *headers, size_t hdr_len) {
    const char *p = headers;
    const char *end = headers + hdr_len;
    while (p < end) {
        if ((size_t)(end - p) >= 15 && strncasecmp(p, "Content-Length:", 15) == 0) {
            const char *v = p + 15;
            while (v < end && (*v == ' ' || *v == '\t')) ++v;
            int len = atoi(v);
            return len > 0 ? len : 0;
        }
        const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
        if (!nl) break;
        p = nl + 1;
    }
    return 0;
}

static void handle_http_client(osk_app *app) {
    for (;;) {
        int cfd = accept4(app->http_fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            break;
        }

        /* Read full HTTP request (headers + optional POST body) with short non-blocking budget */
        char buf[2048];
        size_t total = 0;
        for (int tries = 0; tries < 4 && total < sizeof(buf) - 1; ++tries) {
            ssize_t n = recv(cfd, buf + total, sizeof(buf) - 1 - total, 0);
            if (n > 0) {
                total += (size_t)n;
                buf[total] = '\0';
                const char *hdr_end = strstr(buf, "\r\n\r\n");
                if (hdr_end) {
                    size_t hdr_bytes = (size_t)(hdr_end - buf) + 4u;
                    int clen = find_content_length(buf, hdr_bytes);
                    if (total >= hdr_bytes + (size_t)clen) break;
                }
            } else if (n == 0) {
                break;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd = { .fd = cfd, .events = POLLIN, .revents = 0 };
                if (poll(&pfd, 1, 15) <= 0) break;
            } else {
                break;
            }
        }

        const char *resp_preflight =
            "HTTP/1.1 204 No Content\r\n"
            "Access-Control-Allow-Origin: *\r\n"
            "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
            "Access-Control-Allow-Headers: Content-Type\r\n"
            "Access-Control-Max-Age: 86400\r\n"
            "Connection: close\r\n\r\n";
        const char *resp_ok =
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: application/json\r\n"
            "Access-Control-Allow-Origin: *\r\n"
            "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
            "Access-Control-Allow-Headers: Content-Type\r\n"
            "Connection: close\r\n"
            "Content-Length: 11\r\n\r\n"
            "{\"ok\":true}";
        const char *resp_bad =
            "HTTP/1.1 404 Not Found\r\n"
            "Content-Type: text/plain\r\n"
            "Access-Control-Allow-Origin: *\r\n"
            "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
            "Access-Control-Allow-Headers: Content-Type\r\n"
            "Connection: close\r\n"
            "Content-Length: 9\r\n\r\n"
            "Not Found";

        if (total > 0) {
            buf[total] = '\0';
            am62_osk_http_cmd cmd;
            if (am62_osk_parse_http_request(buf, &cmd) && cmd.valid) {
                if (cmd.is_preflight) {
                    (void)send(cfd, resp_preflight, strlen(resp_preflight), MSG_NOSIGNAL);
                } else {
                    if (cmd.has_layout) {
                        am62_osk_state_set_mode(&app->state, cmd.layout, cmd.suppress_popup);
                    } else if (cmd.suppress_popup) {
                        app->state.suppress_popup = true;
                    }

                    if (cmd.show_action == 1) {
                        app_show(app);
                    } else if (cmd.show_action == 0) {
                        app_hide(app);
                    } else if (cmd.show_action == 2) {
                        if (app->state.visible) app_hide(app);
                        else app_show(app);
                    } else if (cmd.has_layout && app->state.visible) {
                        rebuild_layout(app);
                        app_render_frame(app);
                    }
                    (void)send(cfd, resp_ok, strlen(resp_ok), MSG_NOSIGNAL);
                }
            } else {
                (void)send(cfd, resp_bad, strlen(resp_bad), MSG_NOSIGNAL);
            }
        }
        close(cfd);
    }
}

/* ==========================================================================
 * Main Wayland Event Loop
 * ========================================================================== */
int am62_osk_wayland_run(const am62_osk_daemon_cfg *cfg) {
    osk_app app;
    memset(&app, 0, sizeof(app));
    app.out_w = (cfg && cfg->fallback_w > 0) ? cfg->fallback_w : 1280;
    app.out_h = (cfg && cfg->fallback_h > 0) ? cfg->fallback_h : 720;
    app.repeat_fd = -1;
    app.http_fd = -1;
    app.active_popup_key = -1;
    app.ptr_key_idx = -1;
    app.running = true;

    am62_osk_state_init(&app.state);
    if (cfg) {
        am62_osk_state_set_mode(&app.state, cfg->initial_layout, false);
    }

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);
    signal(SIGPIPE, SIG_IGN);

    app.renderer = am62_osk_renderer_create(cfg ? cfg->font_path : NULL,
                                            cfg ? cfg->allow_freetype : true);
    if (!app.renderer) {
        fprintf(stderr, "am62-osk: failed to initialize renderer\n");
        return 1;
    }

    app.display = wl_display_connect(NULL);
    if (!app.display) {
        fprintf(stderr, "am62-osk: failed to connect to Wayland display\n");
        am62_osk_renderer_destroy(app.renderer);
        return 1;
    }

    app.registry = wl_display_get_registry(app.display);
    wl_registry_add_listener(app.registry, &g_reg_listener, &app);
    wl_display_roundtrip(app.display);
    wl_display_roundtrip(app.display); /* Receive wl_output mode & seat caps */

    if (!app.compositor || !app.shm || !app.layer_shell) {
        fprintf(stderr, "am62-osk: missing required Wayland globals (compositor/shm/wlr-layer-shell)\n");
        wl_display_disconnect(app.display);
        am62_osk_renderer_destroy(app.renderer);
        return 1;
    }

    if (app.seat && app.im_mgr) {
        app.im = zwp_input_method_manager_v2_get_input_method(app.im_mgr, app.seat);
        zwp_input_method_v2_add_listener(app.im, &g_im_listener, &app);
    }
    if (app.seat && app.vk_mgr) {
        app.vk = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(app.vk_mgr, app.seat);
        vk_upload_keymap(&app);
    }

    app.repeat_fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    app.http_fd = setup_http_server(cfg ? cfg->http_port : 47291u);

    rebuild_layout(&app);
    if (cfg && cfg->start_visible) {
        app_show(&app);
    }

    wl_display_flush(app.display);

    int wl_fd = wl_display_get_fd(app.display);

    while (app.running && !g_stop_flag) {
        while (wl_display_prepare_read(app.display) != 0) {
            wl_display_dispatch_pending(app.display);
        }
        wl_display_flush(app.display);

        struct pollfd fds[3];
        nfds_t nfds = 0;

        fds[nfds].fd = wl_fd;
        fds[nfds].events = POLLIN;
        fds[nfds].revents = 0;
        nfds++;

        int idx_repeat = -1;
        if (app.repeat_fd >= 0) {
            idx_repeat = (int)nfds;
            fds[nfds].fd = app.repeat_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }

        int idx_http = -1;
        if (app.http_fd >= 0) {
            idx_http = (int)nfds;
            fds[nfds].fd = app.http_fd;
            fds[nfds].events = POLLIN;
            fds[nfds].revents = 0;
            nfds++;
        }

        int ret = poll(fds, nfds, -1);
        if (ret < 0) {
            wl_display_cancel_read(app.display);
            if (errno == EINTR) continue;
            break;
        }

        if (fds[0].revents & (POLLERR | POLLHUP)) {
            wl_display_cancel_read(app.display);
            break;
        }
        if (fds[0].revents & POLLIN) {
            if (wl_display_read_events(app.display) < 0) break;
            wl_display_dispatch_pending(app.display);
        } else {
            wl_display_cancel_read(app.display);
        }

        if (idx_repeat >= 0 && (fds[idx_repeat].revents & POLLIN)) {
            uint64_t exp = 0;
            if (read(app.repeat_fd, &exp, sizeof(exp)) == (ssize_t)sizeof(exp)) {
                if (app.repeat_active && app.repeat_evdev_code != 0) {
                    emit_vk_key(&app, app.repeat_evdev_code, 0);
                }
            }
        }

        if (idx_http >= 0 && (fds[idx_http].revents & POLLIN)) {
            handle_http_client(&app);
        }
    }

    reclaim_shm_buffers(&app);
    unmap_surface(&app);
    if (app.repeat_fd >= 0) close(app.repeat_fd);
    if (app.http_fd >= 0) close(app.http_fd);
    if (app.vk) zwp_virtual_keyboard_v1_destroy(app.vk);
    if (app.vk_mgr) zwp_virtual_keyboard_manager_v1_destroy(app.vk_mgr);
    if (app.im) zwp_input_method_v2_destroy(app.im);
    if (app.im_mgr) zwp_input_method_manager_v2_destroy(app.im_mgr);
    if (app.layer_shell) zwlr_layer_shell_v1_destroy(app.layer_shell);
    if (app.touch) wl_touch_destroy(app.touch);
    if (app.pointer) wl_pointer_destroy(app.pointer);
    if (app.seat) wl_seat_destroy(app.seat);
    if (app.output) wl_output_destroy(app.output);
    if (app.shm) wl_shm_destroy(app.shm);
    if (app.compositor) wl_compositor_destroy(app.compositor);
    if (app.registry) wl_registry_destroy(app.registry);
    if (app.display) wl_display_disconnect(app.display);
    am62_osk_renderer_destroy(app.renderer);
    return 0;
}

#endif /* HAVE_WAYLAND */
