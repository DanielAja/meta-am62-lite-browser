SUMMARY = "TI AM62x 512 MB Sway + WPE WebKit + Cog + AM62 OSK kiosk image"
DESCRIPTION = "Minimal Wayland kiosk image running Sway (wlroots) with a single borderless \
tiled Cog/WPE WebKit window, am62-osk layer-shell touch keyboard, SW-RLNC stream bridge, \
and 128 MB LZ4 zram tuning."

require am62-lite-image-common.inc

IMAGE_INSTALL:append = " \
    packagegroup-am62-lite-browser \
    sway \
    wlroots \
"
