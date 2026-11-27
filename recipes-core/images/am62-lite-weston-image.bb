SUMMARY = "TI AM62x 512 MB Weston 2-plane tidss + WPE WebKit + Cog kiosk image"
DESCRIPTION = "Minimal 512 MB Scarthgap Wayland kiosk image running OE-core Weston \
(kiosk-shell + drm-backend mixed-mode plane composition) so wl_subsurface NV12 DMA-BUFs \
scan out directly on the tidss VID hardware scaler plane while WPE WebKit UI runs on \
VIDL with 0% GPU compositing in split-screen UI mode."

require am62-lite-image-common.inc

# Override the default Sway-oriented drop-in packagegroup from am62-lite-browser.inc
# so this image builds cleanly using OE-core Weston without meta-wayland or Sway/wlroots.
IMAGE_INSTALL:remove = "packagegroup-am62-lite-browser"

IMAGE_INSTALL:append = " \
    packagegroup-am62-lite-browser-core \
    weston \
    weston-init \
    am62-weston-kiosk \
    am62-osk \
    am62-media-tuning \
"
