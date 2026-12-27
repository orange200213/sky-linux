#!/bin/sh
# M11-07, device side. Close the PCMs before changing routes.
# ssh root@192.168.7.1 'sh -s -- playback' < tools/m11-audio-mix.sh
# Run capture for AMIC1 (round 4 DT), headset for AMIC2, va for DMIC0/1.
# Default "all" sets up WCD playback and AMIC1. Test VA separately.
# "speaker" arms the AW87389 only after AUX setup. "off" disables outputs.
# "speaker-lo" omits the Class H side channel for a controlled comparison.
# Run status while a stream is active to sample its pointers and powered widgets.
set -eu
export LC_ALL=C

# AudioReach mixer controls expose two values but use only element 0.
first_value() {
    sed -n 's/^[[:space:]]*: values=\([^,]*\).*/\1/p'
}

mix() {
    ctl="name='$1'"
    printf '%s <- %s\n' "$1" "$2"
    info=$(amixer -c0 cget "$ctl")
    old=$(printf '%s\n' "$info" | first_value)
    case "$2" in
        on|off|[0-9]*) want=$2 ;;
        *) want=$(printf '%s\n' "$info" |
               sed -n "s/.*; Item #\([0-9][0-9]*\) '$2'$/\1/p") ;;
    esac
    if [ -z "$want" ] || [ -z "$old" ]; then
        printf 'Cannot resolve %s for %s\n%s\n' "$2" "$1" "$info" >&2
        exit 1
    fi

    # RX mux and VA mixer puts can double-count channels on repeated writes.
    # WCD reads port_enable per port, so always write each channel's switch.
    if [ "$old" != "$want" ] || [ "${3-}" = force ]; then
        amixer -q -c0 cset "$ctl" "$2"
        info=$(amixer -c0 cget "$ctl")
        got=$(printf '%s\n' "$info" | first_value)
        if [ "$got" != "$want" ]; then
            printf 'Readback mismatch for %s (expected %s)\n%s\n' "$1" "$want" "$info" >&2
            exit 1
        fi
    fi
}

rx_input() {
    mix 'RX_CODEC_DMA_RX_0 Audio Mixer MultiMedia1' on
    for i in 0 1; do
        mix "RX_MACRO RX$i MUX" AIF1_PB
    done
}

speaker_off() {
    # Allow playback on the previous kernel, where the PA control is absent.
    controls=$(amixer -c0 controls)
    case "$controls" in
        *"name='AW87389 Speaker Switch'"*) mix 'AW87389 Speaker Switch' off force ;;
    esac
    mix 'AUX_RDAC Switch' off
    mix 'LO Switch' off force
    mix 'CLSH PA Switch' off force
    mix 'RX INT2_1 MIX1 INP0' ZERO
    mix 'RX INT2_1 MIX1 INP1' ZERO
}

headphones_off() {
    mix 'HPHL_RDAC Switch' off
    mix 'HPHR_RDAC Switch' off
    mix 'HPHL Switch' off force
    mix 'HPHR Switch' off force
    mix 'RX INT0_1 MIX1 INP0' ZERO
    mix 'RX INT1_1 MIX1 INP0' ZERO
}

speaker() {
    mix 'AW87389 Speaker Switch' off force
    headphones_off
    # Clear RX2 left over from the AIF1/RX2 experiment before opening RX0.
    mix 'RX_MACRO RX2 MUX' ZERO
    mix 'RX HPH Mode' CLS_H_ULP
    # Sky's topology has DMA RX0 only. Mix its L/R into INT2 (AUX).
    mix 'RX_RX2 Digital Volume' 48
    rx_input
    mix 'RX INT2_1 MIX1 INP0' RX0
    mix 'RX INT2_1 MIX1 INP1' RX1
    # DP2 is Class H control, DP4 carries AUX audio. Select before hw_params.
    mix 'CLSH PA Switch' "$1" force
    mix 'LO Switch' on force
    mix 'AUX_RDAC Switch' on
    mix 'AW87389 Speaker Switch' on
}

playback() {
    speaker_off
    mix 'RX HPH Mode' CLS_H_LOHIFI
    mix 'RX_HPH PWR Mode' LOHIFI
    rx_input
    for i in 0 1; do
        mix "RX_RX$i Digital Volume" 54
        mix "RX INT${i}_1 MIX1 INP0" "RX$i"
        mix "RX INT$i DEM MUX" CLSH_DSM_OUT
    done
    # DAPM RDAC gates, then wcd937x_set_swr_port -> connect_port (RX1 mask 0x03).
    mix 'HPHL_RDAC Switch' on
    mix 'HPHR_RDAC Switch' on
    mix 'HPHL Switch' on force
    mix 'HPHR Switch' on force
}

setup_tx() {
    routes=/proc/device-tree/sound/audio-routing
    if [ "$1" = adc1 ] && [ -r "$routes" ] &&
       ! tr '\000' '\n' < "$routes" | grep -Fxq ADC1_OUTPUT; then
        echo 'Warning: live DT lacks ADC1_OUTPUT. Boot the round 4 DT or test headset.' >&2
    fi
    mix 'MultiMedia2 Mixer TX_CODEC_DMA_TX_3' on
    # Both slave ports map to the same master port on sky. Disconnect the
    # previous source before connecting the new one, even when switching back.
    if [ "$1" = adc1 ]; then
        mix 'ADC2 Switch' off force
        mix 'ADC2_MIXER Switch' off
        mix 'ADC1_MIXER Switch' on
        mix 'ADC1 Switch' on force     # TX1 bit 0, ADC1_OUTPUT -> TX SWR_ADC0
        mix 'TX SMIC MUX0' ADC0
    else
        mix 'ADC1 Switch' off force
        mix 'ADC1_MIXER Switch' off
        mix 'ADC2 MUX' INP2
        mix 'ADC2_MIXER Switch' on
        mix 'ADC2 Switch' on force     # TX2 bit 0, ADC2_OUTPUT -> TX SWR_ADC1
        mix 'TX SMIC MUX0' ADC1
    fi
    mix 'TX DEC0 MUX' SWR_MIC
    mix 'TX_DEC0 Volume' 84
    mix 'TX_AIF1_CAP Mixer DEC0' on
}

va() {
    # Independent of the WCD SoundWire ports.
    mix 'MultiMedia3 Mixer VA_CODEC_DMA_TX_0' on
    for i in 0 1; do
        mix "VA DEC$i MUX" VA_DMIC
        mix "VA DMIC MUX$i" "DMIC$i"
        mix "VA_DEC$i Volume" 84
        mix "VA_AIF1_CAP Mixer DEC$i" on
    done
}

status() {
    for ctl in 'CLSH PA Switch' 'LO Switch' 'AUX_RDAC Switch' \
               'AW87389 Speaker Switch' 'RX_RX2 Digital Volume'; do
        printf '%s = ' "$ctl"
        amixer -c0 cget "name='$ctl'" | first_value
    done
    for file in /sys/kernel/debug/regmap/3200000.codec-rx_macro/registers \
                /sys/kernel/debug/regmap/*-wcd937x_csr/registers; do
        [ -r "$file" ] || continue
        echo "$file"
        grep -Ei '^(190|580|584|594|5b4|5c0|5cc|3008|30b4|3128|3408|3409|344f|3467):' "$file" || :
    done
    file=/sys/bus/i2c/devices/1-0058/speaker_regs
    if [ -r "$file" ]; then
        echo "$file"
        cat "$file" || echo 'AW87389 read failed' >&2
    fi
    for pcm in 0p 1c 2c; do
        file="/proc/asound/card0/pcm$pcm/sub0/status"
        if [ -r "$file" ]; then
            echo "$file"
            cat "$file"
        fi
    done
    if [ -d /sys/kernel/debug/asoc ]; then
        find /sys/kernel/debug/asoc -type f -path '*/dapm/*' \
            -exec grep -H -E '^.*: On([[:space:]]|$)' {} + || :
    else
        echo 'ASoC debugfs unavailable' >&2
    fi
}

case "${1:-all}" in
    all) playback; setup_tx adc1 ;;
    playback) playback ;;
    speaker) speaker on ;;
    speaker-lo) speaker off ;;
    off) speaker_off; headphones_off ;;
    capture) setup_tx adc1 ;;
    headset) setup_tx adc2 ;;
    va) va ;;
    status) status; exit 0 ;;
    *) echo 'Usage: sh m11-audio-mix.sh [all|playback|speaker|speaker-lo|off|capture|headset|va|status]' >&2; exit 2 ;;
esac
echo "Mixer readback OK (${1:-all})"
