SUMMARY = "Ultra-lightweight Wayland layer-shell on-screen keyboard for TI AM62x"
DESCRIPTION = "Minimal C/Wayland/FreeType on-screen touch keyboard (~2-4 MB RSS) using \
zwlr_layer_shell_v1 exclusive_zone and zwp_virtual_keyboard_v1 for WPE WebKit/Cog \
under Sway on 512 MB AM62x hardware."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

DEPENDS = " \
    wayland \
    wayland-native \
    wayland-protocols \
    freetype \
"

RDEPENDS:${PN} = " \
    wayland \
    freetype \
    liberation-fonts \
"

FILESEXTRAPATHS:prepend := "${THISDIR}/../../sources:${THISDIR}/files:"

SRC_URI = " \
    file://am62-osk \
    file://am62-osk.service \
"

S = "${WORKDIR}/am62-osk"

inherit meson pkgconfig systemd

SYSTEMD_SERVICE:${PN} = "am62-osk.service"
# Launched directly inside Sway's session via /etc/sway/kiosk.conf by default so
# WAYLAND_DISPLAY is guaranteed ready; enable this unit only for standalone setups.
SYSTEMD_AUTO_ENABLE:${PN} = "disable"

do_install:append() {
    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am62-osk.service ${D}${systemd_system_unitdir}/
}

FILES:${PN} = " \
    ${bindir}/am62-osk \
    ${systemd_system_unitdir}/am62-osk.service \
"
