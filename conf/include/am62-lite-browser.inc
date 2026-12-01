# Drop-in configuration to replace Chromium with WPE WebKit + Cog + AM62 Lite Media
#
# Usage in an existing AM62 Yocto Kirkstone/Scarthgap project (conf/local.conf or distro conf):
#   require conf/include/am62-lite-browser.inc
#
# Safe for existing Sway/Weston images:
#   By default, this installs `packagegroup-am62-lite-browser-core` (WPE WebKit + Cog +
#   am62-osk + am62-sway-kiosk-runtime: /usr/bin/am62-browser-launch, /usr/bin/am62-device-probe,
#   /etc/default/am62-kiosk, JS shims, and /etc/sway/config.d/90-am62-lite-browser.conf) WITHOUT
#   installing or enabling `am62-sway-kiosk.service` on tty1. Existing vendor `sway.service`
#   units (e.g. User=swayuser) continue to own the Wayland session with zero tty1 collision.
#
#   To opt in to the standalone tty1 Sway kiosk session instead, set:
#     AM62_BROWSER_PACKAGEGROUP = "packagegroup-am62-lite-browser"
#     AM62_SWAY_OWN_SESSION = "1"
#
# Note: If your image pulls chromium-ozone-wayland via a vendor packagegroup's
# RDEPENDS, also add a .bbappend for that packagegroup removing chromium-ozone-wayland.

PREFERRED_PROVIDER_virtual/wpebackend ?= "wpebackend-fdo"

# Verified Igalia/meta-webkit (kirkstone/scarthgap) PACKAGECONFIG flags:
#   - `video` enables GStreamer media; `mediasource` enables MSE
#   - Remove heavy unused features (accessibility, gamepad, webrtc) to cut RAM & size
#   - Verify on your pinned meta-webkit SHA with: bitbake -e wpewebkit | grep ^PACKAGECONFIG
PACKAGECONFIG:append:pn-wpewebkit = " video mediasource"
PACKAGECONFIG:remove:pn-wpewebkit = " accessibility gamepad webrtc"

# External hole-punching (opt-in; default off for maximum Kirkstone WPE 2.36/2.38 compatibility).
# Set AM62_WPE_EXTERNAL_HOLEPUNCH = "1" on WPE 2.38+/2.44+ when routing DMA-BUF / GStreamer
# pipelines directly to tidss hardware planes without WebKit texture compositing.
AM62_WPE_EXTERNAL_HOLEPUNCH ?= "0"
EXTRA_OECMAKE:append:pn-wpewebkit = "${@' -DUSE_EXTERNAL_HOLEPUNCH=ON' if d.getVar('AM62_WPE_EXTERNAL_HOLEPUNCH') == '1' else ''}"

# Cog launcher: Wayland (wl on Scarthgap and Cog 0.14+ Kirkstone; override to "fdo" on older
# Cog 0.12 Kirkstone SHAs), direct DRM/KMS (drm), and D-Bus remote control (dbus).
AM62_COG_WAYLAND_PKGCONFIG ?= "wl"
PACKAGECONFIG:pn-cog = "${@bb.utils.contains('DISTRO_FEATURES', 'wayland', '${AM62_COG_WAYLAND_PKGCONFIG}', '', d)} drm dbus"

# GStreamer zero-copy Wayland & KMS sinks for tidss NV12 planes
PACKAGECONFIG:append:pn-gstreamer1.0-plugins-bad = " wayland kms"

# Allow FFmpeg/libav H.264 NEON decoder
LICENSE_FLAGS_ACCEPTED:append = " commercial"

# Non-conflicting default: installs core browser + runtime + Sway config fragment without
# owning tty1. Standalone images (e.g. am62-lite-sway-image) install packagegroup-am62-lite-browser.
AM62_BROWSER_PACKAGEGROUP ?= "packagegroup-am62-lite-browser-core"

# Swap directly-installed Chromium for our minimal browser + OSK + stream bridge
IMAGE_INSTALL:remove = "chromium-ozone-wayland"
IMAGE_INSTALL:append = " ${AM62_BROWSER_PACKAGEGROUP}"
