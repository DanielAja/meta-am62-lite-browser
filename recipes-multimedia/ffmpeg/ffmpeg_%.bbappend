# Optional stripped FFmpeg/libav build for TI AM62x (512 MB RAM, ARM64 NEON)
#
# Default is OFF (`AM62_MINIMAL_FFMPEG ?= "0"`) so existing vendor multimedia stacks
# are never silently stripped when including meta-am62-lite-browser.
#
# Opt in via local.conf or distro config to slash FFmpeg disk & shared-page RAM footprint
# while retaining ARM64 NEON H.264 plus MJPEG/VP8/VP9 camera decoders and MPEG-TS/RTP/RTSP:
#   AM62_MINIMAL_FFMPEG = "1"

AM62_MINIMAL_FFMPEG ?= "0"

AM62_MINIMAL_FFMPEG_CONF = " \
    --disable-everything \
    --enable-decoder=h264,mjpeg,vp8,vp9 \
    --enable-parser=h264,mjpeg,vp8,vp9 \
    --enable-demuxer=h264,mjpeg,matroska,mpegts,rtp,rtsp \
    --enable-protocol=pipe,udp,rtp,file \
    --enable-bsf=h264_mp4toannexb \
    --enable-neon \
    --enable-asm \
    --enable-pthreads \
    --disable-doc \
    --disable-programs \
"

EXTRA_OECONF:append:class-target = "${@' ' + d.getVar('AM62_MINIMAL_FFMPEG_CONF') if d.getVar('AM62_MINIMAL_FFMPEG') == '1' else ''}"

# Drop optional external codec/audio/X11 dependencies when stripped mode is enabled
PACKAGECONFIG:remove:class-target = "${@'alsa bzlib lzma postproc theora vpx x264 x265 xcb xv' if d.getVar('AM62_MINIMAL_FFMPEG') == '1' else ''}"

# With --disable-programs, top-level ffmpeg package has no CLI binaries
# (shared libraries live in libavcodec/libavformat/libavutil/libswscale/libavfilter).
ALLOW_EMPTY:${PN} = "${@'1' if d.getVar('AM62_MINIMAL_FFMPEG') == '1' else '0'}"
