SUMMARY = "TI AM62x/AM64x split-proxy WAN optimizer & Angular/HMI asset cache over PPP"
DESCRIPTION = "Builds am62-edge-proxy (AM62x local HTTP asset cache and Zstd/FastCDC \
WAN demuxer) and am64-wan-proxy (AM64x FastCDC/Zstd priority muxer with NEON 64x64 \
tile-delta compression for low-motion HMI alongside 720p H.264 video pass-through)."
HOMEPAGE = "https://github.com/DanielAja/meta-am62-lite-browser"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

DEPENDS = "zstd"

FILESEXTRAPATHS:prepend := "${THISDIR}/../../sources:${THISDIR}/files:"

SRC_URI = " \
    file://am62-wan-proxy \
    file://am62-edge-proxy.service \
    file://am64-wan-proxy.service \
    file://am62-wan-proxy.default \
"

S = "${WORKDIR}/am62-wan-proxy"

inherit meson pkgconfig systemd

# Configurable defaults for am62-edge-proxy & am64-wan-proxy
AM62_EDGE_PROXY_PORT ?= "8080"
AM62_EDGE_CACHE_MB ?= "24"
AM64_WAN_PROXY_ADDR ?= "169.254.254.1:8081"
AM64_WAN_BIND_ADDR ?= "169.254.254.1"
AM64_WAN_PROXY_PORT ?= "8081"
AM64_WAN_UPSTREAM_ADDR ?= "127.0.0.1:80"

# Split AM64 peer proxy into its own package and share /etc/default/am62-wan-proxy
# via ${PN}-config so both ${PN} and am64-wan-proxy receive the defaults file with
# zero file collision if installed together.
PACKAGES =+ "am64-wan-proxy ${PN}-config"

RDEPENDS:${PN} += "${PN}-config"
RDEPENDS:am64-wan-proxy += "${PN}-config"

SYSTEMD_PACKAGES = "${PN} am64-wan-proxy"
SYSTEMD_SERVICE:${PN} = "am62-edge-proxy.service"
SYSTEMD_SERVICE:am64-wan-proxy = "am64-wan-proxy.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"
SYSTEMD_AUTO_ENABLE:am64-wan-proxy = "enable"

do_install:append() {
    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am62-edge-proxy.service ${D}${systemd_system_unitdir}/
    install -m 0644 ${WORKDIR}/am64-wan-proxy.service ${D}${systemd_system_unitdir}/

    install -d ${D}${sysconfdir}/default
    install -m 0644 ${WORKDIR}/am62-wan-proxy.default ${D}${sysconfdir}/default/am62-wan-proxy
    sed -i \
        -e "s|^AM62_EDGE_PROXY_PORT=.*|AM62_EDGE_PROXY_PORT=${AM62_EDGE_PROXY_PORT}|" \
        -e "s|^AM62_EDGE_CACHE_MB=.*|AM62_EDGE_CACHE_MB=${AM62_EDGE_CACHE_MB}|" \
        -e "s|^AM64_WAN_PROXY_ADDR=.*|AM64_WAN_PROXY_ADDR=\"${AM64_WAN_PROXY_ADDR}\"|" \
        -e "s|^AM64_WAN_BIND_ADDR=.*|AM64_WAN_BIND_ADDR=\"${AM64_WAN_BIND_ADDR}\"|" \
        -e "s|^AM64_WAN_PROXY_PORT=.*|AM64_WAN_PROXY_PORT=${AM64_WAN_PROXY_PORT}|" \
        -e "s|^AM64_WAN_UPSTREAM_ADDR=.*|AM64_WAN_UPSTREAM_ADDR=\"${AM64_WAN_UPSTREAM_ADDR}\"|" \
        ${D}${sysconfdir}/default/am62-wan-proxy
}

FILES:${PN} = " \
    ${bindir}/am62-edge-proxy \
    ${systemd_system_unitdir}/am62-edge-proxy.service \
"

FILES:am64-wan-proxy = " \
    ${bindir}/am64-wan-proxy \
    ${systemd_system_unitdir}/am64-wan-proxy.service \
"

FILES:${PN}-config = " \
    ${sysconfdir}/default/am62-wan-proxy \
"

CONFFILES:${PN}-config = "${sysconfdir}/default/am62-wan-proxy"
