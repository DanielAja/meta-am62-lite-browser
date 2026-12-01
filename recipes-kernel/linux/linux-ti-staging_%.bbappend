# TI AM62x opt-in kernel fragments for media/PPD bridge & 512 MB RAM trimming
#
# Both fragments are disabled by default so dropping this layer into an
# existing vendor BSP never silently alters kernel defconfig or disables
# IPv6/Wi-Fi/BT/filesystems. Enable in local.conf as needed:
#   AM62_KERNEL_MEDIA_CFG = "1"         # Safe DRM/DMA-BUF/LZ4-zram/PPP/nftables enablers
#   AM62_KERNEL_AGGRESSIVE_TRIM = "1"   # Opt-in 64 MiB CMA, PREEMPT/NO_HZ_FULL, strip unused subsystems

FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

AM62_KERNEL_MEDIA_CFG ?= "0"
AM62_KERNEL_AGGRESSIVE_TRIM ?= "0"

SRC_URI:append = " \
    ${@'file://am62-media-core.cfg' if d.getVar('AM62_KERNEL_MEDIA_CFG') == '1' else ''} \
    ${@'file://am62-512mb-trim.cfg' if d.getVar('AM62_KERNEL_AGGRESSIVE_TRIM') == '1' else ''} \
"
