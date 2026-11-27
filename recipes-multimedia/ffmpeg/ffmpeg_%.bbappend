# Ultra-stripped H.264-only FFmpeg/libav build for TI AM62x (512 MB RAM, ARM64 NEON)
#
# Slashes FFmpeg disk & shared-page RAM footprint by >80% while retaining full
# ARM64 NEON H.264 assembly decoding for gstreamer1.0-libav (avdec_h264) and
# MPEG-TS / RTP / RTSP / Annex-B stream handling.
#
# Toggle off in local.conf or distro config if full codec support is required:
#   AM62_MINIMAL_FFMPEG = "0"

AM62_MINIMAL_FFMPEG ?= "1"

AM62_MINIMAL_FFMPEG_CONF = " \
    --disable-everything \
    --enable-decoder=h264 \
    --enable-parser=h264 \
    --enable-demuxer=h264,mpegts,rtp,rtsp \
    --enable-protocol=pipe,udp,rtp,file \
    --enable-bsf=h264_mp4toannexb \
    --enable-neon \
    --enable-asm \
    --enable-pthreads \
    --disable-doc \
    --disable-programs \
"

EXTRA_OECONF:append:class-target = "${@' ' + d.getVar('AM62_MINIMAL_FFMPEG_CONF') if d.getVar('AM62_MINIMAL_FFMPEG') == '1' else ''}"

# Drop optional external codec/audio/X11 dependencies when ultra-stripped mode is enabled
PACKAGECONFIG:remove:class-target = "${@'alsa bzlib lzma postproc theora vpx x264 x265 xcb xv' if d.getVar('AM62_MINIMAL_FFMPEG') == '1' else ''}"

# With --disable-programs, top-level ffmpeg package has no CLI binaries
# (shared libraries live in libavcodec/libavformat/libavutil/libswscale/libavfilter).
ALLOW_EMPTY:${PN} = "${@'1' if d.getVar('AM62_MINIMAL_FFMPEG') == '1' else '0'}"
