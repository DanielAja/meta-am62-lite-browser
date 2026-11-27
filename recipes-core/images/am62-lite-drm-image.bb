SUMMARY = "TI AM62x 512 MB Direct DRM/KMS WPE WebKit + Cog kiosk image"
DESCRIPTION = "Ultra-low-RAM kiosk image running Cog directly on tidss DRM/KMS (-P drm) \
without a Wayland compositor, saving ~20-35 MB of RAM on 512 MB AM62x hardware."

require am62-lite-image-common.inc

# Override the default Sway-oriented drop-in packagegroup from am62-lite-browser.inc
# so this image builds cleanly without meta-wayland or Sway/wlroots.
IMAGE_INSTALL:remove = "packagegroup-am62-lite-browser"
IMAGE_INSTALL:append = " packagegroup-am62-lite-browser-drm"
