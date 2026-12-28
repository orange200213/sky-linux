#!/usr/bin/env bash
set -Eeuo pipefail
umask 022
export LC_ALL=C

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
work=${SKY_DEBIAN_WORK_DIR:-"$HOME/sky-debian"}
out=${SKY_DEBIAN_OUTPUT_DIR:-"$repo/out/sky-debian"}
firmware=${SKY_FIRMWARE_DIR:-"$repo/firmware"}
modules=${SKY_MODULES_DIR:-"$repo/out/sky/wifi"}
boot_only=false
pack_boot=false
m1_compatible=false
key=

die() { printf 'Error: %s\n' "$*" >&2; exit 1; }

while (($#)); do
    case $1 in
        --authorized-key)
            (($# >= 2)) && [[ -r $2 ]] || die 'Supply a readable SSH public key.'
            key=$(realpath -- "$2")
            shift 2 ;;
        --initramfs-only) boot_only=true; shift ;;
        --boot-image) pack_boot=true; shift ;;
        --m1-compatible) m1_compatible=true; shift ;;
        --firmware-dir)
            (($# >= 2)) && [[ -d $2 ]] || die 'Supply a readable firmware directory.'
            firmware=$(realpath -- "$2")
            shift 2 ;;
        --modules-dir)
            (($# >= 2)) && [[ -d $2 ]] || die 'Supply a readable modules directory.'
            modules=$(realpath -- "$2")
            shift 2 ;;
        -h|--help)
            printf '%s\n' 'Usage: sudo bash tools/build-sky-debian.sh --authorized-key PATH.pub [--boot-image [--m1-compatible]]' \
                '       sudo bash tools/build-sky-debian.sh --initramfs-only [--boot-image [--m1-compatible]]' \
                'Environment: SKY_DEBIAN_WORK_DIR, SKY_DEBIAN_OUTPUT_DIR, SKY_FIRMWARE_DIR, SKY_MODULES_DIR'
            exit ;;
        *) die "Unknown option: $1" ;;
    esac
done
if $m1_compatible && ! $pack_boot; then
    die '--m1-compatible requires --boot-image.'
fi
((EUID == 0)) || die 'Run as root in Debian Trixie.'
if ! $boot_only; then
    [[ -n $key ]] || die 'Supply --authorized-key PATH.pub for the Debian rootfs.'
    awk 'NF && (++keys != 1 || $1 !~ /^(ssh-|ecdsa-|sk-)/) { exit 1 }
         END { if (keys != 1) exit 1 }' "$key" || die 'Supply exactly one OpenSSH public key.'
    ssh-keygen -l -f "$key" >/dev/null || die 'Invalid SSH public key.'
fi
for cmd in mmdebstrap aarch64-linux-gnu-gcc aarch64-linux-gnu-readelf cpio gzip zstd modinfo; do
    command -v "$cmd" >/dev/null || die "Missing build tool: $cmd"
done
mkdir -p -- "$firmware" "$modules"
firmware=$(realpath -- "$firmware")
modules=$(realpath -- "$modules")

# The built-in touch driver calls request_firmware() from probe(), before the
# Debian root is mounted; only the FW 0x18 image is known to stay up.
touch_fw=$firmware/novatek/nt36672c.bin
[[ -s $touch_fw ]] ||
    die "Missing touch firmware $touch_fw (copy /vendor/firmware/novatek_ts_fw.bin there)."
printf '%s  %s\n' 87dba28ecbc7e81f908185007ff03dc1c40585b68e9783cd64e9303b45a1902d "$touch_fw" |
    sha256sum --check --quiet --strict ||
    die "$touch_fw is not the verified FW 0x18 image (sha256 87dba28e...)."

mkdir -p "$work" "$out"
work=$(realpath "$work")
out=$(realpath "$out")
case $(stat -f -c %T "$work") in
    9p|drvfs|fuseblk) die 'Put SKY_DEBIAN_WORK_DIR on the WSL Linux filesystem.' ;;
esac
exec 9>"$work/.build.lock"
flock -n 9 || die "A Sky Debian build is using $work."
staging=$(mktemp -d "$work/build.XXXXXX")
trap 'rm -rf -- "$staging"' EXIT

mirrors=('deb https://deb.debian.org/debian trixie main'
         'deb https://deb.debian.org/debian trixie-updates main'
         'deb https://deb.debian.org/debian-security trixie-security main')
busybox=$work/busybox-tree/usr/bin/busybox
if [[ ! -x $busybox ]]; then
    mmdebstrap --mode=root --architectures=arm64 --variant=extract --include=busybox-static \
        trixie "$staging/busybox-tree" "${mirrors[@]}"
    mv -T "$staging/busybox-tree" "$work/busybox-tree"
fi
aarch64-linux-gnu-readelf -h "$busybox" | grep 'Machine:.*AArch64' >/dev/null
if aarch64-linux-gnu-readelf -l "$busybox" | grep 'INTERP' >/dev/null; then
    die 'The ARM64 BusyBox must be statically linked.'
fi

initrd=$staging/initrd
install -d "$initrd"/{bin,dev,mnt,proc,run,sys}
install -m 0755 "$busybox" "$initrd/bin/busybox"
for file in init rescue; do
    tr -d '\r' < "$repo/initramfs/debian/$file" > "$initrd/$file"
    chmod 0755 "$initrd/$file"
done
aarch64-linux-gnu-gcc -Os -static -s -Wall -Wextra -Werror \
    "$repo/initramfs/debian/switch-root.c" -o "$initrd/sky-switch-root"
install -d -m 0755 "$initrd/lib/firmware/novatek"
install -m 0644 "$touch_fw" "$initrd/lib/firmware/novatek/nt36672c.bin"
# Built-in Venus requests its firmware during probe, before switch_root.
venus_fw=qcom/venus-7.0/venus.mbn
[[ -s $firmware/$venus_fw ]] || die "Missing Venus firmware $firmware/$venus_fw"
install -D -m 0644 "$firmware/$venus_fw" "$initrd/lib/firmware/$venus_fw"
mknod -m 0600 "$initrd/dev/console" c 5 1
mknod -m 0666 "$initrd/dev/null" c 1 3
find "$initrd" -exec touch -h -d @0 {} +
(
    cd "$initrd"
    find . -print0 | sort -z | cpio -o -0 -H newc --owner=0:0 --reproducible --quiet | gzip -n -9
) > "$staging/sky-debian-initramfs.cpio.gz"
install -m 0644 "$staging/sky-debian-initramfs.cpio.gz" "$out/"
printf 'Built %s/sky-debian-initramfs.cpio.gz\n' "$out"

if $pack_boot; then
    SKY_OUTPUT_DIR="$out/kernel" bash "$repo/tools/build-sky.sh" --kernel-only \
        --initramfs "$out/sky-debian-initramfs.cpio.gz"
    mkdir "$staging/shim" "$staging/tools"
    cp "$repo"/shim/*.{S,c,h,ld} "$staging/shim/"
    cp "$repo"/tools/{mklinuxpayload,mkbootimg_v3}.py "$staging/tools/"
    for name in make-m1.sh build-sky.sh; do
        tr -d '\r' < "$repo/shim/$name" > "$staging/shim/$name"
        chmod 0755 "$staging/shim/$name"
    done
    dtb=$out/kernel/sm4450-xiaomi-sky.dtb
    boot_name=sky-debian-boot-v4.img
    if $m1_compatible; then
        m1_dtb=$out/kernel/sm4450-xiaomi-sky-m1.dtb
        cp -- "$dtb" "$m1_dtb"
        fdtput -t x "$m1_dtb" /memory@80000000 reg 0 80000000 0 68e00000
        fdtput -t s "$m1_dtb" /soc@0/display-subsystem@ae00000 status disabled
        fdtput -d "$m1_dtb" /chosen stdout-path
        fdtput -t s "$m1_dtb" /chosen bootargs \
            'console=tty0 fbcon=nodefer loglevel=7 nokaslr panic=15 clk_ignore_unused pd_ignore_unused'
        dtb=$m1_dtb
        boot_name=sky-debian-lowbank-boot-v4.img
    fi
    bash "$staging/shim/make-m1.sh" "$out/kernel/Image" "$dtb"
    install -m 0644 "$staging/shim/out/sky-shim-boot-v4.img" "$out/$boot_name"
fi

$boot_only && exit 0

if [[ $(uname -m) != aarch64 && ! -e /proc/sys/fs/binfmt_misc/qemu-aarch64 ]]; then
    [[ -r /usr/lib/binfmt.d/qemu-aarch64.conf ]] ||
        die 'Install qemu-user and qemu-user-binfmt to configure ARM64 packages.'
    cat /usr/lib/binfmt.d/qemu-aarch64.conf > /proc/sys/fs/binfmt_misc/register
fi

packages=systemd-sysv,udev,openssh-server,ca-certificates,iproute2,iputils-ping,kmod,util-linux,procps,e2fsprogs,usbutils,strace,trace-cmd,ethtool,device-tree-compiler,i2c-tools,gpiod,wpasupplicant,iw,rfkill,systemd-timesyncd,dbus,bluez
# M10 userland: NetworkManager (Wi-Fi), zram, Xfce desktop + LightDM autologin.
packages+=,systemd-zram-generator,network-manager,network-manager-gnome,sudo,polkitd
packages+=,xserver-xorg-core,xserver-xorg-input-libinput,xinit,x11-xserver-utils,x11-utils
packages+=,libgl1-mesa-dri,mesa-utils,dbus-x11,desktop-file-utils,xdg-utils,gvfs,gvfs-backends
packages+=,lightdm,lightdm-gtk-greeter,xfce4,xfce4-terminal,mousepad,ristretto
packages+=,xfce4-taskmanager,xfce4-screenshooter,xfce4-power-manager,xfce4-notifyd
packages+=,thunar-archive-plugin,file-roller,onboard
packages+=,fonts-noto-cjk,fonts-dejavu-core,fonts-noto-color-emoji
packages+=,firefox-esr,git,vim,nano,less,unzip,zip,htop,tmux,curl,wget
# M11 audio bring-up / userspace (ALSA tools first, PipeWire stack afterwards).
packages+=,alsa-utils,alsa-ucm-conf,pipewire,pipewire-pulse,pipewire-alsa,wireplumber,pavucontrol,dbus-user-session,libspa-0.2-bluetooth,pulseaudio-utils
# M14 T3 video userspace (H.264 8-bit hardware decode): V4L2 tools, FFmpeg v4l2m2m, mpv, GStreamer v4l2h264dec.
packages+=,v4l-utils,ffmpeg,libavcodec-extra61,mpv
packages+=,gstreamer1.0-tools,gstreamer1.0-plugins-base,gstreamer1.0-plugins-good,gstreamer1.0-plugins-bad
# Keep older bootstrap caches around; a changed package set gets its own dir.
pkg_id=$(printf '%s\n' "$packages" | sha256sum | cut -c1-12)
base=$work/base-$pkg_id
if [[ ! -f $base/.sky-bootstrap-complete ]]; then
    [[ ! -e $base ]] || die "Incomplete bootstrap cache: $base"
    mmdebstrap --mode=root --architectures=arm64 --variant=minbase --include="$packages" \
        trixie "$staging/base" "${mirrors[@]}"
    touch "$staging/base/.sky-bootstrap-complete"
    mv -T "$staging/base" "$base"
fi

root=$staging/skyroot
mkdir "$root"
cp -a --reflink=auto "$base/." "$root/"
rm -- "$root/.sky-bootstrap-complete"
while IFS= read -r -d '' source; do
    target=$root/${source#"$repo/rootfs/debian/"}
    mkdir -p -- "$(dirname -- "$target")"
    tr -d '\r' < "$source" > "$target"
done < <(find "$repo/rootfs/debian" -type f -print0)
chmod 0755 "$root/usr/local/sbin/sky-usb-ncm"
chmod 0755 "$root/usr/local/sbin/sky-adsp" "$root/usr/local/sbin/sky-wifi-load.sh" \
    "$root/usr/local/sbin/sky-wifi-service" "$root/usr/local/sbin/sky-bt-up" \
    "$root/usr/local/sbin/sky-reboot-android" \
    "$root/usr/local/sbin/sky-reboot-fastboot" \
    "$root/usr/local/sbin/sky-display-setup" \
    "$root/usr/local/bin/firefox-venus" "$root/usr/local/bin/sky-audio-speaker" \
    "$root/usr/local/libexec/sky/udhcpc.script" \
    "$root/usr/lib/systemd/system-sleep/sky-usb-gadget"
chmod 0600 "$root/etc/wpa_supplicant/wpa_supplicant.conf"
chmod 0440 "$root/etc/sudoers.d/sky-reboot"
install -D -m 0755 "$busybox" "$root/usr/local/libexec/sky/busybox"

# Firmware: ADSP (battery/charging), WPSS (ath10k_snoc Wi-Fi), WCN3990,
# WCN3988 Bluetooth, Novatek (touch), GPU zap, Venus, speaker amp.
install -d -m 0755 "$root/lib/firmware"
cp -a -- "$firmware/." "$root/lib/firmware/"
rm -f -- "$root/lib/firmware/SHA256SUMS"
for f in qcom/sm4450/xiaomi-sky/adsp.mdt qcom/sm4450/xiaomi-sky/wpss.mdt \
         qcom/sm4450/xiaomi-sky/wpss.mbn novatek/nt36672c.bin \
         ath10k/WCN3990/hw1.0/firmware-5.bin ath10k/WCN3990/hw1.0/board-2.bin \
         qca/cmbtfw13.tlv qca/cmnv13t.bin \
         qcom/sm4450/sm4450-sky-tplg.bin aw87xxx_acf.bin \
         qcom/sm4450/a613_zap.mbn qcom/a630_sqe.fw "$venus_fw"; do
    [[ -s $root/lib/firmware/$f ]] || die "Firmware tree is missing $f"
done

# M8/M9: Wi-Fi is mainline ath10k_snoc (WCN3988 on WPSS) and Bluetooth is
# mainline hci_qca (qcom,wcn3988-bt); no out-of-tree qcacld/icnss modules.

printf 'sky-debian-trixie-arm64\n' > "$root/etc/sky-debian"
printf 'sky\n' > "$root/etc/hostname"
printf '127.0.0.1 localhost\n127.0.1.1 sky\n::1 localhost ip6-localhost ip6-loopback\n' > "$root/etc/hosts"
: > "$root/etc/machine-id"
rm -f -- "$root"/etc/ssh/ssh_host_* "$root/var/lib/systemd/random-seed"
install -d -m 0700 "$root/root/.ssh"
tr -d '\r' < "$key" > "$root/root/.ssh/authorized_keys"
chmod 0600 "$root/root/.ssh/authorized_keys"
install -d "$root"/{proc,sys,dev,run,var/log/journal}
systemctl --root="$root" disable ssh.service
# The package enables the D-Bus wpa_supplicant service; sky-wifi-load.sh runs
# wpa_supplicant on wlan0 itself, so keep the packaged instance out of the way.
systemctl --root="$root" disable wpa_supplicant.service 2>/dev/null || true
for unit in ssh.socket sky-usb-ncm.service sky-adsp.service sky-wifi.service \
            systemd-timesyncd.service bluetooth.service \
            sky-bt.service; do
    systemctl --root="$root" enable "$unit" ||
        die "Cannot enable $unit (missing in the Debian rootfs?)"
done
# M13: no serial console on the USB gadget any more (the ttyGS0 getty with
# autologin root held up shutdown for its 90 s stop timeout).
ln -sfn /dev/null "$root/etc/systemd/system/serial-getty@ttyGS0.service"

# bluetooth.service is only WantedBy=bluetooth.target, which nothing pulls in
# on this rootfs; hook it into multi-user.target so bluetoothd starts at boot.
ln -sfn /usr/lib/systemd/system/bluetooth.service \
    "$root/etc/systemd/system/multi-user.target.wants/bluetooth.service"

# M10: desktop user, NetworkManager, LightDM autologin, zram generator config.
chroot "$root" groupadd -f nopasswdlogin
chroot "$root" groupadd -f netdev
chroot "$root" useradd -m -s /bin/bash sky
echo 'sky:sky' | chroot "$root" chpasswd
for group in sudo video render netdev audio input plugdev dialout nopasswdlogin; do
    chroot "$root" usermod -aG "$group" sky 2>/dev/null || true
done
systemctl --root="$root" enable NetworkManager.service lightdm.service ||
    die 'Cannot enable NetworkManager/lightdm (missing in the Debian rootfs?)'
systemctl --root="$root" set-default graphical.target

# M12: Mesa 26.3.3 (freedreno GL + Turnip) overlay for Adreno 613.  Debian
# trixie ships Mesa 25.0.7 whose freedreno has no A613 (upstream added it in
# 26.2.0); the prebuilt overlay is produced by tools/m12-mesa-build-on-device.sh
# (or see docs/gpu-handoff/HANDOFF.md).
mesa_overlay=$repo/out/mesa/mesa-26.3.3-arm64.tar.gz
if [[ -s $mesa_overlay ]]; then
    # libgbm 26 needs the matching gbm backend; with the trixie 25.0.7
    # dri_gbm.so Xorg's glamor segfaults and lightdm never comes up.
    tar -tzf "$mesa_overlay" | grep -x 'usr/lib/aarch64-linux-gnu/gbm/dri_gbm.so' >/dev/null ||
        die "$mesa_overlay lacks usr/lib/aarch64-linux-gnu/gbm/dri_gbm.so (Xorg glamor would crash)"
    tar --no-same-owner -xzpf "$mesa_overlay" -C "$root"
    printf 'Installed Mesa overlay %s (%s)\n' \
        "$(basename -- "$mesa_overlay")" "$(sha256sum "$mesa_overlay" | cut -c1-12)"
else
    printf 'WARN: %s missing - rootfs will keep Mesa 25.0.7 (no Adreno 613 GL)\n' \
        "$mesa_overlay" >&2
fi

# M14 T4: rpi-ffmpeg 7.1.6 (jc-kynesim, V4L2 M2M + DRM_PRIME) in
# /opt/ffmpeg-venus + the Firefox launcher wrapper so Firefox's RDD process
# dlopens the rpi libavcodec and uses h264_v4l2m2m (see tools/build-rpi-ffmpeg.sh).
rpi_ffmpeg=$repo/out/rpi-ffmpeg/ffmpeg-venus-arm64.tar.gz
if [[ -s $rpi_ffmpeg ]]; then
    install -d -m 0755 "$root/opt"
    tar --no-same-owner -xzpf "$rpi_ffmpeg" -C "$root/opt"
    rm -f "$root/usr/bin/firefox-esr"
    install -m 0755 "$root/usr/local/bin/firefox-venus" "$root/usr/bin/firefox-esr"
    if [[ -f "$root/usr/share/applications/firefox-esr.desktop" ]]; then
        sed -i 's#^Exec=/usr/lib/firefox-esr/firefox-esr#Exec=/usr/bin/firefox-esr#' \
            "$root/usr/share/applications/firefox-esr.desktop"
    fi
    printf 'Installed rpi-ffmpeg overlay %s (%s)\n' \
        "$(basename -- "$rpi_ffmpeg")" "$(sha256sum "$rpi_ffmpeg" | cut -c1-12)"
else
    printf 'WARN: %s missing - Firefox will use software decoding\n' \
        "$rpi_ffmpeg" >&2
fi

tar --numeric-owner --xattrs --acls -C "$staging" -cpf - skyroot |
    zstd -q -T0 -10 -o "$staging/sky-debian-rootfs-arm64.tar.zst"
install -m 0644 "$staging/sky-debian-rootfs-arm64.tar.zst" "$out/"
printf 'Built %s/sky-debian-rootfs-arm64.tar.zst\n' "$out"
