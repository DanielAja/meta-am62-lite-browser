SUMMARY = "Companion TI AM64x PPD video bridge & stream shaper packagegroup"
DESCRIPTION = "Installs the AM64x Ethernet-to-PPD SW-RLNC video shaper, PPP/nftables/fq \
link tuning, and lightweight GStreamer ingest/forwarding plugins."
LICENSE = "MIT"

inherit packagegroup

RDEPENDS:${PN} = " \
    am64-ppd-shaper \
    am64-ppd-tuning \
    ppp \
    nftables \
    iproute2-tc \
    gstreamer1.0 \
    gstreamer1.0-plugins-base \
    gstreamer1.0-plugins-good \
"

RRECOMMENDS:${PN} = " \
    am64-r5f-pacer \
"
