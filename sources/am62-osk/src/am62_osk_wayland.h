/*
 * am62-osk — Wayland Daemon Interface
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef AM62_OSK_WAYLAND_H
#define AM62_OSK_WAYLAND_H

#include "am62_osk_layout.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint16_t http_port;      /* Default 47291; 0 disables loopback HTTP trigger */
    int32_t fallback_w;      /* Default 1280 if compositor sends no output size */
    int32_t fallback_h;      /* Default 720 */
    const char *font_path;   /* Optional TTF/OTF/TTC font path */
    bool allow_freetype;     /* Default true */
    bool start_visible;      /* Default false; true for testing */
    am62_osk_layout_id initial_layout;
} am62_osk_daemon_cfg;

int am62_osk_wayland_run(const am62_osk_daemon_cfg *cfg);

#endif /* AM62_OSK_WAYLAND_H */
