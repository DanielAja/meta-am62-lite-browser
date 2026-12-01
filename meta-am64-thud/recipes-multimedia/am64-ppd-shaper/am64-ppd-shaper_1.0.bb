SUMMARY = "TI AM64x Ethernet-to-PPD SW-RLNC video stream shaper (Yocto Thud 2.6)"
DESCRIPTION = "Builds am64-ppd-shaper from the shared C11/ARM64-NEON source tree \
using direct CC compilation for full compatibility with Yocto Thud (GCC 8 / BitBake 1.40) \
with both SysVinit and optional systemd support."
HOMEPAGE = "https://github.com/DanielAja/meta-am62-lite-browser"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

inherit ${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'systemd', '', d)} update-rc.d

FILESEXTRAPATHS_prepend := "${THISDIR}/files:${THISDIR}/../../../sources:${THISDIR}/../../../recipes-multimedia/am62-stream-bridge/files:"

SRC_URI = " \
    file://am62-stream-bridge \
    file://am64-ppd-shaper.service \
    file://am64-ppd-shaper.default \
    file://am64-ppd-shaper.init \
"

S = "${WORKDIR}/am62-stream-bridge"

AM64_SHAPER_BIND_ADDR ?= "127.0.0.1"
AM64_SHAPER_LISTEN_PORT ?= "5000"
AM64_SHAPER_DST_IP ?= "169.254.254.2"
AM64_SHAPER_DST_PORT ?= "5004"
AM64_SHAPER_MAX_KBPS ?= "3500"

INITSCRIPT_NAME = "am64-ppd-shaper"
INITSCRIPT_PARAMS = "defaults 90 10"

AM64_ARCH_CFLAGS = ""
AM64_ARCH_CFLAGS_aarch64 = "-mcpu=cortex-a53+crc -mfix-cortex-a53-835769"
AM64_ARCH_LDFLAGS = ""
AM64_ARCH_LDFLAGS_aarch64 = "-mfix-cortex-a53-843419"

do_compile() {
    ${CC} ${CFLAGS} -std=c11 -O3 -Wall -Wextra \
        ${AM64_ARCH_CFLAGS} \
        -I${S}/include \
        ${S}/src/am62_gf256.c \
        ${S}/src/am62_sw_rlnc.c \
        ${S}/src/am62_congestion.c \
        ${S}/src/am62_raw_transport.c \
        ${S}/src/am64_ppd_shaper.c \
        ${LDFLAGS} ${AM64_ARCH_LDFLAGS} -lm \
        -o ${B}/am64-ppd-shaper
}

do_install() {
    install -d ${D}${bindir}
    install -m 0755 ${B}/am64-ppd-shaper ${D}${bindir}/am64-ppd-shaper

    install -d ${D}${sysconfdir}/default
    install -m 0644 ${WORKDIR}/am64-ppd-shaper.default ${D}${sysconfdir}/default/am64-ppd-shaper
    sed -i \
        -e "s|^AM64_SHAPER_BIND_ADDR=.*|AM64_SHAPER_BIND_ADDR=\"${AM64_SHAPER_BIND_ADDR}\"|" \
        -e "s|^AM64_SHAPER_LISTEN_PORT=.*|AM64_SHAPER_LISTEN_PORT=\"${AM64_SHAPER_LISTEN_PORT}\"|" \
        -e "s|^AM64_SHAPER_DST_IP=.*|AM64_SHAPER_DST_IP=\"${AM64_SHAPER_DST_IP}\"|" \
        -e "s|^AM64_SHAPER_DST_PORT=.*|AM64_SHAPER_DST_PORT=\"${AM64_SHAPER_DST_PORT}\"|" \
        -e "s|^AM64_SHAPER_MAX_KBPS=.*|AM64_SHAPER_MAX_KBPS=\"${AM64_SHAPER_MAX_KBPS}\"|" \
        ${D}${sysconfdir}/default/am64-ppd-shaper

    install -d ${D}${sysconfdir}/init.d
    install -m 0755 ${WORKDIR}/am64-ppd-shaper.init ${D}${sysconfdir}/init.d/am64-ppd-shaper

    if ${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'true', 'false', d)}; then
        install -d ${D}${systemd_system_unitdir}
        install -m 0644 ${WORKDIR}/am64-ppd-shaper.service ${D}${systemd_system_unitdir}/am64-ppd-shaper.service
    fi
}

SYSTEMD_SERVICE_${PN} = "${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'am64-ppd-shaper.service', '', d)}"
SYSTEMD_AUTO_ENABLE_${PN} = "${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'enable', 'disable', d)}"

CONFFILES_${PN} = "${sysconfdir}/default/am64-ppd-shaper"
FILES_${PN} = " \
    ${bindir}/am64-ppd-shaper \
    ${sysconfdir}/default/am64-ppd-shaper \
    ${sysconfdir}/init.d/am64-ppd-shaper \
    ${@bb.utils.contains('DISTRO_FEATURES', 'systemd', '${systemd_system_unitdir}/am64-ppd-shaper.service', '', d)} \
"
