#!/bin/bash
# Build Mesa 26.3.3 (freedreno GL + Turnip Vulkan) natively on the Redmi 12 5G
# (sky, aarch64) and install it over the trixie Mesa 25.0.7.
#
# Why: Debian trixie ships Mesa 25.0.7, whose freedreno does not know Adreno 613
# (SM4450).  Upstream added A613 in Mesa 26.2.0.  The sid 26.3.x debs need
# libc6 >= 2.43 / libllvm22 (trixie has 2.41 / llvm19), so build from source.
#
# Run as root ON THE DEVICE (needs internet via Wi-Fi):
#   sh m12-mesa-build-on-device.sh
#
# Prereq on device: kernel GPU working (0015 patch + DTS gpu enable + stock
# gpu_microcode@89c1a000 + /lib/firmware/qcom/{a630_sqe.fw,sm4450/a613_zap.mbn}).
set -eu

SRC=/root/mesa-build
VER=26.3.3
URL=http://deb.debian.org/debian/pool/main/m/mesa/mesa_${VER}.orig.tar.xz

# 1. swap (device has 1.1 GB RAM + zram; a 3 GB swapfile keeps -j4 safe)
if ! swapon --show | grep -q /swapfile; then
    [ -f /swapfile ] || { fallocate -l 3G /swapfile || dd if=/dev/zero of=/swapfile bs=1M count=3072; chmod 600 /swapfile; mkswap /swapfile; }
    swapon /swapfile
fi

# 2. build deps (trixie main)
apt-get update -qq
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    build-essential meson ninja-build pkg-config bison flex gettext \
    python3-mako python3-yaml python3-jsonschema python3-ply \
    glslang-tools spirv-tools \
    libdrm-dev libx11-dev libx11-xcb-dev libxext-dev libxfixes-dev \
    libxcb1-dev libxcb-dri2-0-dev libxcb-dri3-dev libxcb-glx0-dev \
    libxcb-present-dev libxcb-randr0-dev libxcb-shm0-dev libxcb-sync-dev \
    libxcb-xfixes0-dev libxshmfence-dev libexpat1-dev libzstd-dev \
    libelf-dev libudev-dev libglvnd-dev libvulkan-dev libgbm-dev \
    libxrandr-dev libxrender-dev libxdamage-dev libxxf86vm-dev \
    libsensors-dev zlib1g-dev libpng-dev
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    mesa-utils glmark2-es2 vulkan-tools || true

# 3. source
mkdir -p "$SRC" && cd "$SRC"
[ -f mesa.tar.xz ] || curl -L -o mesa.tar.xz "$URL"
[ -d "mesa-$VER" ] || tar xf mesa.tar.xz
cd "mesa-$VER"

# 4. configure: freedreno gallium + turnip only, no LLVM
rm -rf build
meson setup build \
  -Dbuildtype=release \
  -Dprefix=/usr -Dlibdir=lib/aarch64-linux-gnu \
  -Dplatforms=x11 \
  -Dgallium-drivers=freedreno \
  -Dvulkan-drivers=freedreno \
  -Dglx=dri -Degl=enabled -Dgles2=enabled \
  -Dllvm=disabled -Dgbm=enabled \
  -Dlibunwind=disabled -Dperfetto=false -Dtools=[] \
  -Dfreedreno-kmds=msm

# 5. build + install (takes ~15-20 min on the 4xA78 cores)
ninja -C build -j4
ninja -C build install
ldconfig

# 6. Xorg has the old libGLX_mesa loaded since boot: restart it
systemctl restart lightdm

echo "done.  Check as user sky:"
echo "  DISPLAY=:0 glxinfo -B      # expect Vendor: freedreno, Device: FD613, Accelerated: yes"
echo "  DISPLAY=:0 glmark2-es2     # expect GL_RENDERER FD613"
echo "  vulkaninfo --summary       # expect Turnip Adreno (TM) 613"
