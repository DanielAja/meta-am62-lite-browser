/*
 * am62-osk — Ultra-Lightweight C11 Wayland On-Screen Keyboard
 * Adaptive layout geometry, zero-dead-zone hit-testing, and state machine.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_OSK_LAYOUT_H
#define AM62_OSK_LAYOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define AM62_OSK_MAX_KEYS         48
#define AM62_OSK_MAX_ROWS          4
#define AM62_OSK_ANIM_DURATION_MS 170.0f
#define AM62_OSK_DOUBLE_TAP_MS    400u

typedef enum {
    OSK_LAYOUT_LOWER = 0,
    OSK_LAYOUT_UPPER,
    OSK_LAYOUT_SYMBOLS,
    OSK_LAYOUT_EXT_SYMBOLS,
    OSK_LAYOUT_URL,
    OSK_LAYOUT_NUMPAD,
    OSK_LAYOUT_COUNT
} am62_osk_layout_id;

typedef enum {
    OSK_KEY_TEXT = 0,       /* Regular printable character or string (e.g. ".com") */
    OSK_KEY_SHIFT,          /* Shift / Caps Lock */
    OSK_KEY_BACKSPACE,      /* Backspace (repeatable) */
    OSK_KEY_ENTER,          /* Return / Go */
    OSK_KEY_SPACE,          /* Spacebar */
    OSK_KEY_LEFT,           /* Left arrow (repeatable) */
    OSK_KEY_RIGHT,          /* Right arrow (repeatable) */
    OSK_KEY_SWITCH_LAYOUT,  /* Switch to target_layout */
    OSK_KEY_HIDE            /* Dismiss keyboard */
} am62_osk_key_action;

typedef enum {
    OSK_STYLE_REGULAR = 0,
    OSK_STYLE_MODIFIER,
    OSK_STYLE_ACCENT,
    OSK_STYLE_SPACE
} am62_osk_key_style;

typedef enum {
    OSK_ICON_NONE = 0,
    OSK_ICON_SHIFT,
    OSK_ICON_BACKSPACE,
    OSK_ICON_ENTER,
    OSK_ICON_LEFT,
    OSK_ICON_RIGHT,
    OSK_ICON_HIDE
} am62_osk_icon;

typedef enum {
    OSK_SHIFT_OFF = 0,
    OSK_SHIFT_ONCE,
    OSK_SHIFT_LOCKED
} am62_osk_shift_mode;

typedef struct {
    int32_t x;
    int32_t y;
    int32_t w;
    int32_t h;
} am62_osk_rect;

typedef struct {
    char label[16];              /* Display label (UTF-8) */
    char text[16];               /* Commit text (UTF-8) */
    am62_osk_key_action action;
    am62_osk_key_style style;
    am62_osk_icon icon;
    am62_osk_layout_id target_layout;
    uint32_t evdev_code;         /* Optional direct Linux evdev keycode */
    uint8_t row;
    bool repeatable;
    bool show_popup;             /* True for printable character keys */
    am62_osk_rect vis;           /* Visual rounded keycap rectangle */
    am62_osk_rect hit;           /* Expanded zero-dead-zone hitbox */
} am62_osk_key;

typedef struct {
    am62_osk_layout_id id;
    int32_t screen_w;
    int32_t screen_h;
    int32_t surface_w;           /* Full Wayland surface width */
    int32_t surface_h;           /* popup_headroom + tray_h */
    int32_t popup_headroom;      /* Transparent top strip for callout popups */
    int32_t tray_y;              /* == popup_headroom */
    int32_t tray_h;              /* Solid keyboard tray height */
    int32_t key_h;               /* Uniform keycap height in this layout */
    int32_t gap_x;
    int32_t gap_y;
    int32_t corner_radius;
    int32_t key_count;
    am62_osk_key keys[AM62_OSK_MAX_KEYS];
} am62_osk_layout;

typedef struct {
    am62_osk_layout_id active_layout;
    am62_osk_layout_id base_alpha_layout; /* LOWER or URL when returning from symbols */
    am62_osk_shift_mode shift_mode;
    uint64_t last_shift_ms;
    bool suppress_popup;                  /* True on password/PIN fields */
    bool visible;
} am62_osk_state;

typedef struct {
    bool valid;
    bool is_preflight;                    /* True for CORS OPTIONS preflight request */
    int show_action;                      /* -1 = unchanged, 0 = hide, 1 = show, 2 = toggle */
    bool has_layout;
    am62_osk_layout_id layout;
    bool suppress_popup;
} am62_osk_http_cmd;

/* Compute adaptive layout geometry for given display dimensions and layout ID. */
void am62_osk_layout_compute(am62_osk_layout *out,
                             int32_t screen_w,
                             int32_t screen_h,
                             am62_osk_layout_id id);

/* Zero-dead-zone hit-test in surface coordinates (returns -1 if in popup headroom or OOB). */
int32_t am62_osk_hit_test(const am62_osk_layout *layout, int32_t x, int32_t y);

/* Compute the magnified callout popup rectangle for a key (clamped inside surface). */
am62_osk_rect am62_osk_popup_rect(const am62_osk_layout *layout, int32_t key_idx);

/* 60 fps cubic ease-out animation curve: 1 - (1 - t)^3 over duration_ms. */
float am62_osk_anim_eval(float elapsed_ms, float duration_ms);

/* Keyboard logical state machine helpers. */
void am62_osk_state_init(am62_osk_state *st);
void am62_osk_state_set_mode(am62_osk_state *st,
                             am62_osk_layout_id layout,
                             bool suppress_popup);
void am62_osk_state_handle_shift(am62_osk_state *st, uint64_t now_ms);
void am62_osk_state_after_text_key(am62_osk_state *st);
void am62_osk_state_switch_layout(am62_osk_state *st, am62_osk_layout_id target);

/* Layout name parsing & formatting. */
const char *am62_osk_layout_name(am62_osk_layout_id id);
bool am62_osk_layout_from_name(const char *name,
                               am62_osk_layout_id *out_id,
                               bool *out_suppress_popup);

/* Parse HTTP trigger request line (e.g. "GET /osk?show=1&mode=url HTTP/1.1"). */
bool am62_osk_parse_http_request(const char *req, am62_osk_http_cmd *out_cmd);

#ifdef __cplusplus
}
#endif

#endif /* AM62_OSK_LAYOUT_H */
