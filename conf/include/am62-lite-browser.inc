# Drop-in configuration to replace Chromium with WPE WebKit + Cog + AM62 Lite Media
#
# Usage in an existing AM62 Yocto Scarthgap project (conf/local.conf or distro conf):
#   require conf/include/am62-lite-browser.inc
#
# Note: If your image pulls chromium-ozone-wayland via a vendor packagegroup's
# RDEPENDS, also add a .bbappend for that packagegroup removing chromium-ozone-wayland.

PREFERRED_PROVIDER_virtual/wpebackend ?= "wpebackend-fdo"

# Verified Igalia/meta-webkit (scarthgap) PACKAGECONFIG flags:
#   - `video` enables GStreamer media; `mediasource` enables MSE
#   - Remove heavy unused features (accessibility, gamepad, webrtc) to cut RAM & size
#   - Verify on your pinned meta-webkit SHA with: bitbake -e wpewebkit | grep ^PACKAGECONFIG
PACKAGECONFIG:append:pn-wpewebkit = " video mediasource"
PACKAGECONFIG:remove:pn-wpewebkit = " accessibility gamepad webrtc"

# Enable external hole-punching so native DMA-BUF / GStreamer pipelines render
# directly to tidss hardware planes without WebKit texture compositing
EXTRA_OECMAKE:append:pn-wpewebkit = " -DUSE_EXTERNAL_HOLEPUNCH=ON"

# Cog launcher: Wayland (wl on Scarthgap/newer Kirkstone; override to "fdo" on older Kirkstone SHAs),
# direct DRM/KMS (drm), and D-Bus remote control (dbus).
AM62_COG_WAYLAND_PKGCONFIG ?= "wl"
PACKAGECONFIG:pn-cog = "${@bb.utils.contains('DISTRO_FEATURES', 'wayland', '${AM62_COG_WAYLAND_PKGCONFIG}', '', d)} drm dbus"

# GStreamer zero-copy Wayland & KMS sinks for tidss NV12 planes
PACKAGECONFIG:append:pn-gstreamer1.0-plugins-bad = " wayland kms"

# Allow FFmpeg/libav H.264 NEON decoder
LICENSE_FLAGS_ACCEPTED:append = " commercial"

# Swap directly-installed Chromium for our minimal browser + OSK + stream bridge
IMAGE_INSTALL:remove = "chromium-ozone-wayland"
IMAGE_INSTALL:append = " packagegroup-am62-lite-browser"
