# Redmi 12 5G (sky) Debian + 主线 Linux 路线图：从蓝牙开始到「几乎完美」

日期：2026-12-26。基于当前已跑通的 Debian 13 + Linux 7.3.0-sky 基线，整理后续要做的里程碑、顺序、具体步骤和风险。
（本文档代替 2026-11-06 的 `docs/status-unimplemented.md` 作为后续计划；历史细节仍可查那份与 `docs/bt-handoff/`。）

---

## 0. 当前基线（2026-12-26 已验证）

### 已工作（真机验证）

| 子系统 | 状态 |
|---|---|
| 启动 | shim + 主线 7.3.0-sky + DTB，`fastboot boot` 临时启动（**boot 分区未刷写**，备份在 `backup/`） |
| 内存 | 4 GB 五段内存，`MemTotal` ≈ 3.3 GB |
| 显示 | DPU/DSI + `m19` 面板 + KTD3136 背光；面板驱动 DDIC 健康检查（每 1 s 读 DCS 0x0A，触摸启动清 DISPLAY 位时自动补发 0x29，约 0.5 s 恢复） |
| 触摸 | NT36672C（SPI/GPI DMA，固件在 initramfs `/lib/firmware/novatek/nt36672c.bin`） |
| 存储 | UFS `/dev/sda21`（linuxroot）上的 Debian 13 `skyroot/` 目录（ext4） |
| USB | gadget ACM（ttyGS0 串口控制台，root 自动登录）+ NCM（192.168.7.1/24），SSH 公钥登录 |
| 电源/充电 | ADSP remoteproc + pmic-glink + `qcom_battmgr-bat/-usb/-wls`（电池 100%、5.2 V 充电） |
| Wi-Fi | WPSS + `wlan_firmware_service`/`icnss2`/`wlan`（qcacld-3.0 移植）加载，`wlan0 up`；`wpa_supplicant.conf` 留空模板 → 尚未关联任何 AP |
| 时间/日志 | `systemd-timesyncd`（无 RTC，启动后校时）；journal 持久化 `/var/log/journal` |
| 重启 | 触摸 IRQ 活跃时 `reboot -f` 会 hang；绕法：unbind 触摸 + `fb0/blank=4` + `reboot -f`（17–19 s 回 Android） |

### 主要缺口

| 子系统 | 现状 |
|---|---|
| **蓝牙** | **未开始**；且当前 `.config` 里 `# CONFIG_BT is not set`、`# CONFIG_RFKILL is not set`（旧 BT handoff 说“已编入”是旧树 config，不适用） |
| 音频 | `CONFIG_SOUND/SND/SND_SOC` 未开；无 codec（WCD937x）/LPASS/ASoC machine；无 sound card；喇叭智能 PA AW87xxx |
| 用户态 | Debian 目前只有控制台 + SSH + wpa_supplicant；无桌面、无 NetworkManager/iwd、无 PipeWire、无字体、无 zram、无传感器/电源用户态 |
| GPU | Adreno 613 节点 disabled；`3da00000.iommu` 探测超时；缺 zap/GMU 固件、OPP/IOMMU 接线 |
| 电源管理 | 深度休眠（s2idle/mem）未验证；CPU DVFS/thermal 未核对；重启 hang 只有绕法 |
| 传感器 | 走 ADSP 的 SSC（QMI），主线无路径（BMA4xy/LIS2HH12 加速度计、MMC56X3/QMC630x 磁力计、BU27030 光感、SX933x 距感）；本机无陀螺仪硬件 |
| 视频编解码 | Venus（`CONFIG_VIDEO_VENUS`/`MEDIA_SUPPORT` 未开，无 DT 节点/固件） |
| 摄像头 | 无 SM4450 CAMSS 主线支持；本机传感器：主 50MP S5KJN1、前 5MP S5K5E9YU05、辅 2MP OV02B10/OV2180 |
| Modem | MPSS remoteproc 节点缺失；无通话/SMS/数据 |
| 小外设 | 马达（AWINIC）、NFC（NXP SN220/SN100）、指纹（FPC/Goodix）、USB OTG host（仅 peripheral） |

---

## 1. 里程碑总览（建议顺序）

| 里程碑 | 内容 | 依赖 | 预期 |
|---|---|---|---|
| **M9 蓝牙** | ✅ 已完成（2026-12-26）：实测芯片是 **WCN3950**（`SOC Version 0x40074130`），`compatible = "qcom,wcn3950-bt"` + `cmbtfw13.tlv`/`cmnv13t.bin` + 4 路 rail（l21b_1p8/l23b_1p8/l14b_1p15/l7e_3）+ `local-bd-address`；`hci0` up、`bluetoothctl scan on` 发现设备。见 `docs/m9-bluetooth.md` | — | 完成 |
| **M10 用户态** | ✅ 已完成（2026-12-26）：NetworkManager 接管 wlan0（扫描到 AP）、zram(zstd) 1.1G swap、Xfce + LightDM 自动登录（用户 `sky`，密码 `sky`）、触摸/键盘 libinput、firefox-esr 等；见 `docs/m10-userland.md` | — | 完成 |
| **M11 音频** | ✅ 完成（六轮验收，2026-12-27）：内核音频全套 + 补丁 0005–0014（sm4450-sndcard、q6prm core-vote skip、q6apm SPF 查询延迟、trace、AW87389 驱动、wcd937x RX 时钟 DAPM、AUX PA input conn、interrupt NULL regmap、rx_macro RX2 DSM/CDSM 修正 + AW87389 时序）+ 自建拓扑 `sm4450-sky-tplg.bin`；**耳机 HPH 清晰出声**、**喇叭 AW87389 出声且无爆音**（用户听感确认）、AMIC1 采集、UCM HiFi/Speaker + PipeWire/WirePlumber（`wpctl`/`pactl`/`speaker-test -D pipewire`/`arecord -D pipewire`）全部通过；`sky-reboot-fastboot`（Debian 直进 fastboot，PMK8350 reboot-reason nvmem）可用；WiFi SSH 可用。余项：可选 `xfce4-pulseaudio-plugin` 与告警清理；**BT A2DP 已用 OPPO Enco Buds3 Pro 实测正常**。详见 `docs/audio-handoff/HANDOFF.md` §8–§16、`docs/reboot-fastboot.md` 与日志 `docs/audio-handoff/logs/` | — | 大 |
| **M12 GPU** | ✅ 完成（2026-12-27）：Adreno 613 内核 + 固件（`a630_sqe.fw`、`a613_zap.mbn`）+ 补丁 0015（gpucc GX/SMMU vote/SMMU 限 5CB·7SMG）+ DTS（GPU 使能、reserved-memory 修正）+ 设备上自编 Mesa 26.3.3 freedreno → `glxinfo` FD613 / Accelerated yes、glmark2-es2 ~260 FPS、Turnip Vulkan 可用；见 `docs/gpu-handoff/HANDOFF.md` | 无 | 中大 |
| **M13 电源与稳定性** | suspend/resume、thermals/DVFS、reboot hang 根因、日志/看门狗 | 无 | 中 |
| **M14 传感器** | SSC via QMI（libssc）+ iio-sensor-proxy | ADSP（已有） | 中大（不确定） |
| **M15 Venus** | 视频硬编解码（Qualcomm Venus） | MEDIA_SUPPORT | 中 |
| **M16 USB OTG** | peripheral → otg/host、角色切换 | 无 | 小中 |
| **M17 小外设** | 马达、NFC、指纹 | 无 | 按需 |
| **M18 相机** | SM4450 CAMSS + 传感器驱动 | 大工程 | 长期 |
| **M19 Modem** | MPSS + rmnet + ModemManager | 大工程 | 长期 |

推荐执行顺序：**M9 → M10 → M11 → M12 → M13 → M14 → M15 → M16 → M17 → M18/M19**。
原则：先把「能上网 + 能连蓝牙键鼠 + 能发声 + 能跑轻量桌面」做出来（M9–M11），再提升图形（GPU）与电源体验，最后啃相机/基带。

---

> **2026-12-27 覆盖 M8/M9**：M8 Wi-Fi 换成主线 **ath10k_snoc**（`qcom,wcn3990-wifi`，固件 `ath10k/WCN3990/hw1.0/*` + WPSS；删掉 qcacld/icnss2 模块与构建；MSA 3 MiB + `qcom,msa-fixed-perm`；udev 规则启动 WPSS）；M9 蓝牙**保留**我们原来好用的 `qcom,wcn3950-bt`（hci_qca + `cmbtfw13.tlv`/`cmnv13t.bin`）——cheip 的 `wcn3988-bt`+补丁路线试过但控制器处于 HCI_UNCONFIGURED（需 bootmac 设地址），已回退。NetworkManager profile 钉死 cloned MAC `02:11:22:33:44:77` + 静态 `192.168.1.186/24`（ath10k 无 MAC 随机）。详见 `docs/m8-m9-handoff/HANDOFF.md`。

## 2. M9 蓝牙（下一步第一件事）

### 2.1 现状核对（2026-12-26 重新查过，注意和旧 handoff 的出入）

> **结果（2026-12-26 晚）**：M9 已完成，完整记录见 `docs/m9-bluetooth.md`。关键结论：芯片实际是 **WCN3950**（不是 WCN6750/3990），用 `qcom,wcn3950-bt` + `cmbtfw13.tlv`/`cmnv13t.bin`；需要 hci_qca 的两处 WCN3950 修补（波特率 vendor event 丢弃、禁用 IBS）；需要 DT `local-bd-address`（取自 Android 设置的真实地址 `FC:5B:8C:CD:10:A7`）；rootfs 加 `bluez`+`dbus`、`bluetooth.service` 链到 multi-user、`sky-bt.service` 兜底。下面 §2.1–2.3 是开始前的调研记录，留作参考。

- **DTS**（`dts/sky-wifi-snapshot-4g.patch` 打的板级 DTS）：
  - `uart2: serial@988000`：`qcom,geni-uart`，`GCC_QUPV3_WRAP0_S2_CLK`，`interrupts-extended = <&intc GIC_SPI 603 …>, <&tlmm 17 …>`，pinctrl `qup_uart2_default`（gpio14 CTS / 15 RTS / 16 TX / 17 RX），`status = "okay"`。
  - 子节点 `bluetooth: bluetooth { compatible = "qcom,wcn6750-bt"; status = "disabled"; qcom,bt-vdd-io-supply = <&vreg_l21b_1p8>; qcom,bt-vdd-aon-supply = <&vreg_s7b_1p12>; qcom,bt-vdd-dig-supply = <&vreg_s7b_1p12>; qcom,bt-vdd-rfa1-supply = <&vreg_s9b_1p872>; qcom,bt-vdd-rfa2-supply = <&vreg_s8b_1p352>; max-speed = <3200000>; }`（vendor 风格，主线 `hci_qca` 不认这些 `qcom,bt-vdd-*` 名）。
- **内核 config**（`out/sky/.config`）：
  - `# CONFIG_BT is not set`、`# CONFIG_RFKILL is not set` → **BT 栈目前根本没编进内核**（旧 `docs/bt-handoff/HANDOFF.md` 的“已编入”是 2026-11-06 旧树的情况）。
  - 已有：`CONFIG_SERIAL_DEV_BUS=y`、`CONFIG_OF_OVERLAY=y`、`CONFIG_SERIAL_DEV_CTRL_TTYPORT=y`。
- **驱动需求**（核对当前 7.3 树 `drivers/bluetooth/hci_qca.c`）：
  - `compatible = "qcom,wcn3990-bt"`：需要 **4 个 regulator**（`qca_soc_data_wcn3990.vregs`）：`vddio`、`vddxo`、`vddrf`、`vddch0`；固件名 `qca/crbtfw%02x.tlv` + `qca/crnv%02x.bin`。
  - `compatible = "qcom,wcn6750-bt"`：需要 **9 个 regulator**：`vddio`、`vddaon`、`vddbtcxmx`、`vddrfacmn`、`vddrfa0p8`、`vddrfa1p7`、`vddrfa1p2`、`vddrfa2p2`、`vddasd`；固件名 `qca/msbtfw%02x.mbn` + `qca/msnv%02x.bin`。
  - `hci_qca` 还需要 `enable-gpios`（或 bluetooth power sequencer）。原厂 DT 给的候选：`qcom,bt-sw-ctrl-gpio = <&tlmm 56 GPIO_ACTIVE_HIGH>`、`qcom,bt-reset-gpio = <&tlmm 39 GPIO_ACTIVE_HIGH>`。
  - `BT_HCIUART_QCA` 会 `select BT_HCIUART_H4` 和 `BT_QCA`；`BT_HCIUART_SERDEV` 在 `SERIAL_DEV_BUS + BT_HCIUART` 下默认 y；`BT_LE` 默认 y。
- **固件**：手机 `bluetooth_a` 分区（FAT16，Android 挂 `/vendor/bt_firmware`）共 30 个文件、**只有 `ap*`/`cm*`/`cr*`，没有 `ms*`**：
  `apbtfw10/11.tlv`、`apnv10/11.bin`、`cmbtfw12/13.tlv`、`cmnv12/13*.bin`、`crbtfw11/20/21.tlv`、`crnv11/20/21.bin`（+ `.ver`）。
  因此 **`qcom,wcn6750-bt` 找不到固件；先绑定成 `qcom,wcn3990-bt`（或 wcn3991-bt），走 `crbtfw/crnv` 路线**。
- **可用 PMIC rail**（DTS 里已有）：`vreg_l21b_1p8`(1.8 V)、`vreg_s7b_1p12`(1.12 V)、`vreg_s8b_1p352`(1.352 V)、`vreg_s9b_1p872`(1.872 V)、`vreg_l25b_3p072`(3.072 V)、`vreg_l5b_0p88`(0.88 V)、`vreg_l1e_0p53` …（完整列表见 DTS 第 ~300–500 行）。缺少的电压用 `regulator-fixed { regulator-always-on; }` stub（照面板 rail stub 的写法）。

### 2.2 行动清单

1. **拉 BT 固件到 `D:\redmi125g\firmware\qca\`**（Android 有 Magisk root；固件目录已 gitignore）
   ```powershell
   # 方式 A：Android 下 /vendor/bt_firmware 是 bluetooth_a 的挂载点
   adb exec-out su -c 'tar -cf - -C /vendor/bt_firmware .' > D:\redmi125g\firmware\bt_firmware.tar
   # 方式 B：直接 dd 分区，再在 WSL 用 mtools/loop 挂 FAT16
   adb exec-out su -c 'cat /dev/block/by-name/bluetooth_a' > D:\redmi125g\firmware\bluetooth_a.img
   ```
   把 `crbtfw11.tlv`、`crbtfw20.tlv`、`crbtfw21.tlv`、`crnv11.bin`、`crnv20.bin`、`crnv21.bin`（以及 `.ver`）放到 `D:\redmi125g\firmware\qca\`（`build-sky-debian.sh` 会把整个 `firmware/` 拷到 `/lib/firmware/`，所以最终路径是 `/lib/firmware/qca/crbtfw11.tlv` 等）。更新 `firmware/SHA256SUMS`。
2. **打开内核 config**（`tools/build-sky.sh` 的 `scripts/config --enable` 列表 + `olddefconfig` 校验列表）：
   ```
   --enable BT --enable BT_LE --enable BT_HCIUART --enable BT_HCIUART_QCA --enable RFKILL
   ```
   可选：`CONFIG_BT_HIDP=y`（蓝牙 HID）、`CONFIG_BT_RFCOMM=y`、`CONFIG_BT_BNEP=y`、`CONFIG_UHID=y`（bluez input 插件需要）。
   校验列表加入：`BT BT_HCIUART_QCA RFKILL`。
   注意：开 BT 会改变 `.config`，增量 make 会重编 `net/bluetooth`、`drivers/bluetooth`、`net/rfkill` 等一批对象（几分钟；**不要删缓存树**）。
3. **改 DTS**（在 `dts/sky-wifi-snapshot-4g.patch` 里加/改 hunk）：
   ```dts
   bluetooth: bluetooth {
           compatible = "qcom,wcn3990-bt";   /* 固件 crbtfw/crnv 路线；wcn6750 需 ms* 固件，暂不可用 */
           status = "okay";
           enable-gpios = <&tlmm 56 GPIO_ACTIVE_HIGH>;   /* 不行再试 gpio39 (bt-reset-gpio) */
           max-speed = <3200000>;
           vddio-supply  = <&vreg_l21b_1p8>;     /* 1.8 V */
           vddxo-supply  = <&vreg_s9b_1p872>;    /* 1.872 V */
           vddrf-supply  = <&vreg_s8b_1p352>;    /* 1.352 V */
           vddch0-supply = <&vreg_l25b_3p072>;   /* 3.072 V；不合适就换 stub（always-on fixed），下同 */
   };
   ```
   起步按上表映射（wcn3990 的 4 个 rail 名与板子 vendor 5 路 rail 不是一一对应，先用最接近的；真机看日志调）。如需手工控制 gpio56/39 电平，再补 pinctrl 状态。
4. **rootfs 加 bluez**：`tools/build-sky-debian.sh` 包列表加 `bluez`（包含 `bluetoothctl`/`hciconfig`/`bluetoothd`），构建时 `systemctl --root="$root" enable bluetooth.service`（`dbus` 会随依赖进来；bluez 默认可能已启用，显式写保险）。可选 `bluez-tools`。重新构建 rootfs 并部署到 `/dev/sda21`。
5. **构建与启动**：`build-sky-debian.sh --authorized-key … --boot-image`（增量内核 + 4G 镜像），`fastboot boot` 临时启动（仍不刷写）。
6. **验证**：
   ```sh
   dmesg | grep -iE 'hci|qca|btqca|serdev|bluetooth'
   rfkill list
   bluetoothctl list; bluetoothctl show
   bluetoothctl scan on          # 应列出周围设备
   # 配对蓝牙键鼠（HID）/BLE 设备
   ```
   完成标准：`hci0` 出现、rfkill 未 blocked、`bluetoothctl scan on` 能扫到设备并配对 HID（键盘/鼠标）。
7. **迭代技巧**：`CONFIG_OF_OVERLAY=y`，可先在运行中试 DT overlay（`/sys/kernel/config/device-tree/overlays/bt/dtbo`）；`CONFIG_MODULE_UNLOAD` 没开（`insmod` 可以、`rmmod` 不行），但 BT 栈是 built-in，改配置/驱动仍需重启。

### 2.3 陷阱

- **不要读 `/sys/kernel/debug/gpio`**（TLMM XPU 保护，之前触发过 synchronous external abort）。
- BT 与 Wi-Fi 共用 WCN6750 电源/固件：`sky-wifi` 20 s 后才加载 icnss2/wlan（会拉高一些 rail）；如果 BT 只在 Wi-Fi 加载后失败，检查 regulator 引用计数/共享 rail 冲突（必要时让 icnss2 与 hci_qca 不重复 enable 同一路，或把 BT 测试放到 Wi-Fi 启动前）。
- `enable-gpios` 极性和引脚（56 先试，39 备选；原厂 `bt-sw-ctrl-gpio` 是高有效）。
- UART 的 CTS/RTS（gpio14/15）保留，不要 `no-flow-control`；`bluetooth` 子节点必须直接挂在 UART 下（现在是）。
- 固件放 rootfs `/lib/firmware/qca/`（不是 initramfs；BT 启动晚于 switch_root）。
- `qcom,wcn3990-bt` 若握手版本对不上（`crbtfw11/20/21` 都装上了，驱动按芯片版本选），可换 `qcom,wcn3991-bt` 或再找 `ms*` 固件试 `qcom,wcn6750-bt`。
- BT 音频（A2DP/HFP）依赖音频栈（M11），M9 先做 HID/BLE/扫描；A2DP 留到 M11 之后。

---

## 3. M10 用户态完善（Debian 桌面/网络/输入/电源用户态）

> **结果（2026-12-26 晚）**：M10 第一版已完成，详见 `docs/m10-userland.md`。已做：NetworkManager（wlan0 受管、usb0/p2p0/wifi-aware0 unmanaged、wpa_supplicant 经 D-Bus 拉起、扫描正常）、zram（`systemd-zram-generator`，zram-size=ram、zstd、prio 100，swappiness=100）、Xfce 桌面（LightDM 自动登录 `sky`/`sky`，Xorg modesetting/软件渲染，libinput 触摸屏 + gpio-keys，nm-applet；桌面菜单含 "Reboot to Android" 助手）。尚未做：连真实 AP（缺凭据）、中文 locale、旋转+触摸矩阵、亮度/音量用户态（音量待 M11）。

目标：把「能通过 SSH 用的系统」变成「能当手机/小电脑用」的系统。

1. **Wi-Fi 真连接**：
   - 目前 `wpa_supplicant.conf` 空模板（用户要求留空）。两种做法：
     - 手动：填 `/etc/wpa_supplicant/wpa_supplicant.conf`（`network={ ssid=… psk=… }`）→ `systemctl restart sky-wifi.service`（或只重启 wpa_supplicant/udhcpc）。
     - 接管：装 `network-manager`（`nmcli`/`nmtui`）或 `iwd`（`iwctl`），把 wlan0 交给它管理（停掉 `sky-wifi-load.sh` 里的 wpa_supplicant/udhcpc 段、或用 NM 接管）；桌面用 NM 最顺手。
   - 测：`ping`、`wget`、`iw dev wlan0 link`、断/重连（qcacld 之前有断连 hang 的修复记录，注意 `docs/bug-inbound-tcp-wlan0.md`）。
2. **桌面/窗口**：
   - GPU 未上前先用软件渲染：`sway`/`weston` 或轻量 X11（`xfce4`/`lxqt`）；手机形态可选 `phosh` + `squeekboard`（触摸软键盘）+ `phoc`（同样能跑 llvmpipe）。
   - 字体：`fonts-noto-cjk`、`fonts-dejavu`；输入法（可选 fcitx5）。
   - 触摸即 libinput/evdev 设备（NT36XXX 输入设备），验证触摸点击/滑动/软键盘。
3. **亮度/音量/电源键**：
   - 亮度：`/sys/class/backlight/ktd3136-backlight/brightness`（max 2047）与 `ae94000.dsi.0`；装 `brightnessctl`。
   - 音量/电源键：检查 gpio-keys（DTS 里 volume_up 已有 IRQ），配 `systemd-logind`/acpid；power 键关机/息屏。
4. **内存/性能**：4 GB 内存 → `zram`（`systemd-zram-generator` 或 `zram-tools`）；精简 GNOME 类重桌面。
5. **系统设置**：时区 `Asia/Shanghai`、locale、主机名、`sudo`/`nano`/`htop`/`curl`/`git` 等常用包；`timedatectl set-ntp true`（已配 NTP）。
6. **（可选）刷写 boot 分区**：等 M9–M13 稳定后再决定是否把 `sky-debian-boot-v4.img` 写入 `boot_a`（**刷前确认备份、当前 slot**；当前策略仍是 `fastboot boot`）。

---

## 4. M11 音频（WCD937x + LPASS + PA + PipeWire）

现状：`CONFIG_SOUND` 未开；无 sound card / codec 节点 / LPASS；codec 是 **WCD937x**（vendor DT `qcom,wcd937x-codec`、`qcom,wcd937x-slave`）；喇叭智能 PA **AW87xxx**（`aw87xxx_acf.bin` 调音文件）。

步骤：
1. 打开 `CONFIG_SOUND=y`、`CONFIG_SND=y`、`CONFIG_SND_SOC=y`、`CONFIG_SND_SOC_QCOM*`（按 7.3 里已有 Kconfig：`SND_SOC_LPASS_*`/`SND_SOC_WCD937X`/`SND_SOC_WCD937X_SDW`/`SND_SOC_QCOM_COMMON`/`SND_SOC_SM8250` 等，需按 SM4450 实际可用的 machine driver 选）；`CONFIG_SOUNDWIRE=y`、`CONFIG_SOUNDWIRE_QCOM=y`（若 WCD937x 走 SoundWire）。
2. DT：LPASS（audio DSP）/SWR（SoundWire master）/WCD937x（codec + 复位/供电 rail）/WSA 或 RX/TX macro、`sound` 节点（ASoC machine driver：`qcom,sm4450-…` 若主线没有 machine driver 要写一个）；PA AW87xxx 节点（I2C + enable GPIO，或先当固定使能）。
3. 固件：audio DSP 固件（ADSP/LPASS 里已有 adsp 固件？audio 可能用 ADSP 的 `adsp.mdt` 或者独立 `lpass`；看 vendor 是否有 `lpass` 分区固件），`aw87xxx_acf.bin`（已在 `firmware/vendor-firmware/`）。
4. 用户态：`pipewire` + `wireplumber` + `alsa-ucm-conf`（或先 `alsa-utils` 的 `aplay/amixer` 验证），UCM 配 speaker/耳机/麦克风路由；`pavucontrol`（可选）。
5. 验证：`aplay -l`、`speaker-test`、`amixer`、录音 `arecord`、拔插耳机、通话路由（无 modem 时先本地）。
6. 顺带：**BT 音频（A2DP/HFP）**在 M9 蓝牙 + 音频栈之后一起测。

---

## 5. M12 GPU（Adreno 613）

现状（2026-12-27 已完成 ✅）：见 `docs/gpu-handoff/HANDOFF.md`。主线 7.3 自带 A613（a6xx catalog、GMU wrapper、UBWC 2.0）；
我们补了 0015（gpucc `gx_gdsc.parent = cx_gdsc`、`GPU_CC_HLOS1_VOTE_GPU_SMMU_CLK`(0x7000) 常开、GPU SMMU 限 5 CB/7 SMG）、
DTS 使能 `gpu@3d00000`、把 reserved-memory 里错的 `gpu_microcode@8941a000` 改回 stock 的 `89c1a000`
（错地址会让 TZ `PAS_MEM_SETUP` 返回 -EINVAL）、放入 `qcom/a630_sqe.fw` + `qcom/sm4450/a613_zap.mbn`。
Mesa：trixie 25.0.7 不认 A613，26.2.0 起才支持 → 在设备上用 Debian pool 的 `mesa_26.3.3.orig.tar.xz` 编 freedreno
（`-Dgallium-drivers=freedreno -Dvulkan-drivers=freedreno -Dllvm=disabled`），装到 `/usr` 后重启 lightdm：
`glxinfo`: freedreno FD613 / Accelerated yes / GL 4.6 / GLES 3.2；`glmark2-es2` ~250–276 FPS；
Vulkan Turnip `Turnip Adreno (TM) 613`（1.3.363）；Xorg `AIGLX: Loaded and initialized msm`。
**Mesa 26.3.3 已烘进 rootfs 镜像**：overlay tar `out/mesa/mesa-26.3.3-arm64.tar.gz`（含 `gbm/dri_gbm.so`，
`build-sky-debian.sh` 在打镜像前解包，并校验 gbm 后端存在；漏 gbm 会导致 Xorg glamor segfault/lightdm 起不来）。
新 rootfs 部署后验收：lightdm active、`glxinfo` FD613/Accelerated yes、`vulkaninfo` Turnip Adreno (TM) 613、
`vkmark` 单轮 919。**vkmark 压测**（`--run-forever` 120 s）：GPU 全程 955 MHz、无 fault/hang、gpu-thermal 30.5→38.3 °C、
USB 输入电流 375→580 mA（平均；`qcom-battmgr-bat power_now` 恒 60.8 W 不可用——满电+充电）。
构建/烘焙步骤见 `tools/m12-mesa-build-on-device.sh` 与 `docs/gpu-handoff/HANDOFF.md` §4–§6。

（历史）原计划步骤 1–5 已完成；后续可选：把 Mesa 26.3.3 烘进 rootfs 镜像、跑 `vkmark`/`glmark2-drm` 压测与功耗观察。

---

## 6. M13 电源与稳定性

1. **suspend/resume**：
   - 先查 `/sys/power/state` 支持哪些（`freeze`/`mem`）；写 `s2idle` 或 `mem` 测试；重点验证：面板（m19 prepare/unprepare + DDIC）、触摸（panel follower 已有 suspend/resume）、USB gadget（掉线后恢复）、ADSP/WPSS、Wi-Fi（icnss2 的 suspend/resume 回调）在休眠唤醒后的状态；唤醒源：电源键、USB 插入（VBUS）。
   - 充电/电池在休眠期间的表现（qcom_battmgr）。
   - 若不支持 `mem`（RPM/HFI 缺），先做 `s2idle` + 关屏待机。
2. **reboot hang 根因修复**：目前靠「unbind 触摸 + fb0/blank=4」绕法；建议查清 `reboot -f` 卡在哪（触摸 IRQ 线程/SPI 或面板 health work 与关机路径），在驱动里加 `.shutdown` 或关机前停 IRQ/取消工作队列，让普通 `reboot` 也能用。
3. **CPU DVFS/thermal**：确认 `/sys/devices/system/cpu/cpu*/cpufreq` 与 `/sys/class/thermal/thermal_zone*`（`CONFIG_QCOM_TSENS=y` 已有）；缺的话补 OPP/冷却设备；看 `sensors`/`lm-sensors` 温度。
4. **其他**：看门狗（`CONFIG_QCOM_WDT`?）、`pstore/ramoops`（已有）在崩溃时保留日志；`zram`；`systemd` 启动时间优化。

---

> **2026-12-27 里程碑编号调整**：**M14 = 视频解码（Venus / HFI Gen2）**，**M15 = 传感器（SSC）**（原 M14/M15 对调；README 已更新，本文档正文里的旧编号暂未逐段改）。M14 进展见 `docs/m14-video/HANDOFF.md`。

## 7. M14 传感器（SSC via QMI）

- 本机传感器挂在 **ADSP 的 SSC**（不是 AP I²C）：`BMA4xy` + `LIS2HH12`（加速度）、`MMC56X3`/`QMC630x`（磁力计）、`BU27030`（光感）、`SX933x`（距感）；没有陀螺仪。
- 路线：ADSP 已经能起（ADSP remoteproc + pmic-glink 正常），试 **QRTR QMI 到 SSC 服务**：
  - 用户态方案：`libssc`（Purism，走 QRTR/QMI 的 SSC 客户端）+ `iio-sensor-proxy`（给桌面方向/光感）+ `sensorfw`/`iio-sensor-proxy`；需要系统里有 SSC 服务（vendor adsp 固件自带？要确认 SSC PD 是否在 ADSP 固件里，可能要把 `sensors.ssc` 固件/配置从 `firmware/jp-2024/sensors/` 和 vendor 分区补进去）。
  - 或内核里写 IIO 驱动经 SSC/QMI 读取（工作量大）。
- 验证：`iio_info`/`monitor-sensor` 有加速度/光感数据；自动旋转/亮度自动调节。
- 风险高（无主线先例），可放到 M11–M12 之后。

---

## 8. M15 Venus 视频编解码

- 打开 `CONFIG_MEDIA_SUPPORT=y`、`CONFIG_MEDIA_PLATFORM_SUPPORT`、`CONFIG_VIDEO_DEV`、`CONFIG_VIDEO_VENUS`（7.3 里是 `CONFIG_VIDEO_QCOM_VENUS`？按 Kconfig 确认）等。
- DT：`venus@…` 节点（对照 vendor DT），IOREMAP/时钟/电源域/IOMMU；固件：`firmware/vendor-firmware/` 里已有 `venus.mbn`/`venus_v6.mbn` 等（确认 SM4450 需要的文件名，放 `/lib/firmware/`）。
- 验证：`v4l2-ctl --list-devices`、`gst-launch`/`ffmpeg` 硬解（H.264/HEVC）播放本地视频。
- 收益：视频播放省电流畅；也为相机（M18）铺路。

---

## 9. M16 USB OTG / M17 小外设

- **USB OTG host**（M16）：现在 `dr_mode = "peripheral"`；要外接 U 盘/键鼠需 `dr_mode = "otg"` + Type-C/角色切换（vendor 有 `pmic_glink_altmode`，但缺 `orientation-switch` 所以一直 deferred）；可能用 `extcon`/GPIO 或 `typec` class 实现角色切换。
- **马达（haptics）**（M17）：vendor 有 `aw8695`（AWINIC 线性马达）；写简单 input force-feedback 驱动或用 mainline 已有（若有 `aw8695` 驱动则加 DT 节点）。
- **NFC**（M17）：NXP SN220/SN100（NCI over I²C），mainline 没有现成驱动，需写/移植（工作量中，按需）。
- **指纹**（M17）：FPC1020/Goodix，SPI + TEE，主线无驱动；优先级低。

---

## 10. M18 相机（长期）

- 本机：主摄 **Samsung S5KJN1**（50MP 4in1，输出 4080×3072）、前摄 **S5K5E9YU05**（5MP）、辅摄 **OV02B10 或 OV2180**（2MP）。
- 缺：主线 **SM4450 CAMSS**（CSIPHY/CCI/CAMSS）完全没有（`QCOM_CAMSS` 不覆盖 sm4450），需从零移植 + 写传感器驱动 + CamX 配置替代（libcamera）；工程量大，放最后。

---

## 11. M19 Modem / 通话（长期）

- 需要：`qcom,sm4450-mpss-pas` remoteproc（MPSS）+ `modem.mdt` 分段固件（从 `NON-HLOS.bin` 拆）+ `rmnet`（`CONFIG_QCOM_BAM_DMUX`/`QRTR`/`RPMSG`）+ ModemManager/libmbim；工作量很大，放最后。

---

## 12. 通用工程约定（每一步都适用）

- **内核构建**：`wsl -d debian-trixie -- bash /mnt/d/redmi125g/tools/build-sky-debian.sh --initramfs-only --boot-image`（增量，缓存树 `/root/sky-build/linux-7.3-2d2255712702` 约 2.7 GiB **不要删**）；只重编模块用 `tools/build-sky.sh --modules-only`。
- **rootfs**：`build-sky-debian.sh --authorized-key /mnt/c/Users/orange/.ssh/id_ed25519.pub --boot-image`，再用 `out/tmp/deploy-rootfs.sh` 部署到 `/dev/sda21` 的 `skyroot`（保留旧目录 `skyroot.old-*`）。
- **测试**：`adb reboot bootloader` → `fastboot boot D:\redmi125g\out\sky-debian\sky-debian-boot-v4.img`（**不刷写 boot 分区**）；USB attach + `out/tmp/wsl-dhcp.sh` + `out/tmp/ssh-dev.sh <脚本>`。
- **调试变体**：`out/tmp/make-masked-images.sh` 生成 safe/nowifi 镜像；cmdline 开关 `sky.noadsp=1`（跳过 ADSP）、`sky.nowifi=1`（跳过 Wi-Fi）。
- **重启**：先用绕法（unbind 触摸 + `echo 4 > /sys/class/graphics/fb0/blank` + `reboot -f`）；直接 `reboot -f` 会 hang（M13 修根因）。
- **红线**：不读 `/sys/kernel/debug/gpio` 等 TLMM 接口；不删内核缓存；不把固件/备份提交进 git（`firmware/`、`backup/` 已忽略）；boot 分区默认不刷写（刷前备份、确认 slot）。
- **文档/提交**：每个里程碑完成后补 `docs/mN-*.md` 或更新本路线图；提交前 `git status` 确认无固件/临时文件；沿用 `sky-linux <orange200213@users.noreply.github.com>` 身份。
- **常用命令**：
  ```powershell
  # 串口控制台（ACM）：WSL /dev/ttyACM0，Windows COM3（不 attach 到 WSL 时）
  wsl -d debian-trixie -- python3 /mnt/d/redmi125g/out/tmp/acm-test3.py
  # 抓串口原始日志：docs/coldboot-20261226/serial-capture.py
  # 快速查看设备状态：out/tmp/devfinal_clean.sh（含服务/ADSP/WiFi/充电）
  ```

---

## 13. 关键文档索引

- 总状态与改动：`docs/debian-sky-changes-summary.zh.md`、`docs/handoff-debian-sky.zh.md`、`docs/debian-bringup.zh.md`
- 蓝牙：`docs/bt-handoff/HANDOFF.md`、`docs/bt-handoff/NEXT-PROMPT.md`（注意 §2.1 的 config 差异）
- Wi-Fi：`docs/m8-wifi.md`、`docs/wifi-handoff/*`、`docs/bug-inbound-tcp-wlan0.md`
- 显示/触摸：`docs/m5-display.md`、`docs/m7-touch.md`、`docs/handoff/HANDOFF.md`
- 硬件：`docs/hardware.md`、`docs/firmware-inventory.md`、`docs/status-unimplemented.md`（历史清单）
- 构建/使用：`kernel/README.md`、`docs/install-and-usage.md`
