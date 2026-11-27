# Cog WPE launcher configuration for TI AM62x (Yocto Scarthgap)
#
# Verified Scarthgap PACKAGECONFIG flags:
#   - wl: Wayland platform plugin (launched via `cog -P wl`)
#   - drm: Direct DRM/KMS platform plugin (launched via `cog -P drm`)
#   - dbus: D-Bus remote control interface
# Omit x11, gtk4, and weston-direct-display to keep dependencies minimal.

PACKAGECONFIG = "${@bb.utils.contains('DISTRO_FEATURES', 'wayland', 'wl', '', d)} drm dbus"
