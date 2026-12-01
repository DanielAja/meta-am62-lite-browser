# WPE WebKit Kirkstone (2.38) / Scarthgap (2.44+) tuning for TI AM62x (512 MB RAM, Cortex-A53)
#
# Verified Igalia/meta-webkit (kirkstone & scarthgap) PACKAGECONFIG flags:
#   - video: enables GStreamer media pipeline
#   - mediasource: enables Media Source Extensions (MSE)
#   - Remove accessibility, gamepad, webrtc to reduce binary size and RAM usage
#
# Memory-pressure knobs (WPE WebKit 2.38+ on 512 MB AM62x):
#   - Runtime JIT caps: export `JSC_useFTLJIT=0` (saves ~30-50 MB RAM; default in
#     /etc/default/am62-kiosk and am62-browser-launch). For ultra-light static dashboards,
#     also set `JSC_useDFGJIT=0` to disable the DFG JIT tier.
#   - Cgroup v2 thresholds: WPE WebKit 2.38+ (`MemoryPressureMonitor.cpp`) natively reads
#     systemd cgroup v2 `MemoryHigh` / `MemoryMax` (e.g. 180M / 220M in kiosk service units)
#     and triggers low-memory GC / cache eviction at 90% / 95% thresholds.
#   - Older WPE forks (<2.38 or non-cgroup-v2): some legacy downstream forks supported
#     `WPE_POLL_MAX_MEMORY` (in MB) to poll RSS when cgroup v2 memory accounting was absent;
#     prefer systemd cgroup v2 `MemoryHigh`/`MemoryMax` on Kirkstone 2.38+ and Scarthgap 2.44+.

PACKAGECONFIG:append = " video mediasource"
PACKAGECONFIG:remove = " accessibility gamepad webrtc"

# External hole-punching is opt-in (default off for maximum Kirkstone WPE 2.36/2.38 compatibility).
# Set `AM62_WPE_EXTERNAL_HOLEPUNCH = "1"` in local.conf on WPE 2.38+/2.44+ when routing native
# DMA-BUF / GStreamer pipelines directly onto tidss hardware overlay planes.
AM62_WPE_EXTERNAL_HOLEPUNCH ?= "0"
EXTRA_OECMAKE:append = "${@' -DUSE_EXTERNAL_HOLEPUNCH=ON' if d.getVar('AM62_WPE_EXTERNAL_HOLEPUNCH') == '1' else ''}"
