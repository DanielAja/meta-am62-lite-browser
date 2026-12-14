SUMMARY = "TI AM64x WAN optimization proxy (Yocto Thud 2.6)"
DESCRIPTION = "Builds am64-wan-proxy (FastCDC/Zstd priority muxer + NEON 64x64 tile-delta) \
from the shared C11/ARM64-NEON source tree using direct CC compilation for full \
compatibility with Yocto Thud (GCC 8 / BitBake 1.40) with both SysVinit and optional \
systemd support."
HOMEPAGE = "https://github.com/DanielAja/meta-am62-lite-browser"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

DEPENDS = "zstd"

inherit ${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'systemd', '', d)} update-rc.d

FILESEXTRAPATHS_prepend := "${THISDIR}/files:${THISDIR}/../../../sources:${THISDIR}/../../../recipes-connectivity/am62-wan-proxy/files:"

SRC_URI = " \
    file://am62-wan-proxy \
    file://am64-wan-proxy.service \
    file://am62-wan-proxy.default \
    file://am64-wan-proxy.init \
"

S = "${WORKDIR}/am62-wan-proxy"

AM64_WAN_BIND_ADDR ?= "169.254.254.1"
AM64_WAN_PROXY_PORT ?= "8081"
AM64_WAN_UPSTREAM_ADDR ?= "127.0.0.1:80"

INITSCRIPT_NAME = "am64-wan-proxy"
INITSCRIPT_PARAMS = "defaults 91 09"

AM64_ARCH_CFLAGS = ""
AM64_ARCH_CFLAGS_aarch64 = "-mcpu=cortex-a53+crc -mfix-cortex-a53-835769"
AM64_ARCH_LDFLAGS = ""
AM64_ARCH_LDFLAGS_aarch64 = "-mfix-cortex-a53-843419"

do_compile() {
    ${CC} ${CFLAGS} -std=c11 -O3 -Wall -Wextra \
        ${AM64_ARCH_CFLAGS} \
        -I${S}/include \
        ${S}/src/am62_fastcdc.c \
        ${S}/src/am62_tile_delta.c \
        ${S}/src/am62_wan_mux.c \
        ${S}/src/am64_wan_proxy.c \
        ${LDFLAGS} ${AM64_ARCH_LDFLAGS} -lzstd -lpthread -lm \
        -o ${B}/am64-wan-proxy
}

do_install() {
    install -d ${D}${bindir}
    install -m 0755 ${B}/am64-wan-proxy ${D}${bindir}/am64-wan-proxy

    install -d ${D}${sysconfdir}/default
    install -m 0644 ${WORKDIR}/am62-wan-proxy.default ${D}${sysconfdir}/default/am62-wan-proxy
    sed -i \
        -e "s|^AM64_WAN_BIND_ADDR=.*|AM64_WAN_BIND_ADDR=\"${AM64_WAN_BIND_ADDR}\"|" \
        -e "s|^AM64_WAN_PROXY_PORT=.*|AM64_WAN_PROXY_PORT=${AM64_WAN_PROXY_PORT}|" \
        -e "s|^AM64_WAN_UPSTREAM_ADDR=.*|AM64_WAN_UPSTREAM_ADDR=\"${AM64_WAN_UPSTREAM_ADDR}\"|" \
        ${D}${sysconfdir}/default/am62-wan-proxy

    install -d ${D}${sysconfdir}/init.d
    install -m 0755 ${WORKDIR}/am64-wan-proxy.init ${D}${sysconfdir}/init.d/am64-wan-proxy

    if ${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'true', 'false', d)}; then
        install -d ${D}${systemd_system_unitdir}
        install -m 0644 ${WORKDIR}/am64-wan-proxy.service ${D}${systemd_system_unitdir}/am64-wan-proxy.service
    fi
}

SYSTEMD_SERVICE_${PN} = "${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'am64-wan-proxy.service', '', d)}"
SYSTEMD_AUTO_ENABLE_${PN} = "${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'enable', 'disable', d)}"

CONFFILES_${PN} = "${sysconfdir}/default/am62-wan-proxy"
FILES_${PN} = " \
    ${bindir}/am64-wan-proxy \
    ${sysconfdir}/default/am62-wan-proxy \
    ${sysconfdir}/init.d/am64-wan-proxy \
    ${@bb.utils.contains('DISTRO_FEATURES', 'systemd', '${systemd_system_unitdir}/am64-wan-proxy.service', '', d)} \
"
