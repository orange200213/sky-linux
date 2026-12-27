#!/bin/sh
# M8: bring up the mainline ath10k_snoc WCN3988 Wi-Fi (no qcacld/icnss).
#
# The WPSS (Wi-Fi firmware processor) runs the WCN3988 firmware.  The udev
# rule /etc/udev/rules.d/90-xiaomi-sky-wpss.rules starts it when the remoteproc
# device appears, but /lib/firmware may not be mounted that early, so make
# sure it is running here as well.  ath10k_snoc talks to it over QMI/QRTR and
# creates wlan0; association and DHCP are left to NetworkManager.
LOG=/var/log/sky-wifi-load.log
LOCK=/run/sky-wifi.lock

log() { echo "sky-wifi-load: $*" >> "$LOG"; sync "$LOG" 2>/dev/null || true; }

[ -f "$LOG" ] && [ "$(wc -l < "$LOG" 2>/dev/null || echo 0)" -gt 300 ] && : > "$LOG"
mkdir -p /run
if ! mkdir "$LOCK" 2>/dev/null; then
    log "another instance is running ($LOCK) -> exit"
    exit 0
fi
trap 'rmdir "$LOCK" 2>/dev/null' EXIT INT TERM

log "=== $(date '+%F %T') start ==="

i=0
state=
while [ "$i" -lt 60 ]; do
    for r in /sys/class/remoteproc/remoteproc*; do
        [ -r "$r/name" ] || continue
        [ "$(cat "$r/name" 2>/dev/null)" = wpss ] || continue
        state=$(cat "$r/state" 2>/dev/null)
        [ "$state" = running ] && break
        echo start > "$r/state" 2>/dev/null
    done
    [ "$state" = running ] && break
    i=$((i + 1))
    sleep 1
done
if [ "$state" = running ]; then
    log "wpss remoteproc running"
else
    log "WARN: wpss not running after 60s"
fi

# ath10k_snoc creates wlan0 once the QMI service on WPSS answers.
i=0
while [ "$i" -lt 120 ] && [ ! -e /sys/class/net/wlan0 ]; do
    i=$((i + 1))
    sleep 0.5
done
if [ -e /sys/class/net/wlan0 ]; then
    ip link set wlan0 up 2>/dev/null && log "wlan0 up"
    # Power save costs latency and made inbound TCP handshakes fail with qcacld.
    iw dev wlan0 set power_save off 2>/dev/null && log "power_save off"
else
    log "WARN: wlan0 did not appear (ath10k_snoc probe failed? see dmesg)"
fi

log "wlan0 left to NetworkManager"
log "=== done ==="
exit 0
