SUMMARY = "TI AM64x PPD/PPP link tuning, nftables MSS clamping, and fq pacing"
DESCRIPTION = "Configures pppd options for minimal framing overhead (asyncmap 0, novj, \
mtu/mru 1492), nftables TCP SYN MSS clamping (set rt mtu), and lightweight fq qdisc \
pacing on ppp0 for the AM64x-to-AM62x video bridge."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

RDEPENDS:${PN} = " \
    ppp \
    nftables \
    iproute2-tc \
"

SRC_URI = " \
    file://pppd-am62-bridge.options \
    file://nftables-am64-ppd.conf \
    file://am64-ppd-tc.service \
"

S = "${WORKDIR}"

inherit systemd

SYSTEMD_SERVICE:${PN} = "am64-ppd-tc.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -d ${D}${sysconfdir}/ppp/peers
    install -m 0644 ${WORKDIR}/pppd-am62-bridge.options ${D}${sysconfdir}/ppp/peers/am62-bridge

    install -d ${D}${sysconfdir}/nftables
    install -m 0644 ${WORKDIR}/nftables-am64-ppd.conf ${D}${sysconfdir}/nftables/am64-ppd.conf

    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am64-ppd-tc.service ${D}${systemd_system_unitdir}/
}

FILES:${PN} = " \
    ${sysconfdir}/ppp/peers/am62-bridge \
    ${sysconfdir}/nftables/am64-ppd.conf \
    ${systemd_system_unitdir}/am64-ppd-tc.service \
"

CONFFILES:${PN} = " \
    ${sysconfdir}/ppp/peers/am62-bridge \
    ${sysconfdir}/nftables/am64-ppd.conf \
"
