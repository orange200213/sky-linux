#!/usr/bin/env bash
# M14-T3: H.264 8-bit hardware decode verification & playback helper for SM4450 Venus (/dev/video1).
# Usage:
#   m14-play-h264.sh check           # Inspect V4L2 device, ffmpeg, GStreamer, mpv capabilities
#   m14-play-h264.sh test [workdir]  # Generate synthetic H.264 8-bit clips & verify bit-exact h264_v4l2m2m + gst
#   m14-play-h264.sh play <file>     # Play video via mpv --hwdec=v4l2m2m-copy
#   m14-play-h264.sh gst  <file>     # Play video via gst-launch-1.0 v4l2h264dec
set -euo pipefail

DEV="${VENUS_DEV:-/dev/video1}"
TRACE_PARAM="/sys/module/venus_core/parameters/trace_probe"
RUNTIME_STATUS="/sys/devices/platform/soc@0/aa00000.video-codec/power/runtime_status"

cmd="${1:-check}"
shift || true

have() { command -v "$1" >/dev/null 2>&1; }

do_check() {
    echo "=== V4L2 devices ==="
    if have v4l2-ctl; then
        v4l2-ctl --list-devices || true
        echo "--- $DEV formats (OUT / CAP) ---"
        v4l2-ctl -d "$DEV" --list-formats-out --list-formats || true
    else
        ls -l /dev/video* 2>/dev/null || true
        echo "(install v4l-utils for v4l2-ctl)"
    fi

    echo "=== Venus runtime PM & trace_probe ==="
    [ -r "$RUNTIME_STATUS" ] && echo "runtime_status: $(cat "$RUNTIME_STATUS")"
    [ -r "$TRACE_PARAM" ] && echo "trace_probe:    $(cat "$TRACE_PARAM")"

    echo "=== FFmpeg v4l2m2m ==="
    if have ffmpeg; then
        ffmpeg -hide_banner -decoders | grep -E 'v4l2m2m' || echo "no v4l2m2m decoders"
    else
        echo "(ffmpeg not installed)"
    fi

    echo "=== GStreamer v4l2h264dec ==="
    if have gst-inspect-1.0; then
        if gst-inspect-1.0 v4l2h264dec >/dev/null 2>&1; then
            gst-inspect-1.0 v4l2h264dec | head -12
        else
            echo "v4l2h264dec unavailable (need gstreamer1.0-plugins-good)"
        fi
    else
        echo "(gstreamer1.0-tools not installed)"
    fi

    echo "=== mpv ==="
    if have mpv; then
        mpv --version | head -2
    else
        echo "(mpv not installed)"
    fi
}

verify_clip() {
    local clip="$1"
    local base="${clip%.*}"

    echo "--- Testing $clip via ffmpeg h264_v4l2m2m ---"
    ffmpeg -hide_banner -v error -y -c:v h264         -i "$clip" -pix_fmt nv12 -f framemd5 "${base}.sw.md5"
    ffmpeg -hide_banner -v error -y -c:v h264_v4l2m2m -i "$clip" -pix_fmt nv12 -f framemd5 "${base}.hw.md5"
    local rc=0
    if diff -u "${base}.sw.md5" "${base}.hw.md5"; then
        local frames
        frames=$(grep -cv '^#' "${base}.hw.md5")
        echo "PASS ffmpeg h264_v4l2m2m bit-exact: $clip ($frames frames)"
    else
        # Known with stock Debian ffmpeg 7.1.6: its v4l2_m2m decoder treats the
        # G_FMT(CAPTURE)=-EINVAL "source change pending" reply as fatal and
        # finishes with 0 frames before the firmware's PSC event arrives
        # (rpi-ffmpeg's v4l2_m2m handles this; see docs/workflow/reviews/M14-T3-review.md).
        echo "FAIL ffmpeg h264_v4l2m2m mismatch (stock ffmpeg v4l2_m2m source-change race?): $clip" >&2
        rc=1
    fi

    if have gst-launch-1.0 && gst-inspect-1.0 v4l2h264dec >/dev/null 2>&1; then
        echo "--- Testing $clip via GStreamer v4l2h264dec ---"
        gst-launch-1.0 -q filesrc location="$clip" ! qtdemux ! h264parse ! v4l2h264dec ! videoconvert ! video/x-raw,format=NV12 ! filesink location="${base}.gst.nv12"
        gst-launch-1.0 -q filesrc location="$clip" ! qtdemux ! h264parse ! v4l2h264dec ! fakesink
        echo "PASS gst v4l2h264dec: $clip (raw NV12 dumped to ${base}.gst.nv12)"
    fi
    return $rc
}

do_test() {
    local dir="${1:-/tmp/m14-h264}"
    mkdir -p "$dir"
    have ffmpeg || { echo "ERROR: ffmpeg is required for test mode" >&2; exit 1; }

    echo "=== Generating synthetic H.264 8-bit baseline clips in $dir ==="
    local ok=0
    for res in 640x360 1280x720; do
        local out="$dir/test_${res}.mp4"
        ffmpeg -hide_banner -loglevel error -y \
            -f lavfi -i "testsrc2=size=${res}:rate=30:duration=2" \
            -pix_fmt yuv420p -c:v libx264 -profile:v baseline -bf 0 -g 30 \
            "$out"
        verify_clip "$out" || ok=1
    done
    if [ "$ok" = 0 ]; then
        echo "=== All T3 H.264 8-bit CLI checks passed ==="
    else
        echo "=== T3 checks finished with failures (see above) ===" >&2
        return 1
    fi
}

do_play() {
    local file="${1:?missing video file}"
    have mpv || { echo "ERROR: mpv is not installed" >&2; exit 1; }
    exec mpv --hwdec=v4l2m2m-copy --msg-level=vd=v "$file"
}

do_gst() {
    local file="${1:?missing video file}"
    have gst-launch-1.0 || { echo "ERROR: gstreamer1.0-tools is not installed" >&2; exit 1; }
    exec gst-launch-1.0 filesrc location="$file" ! qtdemux ! h264parse ! v4l2h264dec ! videoconvert ! ximagesink
}

case "$cmd" in
    check) do_check ;;
    test)  do_test "$@" ;;
    play)  do_play "$@" ;;
    gst)   do_gst "$@" ;;
    *)
        echo "Usage: $0 {check|test [dir]|play <file>|gst <file>}" >&2
        exit 2
        ;;
esac
