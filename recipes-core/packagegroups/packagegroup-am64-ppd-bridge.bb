SUMMARY = "Companion TI AM64x PPD video bridge & stream shaper packagegroup"
DESCRIPTION = "Installs the AM64x Ethernet-to-PPD SW-RLNC video shaper, optional opt-in \
PPP/nftables/qdisc link tuning (AM64_PPD_TUNING=1), and lightweight GStreamer ingest/forwarding plugins."
LICENSE = "MIT"

inherit packagegroup

# Keep am64-ppd-tuning opt-in so existing 3 Mbaud crtscts PPP + CAKE/iptables setups
# are never modified unless explicitly requested with AM64_PPD_TUNING = "1".
AM64_PPD_TUNING ?= "0"

RDEPENDS:${PN} = " \
    am64-ppd-shaper \
    ${@bb.utils.conditional('AM64_PPD_TUNING', '1', 'am64-ppd-tuning', '', d)} \
    ppp \
    nftables \
    iproute2-tc \
    gstreamer1.0 \
    gstreamer1.0-plugins-base \
    gstreamer1.0-plugins-good \
"

RRECOMMENDS:${PN} = " \
    am64-r5f-pacer \
    am64-wan-proxy \
"
