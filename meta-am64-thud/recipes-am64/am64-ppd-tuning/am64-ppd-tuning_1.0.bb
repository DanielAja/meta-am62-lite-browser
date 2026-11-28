SUMMARY = "TI AM64x Ethernet-to-PPP/PPD bridge tuning (Yocto Thud 2.6)"
DESCRIPTION = "Installs zero-stuffing pppd peer options (asyncmap 0, novj, mtu 1492), \
tc fq egress pacing, and iptables/nftables TCP MSS clamping for Yocto Thud."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

inherit systemd

FILESEXTRAPATHS_prepend := "${THISDIR}/files:${THISDIR}/../../../recipes-am64/am64-ppd-tuning/files:"

SRC_URI = " \
    file://pppd-am62-bridge.options \
    file://nftables-am64-ppd.conf \
    file://am64-ppd-net-apply \
    file://am64-ppd-tc-thud.service \
"

do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -d ${D}${sysconfdir}/ppp/peers
    install -m 0644 ${WORKDIR}/pppd-am62-bridge.options ${D}${sysconfdir}/ppp/peers/am62-bridge

    install -d ${D}${sysconfdir}/nftables
    install -m 0644 ${WORKDIR}/nftables-am64-ppd.conf ${D}${sysconfdir}/nftables/am64-ppd.conf

    install -d ${D}${sbindir}
    install -m 0755 ${WORKDIR}/am64-ppd-net-apply ${D}${sbindir}/am64-ppd-net-apply

    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am64-ppd-tc-thud.service ${D}${systemd_system_unitdir}/am64-ppd-tc-thud.service
}

RDEPENDS_${PN} = "ppp iptables iproute2"
SYSTEMD_SERVICE_${PN} = "am64-ppd-tc-thud.service"
SYSTEMD_AUTO_ENABLE_${PN} = "enable"

CONFFILES_${PN} = " \
    ${sysconfdir}/ppp/peers/am62-bridge \
    ${sysconfdir}/nftables/am64-ppd.conf \
"
FILES_${PN} = " \
    ${sysconfdir}/ppp/peers/am62-bridge \
    ${sysconfdir}/nftables/am64-ppd.conf \
    ${sbindir}/am64-ppd-net-apply \
    ${systemd_system_unitdir}/am64-ppd-tc-thud.service \
"
