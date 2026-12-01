SUMMARY = "Direct DRM/KMS WPE WebKit + Cog kiosk service for TI AM62x (no compositor)"
DESCRIPTION = "Runs Cog directly on tidss DRM/KMS (`cog -P drm`) without Sway/wlroots, \
saving ~20-35 MB of RAM on 512 MB AM62x hardware while enforcing systemd cgroup v2 \
MemoryHigh/MemoryMax thresholds."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

RDEPENDS:${PN} = " \
    am62-sway-kiosk-runtime \
    cog \
    wpewebkit \
    wpebackend-fdo \
    seatd \
"

RCONFLICTS:${PN} = "am62-sway-kiosk"

SRC_URI = " \
    file://am62-drm-kiosk.service \
"

S = "${WORKDIR}"

inherit systemd

SYSTEMD_SERVICE:${PN} = "am62-drm-kiosk.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am62-drm-kiosk.service ${D}${systemd_system_unitdir}/
}

FILES:${PN} = " \
    ${systemd_system_unitdir}/am62-drm-kiosk.service \
"
