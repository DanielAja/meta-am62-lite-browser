SUMMARY = "TI AM64x PPD video bridge & stream shaper packagegroup (Yocto Thud 2.6)"
DESCRIPTION = "Legacy Yocto Thud compatible packagegroup installing the C11/NEON \
am64-ppd-shaper, PPP asyncmap 0 + tc fq + iptables TCPMSS tuning, GStreamer ingest, \
and optional Cortex-R5F sub-microsecond pacer."
LICENSE = "MIT"

inherit packagegroup

RDEPENDS_${PN} = " \
    am64-ppd-shaper \
    am64-ppd-tuning \
    ppp \
    iptables \
    iproute2 \
    gstreamer1.0 \
    gstreamer1.0-plugins-base \
    gstreamer1.0-plugins-good \
"

RRECOMMENDS_${PN} = " \
    am64-r5f-pacer \
"
