SUMMARY = "TI AM64x Cortex-R5F sub-microsecond hardware pacer (Yocto Thud 2.6)"
DESCRIPTION = "Installs the shared-memory A53<->R5F IPC headers, zero-FP pacer static \
library, K3 AM642 DT overlay source, and remoteproc loader helper for Yocto Thud."
HOMEPAGE = "https://github.com/DanielAja/meta-am62-lite-browser"
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

FILESEXTRAPATHS_prepend := "${THISDIR}/../../../sources:${THISDIR}/../../../recipes-am64/am64-r5f-pacer/files:"

SRC_URI = " \
    file://am64-r5f-pacer \
    file://k3-am642-r5f-ppd-pacer.dtso \
    file://am64-r5f-load \
"

S = "${WORKDIR}/am64-r5f-pacer"

do_compile() {
    ${CC} ${CFLAGS} -std=c11 -O3 -Wall -Wextra -mgeneral-regs-only \
        -I${S}/include -c ${S}/src/am64_r5f_pacer.c -o ${B}/am64_r5f_pacer.o
    ${AR} rcs ${B}/libam64_r5f_pacer.a ${B}/am64_r5f_pacer.o
}

do_install() {
    install -d ${D}${includedir}/am64-r5f-pacer
    install -m 0644 ${S}/include/am64_r5f_ipc.h ${D}${includedir}/am64-r5f-pacer/
    install -m 0644 ${S}/include/am64_r5f_pacer.h ${D}${includedir}/am64-r5f-pacer/

    install -d ${D}${libdir}
    install -m 0644 ${B}/libam64_r5f_pacer.a ${D}${libdir}/

    install -d ${D}${datadir}/am64-r5f-pacer
    install -m 0644 ${WORKDIR}/k3-am642-r5f-ppd-pacer.dtso ${D}${datadir}/am64-r5f-pacer/
    install -m 0644 ${S}/src/am64_r5f_main.c ${D}${datadir}/am64-r5f-pacer/

    install -d ${D}${sbindir}
    install -m 0755 ${WORKDIR}/am64-r5f-load ${D}${sbindir}/am64-r5f-load
}

RDEPENDS_${PN} = "bash"
FILES_${PN} = " \
    ${sbindir}/am64-r5f-load \
    ${datadir}/am64-r5f-pacer \
"
FILES_${PN}-staticdev = "${libdir}/libam64_r5f_pacer.a"
FILES_${PN}-dev = "${includedir}/am64-r5f-pacer"
