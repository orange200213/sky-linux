# M8 / M9 覆盖：Wi-Fi 换主线 ath10k_snoc (WCN3988)，蓝牙保留可用的 wcn3950-bt 配置

日期：2026-12-27 15:2x–15:4x。参考项目：
`manjuu08/linux-sm4450`、`cheipstudio-cmyk/cheip-os`（`devices/xiaomi-sky/` STATUS.md / kernel patches /
config-additions / pmaports APKBUILD）与 `manjuu08/firmware-xiaomi-sky`。

## 结论（当前状态，已上机验收）

| | 驱动 / 配置 | 结果 |
|---|---|---|
| **M8 Wi-Fi** | 主线 **`ath10k_snoc`**，`compatible = "qcom,wcn3990-wifi"`（WCN3988 固件跑在 WPSS 上） | ✅ `wlan0` 起来、连上 `TP-Link_FD895G`（5 GHz ch40）、静态 IP `192.168.1.186/24`、`curl deb.debian.org` 200；日志 `logs/20261227-1543-final-m8m9.txt` |
| **M9 蓝牙** | 保留我们原来好用的 **`compatible = "qcom,wcn3950-bt"`**（hci_qca，`qca/cmbtfw13.tlv` + `qca/cmnv13t.bin`，`local-bd-address`） | ✅ `bluetoothctl list` → `Controller FC:5B:8C:CD:10:A7 sky [default]`，`bluetoothctl scan on` 能扫到设备，无新报错 |

> 用户提议「继续用我们好用的 wcn3950 蓝牙驱动 + 上 wcn3988 的主线网卡驱动」已验证**可行**：
> Wi-Fi（ath10k_snoc，走 SNOC/QMI/QRTR 到 WPSS）与蓝牙（hci_qca 走 UART）互相独立，可共存。
> 因此本文件里 BT 侧没有采用 cheip 的 `qcom,wcn3988-bt` 方案（见下「wcn3988-bt 尝试」）。

## 改了什么

### DTS（`dts/sm4450-xiaomi-sky.dts`）
* `wifi@22800000` 节点：`compatible = "qcom,icnss"`（qcacld 用）→ 主线 **`qcom,wcn3990-wifi`**：
  - `reg = <0x0 0x22800000 0x0 0x800000>` / `reg-names = "membase"` / `memory-region = <&wlan_msa_mem>` /
    `qcom,msa-fixed-perm`（TZ 不放权 MSA 区域，同 sm6350/sm6375）+ 原来那 12 个中断 + `iommus = <&apps_smmu 0x4c0 0x1>`；
  - 供电：`vdd-0.8-cx-mx-supply = <&vreg_l11b_0p348>`、`vdd-1.8-xo-supply = <&vreg_l23b_1p8>`、
    `vdd-1.3-rfa-supply = <&vreg_l14b_1p15>`、`vdd-3.3-ch0-supply = <&vreg_l7e_3>`。
  - icnss 的 smem-states / smp2p maps 随节点删掉（smp2p-wpss 子节点留着不用）。
* `wlan_msa_mem`：12 MiB（之前对齐日版原厂的改动）→ **3 MiB**（stock DT 尺寸，`qcom,msa-fixed-perm` 下按原厂区域）。
* `bluetooth` 节点 compat 保持 **`qcom,wcn3950-bt`**（不动）；`bootargs` 去掉 M13 调试用的 `initcall_debug`。
* `remoteproc_wpss` 沿用我们已有的 `qcom,sm4450-wpss-pas` + `wpss.mbn`。

### 内核配置 / 构建（`tools/build-sky.sh`、`tools/build-sky-debian.sh`）
* `build-sky.sh`：新增 `--enable MAC80211 --enable ATH10K --enable ATH10K_SNOC`（并加入 verify 列表；
  ATH10K 依赖 MAC80211，之前 `CONFIG_MAC80211 is not set` 导致启用失败）。
* **删除 qcacld/icnss 旧路**：不再 fetch `sky-qcacld-3.0-mainline` / `MiCode/vendor_qcom_opensource_wlan`、
  不再 stage `icnss2.h`、不再构建 `wlan_firmware_service/icnss2/wlan` 模块（`--modules-only` 直接退出）；
  DTB 检查由 `grep qcom,icnss` 改为 `grep qcom,wcn3990-wifi`。
* `build-sky-debian.sh`：删掉 out-of-tree WLAN 模块安装循环；固件校验列表改为
  `ath10k/WCN3990/hw1.0/firmware-5.bin`、`ath10k/WCN3990/hw1.0/board-2.bin`、`qca/cmbtfw13.tlv`、`qca/cmnv13t.bin`
  （其余 adsp/wpss/touch/amp/gpu 不变）。

### 固件（`firmware/`，不入 git）
* 新增 `ath10k/WCN3990/hw1.0/firmware-5.bin`（60 B，linux-firmware）与 `board-2.bin`（893528 B，linux-firmware）。
* 蓝牙固件保持 `qca/cmbtfw13.tlv`、`qca/cmnv13t.bin` 等老文件。
* WPSS：`qcom/sm4450/xiaomi-sky/wpss.mdt` + wpss.b*（已有，ath10k 通过 WPSS 的 QMI 服务加载）。

### rootfs（`rootfs/debian/`）
* 新增 udev 规则 `/etc/udev/rules.d/90-xiaomi-sky-wpss.rules`（同 cheip）：
  `ACTION=="add", SUBSYSTEM=="remoteproc", ATTR{name}=="wpss", ATTR{state}="start"` —— 设备一出现就启动 WPSS。
* `sky-wifi-load.sh` 重写：不再 insmod、不再查 icnss 固件；只做「确保 wpss 在跑 → 等 `wlan0` → `ip link up` →
  `iw ... set power_save off`」，关联/DHCP 交给 NetworkManager。
* `sky-wifi-service` 的启动前 sleep 20 → 3；`sky-wifi.service` 描述 → `ath10k_snoc + WPSS (WCN3988)`；
  `sky-bt.service`/`sky-bt-up` 文案改为 WCN3988 over hci_qca（wcn3950-bt config）。

### 网络（设备上的 NetworkManager profile，跨 deploy 由 deploy-rootfs-wifi.sh 保留）
* ath10k 报 `invalid MAC address; choosing random`（WCN3988 没有自己的 MAC）→ 每次开机随机 MAC → DHCP 给不同 IP。
  已在 `TP-Link_FD895G.nmconnection` 里钉死：
  `wifi.cloned-mac-address=02:11:22:33:44:77` + 静态 IPv4 `192.168.1.186/24`，网关/DNS `192.168.1.1`
  → 主机脚本继续用 `root@192.168.1.186`。

## wcn3988-bt 尝试（已回退）

按 cheip-os 试过完整 `wcn3988` 路线：
* DTS `compatible = "qcom,wcn3988-bt"`；固件 `qca/apbtfw0b.tlv`（= cmbtfw13.tlv）与 `qca/apnv0b.bin`（= cmnv13_jp.bin）；
* 把 cheip 的 3 个 hci_qca 补丁（LL privacy post_init、host IBS 永不睡 + suspend 跳过握手、setup once 不关电）
  移植成 `kernel/patches-build/extra/0017-bt-qca-wcn3988-sky-fixes.patch`（对 7.3 树 dry-run/编译通过）。
* 结果：驱动/firmware 都正常（`setting up wcn399x`、`QCA Downloading qca/apbtfw0b.tlv`、`qca/apnv0b.bin`、
  `QCA setup on UART is completed`、hci0 `UP RUNNING`），但控制器一直处于 **HCI_UNCONFIGURED**
  （WCN3988 走完 NVM 后 BD_ADDR 无效 → `qca_check_bdaddr()` 置 `HCI_QUIRK_USE_BDADDR_PROPERTY`），
  mgmt 索引列表为 0 → `bluetoothctl list` 空、`btmgmt info` → `Index list with 0 items`，bluetoothd 看不到控制器。
  cheip 是靠用户态 `bootmac` 服务在启动时用 mgmt `Set Public Address` 设地址来解锁 UNCONFIGURED 的。
* 结论：不值得为一颗蓝牙先引 bootmac 流程；我们原来的 `wcn3950-bt` 配置直接给出有效 BD_ADDR 且蓝牙栈全通。
  **已回退**：DTS 改回 `qcom,wcn3950-bt`、删除 0017 补丁（并从缓存树 `patch -R` 还原 hci_qca.c）、
  删掉 `qca/apbtfw0b.tlv`/`apnv0b.bin`。若要再试 wcn3988-bt：需要外加一个设公共地址的步骤
  （btmgmt/mgmt socket 设 `FC:5B:8C:CD:10:A7`），可留作以后优化（cheip 的补丁能省一点空闲功耗/避免重配失败）。

## 验收记录（日志在 `logs/`）

1. `20261227-1525-ath10k-first-check.txt`（首轮 ath10k 启动，含 DTS 改动前 wcn3988 BT 的状态）：
   `ath10k_snoc 22800000.wifi: qmi chip_id 0x4130 chip_family 0x4007 ... fw_version 0x3431fb72`、
   `wcn3990 hw1.0 ... htt-ver 3.123`、`invalid MAC address; choosing random`、NetworkManager `wlan0 wifi connected TP-Link_FD895G`。
2. `20261227-1543-final-m8m9.txt`（最终 rootfs 部署后）：
   WiFi：`192.168.1.186/24`、`Connected to 78:8c:b5:82:fd:88 ... TP-Link_FD895G 5200 MHz`、`HTTP/1.1 200 OK`；
   BT：`Controller FC:5B:8C:CD:10:A7 sky [default]`、`hci0 UP RUNNING`、`QCA Downloading qca/cmbtfw13.tlv` +
   `qca/cmnv13t.bin`、`QCA setup on UART is completed`、`scan on` 扫到 `6F:A3:5B:40:19:0C` 等；
   `wpss: running`、`adsp: running`；`sky-wifi-load: power_save off / wlan0 left to NetworkManager / done`。

## 已知小问题 / 遗留
* ath10k：`chan info: invalid frequency 0 (idx 41 out of bounds)` 在初始化/扫描时出现几次（无害告警；
  与 board-2/regdb 或 WMI 频点表有关，后续可查）；`invalid MAC address; choosing random` 已用 NM `cloned-mac-address` 规避开。
* 蓝牙启动时仍会先来几次 `Reading QCA version information failed (-110)` / `Frame reassembly failed (-84)`，
  随后 `setting up wcn399x` 成功（与旧 M9 相同）。
* 固件树里 qcacld 时代的 `adrastea/`、`wlan/qca_cld/`、`firmware/qca/crbtfw*` 等文件还在（不再使用，可后续清理）；
  `out/sky/wifi/*.ko` 旧模块文件仍在 out/（不再打包）。
* 设备上的 `build`/`M13` 相关前期改动（0016 debug 补丁、`initcall_debug`）已撤：0016 文件删除、bootargs 去除。
  M13 现场结论：`reboot -f` 现已正常（device_shutdown 全程走完）；`systemctl reboot` 曾卡在
  `serial-getty@ttyGS0`（autologin root 的交互 shell 不响应 SIGTERM）之后，留待 M13 继续处理。
