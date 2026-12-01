# Cog WPE launcher configuration for TI AM62x (Yocto Kirkstone 0.14-0.16 & Scarthgap 0.18+)
#
# Verified PACKAGECONFIG flags:
#   - wl: Wayland platform plugin (Cog 0.14+, launched via `cog -P wl`)
#   - fdo: Legacy Wayland platform plugin (older Cog 0.12 Kirkstone SHAs; override via
#     AM62_COG_WAYLAND_PKGCONFIG = "fdo" in local.conf)
#   - drm: Direct DRM/KMS platform plugin (launched via `cog -P drm`)
#   - dbus: D-Bus remote control interface (used by am62-device-probe / cogctl)
# Omit x11, gtk4, and weston-direct-display to keep dependencies minimal.

AM62_COG_WAYLAND_PKGCONFIG ?= "wl"
PACKAGECONFIG = "${@bb.utils.contains('DISTRO_FEATURES', 'wayland', '${AM62_COG_WAYLAND_PKGCONFIG}', '', d)} drm dbus"
