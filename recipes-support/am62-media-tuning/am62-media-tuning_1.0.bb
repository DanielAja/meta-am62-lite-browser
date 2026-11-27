SUMMARY = "512 MB RAM, LZ4 zram, IRQ/QoS, and video benchmark tuning for TI AM62x"
DESCRIPTION = "Installs sysctl tuning for 512 MB RAM systems, a 128 MB LZ4 zram swap \
service (lower Cortex-A53 CPU overhead than zstd during software H.264 decode), \
Core 0 IRQ pinning + Cores 1-3 governor & tidss RT QoS tuning, and the on-target \
am62-video-bench tidss/GStreamer/RAM profiler."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

RDEPENDS:${PN} = " \
    bash \
    util-linux-chrt \
    util-linux-zramctl \
    util-linux-mkswap \
    util-linux-swaponoff \
"

SRC_URI = " \
    file://99-am62-512mb.conf \
    file://am62-zram.service \
    file://am62-zram-setup \
    file://am62-irq-qos-tune \
    file://am62-irq-qos-tune.service \
    file://am62-video-bench \
"

S = "${WORKDIR}"

inherit systemd

SYSTEMD_SERVICE:${PN} = " \
    am62-zram.service \
    am62-irq-qos-tune.service \
"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    install -d ${D}${sysconfdir}/sysctl.d
    install -m 0644 ${WORKDIR}/99-am62-512mb.conf ${D}${sysconfdir}/sysctl.d/99-am62-512mb.conf

    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am62-zram.service ${D}${systemd_system_unitdir}/
    install -m 0644 ${WORKDIR}/am62-irq-qos-tune.service ${D}${systemd_system_unitdir}/

    install -d ${D}${sbindir}
    install -m 0755 ${WORKDIR}/am62-zram-setup ${D}${sbindir}/am62-zram-setup
    install -m 0755 ${WORKDIR}/am62-irq-qos-tune ${D}${sbindir}/am62-irq-qos-tune

    install -d ${D}${bindir}
    install -m 0755 ${WORKDIR}/am62-video-bench ${D}${bindir}/am62-video-bench
}

FILES:${PN} = " \
    ${sysconfdir}/sysctl.d/99-am62-512mb.conf \
    ${systemd_system_unitdir}/am62-zram.service \
    ${systemd_system_unitdir}/am62-irq-qos-tune.service \
    ${sbindir}/am62-zram-setup \
    ${sbindir}/am62-irq-qos-tune \
    ${bindir}/am62-video-bench \
"

CONFFILES:${PN} = "${sysconfdir}/sysctl.d/99-am62-512mb.conf"
