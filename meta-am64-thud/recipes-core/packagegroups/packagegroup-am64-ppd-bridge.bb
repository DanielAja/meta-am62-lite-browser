SUMMARY = "TI AM64x PPD video bridge & stream shaper packagegroup (Yocto Thud 2.6)"
DESCRIPTION = "Legacy Yocto Thud compatible packagegroup installing the C11/NEON \
am64-ppd-shaper, optional opt-in PPP/qdisc/TCPMSS tuning (AM64_PPD_TUNING=1), \
GStreamer ingest, and optional Cortex-R5F sub-microsecond pacer."
LICENSE = "MIT"

inherit packagegroup

# Keep am64-ppd-tuning opt-in so existing 3 Mbaud crtscts PPP + CAKE/iptables setups
# are never modified unless explicitly requested with AM64_PPD_TUNING = "1".
AM64_PPD_TUNING ?= "0"

RDEPENDS_${PN} = " \
    am64-ppd-shaper \
    ${@bb.utils.conditional('AM64_PPD_TUNING', '1', 'am64-ppd-tuning', '', d)} \
    ppp \
    iptables \
    iproute2 \
    gstreamer1.0 \
    gstreamer1.0-plugins-base \
    gstreamer1.0-plugins-good \
"

RRECOMMENDS_${PN} = " \
    am64-r5f-pacer \
    am64-wan-proxy \
"
