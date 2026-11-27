#!/bin/bash
# TI AM64x reference video encoder/forwarder feeding `am64-ppd-shaper`
#
# Encodes (or transcodes) a 720p30 / 720p60 H.264 Constrained Baseline stream
# tailored for 4-thread ARM64 NEON software decoding on TI AM62x:
#   - profile=constrained-baseline
#   - bframes=0 (zero B-frame reorder latency)
#   - ref=1 (minimal DPB RAM footprint)
#   - slices=4 (matches quad Cortex-A53 avdec_h264 slice-level threading)
#   - intra-refresh=1 (eliminates huge IDR spikes across the PPD bridge)
#   - max_dec_frame_buffering=1 (1-frame DPB signaling in VUI)
#
# Output is Annex-B H.264 over UDP into `am64-ppd-shaper` (default 127.0.0.1:5000).

set -euo pipefail

BACKEND="gstreamer"
INPUT="test"
FPS=30
WIDTH=1280
HEIGHT=720
BITRATE_KBPS=2500
SHAPER_HOST="127.0.0.1"
SHAPER_PORT=5000

usage() {
    cat <<EOF
Usage: $0 [options]
  --backend <gstreamer|ffmpeg>   Encoder pipeline backend (default: ${BACKEND})
  --input <test|rtsp://...|/dev/video0|file>
                                 Input source or 'test' pattern (default: ${INPUT})
  --fps <30|60>                  Target framerate: 30 or 60 (default: ${FPS})
  --size <WxH>                   Output resolution (default: ${WIDTH}x${HEIGHT})
  --bitrate <kbps>               Target video bitrate in kbps (default: ${BITRATE_KBPS})
  --host <ip>                    am64-ppd-shaper ingest IP (default: ${SHAPER_HOST})
  --port <port>                  am64-ppd-shaper ingest UDP port (default: ${SHAPER_PORT})
  -h, --help                     Show this help
EOF
}

while [[ $# -gt 0 ]]; do
    case "$1" in
        --backend) BACKEND="${2:-gstreamer}"; shift ;;
        --input)   INPUT="${2:-test}"; shift ;;
        --fps)     FPS="${2:-30}"; shift ;;
        --size)
            WIDTH="${2%x*}"
            HEIGHT="${2#*x}"
            shift
            ;;
        --bitrate) BITRATE_KBPS="${2:-2500}"; shift ;;
        --host)    SHAPER_HOST="${2:-127.0.0.1}"; shift ;;
        --port)    SHAPER_PORT="${2:-5000}"; shift ;;
        -h|--help) usage; exit 0 ;;
        *)
            echo "Unknown argument: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
    shift
done

if [[ "${FPS}" != "30" && "${FPS}" != "60" ]]; then
    echo "Warning: unusual fps=${FPS}; recommended values are 30 or 60" >&2
fi

KEYINT=$((FPS * 2))
VBV_BUFSIZE=$((BITRATE_KBPS / 2))

run_gstreamer() {
    if ! command -v gst-launch-1.0 >/dev/null 2>&1; then
        echo "Error: gst-launch-1.0 not found" >&2
        exit 1
    fi

    local src_args=()
    if [[ "${INPUT}" == "test" ]]; then
        src_args=(videotestsrc is-live=true pattern=ball)
    elif [[ "${INPUT}" == /dev/video* ]]; then
        src_args=(v4l2src "device=${INPUT}")
    elif [[ "${INPUT}" == rtsp://* ]]; then
        src_args=(rtspsrc "location=${INPUT}" latency=40 ! decodebin)
    else
        src_args=(filesrc "location=${INPUT}" ! decodebin)
    fi

    local x264_opts="bframes=0:ref=1:slices=4:intra-refresh=1:sliced-threads=1:rc-lookahead=0:sync-lookahead=0:repeat-headers=1:annexb=1:vbv-maxrate=${BITRATE_KBPS}:vbv-bufsize=${VBV_BUFSIZE}:keyint=${KEYINT}:max_dec_frame_buffering=1"

    echo "[am64-stream-sender] GStreamer ${WIDTH}x${HEIGHT}@${FPS} ${BITRATE_KBPS}kbps -> udp://${SHAPER_HOST}:${SHAPER_PORT}"
    exec gst-launch-1.0 -e \
        "${src_args[@]}" \
        ! videoconvert \
        ! videoscale \
        ! videorate \
        ! "video/x-raw,format=I420,width=${WIDTH},height=${HEIGHT},framerate=${FPS}/1" \
        ! x264enc \
            tune=zerolatency \
            speed-preset=ultrafast \
            bitrate="${BITRATE_KBPS}" \
            key-int-max="${KEYINT}" \
            bframes=0 \
            ref=1 \
            intra-refresh=true \
            sliced-threads=true \
            byte-stream=true \
            option-string="${x264_opts}" \
        ! "video/x-h264,profile=constrained-baseline,stream-format=byte-stream,alignment=nal" \
        ! h264parse config-interval=1 \
        ! udpsink host="${SHAPER_HOST}" port="${SHAPER_PORT}" sync=false async=false
}

run_ffmpeg() {
    if ! command -v ffmpeg >/dev/null 2>&1; then
        echo "Error: ffmpeg not found" >&2
        exit 1
    fi

    local in_args=()
    if [[ "${INPUT}" == "test" ]]; then
        in_args=(-re -f lavfi -i "testsrc2=size=${WIDTH}x${HEIGHT}:rate=${FPS}")
    elif [[ "${INPUT}" == /dev/video* ]]; then
        in_args=(-f v4l2 -framerate "${FPS}" -video_size "${WIDTH}x${HEIGHT}" -i "${INPUT}")
    elif [[ "${INPUT}" == rtsp://* ]]; then
        in_args=(-rtsp_transport udp -fflags nobuffer -flags low_delay -i "${INPUT}")
    else
        in_args=(-re -i "${INPUT}")
    fi

    local x264_params="bframes=0:ref=1:slices=4:intra-refresh=1:sliced-threads=1:rc-lookahead=0:sync-lookahead=0:repeat-headers=1:annexb=1:vbv-maxrate=${BITRATE_KBPS}:vbv-bufsize=${VBV_BUFSIZE}:keyint=${KEYINT}"

    echo "[am64-stream-sender] FFmpeg ${WIDTH}x${HEIGHT}@${FPS} ${BITRATE_KBPS}kbps -> udp://${SHAPER_HOST}:${SHAPER_PORT}"
    exec ffmpeg -hide_banner -loglevel warning \
        "${in_args[@]}" \
        -an \
        -vf "scale=${WIDTH}:${HEIGHT},fps=${FPS},format=yuv420p" \
        -c:v libx264 \
        -profile:v baseline \
        -level:v 3.2 \
        -preset ultrafast \
        -tune zerolatency \
        -b:v "${BITRATE_KBPS}k" \
        -maxrate "${BITRATE_KBPS}k" \
        -bufsize "${VBV_BUFSIZE}k" \
        -g "${KEYINT}" \
        -bf 0 \
        -refs 1 \
        -x264-params "${x264_params}" \
        -bsf:v "h264_metadata=num_reorder_frames=0:max_dec_frame_buffering=1" \
        -f h264 \
        "udp://${SHAPER_HOST}:${SHAPER_PORT}?pkt_size=1316"
}

case "${BACKEND}" in
    gstreamer|gst) run_gstreamer ;;
    ffmpeg)        run_ffmpeg ;;
    *)
        echo "Invalid backend: ${BACKEND} (expected gstreamer or ffmpeg)" >&2
        exit 2
        ;;
esac
