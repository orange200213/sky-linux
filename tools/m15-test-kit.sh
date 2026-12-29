#!/usr/bin/env bash
# Build and test the sensor tools without connecting to a device.
set -euo pipefail
case ${1:-check} in
    check|arm64) mode=${1:-check} ;;
    *) echo "Usage: bash tools/m15-test-kit.sh [check|arm64]" >&2; exit 2 ;;
esac
cd "$(dirname "$0")/.."
uapi=${UAPI_SRC:-/usr/include/misc/fastrpc.h}
if [[ ! -r $uapi ]] || ! grep -q FASTRPC_IOCTL_INIT_ATTACH_SNS "$uapi"; then
    echo 'Set UAPI_SRC to the target Linux include/uapi/misc/fastrpc.h' >&2
    exit 1
fi
uapi=$(realpath "$uapi")
mkdir -p out
work=$(mktemp -d "$PWD/out/m15-kit.XXXXXX")
echo "Output: $work"
mkdir -p "$work"/{host,arm64,include/misc}
cp "$uapi" "$work/include/misc/fastrpc.h"
flags=(-O2 -Wall -Wextra -Werror "-I$work/include")
echo '27181aa5d48cc3c1c62abbe9955cf4dd482b8ae08b25f495f4a62365c817f724  dts/sm4450-xiaomi-sky.dts' | sha256sum -c -
patch --batch --fuzz=0 -o "$work/sky-fastrpc-test.dts" dts/sm4450-xiaomi-sky.dts \
    < docs/m15-sensors/sky-fastrpc-test.diff
echo "c4b24e7f6064894a65d019c872c19eb7eca197a4ded1f04e1ae8007a853b2664  $work/sky-fastrpc-test.dts" | sha256sum -c -

python3 -B tools/m15-ssc-registry-check.py --self-test
for name in m15-ssc-probe m15-fastrpc-attach; do
    gcc "${flags[@]}" "tools/$name-test.c" -o "$work/host/$name-test"
    "$work/host/$name-test"
    if [[ $mode == arm64 ]]; then
        aarch64-linux-gnu-gcc "${flags[@]}" -static "tools/$name.c" -o "$work/arm64/$name"
    fi
done
listener=(make -C tools/m15-ssc-listener UAPI_SRC="$uapi" UAPI_STAGE="$work/include")
"${listener[@]}" OUT_DIR="$work/host" test
"$work/host/m15-ssc-listener-test"
if [[ $mode == arm64 ]]; then
    "${listener[@]}" OUT_DIR="$work/arm64" aarch64
fi
for name in discovery accel orientation als mag; do
    make -C "tools/m15-ssc-$name" OUT_DIR="$work/host" check
    if [[ $mode == arm64 ]]; then
        make -C "tools/m15-ssc-$name" OUT_DIR="$work/arm64" arm64
    fi
done
echo 'PASS: M15 offline checks (synthetic inputs only)'
if [[ $mode == arm64 ]]; then
    cd "$work/arm64"
    bins=(m15-ssc-{probe,listener,discovery,accel,orientation,als,mag} m15-fastrpc-attach)
    for bin in "${bins[@]}"; do
        elf=$(LC_ALL=C readelf -hl "$bin")
        [[ $elf == *AArch64* && $elf != *INTERP* && $elf != *DYNAMIC* ]]
    done
    sha256sum "${bins[@]}" > SHA256SUMS
    sha256sum -c SHA256SUMS
    tar -czf "$work/m15-t4b-arm64.tar.gz" SHA256SUMS "${bins[@]}"
    sha256sum "$work/m15-t4b-arm64.tar.gz"
fi
