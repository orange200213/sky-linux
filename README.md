# sky-linux — mainline Linux on the Xiaomi Redmi 12 5G (SM4450 "sky")

> **Tested on one variant only.** Everything in this repository was developed and
> verified on the **Japanese-market Xiaomi Redmi 12 5G** (codename `sky`, SoC
> SM4450 / "ravelin"), stock firmware
> **`sky_jp_global_images_OS1.0.13.0.UMWJPXM_14.0`** (HyperOS 1.0.13 / Android 14).
> Other regional variants of the same model share the name but can differ in panel,
> touch controller, PMIC rails, modem/WLAN firmware and partition layout, so treat
> every value here as "measured on that unit" until someone confirms it on
> another variant.
>
> **AI assistance.** This project was built with the help of
> **DeepSeek** ，**Gemini** and **GPT** — used for code, DTS work,
> reverse-engineering and the documentation in this repository.

Bring-up notes, patches and tools for running a **mainline Linux kernel** on the
Xiaomi Redmi 12 5G (codename `sky`), a Qualcomm **SM4450 / "ravelin"**
(Snapdragon 4 Gen 2) phone.

The device ships Android 13 on a downstream 5.10 kernel. This project replaces
the Android boot image with a small freestanding shim that loads a stock
mainline `Image` plus a hand-written device tree, and then grows a usable
Linux system on top of it.

> **Current state (2026-12-30)** — The test phone runs Debian 13 arm64 from
> `linuxroot:/skyroot` with **niri-tablet v26.04.20 on Wayland** as the default
> desktop. Xfce remains available for rollback. Both Android boot slots remain stock.
>
> Four-way automatic rotation, touch mapping, ambient brightness, the on-screen
> keyboard and Chinese input in GTK and Firefox have been tested on hardware.
> The Wayland session uses Mesa 26.3.3 on the Adreno 613. The power key turns
> the display and backlight off and on. System suspend remains unverified.
>
> The earlier [Firefox VP9 tests](docs/workflow/reviews/M14-T5-vp9-s3-r4-review.md)
> covered 720p and 1080p clips on X11. Video acceleration still needs a Wayland retest.
> Details: [`docs/m10-userland.md`](docs/m10-userland.md),
> [`docs/m9-bluetooth.md`](docs/m9-bluetooth.md),
> [`docs/roadmap-debian-sky.zh.md`](docs/roadmap-debian-sky.zh.md).

---

## Status

| Milestone | Result | Notes |
|-----------|--------|-------|
| **M0** boot shim | ✅ works | ABL loads the shim via `fastboot boot`. The shim starts Linux with the supplied DTB. |
| **M1** mainline kernel boots | ✅ works | Linux 7.3 + ROCKNIX SM4450 series, own `sm4450-xiaomi-sky.dts`, fbcon console |
| **M2** USB gadget (CDC ACM) | ✅ verified during bring-up | The current Debian image uses NCM. The ACM serial console was disabled to avoid shutdown stalls. |
| **M3** USB networking + SSH | ✅ works | NCM + built-in DHCP, OpenSSH 9.x (needs `sshd-auth`/`sshd-session`) |
| **M4** UFS storage | ✅ works | Debian uses the `skyroot` directory on a dedicated ext4 partition with GPT name `linuxroot`. Android retains its own `userdata` partition. |
| **M5** display (DPU/DSI/panel) | ✅ works | DPU 8.6 + DSI 2.6 + `m19` panel at 1080x2460@90 with DSC, KTD3136 backlight, fbcon on `msmdrmfb` — [details](docs/m5-display.md) |
| **M6** power / charging | ✅ works | ADSP firmware + QRTR + pd-mapper + pmic-glink, `battery`/`qcom-battmgr-*` power supplies — [details](docs/m6-power.md) |
| **M7** touch (Novatek SPI) | ✅ works | NT36672C (Tianma M19) on QUPv3 wrapper 1 SE1 via GPI DMA, mainline regmap driver, SPI soft reset, bounded first-frame wait, ESD health poll and runtime recovery; originally tested through Xfce/libinput (`Novatek NT36XXX Touchscreen`, keyed to the landscape rotation via libinput `CalibrationMatrix`) — [details](docs/m7-touch.md), [2026-11-06 handoff](docs/handoff-20261106.md), [M10](docs/m10-userland.md) |
| **M8** Wi-Fi (WCN3988, ath10k_snoc) | ✅ works | Mainline **`ath10k_snoc`** (`compatible = "qcom,wcn3990-wifi"`) replaced the out-of-tree `qcacld-3.0`/`icnss2` stack: DTS `wifi@22800000` node rewritten (3 MiB `wlan_msa_mem` + `qcom,msa-fixed-perm`, 12 IRQs, `iommus` 0x4c0, vdd supplies), firmware `ath10k/WCN3990/hw1.0/{firmware-5.bin,board-2.bin}` + WPSS `wpss.mbn`, kernel `MAC80211`/`ATH10K`/`ATH10K_SNOC`, udev rule starts WPSS, `sky-wifi-load.sh` no longer loads modules; NetworkManager connects `TP-Link_FD895G` (5 GHz) with pinned cloned MAC + static `192.168.1.186/24`. qcacld modules/repo fetch removed from the build; the ath11k route stays closed — [m8-m9 handoff](docs/m8-m9-handoff/HANDOFF.md) |
| **M9** Bluetooth | ✅ works | Kept our working **`qcom,wcn3950-bt`** hci_qca setup (`qca/cmbtfw13.tlv` + `qca/cmnv13t.bin`, 4 rails, `local-bd-address` FC:5B:8C:CD:10:A7) so `bluetoothctl list` / scan / BlueZ work; the cheip `qcom,wcn3988-bt` + 3 hci_qca patches route was tried and reverted (firmware loads fine but the controller comes up `HCI_UNCONFIGURED` without a userspace bootmac-style public-address step) — [m8-m9 handoff](docs/m8-m9-handoff/HANDOFF.md) |
| **M10** original Xfce desktop | ✅ works | Debian 13 arm64 rootfs: **NetworkManager** (wlan0 managed, D-Bus-activated wpa_supplicant, 5 GHz connection verified; usb0/p2p0/wifi-aware0 unmanaged), **zram** (`systemd-zram-generator`, zstd, ~3.2 GiB swap, swappiness 100), **Xfce4 + LightDM** autologin (`sky`/`sky`), landscape output with matching libinput touch calibration matrix, firefox-esr / thunar / xfce4-terminal / onboard / nm-applet / fonts-noto-cjk, "Reboot to Android" helper — [details](docs/m10-userland.md), [roadmap](docs/roadmap-debian-sky.zh.md) |
| **M11** audio | ✅ done *(including BT A2DP)* | WCD9370 (SoundWire) + LPASS rx/tx/va macros + AudioReach topology `sm4450-sky-tplg.bin` + `sc8280xp` machine `qcom,sm4450-sndcard`; headphone HPH playback (audible) / AMIC1 capture verified; AW87389 speaker PA (`0010`, I2C1 0x58, ACF `aw87xxx_acf.bin`) + `0012` (AUX PA input conn) + `0013` (interrupt regmap NULL fix) + `0014` (rx_macro RX2 DSM register offsets/class-H field fix, fixed-width SWR port, AW87389 sequencing) → **speaker audible, no pops**; UCM `HiFi`/`Speaker` + PipeWire/WirePlumber OK. Also `sky-reboot-fastboot` (Debian → fastboot directly via PMK8350 reboot-reason nvmem) — [reboot-fastboot](docs/reboot-fastboot.md); [handoff](docs/audio-handoff/HANDOFF.md) §8–§15, [logs](docs/audio-handoff/logs/) |
| **M12** GPU | ✅ done *(Mesa baked into rootfs; vkmark stress OK)* | Adreno 613 (SM4450, chip id 0x06010300): DTS GPU node enabled + reserved-memory fixed to stock (`gpu_microcode@89c1a000`) + `0015` (gpucc GX parent CX / SMMU clock vote 0x7000 / SMMU caps 5 CB, 7 SMG) + firmware `qcom/a630_sqe.fw` & `qcom/sm4450/a613_zap.mbn`; Mesa **26.3.3** freedreno built on device and **baked into the rootfs image** (overlay `out/mesa/mesa-26.3.3-arm64.tar.gz` incl. `gbm/dri_gbm.so`, unpacked by `build-sky-debian.sh`) → `glxinfo`: `FD613`, `Accelerated: yes`, GL 4.6 / GLES 3.2; `glmark2-es2` ~250–276 FPS; Vulkan Turnip `Turnip Adreno (TM) 613` (1.3.363); **120 s `vkmark --run-forever` stress**: GPU 955 MHz throughout, no faults, gpu-thermal 30.5→38.3 °C max, USB input 375→580 mA avg (battery power_now unusable — full/charging). See [gpu handoff](docs/gpu-handoff/HANDOFF.md) |
| **M13** power & stability | 🟡 mostly done | Power baseline on battery (idle 1.80 W, desktop 1.82 W, vkmark 2.77 W, glmark2-es2 2.89 W; `tools/m13-power-monitor.sh`); **pstore/ramoops + `panic=15` verified** (archives to `/var/lib/systemd/pstore/`, captures panics); **no HW watchdog** (SM4450 APSS WDT is owned by the Gunyah hypervisor — probing it gives a synchronous external abort); **`systemctl reboot` 60–110 s stall fixed** by removing the ttyGS0/ACM serial console (shutdown phase now 1.67 s, Android up 34 s; `sky-reboot-fastboot` → fastboot in 8 s); **s2idle suspend + power-key wake works** (`CONFIG_POWER_RESET_QCOM_PON=y` + `&pon_pwrkey { wakeup-source; }` → `pmic_pwrkey`; patch `0016` skips the WCN3950 IBS suspend handshake); deep suspend fails on `dwc3` `-EAGAIN` (USB-gadget system-sleep hook installed, not yet verified). Still open: deep suspend, suspend drain, `hung_task`/`softlockup` panic, soak test — [details](docs/m13-handoff/HANDOFF.md) |
| **M14** video decode (Venus, HFI Gen2) | ✅ H.264 8-bit and VP9 Profile 0 · HEVC on hold | SM4450 AR50-Lite, patches `0018`–`0032`. [Firefox ESR](docs/workflow/reviews/M14-T5-vp9-s3-r3-review.md) uses private rpi-FFmpeg 7.1.6 and DRM PRIME. [VP9 S3](docs/workflow/reviews/M14-T5-vp9-s3-r4-review.md) passed at 720p and 1080p. Debian FFmpeg and mpv with `--hwdec=v4l2m2m-copy` matched all 60 reference frames per clip. Firefox dropped zero frames. Dynamic resolution changes remain open. [Video handoff](docs/m14-video/HANDOFF.md) |
| **M15** sensors | ✅ T1–T4 tested on hardware | [SSC discovery](docs/workflow/reviews/M15-T1-r5-review.md), [BMA4xy at 25 Hz](docs/workflow/reviews/M15-T2-review.md), [12 orientation events and lock](docs/workflow/reviews/M15-T3-review.md), [BU27030 light cycles](docs/workflow/reviews/M15-T4-A-review.md), [six-field capture](docs/workflow/reviews/M15-T4-A-r1-review.md) and [QMC630x at 20 Hz across eight poses](docs/workflow/reviews/M15-T4-B-review.md) passed. Magnetic calibration is unknown. [Test kit](docs/m15-sensors/README.md) |
| **M15 T5** Wayland desktop | 🟡 N3 tested in place | niri-tablet, three-finger overview and window switching, wvkbd, Fcitx5 Pinyin and visible GLES rendering work. FastRPC registry startup, four-way rotation and ambient brightness passed on the test phone. A clean boot from the new archive is pending. |
| **M16** USB OTG | ⬜ planned | peripheral-only today → otg/host + role switch (Type-C altmode/orientation-switch) |
| **M17** small peripherals | ⬜ planned | haptics (AW8695), NFC (NXP SN220/SN100), fingerprint (FPC1020/Goodix, low priority) |
| **M18** camera | ⬜ planned (long term) | SM4450 CAMSS (CSIPHY/CCI/CAMSS) + sensor drivers (S5KJN1 main, S5K5E9YU05 front, OV02B10 aux) |
| **M19** modem | ⬜ planned (long term) | MPSS remoteproc + rmnet data path + ModemManager (calls/SMS/mobile data) |

Current boot chain:

```
PBL → XBL → ABL fastboot → temporary Debian boot image → shim
    → Linux Image + board DTB + initramfs → linuxroot:/skyroot → systemd → sky-niri.service → niri-tablet
```

## Repository layout

- `docs/` contains milestone notes, test logs and [operator handoff](docs/workflow/OPERATOR-HANDOFF.md).
- `shim/`, `kernel/` and `dts/` contain the boot shim, Linux patches and board configuration.
- `initramfs/debian/` and `rootfs/debian/` contain early boot code and the Debian overlay.
- `tools/` contains build scripts and hardware validation utilities.

---

## Quick start (what you need)

1. **Kernel**: stock Linux 7.3 (`linux-7.3.tar.xz` from kernel.org), the
   ROCKNIX SM4450 patch series applied, plus the patches in
   `kernel/patches/`. See `kernel/README.md`.
2. **Device tree**: drop `dts/sm4450-xiaomi-sky.dts` into
   `arch/arm64/boot/dts/qcom/`, add it to the Makefile, build `dtbs`.
3. **Payload**: `tools/mklinuxpayload.py` appends the DTB behind the `Image`
   and writes a small header the shim understands.
4. **Boot image**: `shim/build-sky.sh` wraps the payload into an Android v4
   boot image with the shim as the "kernel".
5. The [Debian root filesystem](docs/workflow/reviews/M14-vp9-rootfs.md) must already
   be extracted onto an ext4 partition with GPT name `linuxroot`. The archive
   includes the top-level `skyroot/` directory. Boot the companion image temporarily.

```bash
adb reboot bootloader
fastboot boot out/sky-debian/sky-debian-boot-v4.img
```

For a complete Debian rebuild with Firefox hardware decoding, prepare the
firmware and Mesa overlay, then run these commands as root in the Debian
build environment. The FFmpeg package must be present before rootfs assembly.

```bash
bash tools/build-rpi-ffmpeg.sh
bash tools/build-sky-debian.sh --authorized-key /path/to/id_ed25519.pub --boot-image
```

**N3 private build (2026-12-30).** The test phone needs the FastRPC device tree
for sensors. Pair `sky-n3-boot.img` with `sky-n3-rootfs-arm64.tar.zst` from
`out/sky-debian/n3-private/`. Kernel version `#93` alone does not identify the
correct device tree. Both files passed checksum verification. The phone was
updated in place. The archive contains device-specific sensor configuration
and an authorized SSH key and is kept private.

The [verified 2026-12-28 rootfs build](docs/workflow/reviews/M14-vp9-rootfs.md)
includes both Firefox VP9 fixes and Mesa 26.3.3. The local archive is
`out/sky-debian/sky-debian-rootfs-arm64.tar.zst`.
Firefox uses `/opt/ffmpeg-venus/lib` through `/usr/bin/firefox-esr`.
The system FFmpeg and mpv retain Debian's libraries.

---

## Hardware summary

| Item | Value |
|------|-------|
| SoC | Qualcomm SM4450 (ravelin), 6×A55 + 2×A78 |
| RAM | 4 GB unit tested: five segments declared, **~3.2 GB usable** (`free -m` → 3307 MiB); low bank at `0x80000000` |
| Display | 1080×2460 LCD, `m19` panel, DSI, KTD3136 backlight; **rounded corners r = 110 px (40 dp)**, top-centre cutout 70×104 px, 440 dpi density, 30/48/60/90 Hz — [panel / corner / HiDPI notes](docs/display-corners-hidpi.md) |
| Framebuffer left by ABL | `0xb8000000`, stride 4320, 43 MiB "splash region" |
| Storage | On the tested phone, Android `userdata` is 8 GiB and Debian `linuxroot` is 99.9 GiB. Partition numbers and sizes can differ on other devices. |
| USB | dwc3 + SNPS femto HS PHY (no USB3 here) |
| PMIC | PM6450 (+ PMK8350 RTC/ADC, PM7250B charger) |
| Variant tested | Japanese-market Redmi 12 5G (`sky`), stock **`sky_jp_global_images_OS1.0.13.0.UMWJPXM_14.0`** (HyperOS 1.0.13 / Android 14); panel/touch/firmware values are from that unit only |
| Firmware | UEFI (EDK2) on `uefi_a`, application processors start via PSCI |

Firmware inventory (what exists on the phone and where): `docs/firmware-inventory.md`.

Open milestones include sensor cold-boot validation, USB host mode, cameras, the modem,
fingerprint, NFC and haptics. See [hardware inventory](docs/status-unimplemented.md)
for component identifiers and the status table above for current support.

Details: `docs/hardware.md`.

---

## Debugging channels used

No UART is reachable, so the project bootstrapped its own channels — all of
them are documented in `docs/debugging.md`:

1. `fbcon` on the ABL framebuffer (`simple-framebuffer` + `simpledrm`).
2. Coloured progress markers painted into the framebuffer from `start_kernel()`
   (debug patch), plus a "last stage" colour on panic.
3. `pstore`/`ramoops` at `0x97700000`; the record is **raw deflate**, readable
   from TWRP after a deliberate panic.
4. USB CDC-ACM serial console (`/dev/ttyACM0` ↔ `/dev/ttyGS0`).
5. USB NCM network + SSH.
6. Persistent `dmesg` on UFS (`/mnt/log/dmesg-last.txt`).

---

## Releases

[M15 T1–T4-B source snapshot](https://github.com/orange200213/sky-linux/archive/refs/tags/m15-t4b-tests.tar.gz)
includes the [offline checks, ARM64 build and hardware reports](docs/m15-sensors/README.md).
Run `bash tools/m15-test-kit.sh check` on Linux. This snapshot requires no phone for offline tests.

See the [Debian boot layout and release notes](docs/workflow/reviews/M14-vp9-rootfs.md).
The [early bring-up guide](docs/install-and-usage.md) covers an older boot layout.

## License

- `shim/`, `tools/`, `initramfs/`, `docs/`: GPL-2.0-or-later (see `LICENSE`).
- `kernel/patches*/`: GPL-2.0, matching the kernel.
- `dts/`: BSD-3-Clause (device tree convention).

Nothing here is upstream-ready yet; the patches are bring-up quality and
deliberately minimal.

### WiFi (M8)

* **[`sky-qcacld-3.0-mainline`](https://github.com/orange200213/sky-qcacld-3.0-mainline)** -
  the route that actually works: Qualcomm's `qcacld-3.0` WLAN stack ported to this
  mainline kernel. Still being optimised — bugs can appear at any time.
* `docs/m8-wifi.md` - status of both routes plus the experiment logs
* `docs/wifi-handoff/HANDOFF-qcacld-mainline.md` - **how the working qcacld-3.0 route is
  built** (baseline, branches, plan, assets)
* `docs/wifi-handoff/STATUS-qcacld-mainline-2026-11-03.md` and
  `docs/wifi-handoff/FINDINGS-qcacld-device-test-2026-11-04.md` - current status and the
  first on-device test (module symbols, DTS gaps)
* `docs/wifi-handoff/HANDOFF-snoc-mainline.md` - historical record of the **closed** mainline
  ath11k port (kept as evidence, with every trap that cost time)
* `docs/wifi-handoff/NEXT-PROMPT.md` - ready-to-paste brief for a fresh session

### Bluetooth (M9)

* `docs/m9-bluetooth.md` - **result**: the chip is a WCN3950 (`0x40074130`),
  `qcom,wcn3950-bt` + `qca/cmbtfw13.tlv`/`qca/cmnv13t.bin`, four rails,
  `local-bd-address`, the two `hci_qca` WCN3950 quirks; `hci0` up, `bluetoothctl scan on`
  works
* `docs/bt-handoff/HANDOFF.md`, `docs/bt-handoff/NEXT-PROMPT.md` - historical
  `qcom,wcn6750-bt` handoff kept as a record (the controller turned out not to be a
  WCN6750; its firmware files are not used)

### Debian userland / desktop (M10)

* `docs/m10-userland.md` - NetworkManager (wlan0 managed, usb0/p2p0/wifi-aware0
  unmanaged), zram (zstd, `zram-size = ram`, swappiness 100), Xfce4 + LightDM autologin
  (`sky`/`sky`), landscape output + libinput touch calibration matrix,
  `sky-reboot-android`, package list and verification log
* `docs/roadmap-debian-sky.zh.md` - the M9–M19 roadmap with current status
* `docs/display-corners-hidpi.md` - panel metrics from Android dumpsys: rounded
  corners (110 px / 40 dp), cutout, modes/density; X11 corner-mask helper
  (`tools/sky-corners.py`) and HiDPI options (xsettings 2×, xrandr `--scale`,
  per-toolkit env vars)

### Used LLMs
  | Provider | Model | Snapshot | Reasoning Effort | Harness |
| :--- | :--- | :--- | :--- | :--- |
| DeepSeek | `DeepSeek-V4-Flash` | `0731` | `xhigh` | `dsh` |
| DeepSeek | `DeepSeek-V4-Pro` | `0813` | `high` | `dsh` |
| DeepSeek | `DeepSeek-V4.1-Flash` | `1017` | `max` | `dsh` |
| DeepSeek | `DeepSeek-V4.1-Flash` | `1214` | `max` | `dsh` |
| OpenAI | `GPT-5.6 Sol` | — | `high` | `dsh` |
| OpenAI | `GPT-6 Luna` | — | `xhigh` | `codex` |
| OpenAI | `GPT-6 Sol` | — | `high` | `dsh` / `codex` |
| OpenAI | `GPT-6.2 Sol` | — | `medium` / `high` | `codex` |
| OpenAI | `GPT-6.3 Astra` | — | `low` / `medium` / `high` | `codex` |
| Google | `Gemini 4 Neon` | — | `high` | `antigravity` |

*Note: `dsh` = DeepSeek Harness.*

:)How time flies.

