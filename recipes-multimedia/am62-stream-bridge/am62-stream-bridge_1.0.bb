SUMMARY = "TI AM62x/AM64x SW-RLNC stream bridge and PPD video shaper"
DESCRIPTION = "Builds am62-rx-bridge (AM62x SW-RLNC receiver & lock-free ring bridge) \
and am64-ppd-shaper (AM64x Ethernet-to-PPD video shaper with Lyapunov/CoDel congestion \
control and NEON GF(2^8) UEP RLNC)."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

FILESEXTRAPATHS:prepend := "${THISDIR}/../../sources:${THISDIR}/files:"

SRC_URI = " \
    file://am62-stream-bridge \
    file://am62-rx-bridge.service \
    file://am62-rx-bridge.default \
    file://am64-ppd-shaper.service \
    file://am64-ppd-shaper.default \
"

S = "${WORKDIR}/am62-stream-bridge"

inherit meson pkgconfig systemd

# Configurable defaults for am64-ppd-shaper & am62-rx-bridge
AM64_SHAPER_BIND_ADDR ?= "127.0.0.1"
AM64_SHAPER_LISTEN_PORT ?= "5000"
AM64_SHAPER_DST_IP ?= "169.254.254.2"
AM64_SHAPER_DST_PORT ?= "5004"
AM64_SHAPER_MAX_KBPS ?= "3500"

AM62_RX_DECODE_THREADS ?= "4"
AM62_RX_THREAD_MODE ?= "auto"

# Split AM64 sender into its own package so AM62 images only install & enable
# am62-rx-bridge, while AM64 images install & enable am64-ppd-shaper.
PACKAGES =+ "am64-ppd-shaper"

SYSTEMD_PACKAGES = "${PN} am64-ppd-shaper"
SYSTEMD_SERVICE:${PN} = "am62-rx-bridge.service"
SYSTEMD_SERVICE:am64-ppd-shaper = "am64-ppd-shaper.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"
SYSTEMD_AUTO_ENABLE:am64-ppd-shaper = "enable"

do_install:append() {
    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am62-rx-bridge.service ${D}${systemd_system_unitdir}/
    install -m 0644 ${WORKDIR}/am64-ppd-shaper.service ${D}${systemd_system_unitdir}/

    install -d ${D}${sysconfdir}/default
    install -m 0644 ${WORKDIR}/am62-rx-bridge.default ${D}${sysconfdir}/default/am62-rx-bridge
    sed -i \
        -e "s|^AM62_RX_DECODE_THREADS=.*|AM62_RX_DECODE_THREADS=\"${AM62_RX_DECODE_THREADS}\"|" \
        -e "s|^AM62_RX_THREAD_MODE=.*|AM62_RX_THREAD_MODE=\"${AM62_RX_THREAD_MODE}\"|" \
        ${D}${sysconfdir}/default/am62-rx-bridge

    install -m 0644 ${WORKDIR}/am64-ppd-shaper.default ${D}${sysconfdir}/default/am64-ppd-shaper
    sed -i \
        -e "s|^AM64_SHAPER_BIND_ADDR=.*|AM64_SHAPER_BIND_ADDR=\"${AM64_SHAPER_BIND_ADDR}\"|" \
        -e "s|^AM64_SHAPER_LISTEN_PORT=.*|AM64_SHAPER_LISTEN_PORT=\"${AM64_SHAPER_LISTEN_PORT}\"|" \
        -e "s|^AM64_SHAPER_DST_IP=.*|AM64_SHAPER_DST_IP=\"${AM64_SHAPER_DST_IP}\"|" \
        -e "s|^AM64_SHAPER_DST_PORT=.*|AM64_SHAPER_DST_PORT=\"${AM64_SHAPER_DST_PORT}\"|" \
        -e "s|^AM64_SHAPER_MAX_KBPS=.*|AM64_SHAPER_MAX_KBPS=\"${AM64_SHAPER_MAX_KBPS}\"|" \
        ${D}${sysconfdir}/default/am64-ppd-shaper
}

FILES:${PN} = " \
    ${bindir}/am62-rx-bridge \
    ${systemd_system_unitdir}/am62-rx-bridge.service \
    ${sysconfdir}/default/am62-rx-bridge \
"

FILES:am64-ppd-shaper = " \
    ${bindir}/am64-ppd-shaper \
    ${systemd_system_unitdir}/am64-ppd-shaper.service \
    ${sysconfdir}/default/am64-ppd-shaper \
"

CONFFILES:${PN} = "${sysconfdir}/default/am62-rx-bridge"
CONFFILES:am64-ppd-shaper = "${sysconfdir}/default/am64-ppd-shaper"
