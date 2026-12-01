SUMMARY = "TI AM64x PPD/PPP link tuning, optional MSS clamping, and qdisc pacing"
DESCRIPTION = "Opt-in, non-destructive pppd peer options, optional nftables/iptables TCP SYN \
MSS clamping, and optional fq/cake qdisc pacing on ppp0 for the AM64x-to-AM62x video bridge."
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
    file://am64-ppd-net-apply \
    file://am64-ppd-tc.service \
"

S = "${WORKDIR}"

inherit systemd

# Non-destructive defaults: existing PPP/CAKE/iptables/nftables setups are never clobbered
AM64_PPD_IFACE ?= "ppp0"
AM64_PPD_LOCAL_IP ?= ""
AM64_PPD_REMOTE_IP ?= ""
AM64_PPD_BAUD ?= ""
AM64_PPD_CRTSCTS ?= "1"
AM64_PPD_NOCCP ?= "1"
AM64_PPD_MTU ?= ""
AM64_PPD_QDISC ?= "none"
AM64_PPD_CAKE_BANDWIDTH ?= ""
AM64_PPD_MSS_CLAMP ?= "0"

SYSTEMD_SERVICE:${PN} = "am64-ppd-tc.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -d ${D}${sysconfdir}/ppp/peers
    install -m 0644 ${WORKDIR}/pppd-am62-bridge.options ${D}${sysconfdir}/ppp/peers/am62-bridge

    if [ "${AM64_PPD_CRTSCTS}" = "1" ]; then
        echo "crtscts" >> ${D}${sysconfdir}/ppp/peers/am62-bridge
    fi
    if [ "${AM64_PPD_NOCCP}" = "1" ]; then
        echo "noccp" >> ${D}${sysconfdir}/ppp/peers/am62-bridge
    fi
    if [ -n "${AM64_PPD_BAUD}" ]; then
        echo "${AM64_PPD_BAUD}" >> ${D}${sysconfdir}/ppp/peers/am62-bridge
    fi
    if [ -n "${AM64_PPD_MTU}" ]; then
        echo "mtu ${AM64_PPD_MTU}" >> ${D}${sysconfdir}/ppp/peers/am62-bridge
        echo "mru ${AM64_PPD_MTU}" >> ${D}${sysconfdir}/ppp/peers/am62-bridge
    fi
    if [ -n "${AM64_PPD_LOCAL_IP}" ] && [ -n "${AM64_PPD_REMOTE_IP}" ]; then
        echo "${AM64_PPD_LOCAL_IP}:${AM64_PPD_REMOTE_IP}" >> ${D}${sysconfdir}/ppp/peers/am62-bridge
    fi

    install -d ${D}${sysconfdir}/default
    cat > ${D}${sysconfdir}/default/am64-ppd-tuning <<EOF
# Opt-in tuning defaults for am64-ppd-net-apply (non-destructive by default)
AM64_PPD_IFACE="${AM64_PPD_IFACE}"
AM64_PPD_QDISC="${AM64_PPD_QDISC}"
AM64_PPD_CAKE_BANDWIDTH="${AM64_PPD_CAKE_BANDWIDTH}"
AM64_PPD_MSS_CLAMP="${AM64_PPD_MSS_CLAMP}"
EOF
    chmod 0644 ${D}${sysconfdir}/default/am64-ppd-tuning

    install -d ${D}${sysconfdir}/nftables
    install -m 0644 ${WORKDIR}/nftables-am64-ppd.conf ${D}${sysconfdir}/nftables/am64-ppd.conf

    install -d ${D}${sbindir}
    install -m 0755 ${WORKDIR}/am64-ppd-net-apply ${D}${sbindir}/am64-ppd-net-apply

    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am64-ppd-tc.service ${D}${systemd_system_unitdir}/
}

FILES:${PN} = " \
    ${sysconfdir}/ppp/peers/am62-bridge \
    ${sysconfdir}/default/am64-ppd-tuning \
    ${sysconfdir}/nftables/am64-ppd.conf \
    ${sbindir}/am64-ppd-net-apply \
    ${systemd_system_unitdir}/am64-ppd-tc.service \
"

CONFFILES:${PN} = " \
    ${sysconfdir}/ppp/peers/am62-bridge \
    ${sysconfdir}/default/am64-ppd-tuning \
    ${sysconfdir}/nftables/am64-ppd.conf \
"
