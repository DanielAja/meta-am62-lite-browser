SUMMARY = "TI AM64x Cortex-R5F sub-microsecond hardware pacer IPC, DT overlay, and remoteproc loader"
DESCRIPTION = "Installs the cache-line aligned lock-free A53-to-R5F IPC headers and pacer \
static library (am64-r5f-pacer), the TI K3 AM642 Device Tree overlay reserving the 2 MiB \
0xA5000000 shared IPC carveout for main_r5fss0_core0, and the am64-r5f-load helper script \
for remoteproc0 lifecycle and live telemetry inspection."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

FILESEXTRAPATHS:prepend := "${THISDIR}/../../sources:${THISDIR}/files:"

SRC_URI = " \
    file://am64-r5f-pacer \
    file://k3-am642-r5f-ppd-pacer.dtso \
    file://am64-r5f-load \
"

S = "${WORKDIR}/am64-r5f-pacer"

inherit meson

RDEPENDS:${PN} = "bash"

do_install:append() {
    # Install TI K3 AM642 Device Tree overlay source for 0xA5000000 IPC carveout
    install -d ${D}${datadir}/am64-r5f-pacer
    install -m 0644 ${WORKDIR}/k3-am642-r5f-ppd-pacer.dtso \
        ${D}${datadir}/am64-r5f-pacer/k3-am642-r5f-ppd-pacer.dtso

    # Install bare-metal R5F entry source reference for TI MCU+ SDK firmware builds
    install -m 0644 ${S}/src/am64_r5f_main.c \
        ${D}${datadir}/am64-r5f-pacer/am64_r5f_main.c

    # Install remoteproc loader & telemetry inspection helper
    install -d ${D}${bindir}
    install -m 0755 ${WORKDIR}/am64-r5f-load ${D}${bindir}/am64-r5f-load
}

FILES:${PN} = " \
    ${bindir}/am64-r5f-load \
    ${datadir}/am64-r5f-pacer/k3-am642-r5f-ppd-pacer.dtso \
    ${datadir}/am64-r5f-pacer/am64_r5f_main.c \
"

FILES:${PN}-dev += " \
    ${includedir}/am64-r5f-pacer/am64_r5f_ipc.h \
    ${includedir}/am64-r5f-pacer/am64_r5f_pacer.h \
"

FILES:${PN}-staticdev += " \
    ${libdir}/libam64_r5f_pacer.a \
"
