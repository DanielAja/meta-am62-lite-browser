SUMMARY = "AM62 Lite Browser drop-in replacement for Chromium on 512 MB RAM devices"
DESCRIPTION = "Packagegroup providing WPE WebKit, Cog, GStreamer (including NEON H.264 libav), \
the AM62 SW-RLNC stream bridge, minimal Wayland OSK, Sway kiosk configuration, \
and 512 MB RAM/zram media tuning."
LICENSE = "MIT"

inherit packagegroup

PACKAGES = " \
    ${PN} \
    ${PN}-core \
    ${PN}-drm \
"

# Core browser + media + stream bridge stack (shared by Sway and DRM kiosk modes)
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
    ca-certificates \
    fontconfig \
    liberation-fonts \
"

# Default drop-in Chromium replacement: full Sway kiosk + touch OSK stack
RDEPENDS:${PN} = " \
    ${PN}-core \
    am62-osk \
    am62-sway-kiosk \
"

# Direct DRM/KMS variant (no Wayland compositor; saves ~20-35 MB RAM)
RDEPENDS:${PN}-drm = " \
    ${PN}-core \
    am62-drm-kiosk \
"
