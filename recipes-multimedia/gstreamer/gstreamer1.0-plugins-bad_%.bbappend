# GStreamer Bad Plugins tuning for TI AM62x tidss zero-copy video output
#
# Enables waylandsink (for Sway kiosk hole-punched video) and kmssink
# (for direct DRM/KMS NV12 scanout on tidss overlay planes).

PACKAGECONFIG:append = " wayland kms"
