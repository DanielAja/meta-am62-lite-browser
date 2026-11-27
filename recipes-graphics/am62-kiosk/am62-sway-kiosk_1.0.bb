SUMMARY = "Sway/wlroots kiosk configuration and JS shims for TI AM62x WPE WebKit"
DESCRIPTION = "Configures Sway as a zero-chrome single-window kiosk running Cog/WPE WebKit \
with borderless tiling (preserving am62-osk layer-shell exclusive_zone), cgroup v2 \
memory thresholds, and drop-in touch OSK and hole-punch video JS shims."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

RDEPENDS:${PN} = " \
    bash \
    sway \
    seatd \
    cog \
    wpewebkit \
    wpebackend-fdo \
    am62-osk \
"

RCONFLICTS:${PN} = "am62-drm-kiosk"

SRC_URI = " \
    file://sway-kiosk.conf \
    file://am62-sway-kiosk.service \
    file://am62-browser-launch \
    file://am62-kiosk.default \
    file://am62-touch-shim.js \
    file://am62-video-shim.js \
"

S = "${WORKDIR}"

inherit systemd

AM62_KIOSK_URL ?= "http://192.168.100.1/"
AM62_GST_MAX_THREADS ?= "4"

SYSTEMD_SERVICE:${PN} = "am62-sway-kiosk.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -d ${D}${sysconfdir}/sway
    install -m 0644 ${WORKDIR}/sway-kiosk.conf ${D}${sysconfdir}/sway/kiosk.conf

    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am62-sway-kiosk.service ${D}${systemd_system_unitdir}/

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
    ${sysconfdir}/sway/kiosk.conf \
    ${systemd_system_unitdir}/am62-sway-kiosk.service \
    ${bindir}/am62-browser-launch \
    ${sysconfdir}/default/am62-kiosk \
    ${datadir}/am62-kiosk/am62-touch-shim.js \
    ${datadir}/am62-kiosk/am62-video-shim.js \
"

CONFFILES:${PN} = " \
    ${sysconfdir}/sway/kiosk.conf \
    ${sysconfdir}/default/am62-kiosk \
"
