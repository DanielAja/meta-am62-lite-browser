SUMMARY = "Weston mixed-mode 2-plane tidss kiosk configuration for TI AM62x WPE WebKit"
DESCRIPTION = "Configures OE-core Weston with kiosk-shell.so and drm-backend mixed-mode \
plane composition so wl_subsurface NV12 DMA-BUFs are promoted directly onto the TI AM62x \
tidss VID hardware scaler plane while WPE WebKit UI stays on VIDL (0% GPU compositing). \
Launches Cog (-P wl) and am62-osk inside a systemd cgroup v2 memory-capped, Core 0 pinned unit."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

RDEPENDS:${PN} = " \
    am62-sway-kiosk-runtime \
    weston \
    weston-init \
    seatd \
    cog \
    wpewebkit \
    wpebackend-fdo \
    am62-osk \
"

RCONFLICTS:${PN} = "am62-sway-kiosk am62-drm-kiosk"

SRC_URI = " \
    file://weston-kiosk.ini \
    file://am62-weston-kiosk.service \
"

S = "${WORKDIR}"

inherit systemd

SYSTEMD_SERVICE:${PN} = "am62-weston-kiosk.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -d ${D}${sysconfdir}/xdg/weston
    install -m 0644 ${WORKDIR}/weston-kiosk.ini ${D}${sysconfdir}/xdg/weston/weston-kiosk.ini

    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am62-weston-kiosk.service ${D}${systemd_system_unitdir}/
}

FILES:${PN} = " \
    ${sysconfdir}/xdg/weston/weston-kiosk.ini \
    ${systemd_system_unitdir}/am62-weston-kiosk.service \
"

CONFFILES:${PN} = " \
    ${sysconfdir}/xdg/weston/weston-kiosk.ini \
"
