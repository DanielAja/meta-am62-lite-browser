SUMMARY = "Weston mixed-mode 2-plane tidss kiosk configuration for TI AM62x WPE WebKit"
DESCRIPTION = "Configures OE-core Weston with kiosk-shell.so and drm-backend mixed-mode \
plane composition so wl_subsurface NV12 DMA-BUFs are promoted directly onto the TI AM62x \
tidss VID hardware scaler plane while WPE WebKit UI stays on VIDL (0% GPU compositing). \
Launches Cog (-P wl) and am62-osk inside a systemd cgroup v2 memory-capped, Core 0 pinned unit."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

RDEPENDS:${PN} = " \
    bash \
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
    file://am62-browser-launch \
    file://am62-kiosk.default \
    file://am62-touch-shim.js \
    file://am62-video-shim.js \
"

S = "${WORKDIR}"

inherit systemd

AM62_KIOSK_URL ?= "http://192.168.100.1/"
AM62_GST_MAX_THREADS ?= "4"

SYSTEMD_SERVICE:${PN} = "am62-weston-kiosk.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -d ${D}${sysconfdir}/xdg/weston
    install -m 0644 ${WORKDIR}/weston-kiosk.ini ${D}${sysconfdir}/xdg/weston/weston-kiosk.ini

    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am62-weston-kiosk.service ${D}${systemd_system_unitdir}/

    install -d ${D}${bindir}
    install -m 0755 ${WORKDIR}/am62-browser-launch ${D}${bindir}/am62-browser-launch

    install -d ${D}${sysconfdir}/default
    install -m 0644 ${WORKDIR}/am62-kiosk.default ${D}${sysconfdir}/default/am62-kiosk
    sed -i \
        -e 's|^AM62_KIOSK_URL=.*|AM62_KIOSK_URL="${AM62_KIOSK_URL}"|' \
        -e 's|^AM62_GST_MAX_THREADS=.*|AM62_GST_MAX_THREADS=${AM62_GST_MAX_THREADS}|' \
        ${D}${sysconfdir}/default/am62-kiosk

    install -d ${D}${datadir}/am62-kiosk
    install -m 0644 ${WORKDIR}/am62-touch-shim.js ${D}${datadir}/am62-kiosk/am62-touch-shim.js
    install -m 0644 ${WORKDIR}/am62-video-shim.js ${D}${datadir}/am62-kiosk/am62-video-shim.js
}

FILES:${PN} = " \
    ${sysconfdir}/xdg/weston/weston-kiosk.ini \
    ${systemd_system_unitdir}/am62-weston-kiosk.service \
    ${bindir}/am62-browser-launch \
    ${sysconfdir}/default/am62-kiosk \
    ${datadir}/am62-kiosk/am62-touch-shim.js \
    ${datadir}/am62-kiosk/am62-video-shim.js \
"

CONFFILES:${PN} = " \
    ${sysconfdir}/xdg/weston/weston-kiosk.ini \
    ${sysconfdir}/default/am62-kiosk \
"
