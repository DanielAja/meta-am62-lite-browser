# WPE WebKit Scarthgap tuning for TI AM62x (512 MB RAM, Cortex-A53)
#
# Verified Igalia/meta-webkit (scarthgap) PACKAGECONFIG flags:
#   - video: enables GStreamer media pipeline
#   - mediasource: enables Media Source Extensions (MSE)
#   - Remove accessibility, gamepad, webrtc to reduce binary size and RAM usage
#
# Memory management (upstream WPE WebKit 2.44+):
#   MemoryPressureMonitor.cpp natively reads systemd cgroup v2 MemoryHigh/MemoryMax
#   thresholds (90% / 95%) configured in am62-sway-kiosk.service / am62-drm-kiosk.service.
#   Pair with JSC_useFTLJIT=0 at runtime for low-RAM Cortex-A53 targets.

PACKAGECONFIG:append = " video mediasource"
PACKAGECONFIG:remove = " accessibility gamepad webrtc"

# Enable external hole-punching so native DMA-BUF / GStreamer pipelines render
# directly onto tidss hardware overlay planes without WebKit texture compositing
EXTRA_OECMAKE:append = " -DUSE_EXTERNAL_HOLEPUNCH=ON"
