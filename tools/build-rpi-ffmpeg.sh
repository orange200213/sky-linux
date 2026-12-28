#!/bin/bash
# M14 T4: cross-build jc-kynesim/rpi-ffmpeg (FFmpeg 7.1.6 + V4L2 M2M DRM_PRIME)
# for the SM4450 sky Debian rootfs, install to /opt/ffmpeg-venus and package
# out/rpi-ffmpeg/ffmpeg-venus-arm64.tar.gz for build-sky-debian.sh.
#
#   tools/build-rpi-ffmpeg.sh            # clone/build/install/package
#
# WSL (x86_64) prerequisites: aarch64-linux-gnu-gcc, pkg-config,
#   dpkg --add-architecture arm64 && apt-get update && apt-get install -y libdrm-dev:arm64
#
# ABI: the resulting libavcodec.so.61 / libavformat.so.61 / libavutil.so.59 /
# libavfilter.so.10 / libswscale.so.8 / libswresample.so.5 match Debian trixie's
# ffmpeg 7.1.6 (61.19.101 ...) so Firefox's RDD process can dlopen them via
# LD_LIBRARY_PATH (see /usr/local/bin/firefox-venus in the rootfs).
set -e
REPO=$(cd "$(dirname "$0")/.." && pwd)
BRANCH=${RPI_FFMPEG_BRANCH:-test/7.1.6/main}
BUILD=${RPI_FFMPEG_BUILD:-/root/ffmpeg-build}
SRC=$BUILD/rpi-ffmpeg
PREFIX=${RPI_FFMPEG_PREFIX:-/opt/ffmpeg-venus}

mkdir -p "$BUILD"
cd "$BUILD"
if [ ! -d "$SRC/.git" ]; then
    git clone --depth 1 --branch "$BRANCH" https://github.com/jc-kynesim/rpi-ffmpeg.git "$SRC"
fi
cd "$SRC"
git checkout -q -- libavcodec/v4l2_m2m_dec.c libavcodec/v4l2_m2m.h \
    libavcodec/v4l2_context.c libavcodec/v4l2_context.h
for change in sky-dims venus-vp9-empty-cap venus-vp9-packet; do
    patch -p1 --forward --fuzz=0 < "$REPO/tools/rpi-ffmpeg-$change.patch"
done

export PKG_CONFIG_LIBDIR=/usr/lib/aarch64-linux-gnu/pkgconfig:/usr/share/pkgconfig
./configure \
  --arch=aarch64 --target-os=linux --cross-prefix=aarch64-linux-gnu- \
  --prefix="$PREFIX" \
  --enable-cross-compile \
  --enable-shared --disable-static \
  --disable-doc --disable-ffplay \
  --disable-autodetect --pkg-config=pkg-config \
  --enable-libdrm --enable-v4l2-m2m > "$BUILD/configure.log" 2>&1
make -j"$(nproc)" > "$BUILD/make.log" 2>&1
rm -rf "$PREFIX"
make install > "$BUILD/install.log" 2>&1

mkdir -p "$REPO/out/rpi-ffmpeg"
tar -C /opt -czf "$REPO/out/rpi-ffmpeg/ffmpeg-venus-arm64.tar.gz" ffmpeg-venus
ls -l "$REPO/out/rpi-ffmpeg/ffmpeg-venus-arm64.tar.gz"
