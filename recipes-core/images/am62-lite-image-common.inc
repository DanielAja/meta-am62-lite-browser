# Common image definitions for TI AM62x 512 MB RAM Lite Browser images

SUMMARY ?= "Minimal TI AM62x 512 MB WPE WebKit media kiosk image"
LICENSE = "MIT"

inherit core-image

# Minimal SSH access for bring-up and field diagnostics; avoid heavy X11/debug tools
IMAGE_FEATURES += "ssh-server-dropbear"

# Kiosk services (am62-sway-kiosk / am62-drm-kiosk) are WantedBy=graphical.target.
# Without x11-base or weston in IMAGE_FEATURES, Yocto defaults to multi-user.target!
SYSTEMD_DEFAULT_TARGET = "graphical.target"

# Base runtime utilities needed on 512 MB AM62x hardware
IMAGE_INSTALL = " \
    packagegroup-core-boot \
    kernel-modules \
    seatd \
    libdrm-tests \
    util-linux-zramctl \
    util-linux-mkswap \
    util-linux-swaponoff \
    iproute2 \
    ppp \
    ca-certificates \
    ${CORE_IMAGE_EXTRA_INSTALL} \
"

# Keep rootfs compact while leaving modest headroom for logs and runtime state
IMAGE_OVERHEAD_FACTOR = "1.15"
IMAGE_ROOTFS_EXTRA_SPACE = "65536"
