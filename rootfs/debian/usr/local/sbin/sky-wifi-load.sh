#!/bin/sh
# sky: load the mainlined qcacld-3.0 + icnss2 WLAN stack and bring up wlan0.
# One load per boot (the kernel is built with CONFIG_MODULE_UNLOAD=n).
LOG=/var/log/sky-wifi-load.log
MODDIR=/lib/modules/$(uname -r)/extra
FW=/lib/firmware
LOCK=/run/sky-wifi.lock

log() { echo "sky-wifi-load: $*" >> "$LOG"; sync "$LOG" 2>/dev/null || true; }

[ -f "$LOG" ] && [ "$(wc -l < "$LOG" 2>/dev/null || echo 0)" -gt 300 ] && : > "$LOG"
mkdir -p /run /var/run/wpa_supplicant
if ! mkdir "$LOCK" 2>/dev/null; then
    log "another instance is running ($LOCK) -> exit"
    exit 0
fi
trap 'rmdir "$LOCK" 2>/dev/null' EXIT INT TERM

log "=== $(date '+%F %T') start ==="

# Start the WPSS remote processor: the kernel tried before /lib/firmware
# existed, and icnss2's QMI handshake needs the WPSS up.
i=0
while [ "$i" -lt 180 ]; do
    for r in /sys/class/remoteproc/remoteproc*; do
        [ -r "$r/name" ] || continue
        [ "$(cat "$r/name" 2>/dev/null)" = wpss ] || continue
        [ "$(cat "$r/state" 2>/dev/null)" = running ] && i=999 && break
        echo start > "$r/state" 2>/dev/null
    done
    [ "$i" = 999 ] && break
    i=$((i + 1))
    sleep 0.5
done
if [ "$i" = 999 ]; then log "wpss remoteproc running (started on demand)"; else log "WARN: wpss not running after 90s"; fi

mod_loaded() { lsmod | grep -q "^$1 "; }

for f in "$MODDIR/wlan_firmware_service.ko" "$MODDIR/icnss2.ko" "$MODDIR/wlan.ko" \
         "$FW/adrastea/regdb.bin" "$FW/wlan/qca_cld/WCNSS_qcom_cfg.ini"; do
    [ -s "$f" ] || { log "missing/empty: $f -> abort"; exit 1; }
done

# Strict load order: wlan_firmware_service exports wlfw_*_ei for icnss2,
# icnss2 brings the WPSS firmware up and exports symbols for wlan. udev may
# already have auto-loaded the first two via the qcom,icnss OF modalias, so
# load whatever is still missing instead of assuming nothing is loaded.
if ! mod_loaded wlan_firmware_service; then
    insmod "$MODDIR/wlan_firmware_service.ko" || { log "insmod wlan_firmware_service FAILED"; exit 1; }
    log "wlan_firmware_service loaded"
else
    log "wlan_firmware_service already loaded (udev)"
fi
if ! mod_loaded icnss2; then
    insmod "$MODDIR/icnss2.ko" || { log "insmod icnss2 FAILED"; exit 1; }
    log "icnss2 loaded"
else
    log "icnss2 already loaded (udev)"
fi

if ! mod_loaded wlan; then
    i=0
    while [ "$i" -lt 60 ]; do
        dmesg | grep -q "WLAN FW is ready" && break
        i=$((i + 1))
        sleep 0.5
    done
    if dmesg | grep -q "WLAN FW is ready"; then
        log "WLAN FW is ready: $(dmesg | grep -m1 'WLAN FW is ready' | sed 's/.*: //')"
    else
        log "FW ready not seen in 30s -> abort"
        exit 1
    fi

    insmod "$MODDIR/wlan.ko" || { log "insmod wlan FAILED"; exit 1; }
    log "wlan loaded"
    sleep 3
fi

i=0
while [ "$i" -lt 20 ] && [ ! -e /sys/class/net/wlan0 ]; do
    i=$((i + 1))
    sleep 0.5
done
ip link set wlan0 up 2>/dev/null && log "wlan0 up"

# Power save costs this link ~50x its latency (200 ms -> 4 ms RTT) and enough
# loss that the TCP handshake of an inbound ssh never completes. Keep it off.
iw dev wlan0 set power_save off 2>/dev/null && log "power_save off"

# Association and DHCP are left to NetworkManager (which owns wlan0).
log "wlan0 left to NetworkManager"

log "=== done ==="
exit 0
