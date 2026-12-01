SUMMARY = "TI AM64x Ethernet-to-PPP/PPD bridge tuning (Yocto Thud 2.6)"
DESCRIPTION = "Opt-in, non-destructive pppd peer options, optional tc fq/cake egress pacing, \
and optional iptables/nftables TCP MSS clamping for Yocto Thud (SysVinit and systemd)."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

inherit ${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'systemd', '', d)} update-rc.d

FILESEXTRAPATHS_prepend := "${THISDIR}/files:${THISDIR}/../../../recipes-am64/am64-ppd-tuning/files:"

SRC_URI = " \
    file://pppd-am62-bridge.options \
    file://nftables-am64-ppd.conf \
    file://am64-ppd-net-apply \
    file://am64-ppd-tc-thud.service \
    file://am64-ppd-tuning.init \
"

# Non-destructive defaults: existing PPP/CAKE/iptables setups are never clobbered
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

INITSCRIPT_NAME = "am64-ppd-tuning"
INITSCRIPT_PARAMS = "defaults 85 15"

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

    install -d ${D}${sysconfdir}/init.d
    install -m 0755 ${WORKDIR}/am64-ppd-tuning.init ${D}${sysconfdir}/init.d/am64-ppd-tuning

    if ${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'true', 'false', d)}; then
        install -d ${D}${systemd_system_unitdir}
        install -m 0644 ${WORKDIR}/am64-ppd-tc-thud.service ${D}${systemd_system_unitdir}/am64-ppd-tc-thud.service
    fi
}

RDEPENDS_${PN} = "ppp iptables iproute2"
SYSTEMD_SERVICE_${PN} = "${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'am64-ppd-tc-thud.service', '', d)}"
SYSTEMD_AUTO_ENABLE_${PN} = "${@bb.utils.contains('DISTRO_FEATURES', 'systemd', 'enable', 'disable', d)}"

CONFFILES_${PN} = " \
    ${sysconfdir}/ppp/peers/am62-bridge \
    ${sysconfdir}/default/am64-ppd-tuning \
    ${sysconfdir}/nftables/am64-ppd.conf \
"
FILES_${PN} = " \
    ${sysconfdir}/ppp/peers/am62-bridge \
    ${sysconfdir}/default/am64-ppd-tuning \
    ${sysconfdir}/nftables/am64-ppd.conf \
    ${sysconfdir}/init.d/am64-ppd-tuning \
    ${sbindir}/am64-ppd-net-apply \
    ${@bb.utils.contains('DISTRO_FEATURES', 'systemd', '${systemd_system_unitdir}/am64-ppd-tc-thud.service', '', d)} \
"
