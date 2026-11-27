/*
 * am62-osk — Adaptive Layout Geometry, Zero-Dead-Zone Hit-Testing,
 * Animation Curve, State Machine, and HTTP Trigger Parser.
 *
 * SPDX-License-Identifier: MIT
 */

#include "am62_osk_layout.h"

#include <ctype.h>
#include <math.h>
#include <string.h>

/* Evdev keycode constants for special keys (matches linux/input-event-codes.h) */
#define OSK_EVDEV_BACKSPACE 14u
#define OSK_EVDEV_ENTER     28u
#define OSK_EVDEV_SPACE     57u
#define OSK_EVDEV_LEFT     105u
#define OSK_EVDEV_RIGHT    106u

typedef struct {
    const char *label;
    const char *text;
    float weight;
    am62_osk_key_action action;
    am62_osk_key_style style;
    am62_osk_icon icon;
    am62_osk_layout_id target_layout;
    uint32_t evdev_code;
    bool repeatable;
    bool show_popup;
} key_spec;

typedef struct {
    const key_spec *keys;
    int32_t count;
    float side_inset_units; /* Centered row inset (e.g. 0.5u on QWERTY home row) */
} row_spec;

#define K_CHAR(s) \
    { (s), (s), 1.0f, OSK_KEY_TEXT, OSK_STYLE_REGULAR, OSK_ICON_NONE, OSK_LAYOUT_LOWER, 0u, false, true }

#define K_CHAR_W(s, w) \
    { (s), (s), (w), OSK_KEY_TEXT, OSK_STYLE_REGULAR, OSK_ICON_NONE, OSK_LAYOUT_LOWER, 0u, false, true }

#define K_MOD_TEXT(lbl, txt, w) \
    { (lbl), (txt), (w), OSK_KEY_TEXT, OSK_STYLE_MODIFIER, OSK_ICON_NONE, OSK_LAYOUT_LOWER, 0u, false, true }

#define K_SHIFT(w) \
    { "", "", (w), OSK_KEY_SHIFT, OSK_STYLE_MODIFIER, OSK_ICON_SHIFT, OSK_LAYOUT_LOWER, 0u, false, false }

#define K_BKSP(w) \
    { "", "", (w), OSK_KEY_BACKSPACE, OSK_STYLE_MODIFIER, OSK_ICON_BACKSPACE, OSK_LAYOUT_LOWER, OSK_EVDEV_BACKSPACE, true, false }

#define K_ENTER(lbl, w) \
    { (lbl), "\n", (w), OSK_KEY_ENTER, OSK_STYLE_ACCENT, OSK_ICON_ENTER, OSK_LAYOUT_LOWER, OSK_EVDEV_ENTER, false, false }

#define K_SPACE(w) \
    { "space", " ", (w), OSK_KEY_SPACE, OSK_STYLE_SPACE, OSK_ICON_NONE, OSK_LAYOUT_LOWER, OSK_EVDEV_SPACE, false, false }

#define K_LEFT(w) \
    { "", "", (w), OSK_KEY_LEFT, OSK_STYLE_MODIFIER, OSK_ICON_LEFT, OSK_LAYOUT_LOWER, OSK_EVDEV_LEFT, true, false }

#define K_RIGHT(w) \
    { "", "", (w), OSK_KEY_RIGHT, OSK_STYLE_MODIFIER, OSK_ICON_RIGHT, OSK_LAYOUT_LOWER, OSK_EVDEV_RIGHT, true, false }

#define K_SWITCH(lbl, tgt, w) \
    { (lbl), "", (w), OSK_KEY_SWITCH_LAYOUT, OSK_STYLE_MODIFIER, OSK_ICON_NONE, (tgt), 0u, false, false }

#define K_HIDE(w) \
    { "", "", (w), OSK_KEY_HIDE, OSK_STYLE_MODIFIER, OSK_ICON_HIDE, OSK_LAYOUT_LOWER, 0u, false, false }

/* --------------------------------------------------------------------------
 * 1. OSK_LAYOUT_LOWER (QWERTY lowercase)
 * -------------------------------------------------------------------------- */
static const key_spec lower_r0[] = {
    K_CHAR("q"), K_CHAR("w"), K_CHAR("e"), K_CHAR("r"), K_CHAR("t"),
    K_CHAR("y"), K_CHAR("u"), K_CHAR("i"), K_CHAR("o"), K_CHAR("p")
};
static const key_spec lower_r1[] = {
    K_CHAR("a"), K_CHAR("s"), K_CHAR("d"), K_CHAR("f"), K_CHAR("g"),
    K_CHAR("h"), K_CHAR("j"), K_CHAR("k"), K_CHAR("l")
};
static const key_spec lower_r2[] = {
    K_SHIFT(1.5f),
    K_CHAR("z"), K_CHAR("x"), K_CHAR("c"), K_CHAR("v"), K_CHAR("b"), K_CHAR("n"), K_CHAR("m"),
    K_BKSP(1.5f)
};
static const key_spec lower_r3[] = {
    K_SWITCH("?123", OSK_LAYOUT_SYMBOLS, 1.20f),
    K_MOD_TEXT(",", ",", 0.75f),
    K_SPACE(3.15f),
    K_MOD_TEXT(".", ".", 0.75f),
    K_LEFT(0.85f),
    K_RIGHT(0.85f),
    K_ENTER("", 1.45f),
    K_HIDE(1.00f)
};
static const row_spec layout_lower_rows[4] = {
    { lower_r0, 10, 0.0f },
    { lower_r1,  9, 0.5f },
    { lower_r2,  9, 0.0f },
    { lower_r3,  8, 0.0f }
};

/* --------------------------------------------------------------------------
 * 2. OSK_LAYOUT_UPPER (QWERTY uppercase)
 * -------------------------------------------------------------------------- */
static const key_spec upper_r0[] = {
    K_CHAR("Q"), K_CHAR("W"), K_CHAR("E"), K_CHAR("R"), K_CHAR("T"),
    K_CHAR("Y"), K_CHAR("U"), K_CHAR("I"), K_CHAR("O"), K_CHAR("P")
};
static const key_spec upper_r1[] = {
    K_CHAR("A"), K_CHAR("S"), K_CHAR("D"), K_CHAR("F"), K_CHAR("G"),
    K_CHAR("H"), K_CHAR("J"), K_CHAR("K"), K_CHAR("L")
};
static const key_spec upper_r2[] = {
    K_SHIFT(1.5f),
    K_CHAR("Z"), K_CHAR("X"), K_CHAR("C"), K_CHAR("V"), K_CHAR("B"), K_CHAR("N"), K_CHAR("M"),
    K_BKSP(1.5f)
};
static const row_spec layout_upper_rows[4] = {
    { upper_r0, 10, 0.0f },
    { upper_r1,  9, 0.5f },
    { upper_r2,  9, 0.0f },
    { lower_r3,  8, 0.0f }
};

/* --------------------------------------------------------------------------
 * 3. OSK_LAYOUT_SYMBOLS (1-0, @#$%&-+(), *"':;!?, #+=, ABC, ...)
 * -------------------------------------------------------------------------- */
static const key_spec sym_r0[] = {
    K_CHAR("1"), K_CHAR("2"), K_CHAR("3"), K_CHAR("4"), K_CHAR("5"),
    K_CHAR("6"), K_CHAR("7"), K_CHAR("8"), K_CHAR("9"), K_CHAR("0")
};
static const key_spec sym_r1[] = {
    K_CHAR("@"), K_CHAR("#"), K_CHAR("$"), K_CHAR("%"), K_CHAR("&"),
    K_CHAR("-"), K_CHAR("+"), K_CHAR("("), K_CHAR(")")
};
static const key_spec sym_r2[] = {
    K_SWITCH("#+=", OSK_LAYOUT_EXT_SYMBOLS, 1.5f),
    K_CHAR("*"), K_CHAR("\""), K_CHAR("'"), K_CHAR(":"), K_CHAR(";"), K_CHAR("!"), K_CHAR("?"),
    K_BKSP(1.5f)
};
static const key_spec sym_r3[] = {
    K_SWITCH("ABC", OSK_LAYOUT_LOWER, 1.5f),
    K_SPACE(4.0f),
    K_LEFT(1.0f),
    K_RIGHT(1.0f),
    K_ENTER("", 1.5f),
    K_HIDE(1.0f)
};
static const row_spec layout_symbols_rows[4] = {
    { sym_r0, 10, 0.0f },
    { sym_r1,  9, 0.5f },
    { sym_r2,  9, 0.0f },
    { sym_r3,  6, 0.0f }
};

/* --------------------------------------------------------------------------
 * 4. OSK_LAYOUT_EXT_SYMBOLS (~`|•√π÷×¶∆, £¢€¥^°={}\, %©®™✓[]<>, 123, ABC, ...)
 * -------------------------------------------------------------------------- */
static const key_spec ext_r0[] = {
    K_CHAR("~"), K_CHAR("`"), K_CHAR("|"), K_CHAR("\xE2\x80\xA2"), K_CHAR("\xE2\x88\x9A"),
    K_CHAR("\xCF\x80"), K_CHAR("\xC3\xB7"), K_CHAR("\xC3\x97"), K_CHAR("\xC2\xB6"), K_CHAR("\xE2\x88\x86")
};
static const key_spec ext_r1[] = {
    K_CHAR("\xC2\xA3"), K_CHAR("\xC2\xA2"), K_CHAR("\xE2\x82\xAC"), K_CHAR("\xC2\xA5"), K_CHAR("^"),
    K_CHAR("\xC2\xB0"), K_CHAR("="), K_CHAR("{"), K_CHAR("}"), K_CHAR("\\")
};
static const key_spec ext_r2[] = {
    K_SWITCH("123", OSK_LAYOUT_SYMBOLS, 1.25f),
    K_CHAR("%"), K_CHAR("\xC2\xA9"), K_CHAR("\xC2\xAE"), K_CHAR("\xE2\x84\xA2"),
    K_CHAR("\xE2\x9C\x93"), K_CHAR("["), K_CHAR("]"), K_CHAR("<"), K_CHAR(">"),
    K_BKSP(1.25f)
};
static const row_spec layout_ext_symbols_rows[4] = {
    { ext_r0, 10, 0.0f },
    { ext_r1, 10, 0.0f },
    { ext_r2, 11, 0.0f },
    { sym_r3,  6, 0.0f }
};

/* --------------------------------------------------------------------------
 * 5. OSK_LAYOUT_URL (QWERTY + dedicated /, ., .com, @ bottom-row keys)
 * -------------------------------------------------------------------------- */
static const key_spec url_r3[] = {
    K_SWITCH("?123", OSK_LAYOUT_SYMBOLS, 1.20f),
    K_MOD_TEXT("/", "/", 0.85f),
    K_MOD_TEXT(".", ".", 0.85f),
    K_SPACE(2.30f),
    K_MOD_TEXT("@", "@", 0.90f),
    K_MOD_TEXT(".com", ".com", 1.35f),
    K_ENTER("", 1.55f),
    K_HIDE(1.00f)
};
static const row_spec layout_url_rows[4] = {
    { lower_r0, 10, 0.0f },
    { lower_r1,  9, 0.5f },
    { lower_r2,  9, 0.0f },
    { url_r3,    8, 0.0f }
};

/* --------------------------------------------------------------------------
 * 6. OSK_LAYOUT_NUMPAD (Oversized 3x4 keypad + ., -, Backspace, Enter, ABC, Hide)
 * -------------------------------------------------------------------------- */
static const key_spec num_r0[] = {
    K_CHAR_W("1", 1.0f), K_CHAR_W("2", 1.0f), K_CHAR_W("3", 1.0f), K_BKSP(1.15f)
};
static const key_spec num_r1[] = {
    K_CHAR_W("4", 1.0f), K_CHAR_W("5", 1.0f), K_CHAR_W("6", 1.0f), K_MOD_TEXT("-", "-", 1.15f)
};
static const key_spec num_r2[] = {
    K_CHAR_W("7", 1.0f), K_CHAR_W("8", 1.0f), K_CHAR_W("9", 1.0f), K_ENTER("", 1.15f)
};
static const key_spec num_r3[] = {
    K_SWITCH("ABC", OSK_LAYOUT_LOWER, 1.0f), K_CHAR_W("0", 1.0f), K_MOD_TEXT(".", ".", 1.0f), K_HIDE(1.15f)
};
static const row_spec layout_numpad_rows[4] = {
    { num_r0, 4, 0.0f },
    { num_r1, 4, 0.0f },
    { num_r2, 4, 0.0f },
    { num_r3, 4, 0.0f }
};

static const row_spec *get_rows_for_layout(am62_osk_layout_id id) {
    switch (id) {
        case OSK_LAYOUT_LOWER:       return layout_lower_rows;
        case OSK_LAYOUT_UPPER:       return layout_upper_rows;
        case OSK_LAYOUT_SYMBOLS:     return layout_symbols_rows;
        case OSK_LAYOUT_EXT_SYMBOLS: return layout_ext_symbols_rows;
        case OSK_LAYOUT_URL:         return layout_url_rows;
        case OSK_LAYOUT_NUMPAD:      return layout_numpad_rows;
        default:                     return layout_lower_rows;
    }
}

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void copy_str(char *dst, size_t dst_sz, const char *src) {
    if (dst_sz == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_sz) n = dst_sz - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

void am62_osk_layout_compute(am62_osk_layout *out,
                             int32_t screen_w,
                             int32_t screen_h,
                             am62_osk_layout_id id) {
    if (!out) return;
    memset(out, 0, sizeof(*out));

    if (screen_w < 320) screen_w = 320;
    if (screen_h < 240) screen_h = 240;
    if (id < 0 || id >= OSK_LAYOUT_COUNT) id = OSK_LAYOUT_LOWER;

    out->id = id;
    out->screen_w = screen_w;
    out->screen_h = screen_h;

    /* Adaptive spacing & touch target sizing:
     * 800x480  -> key_h = 48 (>= 46), popup_headroom = 48
     * 1024x600 -> key_h = 56 (>= 46), popup_headroom = 52
     * 1280x720 -> key_h = 66 (>= 60), popup_headroom = 60
     * 1920x1080 -> key_h = 84 (>= 60), popup_headroom = 64
     */
    int32_t gap_x = clamp_i32((int32_t)lroundf((float)screen_w * 0.0065f), 4, 10);
    int32_t gap_y = clamp_i32((int32_t)lroundf((float)screen_h * 0.0110f), 5, 10);
    int32_t pad_x = clamp_i32((int32_t)lroundf((float)screen_w * 0.0100f), 6, 16);
    int32_t pad_y = clamp_i32((int32_t)lroundf((float)screen_h * 0.0140f), 6, 14);

    int32_t key_h = (int32_t)lroundf((float)screen_h * 0.092f);
    if (screen_h >= 720 && key_h < 62) key_h = 62;
    else if (screen_h >= 480 && key_h < 48) key_h = 48;
    key_h = clamp_i32(key_h, 36, 86);

    int32_t popup_headroom = clamp_i32((int32_t)lroundf((float)key_h * 0.92f), 48, 64);
    int32_t tray_h = (AM62_OSK_MAX_ROWS * key_h) + ((AM62_OSK_MAX_ROWS - 1) * gap_y) + (2 * pad_y);

    out->surface_w = screen_w;
    out->surface_h = popup_headroom + tray_h;
    out->popup_headroom = popup_headroom;
    out->tray_y = popup_headroom;
    out->tray_h = tray_h;
    out->key_h = key_h;
    out->gap_x = gap_x;
    out->gap_y = gap_y;
    out->corner_radius = clamp_i32((int32_t)lroundf((float)key_h * 0.145f), 6, 12);

    /* Centered usable keyboard content width for ergonomic wide-screen & numpad proportions */
    int32_t content_w = screen_w - 2 * pad_x;
    if (id == OSK_LAYOUT_NUMPAD) {
        int32_t max_num_w = clamp_i32((int32_t)lroundf((float)screen_h * 1.15f), 520, 920);
        if (content_w > max_num_w) content_w = max_num_w;
    } else if (screen_w > 1440) {
        int32_t max_qwerty_w = 1440;
        if (content_w > max_qwerty_w) content_w = max_qwerty_w;
    }
    int32_t content_x0 = (screen_w - content_w) / 2;

    const row_spec *rows = get_rows_for_layout(id);
    int32_t k_idx = 0;

    for (int32_t r = 0; r < AM62_OSK_MAX_ROWS; ++r) {
        const row_spec *rs = &rows[r];
        float sum_w = 0.0f;
        for (int32_t i = 0; i < rs->count; ++i) {
            sum_w += rs->keys[i].weight;
        }
        float total_units = sum_w + 2.0f * rs->side_inset_units;
        int32_t total_gaps = (rs->count > 1) ? (rs->count - 1) * gap_x : 0;
        float unit_px = ((float)content_w - (float)total_gaps) / total_units;
        if (unit_px < 10.0f) unit_px = 10.0f;

        float row_vis_w = sum_w * unit_px + (float)total_gaps;
        float cur_x = (float)content_x0 + ((float)content_w - row_vis_w) * 0.5f;
        int32_t vis_y = out->tray_y + pad_y + r * (key_h + gap_y);

        /* Vertical hitbox bounds meet mid-gutter; top row extends to tray_y, bottom to surface_h */
        int32_t hit_y0 = (r == 0) ? out->tray_y : (vis_y - (gap_y / 2));
        int32_t hit_y1 = (r == AM62_OSK_MAX_ROWS - 1)
                       ? out->surface_h
                       : (vis_y + key_h + ((gap_y + 1) / 2));

        int32_t row_start_idx = k_idx;
        for (int32_t i = 0; i < rs->count && k_idx < AM62_OSK_MAX_KEYS; ++i) {
            const key_spec *ks = &rs->keys[i];
            am62_osk_key *k = &out->keys[k_idx++];

            copy_str(k->label, sizeof(k->label), ks->label);
            copy_str(k->text, sizeof(k->text), ks->text);
            k->action = ks->action;
            k->style = ks->style;
            k->icon = ks->icon;
            k->target_layout = ks->target_layout;
            k->evdev_code = ks->evdev_code;
            k->row = (uint8_t)r;
            k->repeatable = ks->repeatable;
            k->show_popup = ks->show_popup;

            int32_t x0 = (int32_t)lroundf(cur_x);
            float next_x = cur_x + ks->weight * unit_px;
            int32_t x1 = (int32_t)lroundf(next_x);
            if (x1 <= x0 + 4) x1 = x0 + 4;

            k->vis.x = x0;
            k->vis.y = vis_y;
            k->vis.w = x1 - x0;
            k->vis.h = key_h;

            k->hit.y = hit_y0;
            k->hit.h = hit_y1 - hit_y0;

            cur_x = next_x + (float)gap_x;
        }

        /* Compute horizontal zero-dead-zone hitboxes meeting at exact gutter midpoints */
        int32_t row_end_idx = k_idx;
        for (int32_t idx = row_start_idx; idx < row_end_idx; ++idx) {
            am62_osk_key *k = &out->keys[idx];
            int32_t hx0;
            int32_t hx1;

            if (idx == row_start_idx) {
                hx0 = 0;
            } else {
                const am62_osk_key *prev = &out->keys[idx - 1];
                int32_t prev_right = prev->vis.x + prev->vis.w;
                hx0 = prev_right + (k->vis.x - prev_right) / 2;
            }

            if (idx == row_end_idx - 1) {
                hx1 = out->surface_w;
            } else {
                const am62_osk_key *next = &out->keys[idx + 1];
                int32_t cur_right = k->vis.x + k->vis.w;
                hx1 = cur_right + (next->vis.x - cur_right) / 2;
            }

            k->hit.x = hx0;
            k->hit.w = hx1 - hx0;
        }
    }

    out->key_count = k_idx;
}

int32_t am62_osk_hit_test(const am62_osk_layout *layout, int32_t x, int32_t y) {
    if (!layout) return -1;
    if (x < 0 || x >= layout->surface_w) return -1;
    if (y < layout->tray_y || y >= layout->surface_h) return -1;

    for (int32_t i = 0; i < layout->key_count; ++i) {
        const am62_osk_rect *h = &layout->keys[i].hit;
        if (x >= h->x && x < h->x + h->w && y >= h->y && y < h->y + h->h) {
            return i;
        }
    }
    return -1;
}

am62_osk_rect am62_osk_popup_rect(const am62_osk_layout *layout, int32_t key_idx) {
    am62_osk_rect r = {0, 0, 0, 0};
    if (!layout || key_idx < 0 || key_idx >= layout->key_count) return r;

    const am62_osk_key *k = &layout->keys[key_idx];
    if (!k->show_popup) return r;

    int32_t pw = (int32_t)lroundf((float)k->vis.w * 1.38f);
    int32_t min_pw = (int32_t)lroundf((float)layout->key_h * 1.15f);
    int32_t max_pw = (int32_t)lroundf((float)layout->key_h * 1.65f);
    if (k->vis.w > max_pw) max_pw = k->vis.w;
    if (pw < min_pw) pw = min_pw;
    if (pw > max_pw) pw = max_pw;
    if (pw > layout->surface_w - 16) pw = layout->surface_w - 16;

    int32_t ph = (int32_t)lroundf((float)layout->key_h * 1.28f);
    int32_t gap = 6;

    int32_t px = k->vis.x + (k->vis.w - pw) / 2;
    int32_t py = k->vis.y - ph - gap;

    /* Clamp cleanly inside surface while leaving room for drop shadow */
    if (px < 8) px = 8;
    if (px + pw > layout->surface_w - 8) px = layout->surface_w - 8 - pw;
    if (py < 4) {
        py = 4;
        if (py + ph > k->vis.y - 2) {
            ph = k->vis.y - 2 - py;
            if (ph < 32) ph = 32;
        }
    }

    r.x = px;
    r.y = py;
    r.w = pw;
    r.h = ph;
    return r;
}

float am62_osk_anim_eval(float elapsed_ms, float duration_ms) {
    if (duration_ms <= 0.0f) return 1.0f;
    if (elapsed_ms <= 0.0f) return 0.0f;
    if (elapsed_ms >= duration_ms) return 1.0f;
    float t = elapsed_ms / duration_ms;
    float inv = 1.0f - t;
    return 1.0f - (inv * inv * inv);
}

void am62_osk_state_init(am62_osk_state *st) {
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->active_layout = OSK_LAYOUT_LOWER;
    st->base_alpha_layout = OSK_LAYOUT_LOWER;
    st->shift_mode = OSK_SHIFT_OFF;
    st->suppress_popup = false;
    st->visible = false;
}

void am62_osk_state_set_mode(am62_osk_state *st,
                             am62_osk_layout_id layout,
                             bool suppress_popup) {
    if (!st) return;
    if (layout < 0 || layout >= OSK_LAYOUT_COUNT) layout = OSK_LAYOUT_LOWER;
    st->active_layout = layout;
    if (layout == OSK_LAYOUT_URL || layout == OSK_LAYOUT_LOWER) {
        st->base_alpha_layout = layout;
    } else if (layout == OSK_LAYOUT_UPPER) {
        st->base_alpha_layout = OSK_LAYOUT_LOWER;
    }
    st->shift_mode = (layout == OSK_LAYOUT_UPPER) ? OSK_SHIFT_ONCE : OSK_SHIFT_OFF;
    st->suppress_popup = suppress_popup;
}

void am62_osk_state_handle_shift(am62_osk_state *st, uint64_t now_ms) {
    if (!st) return;

    if (st->shift_mode == OSK_SHIFT_OFF) {
        st->shift_mode = OSK_SHIFT_ONCE;
        st->active_layout = OSK_LAYOUT_UPPER;
        st->last_shift_ms = now_ms;
    } else if (st->shift_mode == OSK_SHIFT_ONCE) {
        if (now_ms >= st->last_shift_ms && (now_ms - st->last_shift_ms) <= AM62_OSK_DOUBLE_TAP_MS) {
            st->shift_mode = OSK_SHIFT_LOCKED;
            st->active_layout = OSK_LAYOUT_UPPER;
        } else {
            st->shift_mode = OSK_SHIFT_OFF;
            st->active_layout = st->base_alpha_layout;
        }
    } else {
        st->shift_mode = OSK_SHIFT_OFF;
        st->active_layout = st->base_alpha_layout;
    }
}

void am62_osk_state_after_text_key(am62_osk_state *st) {
    if (!st) return;
    if (st->shift_mode == OSK_SHIFT_ONCE) {
        st->shift_mode = OSK_SHIFT_OFF;
        st->active_layout = st->base_alpha_layout;
    }
}

void am62_osk_state_switch_layout(am62_osk_state *st, am62_osk_layout_id target) {
    if (!st) return;
    if (target < 0 || target >= OSK_LAYOUT_COUNT) target = OSK_LAYOUT_LOWER;

    if (target == OSK_LAYOUT_LOWER) {
        st->active_layout = st->base_alpha_layout;
        st->shift_mode = OSK_SHIFT_OFF;
    } else {
        st->active_layout = target;
        if (target == OSK_LAYOUT_UPPER) {
            st->shift_mode = OSK_SHIFT_ONCE;
        } else {
            st->shift_mode = OSK_SHIFT_OFF;
        }
    }
}

const char *am62_osk_layout_name(am62_osk_layout_id id) {
    switch (id) {
        case OSK_LAYOUT_LOWER:       return "lower";
        case OSK_LAYOUT_UPPER:       return "upper";
        case OSK_LAYOUT_SYMBOLS:     return "symbols";
        case OSK_LAYOUT_EXT_SYMBOLS: return "ext_symbols";
        case OSK_LAYOUT_URL:         return "url";
        case OSK_LAYOUT_NUMPAD:      return "numpad";
        default:                     return "unknown";
    }
}

static bool str_eq_ci(const char *a, const char *b) {
    if (!a || !b) return false;
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

bool am62_osk_layout_from_name(const char *name,
                               am62_osk_layout_id *out_id,
                               bool *out_suppress_popup) {
    if (!name || !out_id) return false;
    bool suppress = false;

    if (str_eq_ci(name, "lower") || str_eq_ci(name, "text") ||
        str_eq_ci(name, "normal") || str_eq_ci(name, "search") ||
        str_eq_ci(name, "alpha")) {
        *out_id = OSK_LAYOUT_LOWER;
    } else if (str_eq_ci(name, "upper") || str_eq_ci(name, "caps")) {
        *out_id = OSK_LAYOUT_UPPER;
    } else if (str_eq_ci(name, "symbols") || str_eq_ci(name, "sym") || str_eq_ci(name, "123")) {
        *out_id = OSK_LAYOUT_SYMBOLS;
    } else if (str_eq_ci(name, "ext_symbols") || str_eq_ci(name, "ext") || str_eq_ci(name, "symbols2")) {
        *out_id = OSK_LAYOUT_EXT_SYMBOLS;
    } else if (str_eq_ci(name, "url") || str_eq_ci(name, "email") || str_eq_ci(name, "uri")) {
        *out_id = OSK_LAYOUT_URL;
    } else if (str_eq_ci(name, "numpad") || str_eq_ci(name, "number") ||
               str_eq_ci(name, "digits") || str_eq_ci(name, "phone") ||
               str_eq_ci(name, "tel") || str_eq_ci(name, "numeric")) {
        *out_id = OSK_LAYOUT_NUMPAD;
    } else if (str_eq_ci(name, "pin")) {
        *out_id = OSK_LAYOUT_NUMPAD;
        suppress = true;
    } else if (str_eq_ci(name, "password") || str_eq_ci(name, "pass")) {
        *out_id = OSK_LAYOUT_LOWER;
        suppress = true;
    } else {
        return false;
    }

    if (out_suppress_popup) *out_suppress_popup = suppress;
    return true;
}

static void apply_kv_param(am62_osk_http_cmd *cmd, const char *key, const char *val) {
    if (!cmd || !key || !val) return;

    if (str_eq_ci(key, "show")) {
        if (str_eq_ci(val, "1") || str_eq_ci(val, "true") || str_eq_ci(val, "on") || str_eq_ci(val, "show")) {
            cmd->show_action = 1;
        } else if (str_eq_ci(val, "0") || str_eq_ci(val, "false") || str_eq_ci(val, "off") || str_eq_ci(val, "hide")) {
            cmd->show_action = 0;
        } else if (str_eq_ci(val, "toggle")) {
            cmd->show_action = 2;
        }
    } else if (str_eq_ci(key, "action")) {
        if (str_eq_ci(val, "show") || str_eq_ci(val, "open") || str_eq_ci(val, "1")) {
            cmd->show_action = 1;
        } else if (str_eq_ci(val, "hide") || str_eq_ci(val, "close") || str_eq_ci(val, "0")) {
            cmd->show_action = 0;
        } else if (str_eq_ci(val, "toggle")) {
            cmd->show_action = 2;
        }
    } else if (str_eq_ci(key, "mode") || str_eq_ci(key, "layout")) {
        am62_osk_layout_id lid = OSK_LAYOUT_LOWER;
        bool supp = false;
        if (am62_osk_layout_from_name(val, &lid, &supp)) {
            cmd->has_layout = true;
            cmd->layout = lid;
            if (supp) cmd->suppress_popup = true;
        }
    } else if (str_eq_ci(key, "password") || str_eq_ci(key, "privacy") || str_eq_ci(key, "suppress_popup")) {
        if (str_eq_ci(val, "1") || str_eq_ci(val, "true")) {
            cmd->suppress_popup = true;
        } else if (str_eq_ci(val, "0") || str_eq_ci(val, "false")) {
            cmd->suppress_popup = false;
        }
    } else if (str_eq_ci(key, "inputType")) {
        if (str_eq_ci(val, "password")) {
            cmd->suppress_popup = true;
        }
    }
}

static void parse_form_pairs(am62_osk_http_cmd *cmd, const char *s) {
    if (!s || !*s) return;
    char buf[512];
    copy_str(buf, sizeof(buf), s);

    char *q = buf;
    while (q && *q) {
        char *amp = strchr(q, '&');
        if (amp) *amp = '\0';

        char *eq = strchr(q, '=');
        if (eq) {
            *eq = '\0';
            apply_kv_param(cmd, q, eq + 1);
        }
        q = amp ? (amp + 1) : NULL;
    }
}

/* Minimal, zero-dependency flat JSON object parser for {"action":"show","layout":"url",...}
 * and {"show":true,"mode":"url","password":false}. */
static void parse_json_body(am62_osk_http_cmd *cmd, const char *p) {
    if (!p) return;
    while (*p && *p != '{') ++p;
    if (*p != '{') return;
    ++p;

    while (*p) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) ++p;
        if (*p == '}' || *p == '\0') break;
        if (*p != '"') {
            ++p;
            continue;
        }
        ++p;
        char key[48];
        size_t ki = 0;
        while (*p && *p != '"' && *p != '\r' && *p != '\n') {
            if (*p == '\\' && p[1]) ++p;
            if (ki + 1 < sizeof(key)) key[ki++] = *p;
            ++p;
        }
        key[ki] = '\0';
        if (*p == '"') ++p;

        while (*p && isspace((unsigned char)*p)) ++p;
        if (*p != ':') continue;
        ++p;
        while (*p && isspace((unsigned char)*p)) ++p;

        char val[64];
        size_t vi = 0;
        if (*p == '"') {
            ++p;
            while (*p && *p != '"' && *p != '\r' && *p != '\n') {
                if (*p == '\\' && p[1]) ++p;
                if (vi + 1 < sizeof(val)) val[vi++] = *p;
                ++p;
            }
            val[vi] = '\0';
            if (*p == '"') ++p;
        } else {
            while (*p && *p != ',' && *p != '}' && !isspace((unsigned char)*p)) {
                if (vi + 1 < sizeof(val)) val[vi++] = *p;
                ++p;
            }
            val[vi] = '\0';
        }

        if (ki > 0 && vi > 0) {
            apply_kv_param(cmd, key, val);
        }
    }
}

bool am62_osk_parse_http_request(const char *req, am62_osk_http_cmd *out_cmd) {
    if (!req || !out_cmd) return false;
    memset(out_cmd, 0, sizeof(*out_cmd));
    out_cmd->show_action = -1;

    /* Extract HTTP method: GET, POST, or OPTIONS */
    const char *sp1 = strchr(req, ' ');
    if (!sp1) return false;
    size_t meth_len = (size_t)(sp1 - req);
    if (meth_len == 0 || meth_len > 15) return false;

    char method[16];
    memcpy(method, req, meth_len);
    method[meth_len] = '\0';

    bool is_get = str_eq_ci(method, "GET");
    bool is_post = str_eq_ci(method, "POST");
    bool is_options = str_eq_ci(method, "OPTIONS");
    if (!is_get && !is_post && !is_options) return false;

    while (*sp1 == ' ') ++sp1;
    const char *sp2 = sp1;
    while (*sp2 && *sp2 != ' ' && *sp2 != '\r' && *sp2 != '\n') ++sp2;
    size_t uri_len = (size_t)(sp2 - sp1);
    if (uri_len == 0 || uri_len > 256) return false;

    char uri[260];
    memcpy(uri, sp1, uri_len);
    uri[uri_len] = '\0';

    if (strncmp(uri, "/health", 7) == 0 && (uri[7] == '\0' || uri[7] == '?')) {
        out_cmd->valid = true;
        out_cmd->is_preflight = is_options;
        return true;
    }

    if (strncmp(uri, "/osk", 4) != 0) return false;
    if (uri[4] != '\0' && uri[4] != '?') return false;

    out_cmd->valid = true;
    if (is_options) {
        out_cmd->is_preflight = true;
        return true;
    }

    /* 1. Parse URL query parameters if present */
    if (uri[4] == '?') {
        parse_form_pairs(out_cmd, uri + 5);
    }

    /* 2. For POST requests, parse HTTP body (JSON or form-urlencoded) */
    if (is_post) {
        const char *body = strstr(req, "\r\n\r\n");
        if (body) {
            body += 4;
        } else {
            body = strstr(req, "\n\n");
            if (body) body += 2;
        }
        if (body) {
            while (*body && isspace((unsigned char)*body)) ++body;
            if (*body == '{') {
                parse_json_body(out_cmd, body);
            } else if (*body != '\0') {
                parse_form_pairs(out_cmd, body);
            }
        }
    }

    return true;
}
