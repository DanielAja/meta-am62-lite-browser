SUMMARY = "Direct DRM/KMS WPE WebKit + Cog kiosk service for TI AM62x (no compositor)"
DESCRIPTION = "Runs Cog directly on tidss DRM/KMS (`cog -P drm`) without Sway/wlroots, \
saving ~20-35 MB of RAM on 512 MB AM62x hardware while enforcing systemd cgroup v2 \
MemoryHigh/MemoryMax thresholds."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

RDEPENDS:${PN} = " \
    cog \
    wpewebkit \
    wpebackend-fdo \
    seatd \
"

RCONFLICTS:${PN} = "am62-sway-kiosk"

SRC_URI = " \
    file://am62-drm-kiosk.service \
    file://am62-kiosk.default \
    file://am62-video-shim.js \
"

S = "${WORKDIR}"

inherit systemd

AM62_KIOSK_URL ?= "http://192.168.100.1/"
AM62_GST_MAX_THREADS ?= "4"

SYSTEMD_SERVICE:${PN} = "am62-drm-kiosk.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am62-drm-kiosk.service ${D}${systemd_system_unitdir}/

    install -d ${D}${sysconfdir}/default
    install -m 0644 ${WORKDIR}/am62-kiosk.default ${D}${sysconfdir}/default/am62-kiosk
    sed -i \
        -e 's|^AM62_KIOSK_URL=.*|AM62_KIOSK_URL="${AM62_KIOSK_URL}"|' \
        -e 's|^AM62_GST_MAX_THREADS=.*|AM62_GST_MAX_THREADS=${AM62_GST_MAX_THREADS}|' \
        ${D}${sysconfdir}/default/am62-kiosk

    install -d ${D}${datadir}/am62-kiosk
    install -m 0644 ${WORKDIR}/am62-video-shim.js ${D}${datadir}/am62-kiosk/am62-video-shim.js
}

FILES:${PN} = " \
    ${systemd_system_unitdir}/am62-drm-kiosk.service \
    ${sysconfdir}/default/am62-kiosk \
    ${datadir}/am62-kiosk/am62-video-shim.js \
"

CONFFILES:${PN} = "${sysconfdir}/default/am62-kiosk"
