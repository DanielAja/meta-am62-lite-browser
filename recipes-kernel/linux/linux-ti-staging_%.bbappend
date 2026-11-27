# TI AM62x 512 MB RAM media, CMA DMA-BUF, LZ4 zram, and PPD/PPP kernel fragment

FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

SRC_URI:append = " file://am62-512mb-media.cfg"
