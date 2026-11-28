# Drop-in include for existing TI AM64x Yocto Thud (2.6) builds
#
# Usage in conf/local.conf (after adding meta-am62-lite-browser/meta-am64-thud to bblayers.conf):
#   require conf/include/am64-ppd-bridge-thud.inc

IMAGE_INSTALL_append = " packagegroup-am64-ppd-bridge"
