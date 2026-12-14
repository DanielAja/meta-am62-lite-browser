SUMMARY = "AM62 Lite Browser drop-in replacement for Chromium on 512 MB RAM devices"
DESCRIPTION = "Packagegroup providing WPE WebKit, Cog, GStreamer (including NEON H.264 libav), \
the AM62 SW-RLNC stream bridge, minimal Wayland OSK, non-conflicting Sway kiosk runtime \
fragment, optional standalone Sway/DRM kiosk sessions, and 512 MB RAM/zram media tuning."
LICENSE = "MIT"

inherit packagegroup

PACKAGES = " \
    ${PN} \
    ${PN}-core \
    ${PN}-drm \
"

# Non-conflicting core browser + media + OSK + Sway runtime stack:
# Safe drop-in for existing vendor Sway/Weston images (e.g. User=swayuser) with ZERO tty1 collision.
# Includes am62-sway-kiosk-runtime (/usr/bin/am62-browser-launch, /usr/bin/am62-device-probe,
# /etc/default/am62-kiosk, JS shims, and /etc/sway/config.d/90-am62-lite-browser.conf).
RDEPENDS:${PN}-core = " \
    wpewebkit \
    cog \
    wpebackend-fdo \
    gstreamer1.0 \
    gstreamer1.0-plugins-base \
    gstreamer1.0-plugins-good \
    gstreamer1.0-plugins-bad \
    gstreamer1.0-libav \
    am62-stream-bridge \
    am62-media-tuning \
    am62-osk \
    am62-sway-kiosk-runtime \
    ca-certificates \
    fontconfig \
    liberation-fonts \
"

RRECOMMENDS:${PN}-core = " \
    am62-wan-proxy \
"

# Full standalone Sway tty1 kiosk stack (used by am62-lite-sway-image.bb)
RDEPENDS:${PN} = " \
    ${PN}-core \
    am62-sway-kiosk \
"

# Direct DRM/KMS variant (no Wayland compositor; saves ~20-35 MB RAM)
RDEPENDS:${PN}-drm = " \
    ${PN}-core \
    am62-drm-kiosk \
"
