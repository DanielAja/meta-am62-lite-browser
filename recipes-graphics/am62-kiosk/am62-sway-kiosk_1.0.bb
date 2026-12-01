SUMMARY = "Sway/wlroots kiosk configuration and JS shims for TI AM62x WPE WebKit"
DESCRIPTION = "Provides two packages: (1) am62-sway-kiosk-runtime, a non-conflicting drop-in \
runtime (browser launcher, D-Bus device probe, /etc/default/am62-kiosk, touch/video JS shims, \
and /etc/sway/config.d/90-am62-lite-browser.conf) safe for existing vendor Sway sessions \
(e.g. User=swayuser) with zero tty1 collision; and (2) am62-sway-kiosk, an opt-in standalone \
tty1 Sway kiosk session with cgroup v2 memory guardrails."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

PACKAGES =+ "${PN}-runtime"

RDEPENDS:${PN}-runtime = "bash"

RDEPENDS:${PN} = " \
    ${PN}-runtime \
    sway \
    seatd \
"

RCONFLICTS:${PN} = "am62-drm-kiosk"

SRC_URI = " \
    file://90-am62-lite-browser.conf \
    file://sway-kiosk.conf \
    file://am62-sway-kiosk.service \
    file://am62-browser-launch \
    file://am62-device-probe \
    file://am62-kiosk.default \
    file://am62-touch-shim.js \
    file://am62-video-shim.js \
"

S = "${WORKDIR}"

inherit systemd

# Configurable display, touch, and browser runtime defaults
AM62_SWAY_OUTPUT ?= "LVDS-1"
AM62_SWAY_MODE ?= ""
AM62_SWAY_TRANSFORM ?= ""
AM62_TOUCH_DEVICE ?= "type:touch"
AM62_TOUCH_CALIBRATION ?= "1 0 0 0 1 0"
AM62_KIOSK_URL ?= "http://169.254.254.1/"
AM62_PROBE_URLS ?= ""
AM62_COG_PLATFORM ?= "auto"
AM62_GST_MAX_THREADS ?= "4"

# Opt-in standalone tty1 Sway session ownership (default "0" to avoid colliding with
# an existing vendor sway.service; enabled in am62-lite-sway-image.bb).
AM62_SWAY_OWN_SESSION ?= "0"

SYSTEMD_PACKAGES = "${PN}"
SYSTEMD_SERVICE:${PN} = "am62-sway-kiosk.service"
SYSTEMD_AUTO_ENABLE:${PN} = "${@'enable' if d.getVar('AM62_SWAY_OWN_SESSION') == '1' else 'disable'}"

do_configure[noexec] = "1"
do_compile[noexec] = "1"

do_install() {
    # Standalone tty1 Sway session files (${PN})
    install -d ${D}${sysconfdir}/sway
    install -m 0644 ${WORKDIR}/sway-kiosk.conf ${D}${sysconfdir}/sway/kiosk.conf

    install -d ${D}${systemd_system_unitdir}
    install -m 0644 ${WORKDIR}/am62-sway-kiosk.service ${D}${systemd_system_unitdir}/

    # Non-conflicting runtime files (${PN}-runtime)
    install -d ${D}${sysconfdir}/sway/config.d
    {
        while IFS= read -r line; do
            if [ "${line}" = "@AM62_SWAY_OUTPUT_BLOCK@" ]; then
                if [ -n "${AM62_SWAY_MODE}" ] || [ -n "${AM62_SWAY_TRANSFORM}" ]; then
                    printf 'output %s {\n' "${AM62_SWAY_OUTPUT}"
                    if [ -n "${AM62_SWAY_MODE}" ]; then
                        printf '    mode %s\n' "${AM62_SWAY_MODE}"
                    fi
                    if [ -n "${AM62_SWAY_TRANSFORM}" ]; then
                        printf '    transform %s\n' "${AM62_SWAY_TRANSFORM}"
                    fi
                    printf '}\n'
                else
                    printf '# Optional output override (set AM62_SWAY_MODE / AM62_SWAY_TRANSFORM in local.conf):\n'
                    printf '# output %s {\n#     mode 1024x600\n#     transform 180\n# }\n' "${AM62_SWAY_OUTPUT}"
                fi
            else
                printf '%s\n' "${line}"
            fi
        done < ${WORKDIR}/90-am62-lite-browser.conf
    } > ${D}${sysconfdir}/sway/config.d/90-am62-lite-browser.conf
    chmod 0644 ${D}${sysconfdir}/sway/config.d/90-am62-lite-browser.conf
    sed -i \
        -e "s|@AM62_SWAY_OUTPUT@|${AM62_SWAY_OUTPUT}|g" \
        -e "s|@AM62_TOUCH_DEVICE@|${AM62_TOUCH_DEVICE}|g" \
        -e "s|@AM62_TOUCH_CALIBRATION@|${AM62_TOUCH_CALIBRATION}|g" \
        ${D}${sysconfdir}/sway/config.d/90-am62-lite-browser.conf

    install -d ${D}${bindir}
    install -m 0755 ${WORKDIR}/am62-browser-launch ${D}${bindir}/am62-browser-launch
    install -m 0755 ${WORKDIR}/am62-device-probe ${D}${bindir}/am62-device-probe

    install -d ${D}${sysconfdir}/default
    install -m 0644 ${WORKDIR}/am62-kiosk.default ${D}${sysconfdir}/default/am62-kiosk
    sed -i \
        -e 's|^AM62_KIOSK_URL=.*|AM62_KIOSK_URL="${AM62_KIOSK_URL}"|' \
        -e 's|^AM62_PROBE_URLS=.*|AM62_PROBE_URLS="${AM62_PROBE_URLS}"|' \
        -e 's|^AM62_COG_PLATFORM=.*|AM62_COG_PLATFORM="${AM62_COG_PLATFORM}"|' \
        -e 's|^AM62_GST_MAX_THREADS=.*|AM62_GST_MAX_THREADS=${AM62_GST_MAX_THREADS}|' \
        ${D}${sysconfdir}/default/am62-kiosk

    install -d ${D}${datadir}/am62-kiosk
    install -m 0644 ${WORKDIR}/am62-touch-shim.js ${D}${datadir}/am62-kiosk/am62-touch-shim.js
    install -m 0644 ${WORKDIR}/am62-video-shim.js ${D}${datadir}/am62-kiosk/am62-video-shim.js
}

FILES:${PN}-runtime = " \
    ${bindir}/am62-browser-launch \
    ${bindir}/am62-device-probe \
    ${sysconfdir}/default/am62-kiosk \
    ${datadir}/am62-kiosk/am62-touch-shim.js \
    ${datadir}/am62-kiosk/am62-video-shim.js \
    ${sysconfdir}/sway/config.d/90-am62-lite-browser.conf \
"

CONFFILES:${PN}-runtime = " \
    ${sysconfdir}/default/am62-kiosk \
    ${sysconfdir}/sway/config.d/90-am62-lite-browser.conf \
"

FILES:${PN} = " \
    ${sysconfdir}/sway/kiosk.conf \
    ${systemd_system_unitdir}/am62-sway-kiosk.service \
"

CONFFILES:${PN} = " \
    ${sysconfdir}/sway/kiosk.conf \
"
