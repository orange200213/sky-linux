> **2026-12-27:** M9 stays on the `qcom,wcn3950-bt` setup described here (a `qcom,wcn3988-bt` + hci_qca patch attempt was reverted; see `docs/m8-m9-handoff/HANDOFF.md`).

# M9 — Bluetooth (WCN3950, `hci_qca` over UART2) 完成记录

状态：**可用**（2026-12-26）。冷启动自动初始化成功，`hci0` up、`bluetoothctl scan on` 能发现周边设备。

## 1. 硬件事实（从本机 Android 运行时 DT / dmesg 确认）

| 项 | 值 |
|---|---|
| 芯片 | Qualcomm **WCN3950**（vendor DT 节点名/兼容串叫 `bt_wcn3990` / `qcom,wcn3990`，但芯片上报 `SOC Version 0x40074130` = `QCA_WCN3950_SOC_ID_T`，`Product ID 0x0f`，`ROM 0x103`，`Patch 0x01` → 主线 `rom_ver = 0x13`） |
| 固件（主板 `bluetooth_a` 分区 FAT16，`/vendor/bt_firmware/image`） | `cmbtfw13.tlv`（rampatch）+ `cmnv13t.bin`（NVM，SOC_ID_T 专用）；主线 `btqca` 对 `qcom,wcn3950-bt` 正是请求 `qca/cmbtfw13.tlv` + `qca/cmnv13t.bin` |
| 电源（vendor `bt_wcn3990` 节点） | `io` = `pm6450_l21`（1.8 V）→ 主线 `vreg_l21b_1p8`；`xtal` = `pm6450_l23`（1.8 V）→ `vreg_l23b_1p8`；`core` = `pm6450_l14`（1.302 V）→ `vreg_l14b_1p15`；`pa` = `pm8010_l7`（3.0 V）→ `vreg_l7e_3` |
| 使能脚 | 无；vendor 节点只有 `qcom,bt-sw-ctrl-gpio = gpio56`（状态输入，主线不需要）。主线 `hci_qca` 对 wcn399x 不需要 `enable-gpios`（走 4 路 regulator + TX power pulse 流程） |
| UART | `uart2: serial@988000`（QUPv3 wrapper 0 SE2，`GCC_QUPV3_WRAP0_S2_CLK`，gpio14 CTS / 15 RTS / 16 TX / 17 RX，`qup0_se2`），`max-speed = <3200000>` |
| BD 地址 | 芯片出厂 BD 地址为全 0（NVM 里没有），主线需 `local-bd-address`；本机真实地址取自 Android `settings get secure bluetooth_address` = `FC:5B:8C:CD:10:A7` → DT 小端数组 `[ a7 10 cd 8c 5b fc ]` |

## 2. 改动清单

1. **内核配置**（`tools/build-sky.sh`）：打开 `CONFIG_BT=y`、`BT_LE`、`BT_HCIUART`、`BT_HCIUART_QCA`（自动 select `BT_HCIUART_H4`+`BT_QCA`）、`RFKILL`、`HID`、`UHID`、`BT_HIDP`；校验列表加入 `BT BT_HCIUART_QCA RFKILL HID UHID BT_HIDP`。
2. **DTS**（`dts/sky-wifi-snapshot-4g.patch` 新增 bluetooth hunk）：
   ```dts
   bluetooth: bluetooth {
           compatible = "qcom,wcn3950-bt";
           status = "okay";
           local-bd-address = [ a7 10 cd 8c 5b fc ];
           vddio-supply = <&vreg_l21b_1p8>;
           vddxo-supply = <&vreg_l23b_1p8>;
           vddrf-supply = <&vreg_l14b_1p15>;
           vddch0-supply = <&vreg_l7e_3>;
           max-speed = <3200000>;
   };
   ```
   顺带修了两个 patch 文件自身的小问题：删掉旧 memory hunk 末尾多出的 3 行（之前 EOF 忽略、加 hunk 后会破坏解析），并按行号重排 hunk 顺序（patch 要求顺序递增）。
3. **`kernel/patches-build/extra/0003-hci_qca-wcn3950-baud-vendor-event.patch`**：`qca_set_speed()` 里 `QCA_DROP_VENDOR_EVENT` 的安装/等待原来只对 `QCA_WCN3990` 做；WCN3950 切波特率后控制器会在新波特率发一个 vendor event，不被丢弃就会在随后的 TLV 下载里被当成 ACK 导致下载错位（表现为 setup 完成后第一条 HCI 命令超时 → crash/memdump 循环）。把 `QCA_WCN3950` 加入两处 switch。
4. **`kernel/patches-build/extra/0004-hci_qca-wcn3950-disable-ibs.patch`**：WCN3950 固件不回应 `HCI_IBS_WAKE_IND (0xfd)`（IBS 计数器：host 发几十次 wake，芯片只回 4 次 ack，命令滞留 `tx_wait_q` 直到超时）。对 `QCA_WCN3950` 保留 `QCA_IBS_DISABLED`，链路常醒（代价：空闲功耗略高；后续可研究芯片真正的 wake 协议）。
5. **`tools/build-sky.sh` 的 extra patch 机制**：`kernel/patches-build/extra/*.patch` 在每次构建时幂等地应用到缓存树（`patch --dry-run` 判断是否已应用），**不进入 `patch_id` 哈希**，所以新增这类补丁不会触发全量重编（这次差点被迫全量重建，已中止并清理了新树）。注意：从零全新构建时 extra 补丁也会在树建好后应用（逻辑放在 stage 段后，对新建树同样生效）。
6. **Debian rootfs**（`tools/build-sky-debian.sh` + `rootfs/debian/`）：
   - 包列表加 `dbus,bluez`；`systemctl enable bluetooth.service` + 额外把 `bluetooth.service` 链到 `multi-user.target.wants`（Debian 的 unit 只 `WantedBy=bluetooth.target`，而该 target 默认没人拉）。
   - 新增 `sky-bt.service`（oneshot，`After=bluetooth.service sky-adsp.service`，`WantedBy=multi-user.target`）→ `/usr/local/sbin/sky-bt-up`：若 hci0 已 `UP RUNNING` 直接记日志退出；否则最多 15 次（每 2 s）`hciconfig hci0 up`，并在 bluetoothd 没看到控制器时 `systemctl restart bluetooth.service`；支持 cmdline `sky.nobt=1` 跳过；日志 `/var/log/sky-bt.log`。
   - 固件校验列表加入 `qca/cmbtfw13.tlv`、`qca/cmnv13t.bin` 等（`firmware/qca/` 里同时保留 cr* 备查；`firmware/bt/` 存整份 `bluetooth_a` 解包内容）。
7. 固件来源：Android Magisk root 下 `dd if=/dev/block/sde7 of=bluetooth_a.img`（5 MiB FAT16）→ WSL loop 挂载 → 拷出 `image/*`；`bluetooth_a-20261226.img` 另存 `backup/`（不入 rootfs）。`firmware/SHA256SUMS` 已更新。

## 3. 验证结果（`fastboot boot out/sky-debian/sky-debian-boot-v4.img`，冷启动）

```
[    0.212] Bluetooth: hci0: setting up wcn399x
[    2.338] Bluetooth: hci0: command 0xfc00 tx timeout          <- 非常早期第一次尝试偶发超时（驱动自动重试）
[    2.344] Bluetooth: hci0: Retry BT power ON:0
[    2.472] Bluetooth: hci0: QCA Product ID   :0x0000000f
[    2.474] Bluetooth: hci0: QCA SOC Version  :0x40074130
[    2.477] Bluetooth: hci0: QCA ROM Version  :0x00000103
[    2.492] Bluetooth: hci0: QCA controller version 0x41300103
[    2.494] Bluetooth: hci0: QCA Downloading qca/cmbtfw13.tlv
[    2.714] Bluetooth: hci0: QCA Downloading qca/cmnv13t.bin
[    2.787] Bluetooth: hci0: QCA setup on UART is completed
```
- 服务：`bluetooth`、`sky-bt`、`sky-adsp` active；`/var/log/sky-bt.log` = `sky-bt: hci0 already up`。
- `hciconfig -a`：`BD Address: FC:5B:8C:CD:10:A7`、`UP RUNNING`、`Name: 'sky'`、`HCI Version: 5.0 (0x9)`、`Manufacturer: Qualcomm (29)`、`ACL MTU 1024:8`。
- `btmgmt info`：`Index list with 1 item`，`Primary controller`，`current settings: powered ssp br/edr le secure-conn`，`name sky`。
- `bluetoothctl list`：`Controller FC:5B:8C:CD:10:A7 sky [default]`；`show`：`Powered: yes`，UUID 含 GATT/GAP/A2DP/AVRCP/Device Info。
- `bluetoothctl --timeout 8 scan on`：`Discovery started`，发现多个设备（`D4:76:86:AB:46:E7`、`74:93:A2:C1:78:45`、`6C:E4:A4:8F:6A:17`（Square Reader 1458）、`51:14:40:AA:37:87` 等）。

## 4. 已知事项 / 后续

- 冷启动第 1 次 HCI 命令偶发超时（rails 刚起/芯片刚上电），驱动内部重试（最多 4 次）通常在第 2 次成功；`sky-bt.service` 作为兜底（万一 4 次都超时，开机后 15 次重试再拉起 hci0）。可继续查为什么最早 0.2 s 的初始化不稳定（可能与 4 路 LDO 上电建立时间有关，后续可在 driver 里加 msleep 或改 pwrseq）。
- IBS 被禁用（`0004` 补丁）：链路不休眠，空闲功耗略高；后续若搞清 WCN3950 的 wake 协议（vendor 用 `qcom,wakeup-byte = 0xfd` + 38.4k 波特率握手的 "SocRxDWakeup" 机制），可重新启用。
- 扫描时 dmesg 偶发 `Bluetooth: hci0: unknown advertising packet type: 0x05`（扩展广播包），无害。
- BT 音频（A2DP/HFP）需要音频栈（M11 WCD937x/LPASS），当前只做 HID/BLE/扫描；HID 键鼠尚未实体配对测试（`CONFIG_BT_HIDP`/`UHID` 已编入）。
- 没有 `CONFIG_BT_BNEP`（bluetoothd 启动日志提一句 bnep 缺失，仅影响蓝牙网络共享）。
- cmdline 开关：`sky.nobt=1` 跳过 sky-bt 兜底服务。
- 相关文件：`tools/build-sky.sh`、`tools/build-sky-debian.sh`、`dts/sky-wifi-snapshot-4g.patch`、`kernel/patches-build/extra/{0003,0004}-*.patch`、`rootfs/debian/usr/local/sbin/sky-bt-up`、`rootfs/debian/etc/systemd/system/sky-bt.service`、`firmware/qca/{cmbtfw13.tlv,cmnv13t.bin}`。
