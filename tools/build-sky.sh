#!/usr/bin/env bash
set -Eeuo pipefail
export LC_ALL=C

repo=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
work=${SKY_BUILD_DIR:-"$HOME/sky-build"}
out=${SKY_OUTPUT_DIR:-"$repo/out/sky"}
jobs=${JOBS:-$(nproc)}
cross=${CROSS_COMPILE:-aarch64-linux-gnu-}

usage() {
    cat <<'EOF'
Usage: bash tools/build-sky.sh [--install-deps] [--initramfs PATH] [--kernel-only | --modules-only]
Build the Linux 7.3 arm64 Image, board DTB, and downstream WCN6750 modules.

--install-deps    Install build dependencies on Debian, then build.
--initramfs PATH  Embed a prepared arm64 initramfs directory or cpio archive.
                  The default produces an Image without an embedded initramfs.
--kernel-only     Skip building and exporting the out-of-tree WLAN modules.
--modules-only    Only (re)build the out-of-tree WLAN modules against the
                  already configured kernel tree; never touches Image or DTB.

Environment: SKY_BUILD_DIR (default ~/sky-build, Linux filesystem),
SKY_OUTPUT_DIR (default out/sky in the project), JOBS, CROSS_COMPILE.
EOF
}

die() { printf 'Error: %s\n' "$*" >&2; exit 1; }

install_deps=false
kernel_only=false
modules_only=false
initramfs=
while (($#)); do
    case $1 in
        -h|--help) usage; exit ;;
        --install-deps) install_deps=true; shift ;;
        --kernel-only) kernel_only=true; shift ;;
        --modules-only) modules_only=true; shift ;;
        --initramfs)
            (($# >= 2)) && [[ -n $2 && -e $2 ]] || die 'Supply a prepared initramfs path.'
            initramfs=$(realpath -- "$2")
            [[ $initramfs != *[[:space:]]* && $initramfs != *[\"\\]* ]] ||
                die 'The initramfs path must have no spaces, quotes or backslashes.'
            shift 2 ;;
        *) die "Unknown option: $1" ;;
    esac
done
[[ $jobs =~ ^[1-9][0-9]*$ ]] || die 'JOBS must be a positive integer.'
if $kernel_only && $modules_only; then
    die '--kernel-only and --modules-only are mutually exclusive.'
fi
if $modules_only && [[ -n $initramfs ]]; then
    die '--modules-only does not take --initramfs.'
fi

if $install_deps; then
    apt=(apt-get)
    ((EUID == 0)) || apt=(sudo apt-get)
    "${apt[@]}" update
    "${apt[@]}" install -y build-essential gcc-aarch64-linux-gnu binutils-aarch64-linux-gnu \
        git curl ca-certificates patch xz-utils bc bison flex libssl-dev libelf-dev \
        pkg-config cpio kmod device-tree-compiler python3
fi
for cmd in git make gcc cpp curl patch xz bc bison flex pkg-config cpio modinfo dtc fdtget \
           python3 flock "${cross}gcc" "${cross}ld" "${cross}readelf"; do
    command -v "$cmd" >/dev/null || die "Missing $cmd. Run again with --install-deps."
done
pkg-config --exists libelf openssl || die 'Install libelf-dev and libssl-dev.'

mkdir -p -- "$work" "$out"
work=$(realpath -- "$work")
out=$(realpath -- "$out")
[[ $work != *[[:space:]]* ]] || die 'SKY_BUILD_DIR must have no spaces.'
case $(stat -f -c %T -- "$work") in
    9p|drvfs|fuseblk) die 'Put SKY_BUILD_DIR on the WSL Linux filesystem, such as ~/sky-build.' ;;
esac
exec 9>"$work/.lock"
flock -n 9 || die "A build is already using $work."
printf 'Build log: %s/build.log\n' "$work"
exec > >(tee "$work/build.log") 2>&1
trap 'printf "Build stopped at line %s. See %s/build.log\n" "$LINENO" "$work" >&2' ERR

downloads=$work/downloads
mkdir -p -- "$downloads"
wifi_rev=978c4671050f99ae61fe7dcd97751b6eb9bb0f50
fw_rev=02e10575f1357db03d74b9d59a1edd3a88614181
rock_rev=39580f60ab8815971d4cdc4d7b3c742fa5ab6cf7
rock_path=projects/ROCKNIX/devices/SM4450/patches/linux
wifi=$downloads/wifi
fw=$downloads/micode-wlan
rock=$downloads/rocknix

fetch_source() {
    local dir=$1 url=$2 rev=$3
    shift 3
    if [[ ! -d $dir/.git ]]; then
        git init -q "$dir"
        git -C "$dir" remote add origin "$url"
    fi
    if ! git -C "$dir" cat-file -e "$rev^{commit}" 2>/dev/null; then
        git -C "$dir" fetch --depth=1 origin "$rev"
    fi
    if [[ $(git -C "$dir" rev-parse HEAD 2>/dev/null || true) != "$rev" ]]; then
        git -C "$dir" sparse-checkout set "$@"
        git -C "$dir" checkout --detach "$rev"
    fi
}

fetch_source "$wifi" https://github.com/orange200213/sky-qcacld-3.0-mainline.git "$wifi_rev" src dts
fetch_source "$fw" https://github.com/MiCode/vendor_qcom_opensource_wlan.git "$fw_rev" fw-api
fetch_source "$rock" https://github.com/ROCKNIX/distribution.git "$rock_rev" "$rock_path"
ln -sfnT "$fw/fw-api" "$wifi/src/fw-api"

archive=$downloads/linux-7.3.tar.xz
if [[ ! -f $archive ]]; then
    curl -fL --retry 3 -o "$archive.part" https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-7.3.tar.xz
    mv -- "$archive.part" "$archive"
fi
printf '%s  %s\n' 87363c24f10e06321eb362765521094e94471f6bff8bce2d6b3e40f39f004953 "$archive" |
    sha256sum --check

# A new patch set gets its own kernel tree. A failed preparation is never reused.
patches=("$repo"/kernel/patches/000[123]-*.patch "$repo"/kernel/patches-build/*.patch)
patch_id=$({ printf '%s\n' "$rock_rev"; sha256sum "${patches[@]}" | cut -d ' ' -f 1; } | sha256sum)
kernel=$work/linux-7.3-${patch_id:0:12}
if [[ ! -d $kernel ]]; then
    staging=$(mktemp -d "$work/prepare.XXXXXX")
    trap 'rm -rf -- "$staging"' EXIT
    tar -xJf "$archive" --strip-components=1 -C "$staging"
    (
        cd "$staging"
        for number in 0001 0002 0003 0004 0005 0006 0008 0009 0011 0012 0013 0014 \
            0015 0017 0018 0019 0022 0023 0040 0043 0049 0051 0052 0057; do
            for source_patch in "$rock/$rock_path/$number"-*.patch; do
                printf 'Applying %s\n' "${source_patch##*/}"
                case $number in
                    0009) sed '/^diff .*drivers\/soc\/qcom\/ubwc_config\.c/,$d' "$source_patch" ;;
                    0022) awk '/^@@ / { skip = /^@@ -62,/ } !skip' "$source_patch" ;;
                    *) cat "$source_patch" ;;
                esac | patch -p1 --batch --forward --no-backup-if-mismatch
            done
        done
        for source_patch in "${patches[@]}"; do
            patch -p1 --batch --forward --no-backup-if-mismatch < "$source_patch"
        done
    )
    mv -- "$staging" "$kernel"
    trap - EXIT
fi

stage_text() {
    tr -d '\r' < "$1" > "$2.new"
    if cmp -s "$2.new" "$2"; then
        rm -- "$2.new"
    else
        mv -- "$2.new" "$2"
    fi
}

kmake=(make -C "$kernel" ARCH=arm64 CROSS_COMPILE="$cross" LOCALVERSION=)
if $modules_only; then
    [[ -s $kernel/.config && -s $kernel/Module.symvers ]] ||
        die "No configured kernel tree at $kernel; run a full build first."
    release=$("${kmake[@]}" -s --no-print-directory kernelrelease)
    printf 'Reusing configured kernel tree %s (%s)\n' "$kernel" "$release"
else
drivers=$repo/kernel/drivers
stage_text "$wifi/src/icnss2/include/soc/qcom/icnss2.h" "$kernel/include/soc/qcom/icnss2.h"
stage_text "$drivers/panel/panel-xiaomi-m19.c" "$kernel/drivers/gpu/drm/panel/panel-xiaomi-m19.c"
stage_text "$drivers/backlight/ktd3136.c" "$kernel/drivers/video/backlight/ktd3136.c"
touch_dir=$kernel/drivers/input/touchscreen/nt36xxx-ml
mkdir -p "$touch_dir"
for source in "$drivers"/touchscreen/nt36xxx/*; do
    stage_text "$source" "$touch_dir/${source##*/}"
done

# Extra in-tree patches are applied to the cached tree at build time; they are
# deliberately kept out of the patch_id hash so adding one does not force a
# full rebuild.
for source_patch in "$repo"/kernel/patches-build/extra/*.patch; do
    [[ -r $source_patch ]] || continue
    if patch -d "$kernel" -p1 --batch --forward --dry-run --silent < "$source_patch" >/dev/null 2>&1; then
        printf 'Applying extra patch %s\n' "${source_patch##*/}"
        patch -d "$kernel" -p1 --batch --forward --no-backup-if-mismatch --silent < "$source_patch"
    fi
done

dts_target=$kernel/arch/arm64/boot/dts/qcom/sm4450-xiaomi-sky.dts
if [[ -r $repo/dts/sm4450-xiaomi-sky.dts ]] && grep -q '^#include' "$repo/dts/sm4450-xiaomi-sky.dts"; then
    dts=$repo/dts/sm4450-xiaomi-sky.dts
    stage_text "$dts" "$dts_target"
else
    dts=$wifi/dts/sm4450-xiaomi-sky.dts
    patch --batch --forward -o "$work/sky-4g.dts" "$dts" "$repo/dts/sky-wifi-snapshot-4g.patch"
    stage_text "$work/sky-4g.dts" "$dts_target"
fi
printf 'Using DTS: %s\n' "$dts"

config=$kernel/.config
tr -d '\r' < "$repo/kernel/configs/sky-m1.config" > "$config"
"$kernel/scripts/config" --file "$config" --set-str INITRAMFS_SOURCE "$initramfs" \
    --set-str LOCALVERSION -sky --disable LOCALVERSION_AUTO \
    --enable DEBUG_INFO_NONE --disable DEBUG_INFO_DWARF_TOOLCHAIN_DEFAULT \
    --disable DEBUG_INFO_DWARF4 --disable DEBUG_INFO_DWARF5 --disable DEBUG_INFO_BTF \
    --enable MODULES --disable MODULE_SIG --disable MODULE_UNLOAD \
    --enable NETDEVICES --enable PACKET --enable CFG80211 --disable ATH11K \
    --enable QRTR --enable QRTR_SMD --enable IIO --enable QCOM_LLCC --enable QCOM_OCMEM \
    --enable QCOM_Q6V5_PAS --enable RPMSG_QCOM_GLINK_SMEM --enable QCOM_SYSMON \
    --enable QCOM_PMIC_GLINK --enable BATTERY_QCOM_BATTMGR \
    --enable DRM_MSM --enable DRM_MSM_DPU --enable DRM_MSM_DSI \
    --enable DRM_PANEL_XIAOMI_M19 --enable BACKLIGHT_CLASS_DEVICE --enable BACKLIGHT_KTD3136 \
    --enable TOUCHSCREEN_NT36XXX_ML --enable REGMAP_SPI \
    --enable SPI_QCOM_GENI --enable I2C_QCOM_GENI --enable QCOM_GPI_DMA \
    --enable SM_DISPCC_4450 --enable SM_GPUCC_4450 \
    --enable BT --enable BT_LE --enable BT_HCIUART --enable BT_HCIUART_QCA \
    --enable RFKILL --enable HID --enable UHID --enable BT_HIDP \
    --enable ZRAM --enable ZRAM_BACKEND_ZSTD --enable ZRAM_BACKEND_LZO \
    --enable SOUND --enable SND --enable SND_SOC \
    --enable SND_SOC_QCOM --enable SND_SOC_QCOM_COMMON --enable SND_SOC_QCOM_SDW \
    --enable QCOM_APR --enable SOUNDWIRE --enable SOUNDWIRE_QCOM \
    --enable SND_SOC_SC8280XP --enable SND_SOC_WCD937X_SDW \
    --enable SND_SOC_LPASS_RX_MACRO --enable SND_SOC_LPASS_TX_MACRO \
 --enable SND_SOC_LPASS_VA_MACRO --enable SND_SOC_LPASS_MACRO_COMMON \
 --enable SND_SOC_SKY_AW87389 --enable CRYPTO_LIB_SHA256 \
 --enable NVMEM_REBOOT_MODE --enable NVMEM_SPMI_SDAM \
 --enable PINCTRL_LPASS_LPI --enable PINCTRL_SM8450_LPASS_LPI

"${kmake[@]}" olddefconfig
for symbol in MODULES PACKET CFG80211 QRTR QRTR_SMD IIO QCOM_QMI_HELPERS QCOM_Q6V5_PAS \
              QCOM_PMIC_GLINK BATTERY_QCOM_BATTMGR QCOM_PD_MAPPER \
              INTERCONNECT_QCOM_SM4450 SCSI_UFS_QCOM DRM_MSM DRM_PANEL_XIAOMI_M19 \
              BACKLIGHT_KTD3136 TOUCHSCREEN_NT36XXX_ML BT BT_HCIUART_QCA RFKILL \
              HID UHID BT_HIDP ZRAM ZRAM_BACKEND_ZSTD \
              SOUND SND_SOC SND_SOC_QCOM SND_SOC_SC8280XP SND_SOC_WCD937X_SDW \
              SND_SOC_QDSP6 SND_SOC_LPASS_RX_MACRO SND_SOC_LPASS_TX_MACRO \
              SND_SOC_LPASS_VA_MACRO SND_SOC_SKY_AW87389 CRYPTO_LIB_SHA256 \
              NVMEM_REBOOT_MODE NVMEM_SPMI_SDAM \
              SOUNDWIRE SOUNDWIRE_QCOM QCOM_APR \
              PINCTRL_LPASS_LPI PINCTRL_SM8450_LPASS_LPI; do
    grep -qx "CONFIG_$symbol=y" "$config" || die "Kconfig did not enable $symbol."
done
"${kmake[@]}" -j"$jobs" Image qcom/sm4450-xiaomi-sky.dtb modules
[[ -s $kernel/Module.symvers ]] || die 'The kernel build did not create Module.symvers.'
release=$("${kmake[@]}" -s --no-print-directory kernelrelease)

dtb=$kernel/arch/arm64/boot/dts/qcom/sm4450-xiaomi-sky.dtb
fdtget "$dtb" /soc@0/wifi@22800000 compatible | grep -qw 'qcom,icnss'
if $kernel_only; then
    install -m 644 "$kernel/arch/arm64/boot/Image" "$dtb" "$config" "$kernel/Module.symvers" "$out/"
    printf '%s\n' "$release" > "$out/kernelrelease"
    printf '\nBuilt Linux %s in %s\n' "$release" "$out"
    exit 0
fi
fi

icnss=$wifi/src/icnss2
qcacld=$wifi/src/qcacld-3.0
port=(make -C "$icnss" -f port.mk -j"$jobs" KERNEL_SRC="$kernel"
      ARCH=arm64 CROSS_COMPILE="$cross" LOCALVERSION=)
"${port[@]}" dependencies
"${port[@]}" WLAN_DIR="$qcacld" wlan

modules=("$icnss/wlan_firmware_service.ko" "$icnss/cnss_utils.ko"
         "$icnss/drivers/soc/qcom/icnss2/icnss2.ko" "$qcacld/wlan.ko")
for module in "${modules[@]}"; do
    "${cross}readelf" -h "$module" | grep -q 'Machine:.*AArch64'
    vermagic=$(modinfo -F vermagic "$module")
    [[ ${vermagic%% *} == "$release" ]] || die "${module##*/} vermagic does not match $release."
done

if $modules_only; then
    install -d "$out/wifi"
    install -m 644 "${modules[@]}" "$out/wifi/"
    printf '\nBuilt Wi-Fi modules (%s) in %s/wifi\n' "$release" "$out"
    exit 0
fi

install -m 644 "$kernel/arch/arm64/boot/Image" "$dtb" "$config" "$kernel/Module.symvers" "$out/"
install -d "$out/wifi"
install -m 644 "${modules[@]}" "$out/wifi/"
printf '%s\n' "$release" > "$out/kernelrelease"
printf '\nBuilt Linux %s and Wi-Fi modules in %s\n' "$release" "$out"
