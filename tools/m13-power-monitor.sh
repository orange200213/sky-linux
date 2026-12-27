#!/bin/sh
# M13 power monitor for the Redmi 12 5G (sky) on mainline Linux.
#
# Run as root on the device:
#   sh m13-power-monitor.sh [seconds] [label]
#
# Why this exists: qcom-battmgr-bat's power_now is the ADSP's raw
# BATT_POWER_NOW value and reads a constant ~62 W while the battery is full
# and charging, and current_now reads 0 then - so neither is usable on the
# charger.  The charger path (qcom-battmgr-usb voltage_now * current_now) is
# usable for relative comparisons while charging, and on battery the battery
# side (voltage_now * current_now, signed) is the real whole-device draw.
# (charge_control_* thresholds are not exposed on this battmgr variant, and
# writing input_current_limit has no effect on the ADSP.)
#
# Output: /tmp/power-<label>.csv (1 Hz) and a summary on stdout.
# For a clean discharge number: unplug USB, let it settle ~10 s, run this.
set -u

SECS=${1:-20}
LABEL=${2:-run}
CSV=/tmp/power-$LABEL.csv
BAT=/sys/class/power_supply/qcom-battmgr-bat
USB=/sys/class/power_supply/qcom-battmgr-usb
GF=/sys/class/devfreq/3d00000.gpu/cur_freq
GT=$(for z in /sys/class/thermal/thermal_zone*; do
        [ "$(cat "$z/type" 2>/dev/null)" = gpu-thermal ] && echo "$z/temp"; done | head -1)
CT=$(for z in /sys/class/thermal/thermal_zone*; do
        [ "$(cat "$z/type" 2>/dev/null)" = cpu6-1-thermal ] && echo "$z/temp"; done | head -1)

echo "ts,status,cap,bat_v_uV,bat_i_uA,bat_p_raw_uW,usb_v_uV,usb_i_uA,gpu_freq,gpu_temp_mC,cpu6_temp_mC,load1" > "$CSV"
i=0
while [ "$i" -lt "$SECS" ]; do
    echo "$(date +%s),$(cat $BAT/status 2>/dev/null),$(cat $BAT/capacity 2>/dev/null),\
$(cat $BAT/voltage_now 2>/dev/null),$(cat $BAT/current_now 2>/dev/null),$(cat $BAT/power_now 2>/dev/null),\
$(cat $USB/voltage_now 2>/dev/null),$(cat $USB/current_now 2>/dev/null),\
$(cat $GF 2>/dev/null),$(cat $GT 2>/dev/null),$(cat $CT 2>/dev/null),$(cut -d' ' -f1 /proc/loadavg)" >> "$CSV"
    i=$((i + 1))
    sleep 1
done

echo "== $LABEL ($SECS s) =="
awk -F, 'NR > 1 {
        n++
        st[$2]++
        bv += $4; bi += $5; bp += $6
        uv += $7; ui += $8; up += ($7 / 1e6) * ($8 / 1e6) * 1e6
        gf += $9; if ($9 > mgf) mgf = $9
        gt += $10; if ($10 > mgt) mgt = $10
        ct += $11; if ($11 > mct) mct = $11
        if ($5 < 0) neg++
    }
    END {
        if (!n) { print "no samples"; exit }
        printf "samples=%d status=", n
        for (s in st) printf "%s(%d) ", s, st[s]
        printf "\n"
        printf "battery: V=%.3f V I=%.0f mA (signed, %d neg samples) P=U*I=%.2f W   [raw power_now avg=%.2f W]\n", \
            bv / n / 1e6, bi / n / 1e3, neg, (bv / n / 1e6) * (bi / n / 1e6), bp / n / 1e6
        printf "usb-in:  U=%.2f V I=%.0f mA P=U*I=%.2f W\n", uv / n / 1e6, ui / n / 1e3, up / n / 1e6
        printf "gpu: %.0f MHz avg, max %.0f MHz | temp gpu avg %.1f max %.1f C | cpu6 avg %.1f max %.1f C\n", \
            gf / n / 1e6, mgf / 1e6, gt / n / 1000, mgt / 1000, ct / n / 1000, mct / 1000
    }' "$CSV"
echo "csv: $CSV"
