SUMMARY = "TI AM62x 512 MB Sway + WPE WebKit + Cog + AM62 OSK kiosk image"
DESCRIPTION = "Minimal Wayland kiosk image running Sway (wlroots) with a single borderless \
tiled Cog/WPE WebKit window, am62-osk layer-shell touch keyboard, SW-RLNC stream bridge, \
and 128 MB LZ4 zram tuning."

require am62-lite-image-common.inc

# Opt in to standalone tty1 Sway kiosk session ownership on this dedicated image
AM62_SWAY_OWN_SESSION = "1"

IMAGE_INSTALL:append = " \
    packagegroup-am62-lite-browser \
    sway \
    wlroots \
"

# Ensure am62-sway-kiosk.service is enabled in this standalone image rootfs even if
# AM62_SWAY_OWN_SESSION was not set globally in local.conf.
enable_am62_sway_kiosk_service() {
    if [ -f "${IMAGE_ROOTFS}${systemd_system_unitdir}/am62-sway-kiosk.service" ]; then
        install -d "${IMAGE_ROOTFS}${sysconfdir}/systemd/system/graphical.target.wants"
        ln -sf "${systemd_system_unitdir}/am62-sway-kiosk.service" \
            "${IMAGE_ROOTFS}${sysconfdir}/systemd/system/graphical.target.wants/am62-sway-kiosk.service"
    fi
}
ROOTFS_POSTPROCESS_COMMAND += "enable_am62_sway_kiosk_service; "
