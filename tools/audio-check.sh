#!/bin/sh
# Device-side audio bring-up probe for the Redmi 12 5G (WCD9370 + LPASS AudioReach).
# Usage: ssh root@192.168.7.1 'sh -s' < tools/audio-check.sh
#        or scp to /tmp and run.
echo "===== M11 audio probe: $(date '+%F %T') uptime=$(cut -d' ' -f1 /proc/uptime)s ====="
echo "== kernel =="
uname -r
echo "== dmesg (audio/apr/q6apm/q6prm/lpass/soundwire/wcd937x/aw87) =="
dmesg | grep -iE 'asoc|snd|sound|audio|apr|q6apm|q6prm|q6dsp|lpass|swr|soundwire|wcd93|wcd937|aw87|adsp|gpr|qcom_apr|snd_soc' | tail -80
echo "== /proc/asound =="
cat /proc/asound/cards 2>&1
cat /proc/asound/devices 2>&1 | head -20
cat /proc/asound/pcm 2>&1 | head -20
echo "== aplay -l / arecord -l =="
which aplay amixer speaker-test arecord 2>&1
aplay -l 2>&1
arecord -l 2>&1
echo "== amixer controls (if any) =="
amixer -c0 scontrols 2>&1 | head -30
echo "== soundwire bus =="
ls /sys/bus/soundwire/devices/ 2>&1
for d in /sys/bus/soundwire/devices/*/; do
  [ -f "$d/status" ] || continue
  echo "--- $d"; cat "$d/status" 2>&1; ls "$d" 2>&1 | head -12
done
echo "== asoc debugfs =="
ls /sys/kernel/debug/asoc 2>&1 | head -10
for c in /sys/kernel/debug/asoc/*/components; do [ -f "$c" ] && { echo "--- $c"; cat "$c" 2>/dev/null | head -10; }; done
echo "== regulators used by codec =="
for r in vreg_l20b_1p7 vreg_l21b_1p8; do
  for f in /sys/class/regulator/regulator.*/name; do
    [ "$(cat "$f" 2>/dev/null)" = "$r" ] || continue
    d=${f%/name}
    echo "$r: state=$(cat $d/state 2>/dev/null) microvolts=$(cat $d/microvolts 2>/dev/null) users=$(cat $d/num_users 2>/dev/null)"
  done
done
echo "== sound-related sysfs =="
ls /sys/class/sound 2>&1 | head -20
echo "===== end ====="
