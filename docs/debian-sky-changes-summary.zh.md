# Redmi 12 5G (sky) 主线 Linux 7.3 + Debian 移植：完整改动总结

日期：2026-12-26（本日会话）。本文档汇总今天全部代码/脚本/配置改动、产物、真机验证结论与已知限制。
（git 改动**尚未提交**，清单见文末。）

---

## 0. 概要

在已有「主线 Linux 7.3 能启动 + 显示/触摸/串口/低地址内存可用」的基础上，今天完成了：

1. **4 GB 内存 DTB 修复**：按真机 Android `/proc/device-tree/memory/reg` 把 `memory` 节点改成 5 段，真机 `MemTotal` ≈ 3.3 GB（修复前低内存镜像只有 1.13 GiB）。
2. **显示黑屏根因定位并修复**：触摸 MCU（NT36672C）启动时 DDIC 的 MIPI DCS 电源模式被清掉 DISPLAY 位（`0x9c → 0x98`，DDIC 未复位、背光芯片 KTD3136 未复位、DPU/DSI 视频流正常）。面板驱动增加 DDIC 健康检查，每 1 s 读一次 DCS 0x0A，DISPLAY 位为 0 就自动重发 DCS 0x29（Display On）。实测触摸初始化后约 0.5 s 自动恢复、屏幕保持常亮。
3. **ADSP 启动后 USB 消失的绕法**：`sky-adsp` 改为分级恢复（UDC 重绑 → HS PHY 重绑 → `dwc3-qcom` 重绑 + UDC 写入 → 重启 `sky-usb-ncm`），最终 UDC 状态 `configured`，主机重新枚举、SSH 正常（约启动后 13–18 s 恢复）。ADSP 起后电池/充电（`qcom-battmgr-*`）正常。
4. **Debian rootfs 集成**：从设备拉取的 ADSP/WPSS/Wi-Fi/触控固件、与内核配套的 4 个 `wlan*.ko` 模块、systemd 服务（`sky-adsp`、`sky-wifi`、`sky-usb-ncm`、`sky-ssh-host-keys`、`ssh.socket`、`serial-getty@ttyGS0`、`systemd-timesyncd`）、Wi-Fi 配置模板（留空）、串口 root 自动登录等全部打进可部署 rootfs，并已部署到 `/dev/sda21`。
5. **串口控制台（ACM/ttyGS0）**：确认可用；按用户选择配置 `serial-getty@ttyGS0` 自动登录 root（免密码）；SSH 仍只允许公钥。
6. **重启 hang 的规律与绕法**：触摸 IRQ 活跃时直接 `reboot -f` 会卡住；先 unbind 触摸驱动 + `fb0/blank=4` 再 `reboot -f`，17–19 s 正常回到 Android。
7. **`tools/build-sky.sh` 增强**（WSL 一键构建、`--modules-only`、`BATTERY_QCOM_BATTMGR` 等）与新增 `tools/build-sky-debian.sh`（initramfs + rootfs + boot 镜像）。

约束/前提（用户要求）：

- 内核缓存树 `/root/sky-build/linux-7.3-2d2255712702`（约 2.7 GiB，含 `vmlinux`/`Module.symvers`/中间文件/.config）**保留，只做增量编译**，禁止全量重编或删除。
- **不刷写 `boot_a`/`boot_b`**：只允许 `fastboot boot` 临时启动验证；`boot_a`、`boot_b` 已备份到 `D:\redmi125g\backup\boot_a-stock-android-20261226-164503.img`、`boot_b-current-20261226-164503.img`（均为原厂 Android，128 MiB，sha256 `9888E1953AA57722954BE724F67E3FDEF71C18C6F2A7A34EE2EBADA58A65389F`）。
- `wpa_supplicant.conf` 按用户选择**留空模板**（不预置 SSID/密码）。
- 应用户要求：串口控制台**自动登录 root（免密码）**；SSH 仅公钥。
- 设备：Redmi 12 5G `sky`（SM4450），ADB 序列号 `fca0f6c74737`，当前在 Android（Android 未被改动）。
- 设备时间无 RTC，每次启动从 1970 起跳，`systemd-timesyncd` 起后校时到 ntp.aliyun.com。

---

## 1. 改动文件总表

| 路径 | 状态 | 说明 |
|---|---|---|
| `kernel/drivers/panel/panel-xiaomi-m19.c` | 已修改（+53/-2） | 面板驱动加 DDIC 健康检查（`m19_health_work`），自动补发 DCS 0x29；移除 `m19_remove` 里未使用的 `ctx` 变量 |
| `tools/build-sky.sh` | 新增（未跟踪） | WSL 一键构建内核/模块/initramfs；打开 `QCOM_PMIC_GLINK`、`BATTERY_QCOM_BATTMGR`；新增 `--modules-only`；应用 `dts/sky-wifi-snapshot-4g.patch`、`kernel/patches-build/*.patch`、`kernel/patches/000[123]-*.patch`；校验符号列表 |
| `tools/build-sky-debian.sh` | 新增（未跟踪） | 构建 Debian 救援 initramfs、rootfs（mmdebstrap 缓存）、4G/低地址 boot 镜像；固件/模块/脚本/服务集成 |
| `tools/install-rootfs.sh` | 已修改（2 行） | 推送到设备时排除 `./debian` 目录（Debian rootfs 目录不是旧 Alpine overlay 的一部分） |
| `dts/sky-wifi-snapshot-4g.patch` | 新增（未跟踪） | 板级 DTS 修正：4 GB 内存 5 段、`vreg_panel_1p8` `regulator-always-on`、USB `iommus`/`dma-coherent`、触控节点移除 `reset-gpios` |
| `kernel/patches-build/0001-rocknix-linux-7.3.patch` | 新增（未跟踪） | 由 `build-sky.sh` 从缓存树生成的 ROCKNIX 7.3 补丁汇总（构建中间物） |
| `kernel/patches-build/0002-wire-sky-drivers.patch` | 新增（未跟踪） | 同上：sky 驱动接线补丁汇总（构建中间物） |
| `kernel/patches/0003-dpu-dsc-sm4450-output-buffer-size.patch` | 已修改 | 更新补丁上下文（`@@ -4,6 +4,7 @@` / `@@ -66,5 +67,12 @@`），适配 Linux 7.3 源码行号 |
| `kernel/README.md` | 已修改（+31） | 增加「WSL 一键编译」章节（`--install-deps`、`--initramfs`、`--modules-only`） |
| `initramfs/debian/init` | 新增（未跟踪） | Debian 救援 initramfs 的 `/init`（挂载分区、找 rootfs、失败进救援 shell） |
| `initramfs/debian/rescue` | 新增（未跟踪） | 救援 shell 脚本（串口/控制台提供 busybox 环境） |
| `initramfs/debian/switch-root.c` | 新增（未跟踪） | 静态编译的 switch_root 小工具（在 initramfs 内使用） |
| `rootfs/debian/**` | 新增（未跟踪） | Debian rootfs overlay（服务/脚本/配置，逐项见 §4） |
| `.gitignore` | 已修改（+4） | 增加 `firmware/`、`backup/`（设备固件 blob 与分区备份不入库） |
| `docs/debian-bringup.zh.md` | 新增（未跟踪） | Debian 移植 bring-up 记录 |
| `docs/handoff-debian-sky.zh.md` | 新增（未跟踪） | Debian 交接/状态记录（含 2026-12-26 晚进展与最终结果） |
| `docs/debian-sky-changes-summary.zh.md` | 新增（本文） | 完整改动总结 |
| `docs/coldboot-20261226/{serial.log,events.log,timeline.log,serial-capture.py,serial-session.py}` | 新增（未跟踪） | 冷启动复测证据：ttyGS0 串口原始日志、ACM 打开/关闭事件、USB 枚举时间线、抓取/发送脚本 |

未改动但被使用/验证的：`kernel/drivers/touchscreen/nt36xxx/*`（已用 `git checkout` 还原为干净版本，调试日志全部移除）、`kernel/configs/sky-m1.config`、`out/sky/wifi/*.ko`。

---

## 2. 内核、DTB、配置

### 2.1 `tools/build-sky.sh`（新增）

- 用法：`bash tools/build-sky.sh [--install-deps] [--initramfs PATH] [--kernel-only | --modules-only]`
- 缓存：源码与编译树在 WSL 的 `/root/sky-build`（`linux-7.3-2d2255712702` 为编译树，`downloads/` 为源码/补丁/Wi-Fi 移植仓库缓存）。增量构建：只重编变动的对象再链接（本次多次修改面板/触摸驱动，单次构建约 40 s–1 min）。
- 补丁顺序：`kernel/patches/000[12]-*.patch` → `kernel/patches/0003-dpu-dsc-sm4450-output-buffer-size.patch` → `kernel/patches-build/*.patch` → 把 `kernel/drivers/touchscreen/nt36xxx/*` 拷到 `drivers/input/touchscreen/nt36xxx-ml/` → 应用 `dts/sky-wifi-snapshot-4g.patch` 到板级 DTS。
- `scripts/config` 关键项：
  - 调试/模块：`DEBUG_INFO_NONE`、`MODULES`、`MODULE_SIG=n`、`MODULE_UNLOAD=n`
  - 网络：`NETDEVICES`、`PACKET`、`CFG80211`、`ATH11K=n`、`QRTR`、`QRTR_SMD`
  - 供电/ADSP：`QCOM_PMIC_GLINK=y`、`BATTERY_QCOM_BATTMGR=y`（今天新增，M6 电池/充电）、`QCOM_Q6V5_PAS`、`RPMSG_QCOM_GLINK_SMEM`、`QCOM_SYSMON`、`QCOM_LLCC`、`QCOM_OCMEM`、`IIO`
  - 显示：`DRM_MSM`、`DRM_MSM_DPU`、`DRM_MSM_DSI`、`DRM_PANEL_XIAOMI_M19`、`BACKLIGHT_CLASS_DEVICE`、`BACKLIGHT_KTD3136`、`SM_DISPCC_4450`、`SM_GPUCC_4450`
  - 触控/总线：`TOUCHSCREEN_NT36XXX_ML`、`REGMAP_SPI`、`SPI_QCOM_GENI`、`I2C_QCOM_GENI`、`QCOM_GPI_DMA`
- 校验列表（Kconfig 后必须 `=y`）：`QCOM_PMIC_GLINK BATTERY_QCOM_BATTMGR QCOM_PD_MAPPER INTERCONNECT_QCOM_SM4450 SCSI_UFS_QCOM DRM_MSM DRM_PANEL_XIAOMI_M19 BACKLIGHT_KTD3136 TOUCHSCREEN_NT36XXX_ML`。
- `--modules-only`：复用已配置缓存树，只对 `wlan_firmware_service`、`cnss_utils`、`icnss2`、`wlan` 做 M（模块）构建并导出到 `out/sky/wifi/`，完全不碰 `Image`/DTB。本次用它验证 4 个模块与内核 `Module.symvers`（sha256 `2616bf43…`）配套。
- 产物目录 `D:\redmi125g\out\sky`：`Image`、`sm4450-xiaomi-sky.dtb`、`.config`、`Module.symvers`、`kernelrelease`（`7.3.0-sky`）、`wifi/*.ko`。
- 模块校验结果：均为 AArch64，`vermagic = "7.3.0-sky SMP preempt aarch64"`，依赖 `wlan → icnss2 → wlan_firmware_service`，无未解析符号（未定义符号都在内核 `Module.symvers` 或模块彼此导出中）。

### 2.2 DTB 修正 `dts/sky-wifi-snapshot-4g.patch`

对 `sm4450-xiaomi-sky.dts` 的修改：

1. **4 GB 多段内存**（`hunk @@ -3349,14 +3350,17 @@`）：以真机 Android `/proc/device-tree/memory/reg` 为准改成 5 段：
   - `0x0 0x80000000 0x0 0x68e00000`（2 GiB 低内存）
   - `0x0 0xf1300000 0x0 0x0ed00000`
   - `0x8 0x00000000 0x0 0x3fe00000`
   - `0x8 0x40000000 0x0 0x3c700000`
   - `0x8 0x7cd00000 0x0 0x01e00000`
   - （原 patch 只有 4 段且 `0x8_40000000` 段写错成 `0x3fe00000` 与 `0x8_7cd00000` 重叠、缺 `0x8_00000000` 段）
   - 验证：修复后真机 `MemTotal` = 3382888 kB（约 3.3 GB），`systemd`/USB/触摸/显示正常；未修复的低内存镜像仅 1.13 GiB。
2. **`vreg_panel_1p8`**（gpio97，TLMM；`hunk @@ -216,6 +216,7 @@`）：加 `regulator-always-on`，消除 31.7 s 的 `vreg_panel_1p8: disabling`（面板/触控共用 1.8 V 轨）。
3. **USB 节点**（`hunk @@ -995,6 +995,8 @@`）：加 `iommus = <&apps_smmu 0x540 0x0>;` 与 `dma-coherent;`。
4. **触控节点**（`hunk @@ -3283,7 +3285,6 @@`）：移除 `reset-gpios`（厂家驱动同样不拉 GPIO12；pinctrl `ts_active` 已把 gpio12/13 配为 pull-up input）。

### 2.3 `kernel/patches/0003-dpu-dsc-sm4450-output-buffer-size.patch`

仅补丁上下文行号调整（`include <linux/of.h>` 位置、hunk 头），逻辑不变：SM4450 DSC 1.2 输出 buffer 大小按 `qcom,mdss-dsc-...` 之类的配置计算（见原补丁）。

### 2.4 构建产物与关键日志

- 最终内核：`7.3.0-sky #31 SMP PREEMPT Sat Dec 26 19:29:56 JST 2026 aarch64`（干净版，无调试日志）。
- 构建日志 `/root/sky-build/build.log`；构建输出 `out/sky-debian/kernel/{Image,sm4450-xiaomi-sky.dtb,Module.symvers,kernelrelease}`。

---

## 3. 面板驱动：DDIC 健康检查（修复触摸后黑屏）

文件：`kernel/drivers/panel/panel-xiaomi-m19.c`

### 3.1 问题定位过程（结论）

- 现象：开机约 15.9 s（触摸驱动首次下载固件并写 `BOOT_RDY` 让触控 MCU 运行后约 0.15 s），屏幕黑/灰；DRM 仍 `enabled/On`，背光 `ktd3136-backlight` brightness=1024、`bl_power=0`，所有显示 regulator 仍 enabled，无 DSI/panel/SMMU 报错，系统存活。
- 实验 A：去掉触摸驱动里 `pm_runtime_disable/enable` → 仍黑（排除 runtime PM）。
- 实验 B：不写 `BOOT_RDY`（触控 MCU 留在 bootloader 不运行固件）→ 屏幕一直亮（确认是触控 MCU 运行固件导致）。
- 触摸驱动 unbind + `echo 4 > /sys/class/graphics/fb0/blank; echo 0 > ...` 完整走一次面板 disable/unprepare + prepare/enable → 屏幕恢复并保持（驱动 bound 时 `panel_enabled` 会在 40 ms 后重刷触摸固件 → MCU 再启动 → 立刻又黑）。
- KTD3136 背光寄存器（`i2cget -f -y 1 0x36 0x02/0x06/0x08/0x09`）在亮屏/黑屏完全一致（`0x02=c9, 0x06=9b, 0x08=13, 0x09=5f`）→ 背光芯片没有被复位。
- 面板 DCS 回读（调试属性 `sky_dcs`）：黑屏时 `id_ret=3 id=c0 11 00`、`c0_ret=1 c0=03` 原样，但 `pm_ret=1 pm=98`（正常为 `9c`）→ **DDIC 没复位、寄存器未丢，只是 MIPI DCS 0x0A 的 DISPLAY 位（bit2, 0x04）被清零**（display off）；DRM/DPU 状态与 `msm` IRQ 速率在亮/黑时一致 → 视频流仍在。
- 手动在黑屏状态下发一次 DCS 0x29（Display On）→ 模式回到 `0x9c`，屏幕立即恢复且之后一直正常（触摸 MCU 继续扫描也不掉）。
- 从黑屏状态 `reboot -f` 会卡死（挂住）；从亮屏状态安全重启正常。

### 3.2 最终代码改动（保留的）

```c
struct m19_panel {
	...
	bool prepared;
	struct delayed_work health_work;
	bool health_on;
};

#define M19_HEALTH_MS	1000

static void m19_health_work(struct work_struct *work)
{
	struct m19_panel *ctx = container_of(to_delayed_work(work),
					     struct m19_panel, health_work);
	u8 pm = 0;
	int ret;

	if (!ctx->health_on)
		return;
	ret = mipi_dsi_dcs_read(ctx->dsi, MIPI_DCS_GET_POWER_MODE, &pm, 1);
	if (ret == 1 && !(pm & MIPI_DSI_DCS_POWER_MODE_DISPLAY)) {
		int r = mipi_dsi_dcs_set_display_on(ctx->dsi);

		pr_info("sky-m19: DDIC display bit cleared (pm=%02x), display on ret=%d\n",
			pm, r);
	} else if (ret < 0) {
		pr_info("sky-m19: DDIC power mode read failed: %d\n", ret);
	}
	if (ctx->health_on)
		schedule_delayed_work(&ctx->health_work,
				      msecs_to_jiffies(M19_HEALTH_MS));
}
```

- `m19_probe`：`devm_delayed_work_autocancel(dev, &ctx->health_work, m19_health_work)`（`#include <linux/devm-helpers.h>`），失败返回错误。
- `m19_enable`：`m19_on(ctx)` 成功后 `ctx->health_on = true; schedule_delayed_work(...1000ms)`。
- `m19_disable` / `m19_unprepare`：开头 `ctx->health_on = false; cancel_delayed_work_sync(&ctx->health_work);`。
- `m19_remove`：恢复原样（只 `mipi_dsi_detach`）；去掉了未使用的 `ctx` 变量（消除了 `unused variable` 警告）。
- 调试期临时用过、**已删除**的面板调试属性：`sky_dcs`（读 DCS 0x04/0x0A/0xC0）、`sky_dcs_on`、`sky_dcs_off`（写 0x29/0x28）与 `m19_dbg_ctx` 全局指针。
- 触摸驱动 `kernel/drivers/touchscreen/nt36xxx/nt36xxx_core.c`：调试期的 `sky-step:`/`sky-first`/逐轮 `sky-state` 日志与 Test A/B 改动已全部 `git checkout` 还原（当前无未提交改动）。

### 3.3 实测

- 开机 `16.61 s`：`sky-m19: DDIC display bit cleared (pm=98), display on ret=0`（只触发一次），之后 `sky_dcs` 回读 `pm=9c`，屏幕保持常亮。
- 触摸 MCU 再次启动（`echo 1 > /sys/bus/spi/devices/spi0.0/sky_reinit`）也会在 ~1 s 内自动恢复。

---

## 4. Debian rootfs 构建与集成

### 4.1 `tools/build-sky-debian.sh`（新增）

用法：

```
sudo bash tools/build-sky-debian.sh --authorized-key PATH.pub [--boot-image [--m1-compatible]]
sudo bash tools/build-sky-debian.sh --initramfs-only [--boot-image [--m1-compatible]]
环境变量：SKY_DEBIAN_WORK_DIR、SKY_DEBIAN_OUTPUT_DIR、SKY_FIRMWARE_DIR（默认 $repo/firmware）、SKY_MODULES_DIR（默认 $repo/out/sky/wifi）
```

要点：

- **initramfs**（`--initramfs-only` 或全量时都会重建）：`initramfs/debian/{init,rescue,switch-root.c}` + 静态编译 `sky-switch-root`（`gcc -static`）+ 放入触控固件 `/lib/firmware/novatek/nt36672c.bin`。原因：内置触控驱动在 probe 时同步 `request_firmware()`，早于 rootfs 挂载，必须放 initramfs。触控固件校验：sha256 必须等于 `87dba28ecbc7e81f908185007ff03dc1c40585b68e9783cd64e9303b45a1902d`（FW 0x18，139264 B）。
- **内核**：如果缺少 `out/sky-debian/kernel/Image` 或需要重建，会调用 `tools/build-sky.sh --initramfs <cpio.gz>`（把新 initramfs 内嵌进 Image）。然后打 boot 镜像（`out/tmp` 下现有 mkboot 流程/公共脚本；payload 布局 Image 0xc0000000 + DTB 0xc2a00000）。
- **`--boot-image`**：生成 4G 正常版 `out/sky-debian/sky-debian-boot-v4.img`（cmdline 来自原镜像：`console=tty0 fbcon=nodefer loglevel=7 ignore_loglevel nokaslr panic=15 clk_ignore_unused pd_ignore_unused console=ttyGS0`）。
- **`--m1-compatible`**（需配合 `--boot-image`）：生成低地址内存回退版 `out/sky-debian/sky-debian-lowbank-boot-v4.img`（DTB 副本把 display-subsystem 等节点按低内存配置、内存节点改为低地址；用于 M1 兼容回退）。
- **rootfs**（全量，约 87 MB zstd，解压 338 MB）：
  - `mmdebstrap --mode=root --architectures=arm64 --variant=minbase --include=<包列表>`，bootstrap 缓存按包列表 hash 分目录 `$work/base-<pkg_id>`（保留旧 `base`）。需要 `qemu-user`/`qemu-user-binfmt` 配置 ARM64 包。
  - 包列表：`systemd-sysv, udev, openssh-server, ca-certificates, iproute2, iputils-ping, kmod, util-linux, procps, e2fsprogs, usbutils, strace, trace-cmd, ethtool, device-tree-compiler, i2c-tools, gpiod, wpasupplicant, iw, rfkill, systemd-timesyncd`（今天新增最后 4 个）。
  - 固件：整棵 `$firmware`（`D:\redmi125g\firmware`，已 gitignore）拷到 `/lib/firmware/`，删掉 `SHA256SUMS`；构建时检查关键文件存在：
    - `qcom/sm4450/xiaomi-sky/adsp.mdt`（+ `adsp.b00..b39,b41`，设备无 b40）
    - `qcom/sm4450/xiaomi-sky/wpss.mdt`、`wpss.mbn`（mdt 副本）、`wpss.b00..b08,b10`
    - `adrastea/regdb.bin`、`adrastea/bdwlant_jp.bin`、`adrastea/bdwlant_cn.bin`
    - `wlan/qca_cld/WCNSS_qcom_cfg.ini`
    - `novatek/nt36672c.bin`
  - 模块：`$modules`（`out/sky/wifi`）4 个 .ko 拷到 `/lib/modules/<kernelrelease>/extra/`，构建时校验 AArch64 与 `vermagic` 前缀 == `kernelrelease`（`7.3.0-sky`）。
  - **刻意不生成 `modules.dep`/`modules.alias` 等 depmod 元数据**：有 `modules.alias` 时 udev 会经 `qcom,icnss` OF modalias 在约 3 s 自动加载 `icnss2`+`wlan_firmware_service`，导致 `sky-wifi-load.sh` 误判半加载而跳过 `wlan.ko`；现在由 loader 按序 `insmod`。
  - overlay：把 `rootfs/debian/` 整个复制进 rootfs（保留权限；`wpa_supplicant.conf` 0600）。
  - systemd（chroot 内 `systemctl --root=...`）：
    - `disable ssh.service`（改用 `ssh.socket`）
    - `disable wpa_supplicant.service`（打包的 D-Bus 实例会抢 wlan0，由 `sky-wifi-load.sh` 自己起 wpa_supplicant）
    - `enable`：`ssh.socket`、`sky-usb-ncm.service`、`sky-adsp.service`、`sky-wifi.service`、`serial-getty@ttyGS0.service`、`systemd-timesyncd.service`、`sky-ssh-host-keys.service`
    - `set-default multi-user.target`
  - 部署：`out/tmp/deploy-rootfs.sh`（SSH 流式解压到 `/mnt/part/skyroot.new`，校验后交换 `skyroot` ↔ `skyroot.old-<时间>`；多次部署，旧目录保留）。

### 4.2 `rootfs/debian/` overlay 文件逐项说明

**服务单元（`etc/systemd/system/`）**

| 文件 | 作用 |
|---|---|
| `sky-usb-ncm.service` | 运行 `sky-usb-ncm`：配置 configfs USB gadget（VID/PID `1d6b:0104`，ACM + NCM 两个功能，NCM 固定 MAC `02:11:22:33:44:66`、设备侧 IP 192.168.7.1/24），启动 `busybox udhcpd`（租约 192.168.7.47 等）。被 `sky-adsp` 恢复流程重启以重新拉起 udhcpd。 |
| `sky-adsp.service` | oneshot，`RemainAfterExit=yes`，运行 `sky-adsp` 启动 ADSP remoteproc 并做 USB 分级恢复；cmdline `sky.noadsp=1` 时跳过；日志 `/var/log/sky-adsp.log`（带 sync）。 |
| `sky-wifi.service` | 启动 `sky-wifi-service`（先 sleep 20 s 再调用 `sky-wifi-load.sh`）；带崩溃循环保护（in-progress 标记 + pstore 证据）、cmdline `sky.nowifi=1` 跳过；日志 `/var/log/sky-wifi-console.log`。`Wants=sky-adsp.service`，排在 `sky-usb-ncm`/`sky-adsp`/`ssh.socket`/`serial-getty@ttyGS0` 之后。 |
| `sky-ssh-host-keys.service` | 首次启动生成 SSH host key（避免镜像里带固定密钥）。 |
| `ssh.socket.d/10-sky-usb.conf` | ssh.socket 监听设置（USB 网络可达），`ssh.service` 被禁用改由 socket 激活。 |
| `serial-getty@ttyGS0.service.d/10-sky-autologin.conf` | 串口控制台 ACM 自动登录 root：`ExecStart=` 清空后重写为 `/sbin/agetty --noreset --noclear --autologin root --keep-baud 115200,57600,38400,9600 - ${TERM}`（**必须去掉原 Debian unit 的 `-o '-- \\u'`，否则 autologin 不生效反而问密码**）。 |
| `journald.conf.d/10-sky-persistent.conf` | journald 持久化存储到 `/var/log/journal`（设备无 RTC，`journalctl -b -1` 可看上次启动）。 |
| `timesyncd.conf.d/10-sky.conf` | `NTP=ntp.aliyun.com`。 |

**脚本**

| 文件 | 作用 |
|---|---|
| `usr/local/sbin/sky-usb-ncm` | 建 configfs gadget（ACM+NCM）、`idVendor=0x1d6b idProduct=0x0104`、绑定 UDC `a600000.usb`、起 `udhcpd`。 |
| `usr/local/sbin/sky-adsp` | 等 `remoteproc*/name == adsp` 并写 `start`（最多重试 30 次）；running 后 `rebind_usb()`：记录 `/sys/class/udc/a600000.usb/state` → 1) UDC 解绑/重绑（sleep 1）→ 2) 重绑 HS PHY `88e3000.phy`（`qcom-snps-hs-femto-v2-phy` unbind/bind）→ 3) 解绑 UDC、`dwc3-qcom`（`a600000.usb`）unbind/bind、重写 UDC → 4) `systemctl restart sky-usb-ncm.service`（失败则 `pkill -f 'busybox udhcpd'`），每步记日志 + sync。支持 `sky.noadsp=1`。 |
| `usr/local/sbin/sky-wifi-load.sh` | 启动 WPSS（写 `start` 到 wpss remoteproc，若未运行）；按序 `insmod wlan_firmware_service.ko` → `cnss_utils.ko`（若存在）→ `icnss2.ko`（`mod_loaded` 兼容预加载）→ 等待 `WLAN FW is ready`（icnss2 日志）→ `insmod wlan.ko` → 等 `wlan0` 出现 → `iw dev wlan0 set power_save off` → 若 `/etc/wpa_supplicant/wpa_supplicant.conf` 里有 `network=` 才起 `wpa_supplicant` + `busybox udhcpc -i wlan0 -s /usr/local/libexec/sky/udhcpc.script`；日志 `/var/log/sky-wifi-load.log`（带 sync）。 |
| `usr/local/sbin/sky-wifi-service` | 调 `sky-wifi-load.sh` 的外层：检查 `/var/lib/sky-wifi/in-progress` 崩溃循环保护（上次未完成则看 pstore 是否可疑，决定跳过）、sleep 20、处理 `sky.nowifi=1`，输出到 `/var/log/sky-wifi-console.log`。 |
| `usr/local/libexec/sky/udhcpc.script` | busybox udhcpc 的脚本：bound/renew 时配置 IP/默认路由（metric 10）/`resolv.conf`。 |

**配置**

| 文件 | 作用 |
|---|---|
| `etc/wpa_supplicant/wpa_supplicant.conf` | 空模板（仅注释，0600）——按用户要求不预置 SSID/密码。 |
| `etc/ssh/sshd_config.d/10-sky-access.conf` | SSH 访问策略（root 公钥登录；`PermitRootLogin prohibit-password` 等）。root 的 `authorized_keys` 由构建脚本从 `--authorized-key` 写入。 |

---

## 5. 引导镜像、cmdline 开关、调试变体

- `out/sky-debian/sky-debian-boot-v4.img`：4G 正常版，最新内核 `#31`。
- `out/sky-debian/sky-debian-lowbank-boot-v4.img`：低地址内存回退版（`--m1-compatible`）。
- 调试变体（`out/tmp/make-masked-images.sh` 从 `sky-debian-boot-v4.img` 复制 boot 镜像并改 bootargs 追加 `systemd.mask=`）：
  - `sky-debian-boot-v4-safe.img`：`systemd.mask=sky-wifi.service systemd.mask=sky-adsp.service`
  - `sky-debian-boot-v4-nowifi.img`：`systemd.mask=sky-wifi.service`
- 运行时 cmdline 开关（脚本内读取 `/proc/cmdline`）：
  - `sky.noadsp=1`：跳过 ADSP 启动（`sky-adsp` 直接退出）
  - `sky.nowifi=1`：跳过 Wi-Fi 加载（`sky-wifi-service` 跳过）
- 设备当前 `boot_a`/`boot_b` 仍是原厂 Android（未刷写）；所有测试都是 `fastboot boot <img>` 临时启动。

---

## 6. 已知问题与绕法 / 注意事项

1. **重启 hang（重要）**：当触摸驱动 IRQ 活跃（正常运行）时直接 `reboot -f` 会卡住（USB/ADB 全部消失，需长按电源键 10–15 秒）。
   - **绕法（多次实测有效，17–19 s 回到 Android）**：
     ```sh
     for d in /sys/bus/spi/drivers/*; do
       case "$d" in *nt36*|*novatek*|*nvt*) echo spi0.0 > "$d/unbind" 2>/dev/null;; esac
     done
     echo 4 > /sys/class/graphics/fb0/blank
     sleep 1
     sync
     reboot -f
     ```
   - 推测与触摸 IRQ/SPI 线程或面板健康检查工作与关机路径的交互有关（未深入追根因）；面板 health work 在 `fb0/blank=4`（panel disable）时会 `cancel_delayed_work_sync`。
2. **触摸启动时 DDIC display-off**：由面板驱动健康检查自动恢复（每 1 s 轮询 DCS 0x0A 并补发 0x29），恢复窗口约 0.5 s（偶有极短闪黑）。
3. **ADSP 启动导致 USB gadget 掉线**：`sky-adsp` 的分级恢复（UDC → PHY → dwc3-qcom → sky-usb-ncm）需要 10–15 s 完成，期间主机端 USB 会消失（约 6 s 掉、约 18 s 回）。若 ADSP 启动失败/未启，则无此现象。
4. **Wi‑Fi 未关联**：`wpa_supplicant.conf` 留空模板（用户要求）；`wlan0` 已 up，需用户自行填 SSID/密码后重启 `sky-wifi.service` 或重启系统。
5. **无 depmod 元数据**：不要在该 rootfs 上跑 `depmod`（否则 udev 会通过 OF modalias 自动加载 `icnss2`/`wlan_firmware_service`，破坏 `sky-wifi-load.sh` 的顺序）。模块由 loader `insmod`。
6. **不要读 `/sys/kernel/debug/gpio`、`gpioinfo` 等遍历 TLMM 的接口**：会触发 XPU 保护的同步外部 abort（之前 oops 过）。
7. **串口控制台**：`serial-getty@ttyGS0` 自动登录 root（免密码，物理 USB 接触即可 root；安全上按用户要求接受）。SSH 仍只有公钥（root 密码锁定 `root:*`）。
8. **无 RTC**：每次启动时间从 1970 起，靠 `systemd-timesyncd` 校时；journal 持久化在 `/var/log/journal`。
9. **`qcom-battmgr` 未知通知**：ADSP 起后 journal 周期出现 `qcom_battmgr unknown notification 0x50`，无害。
10. **`pmic_glink_altmode` deferred probe**（缺 orientation-switch），不影响充电/电池读取。

---

## 7. 最终产物、校验和与部署状态

目录 `D:\redmi125g\out\sky-debian`：

| 文件 | 大小/时间 | sha256 |
|---|---|---|
| `sky-debian-boot-v4.img` | 41,033,728 B，12-26 19:30 | `7b29ad2ee472968b1382fec209bf681993f2d20f7ee0ca0f460a1d2b1ea9ca5d` |
| `sky-debian-boot-v4-safe.img` | 19:25 | `002a1380b5ab73529da7af13ec9f4db4ebc113171bd22717fe2d69390fd36dec` |
| `sky-debian-boot-v4-nowifi.img` | 19:25 | `cfac08fcde64bcb67e40f10f4b6cb93a7bff28c0396c3c1e08416c3215477a68` |
| `sky-debian-lowbank-boot-v4.img` | 19:25 | `a8e6cc396a5f4e09f44c39907f078a6bcf86f343977b153fbc01fbb65c1b87d1` |
| `sky-debian-rootfs-arm64.tar.zst` | 86,899,372 B，19:30 | `47eda75f70014b23f9bfebfe915a5029901c951b31c1a43356b3097098b3b71f` |
| `sky-debian-initramfs.cpio.gz` | 1,349,073 B | `d1d9e258275a268d4a24f0a1e819941c227cc8f682ee430fdac2e38f367c69e9` |

`out/sky/wifi/`（vermagic `7.3.0-sky SMP preempt aarch64`，AArch64）：

| 文件 | sha256 |
|---|---|
| `wlan.ko` | `2c0c62cbae2ab4353b9c59e3b0d24af89ad9e142bd99f06c3c9bc559350971cb` |
| `icnss2.ko` | `96c38bc2a836ee572593ea24e39fc9c07fd8ea6145ed1307c585513583815e7c` |
| `wlan_firmware_service.ko` | `c33f784747e61c898053d6afbeb6a7bbb1b5f214e93691a883f745d3d199b112` |
| `cnss_utils.ko` | `669bd1cafa4ba63580b014bcdf6599d4c2da94291c4d6c33eb1318f1b6deede8` |

设备侧部署状态：

- `/dev/sda21` 上的 `skyroot` = 最终 rootfs（19:30 构建、`47eda75f…`），旧目录保留为 `skyroot.old-20261226-170408`、`-171620`、`-173412`、`-180055`、`-191802`、`-192431`、`-193034` 等。
- `nvme`/UFS 根分区挂载路径：`/mnt/part/skyroot`（`/dev/sda21`）。内核 + initramfs 在临时启动的 boot 镜像里（未刷写）。
- 设备固件源 `D:\redmi125g\firmware\`（23 MB，60 个文件，含 `SHA256SUMS`，已 gitignore）。
- 备份：`D:\redmi125g\backup\boot_a-stock-android-20261226-164503.img`、`boot_b-current-20261226-164503.img`（sha256 `9888E195…`）。

---

## 8. 真机验证记录（关键实测）

### 8.1 19:31 / 19:38 完整镜像（内核 `#31`）验证

- 启动：`fastboot boot sky-debian-boot-v4.img`。
- USB 时间线（usbipd 观察）：+5 s gadget 出现（`1d6b:0104`，Shared）→ +6 s 消失（ADSP 启动）→ **+18 s 重新出现并稳定**；`usbipd attach` + DHCP → SSH 正常。
- `systemctl is-active`：`sky-adsp`、`sky-wifi`、`sky-usb-ncm`、`ssh.socket`、`serial-getty@ttyGS0`、`systemd-timesyncd` 全部 `active`；`systemctl --failed` 为空。
- 内核日志：`[4.015] remoteproc remoteproc0: remote processor adsp is now up`；`[16.117] nt36xxx-ml spi0.0: Touch IC fw loaded ok`；`[16.609] sky-m19: DDIC display bit cleared (pm=98), display on ret=0`（仅一次）；`[43.464] icnss2: WLAN FW is ready: 0x487`；`[43.950] wlan: Loading driver v2.0.9.17N +PANIC_ON_BUG`。
- `sky-adsp.log`：
  ```
  sky-adsp: start requested, state=running
  sky-adsp: ADSP is running
  sky-adsp: usb: state before recovery=default
  sky-adsp: usb: after UDC rebind state=default
  sky-adsp: usb: unbinding HS PHY
  sky-adsp: usb: after PHY rebind state=not attached
  sky-adsp: usb: unbinding dwc3-qcom
  sky-adsp: usb: after dwc3 rebind state=not attached udc=a600000.usb
  sky-adsp: usb: sky-usb-ncm restarted, final state=configured
  ```
- `sky-wifi-load.log`：`wpss remoteproc running (started on demand)` → `wlan_firmware_service loaded` → `icnss2 loaded` → `WLAN FW is ready: 0x487` → `wlan loaded` → `wlan0 up` → `power_save off` → `done`。
- `lsmod`：`wlan`（8,523,776）、`icnss2`（139,264）、`wlan_firmware_service`（69,632），引用计数 `-2`。
- 网络：`usb0` 192.168.7.1/24；`wlan0` DOWN/NO-CARRIER（未配 SSID，正常）；`p2p0`、`wifi-aware0` 存在。
- 电池/充电（`qcom-battmgr-*`）：`bat`: STATUS=Full、CAPACITY=100、VOLTAGE_NOW≈4.427 V、CURRENT_NOW=0；`usb`: ONLINE=1、VOLTAGE_NOW=5.22 V、CURRENT_NOW=210–265 mA；`wls` 存在。
- UDC：`/sys/class/udc/a600000.usb/state` = `configured`；remoteproc：`adsp: running`、`wpss: running`。
- 串口：`/dev/ttyACM0`（WSL）raw 打开 → `echo ACM_OK_$((1+1))` 输出 `ACM_OK_2` 与 `root@sky:~#`（自动登录 root 生效）；此前未改 `-o` 时 ACM 会显示 `sky login:` 并要 `Password:`。
- 安全重启：串口/SSH 执行 unbind 触摸 + `echo 4 > /sys/class/graphics/fb0/blank` + `sync; reboot -f` → 17–19 s 回到 Android（`adb devices` 出现 `fca0f6c74737 device`）。

### 8.2 冷启动复测（v4 正常版，全程串口日志）

时间：2026-12-26 19:37–19:39（主机时钟）。设备从 Android 出发，`adb reboot bootloader` → `fastboot boot out/sky-debian/sky-debian-boot-v4.img`（`sky-debian-boot-v4.img`，sha256 `7b29ad2e…`，内核 `#31`），全程用 WSL 的 `/dev/ttyACM0`（ttyGS0 串口控制台）抓取原始字节到 `out/tmp/coldboot/serial-20261226-193717.log`，并记录 USB 时间线。证据文件已复制到 `docs/coldboot-20261226/`：`serial.log`、`events.log`、`timeline.log`、`serial-capture.py`、`serial-session.py`。

**USB 枚举时间线（主机 `usbipd list` 每 250 ms 轮询）**

| 时间 | 事件 |
|---|---|
| 19:37:34.735 | `fastboot boot` 发出 |
| t+5.82 s（19:37:40.558） | gadget 首次出现（`4-1 1d6b:0104`，Shared）；立即 `usbipd attach`，但 **attach 失败**（与 ADSP 启动导致的 USB 掉线竞争：1.3 s 后设备消失） |
| t+7.42 s（19:37:42.157） | gadget 消失（ADSP 启动 → USB 掉线，与之前一致） |
| t+19.38 s（19:37:54.110） | gadget **重新出现**（`sky-adsp` 分级恢复：UDC 重绑→HS PHY→dwc3-qcom + UDC → 重启 sky-usb-ncm 完成） |
| t+20.84 s（19:37:55.573） | `usbipd attach` 成功 → WSL `/dev/ttyACM0` 打开，串口日志开始记录（此时内核 ~20 s） |
| t+24.91 s | gadget 稳定，停止轮询 |

说明：ADSP 启动让 USB gadget 在约内核 6 s 到 19 s 之间不存在，所以 ttyGS0 的串口通道在这段时间也物理上断开（内核 16.58 s 的 DDIC 恢复 printk 无法直接经 ACM 捕获，它记录在持久化 journal/dmesg 中，并在串口会话里用 `dmesg | grep` 打印到了串口日志里，见下）；这是普通版（ADSP 开机自启）的必然结果。

**串口日志内容（`docs/coldboot-20261226/serial.log`，节选）**

- ACM 打开后首屏：`sky login: root (automatic login)` → `root@sky:~#`（串口自动登录 root 生效）。
- 在串口 shell 中执行证据打印：
  ```
  root@sky:~# dmesg | grep -E 'remote processor adsp is now up|Touch IC fw loaded ok|DDIC display bit cleared|WLAN FW is ready|wlan: Loading driver'
  [    3.617306] remoteproc remoteproc0: remote processor adsp is now up
  [   16.109268] nt36xxx-ml spi0.0: Touch IC fw loaded ok
  [   16.580781] sky-m19: DDIC display bit cleared (pm=98), display on ret=0
  [   43.111801] icnss2: WLAN FW is ready: 0x487
  ```
  → **冷启动路径上触摸初始化 → DDIC 自动恢复成立**（16.11 s 固件加载，16.58 s 自动补发 0x29）。
- 同一段里 `tail -7 /var/log/sky-adsp.log` 的串口输出：
  ```
  sky-adsp: usb: state before recovery=default
  sky-adsp: usb: after UDC rebind state=default
  sky-adsp: usb: unbinding HS PHY
  sky-adsp: usb: after PHY rebind state=not attached
  sky-adsp: usb: unbinding dwc3-qcom
  sky-adsp: usb: after dwc3 rebind state=not attached udc=a600000.usb
  sky-adsp: usb: sky-usb-ncm restarted, final state=configured
  ```
  → **冷启动路径上 ADSP 启动 → USB 分级恢复 → UDC 重新 `configured` 成立**（主机端 t+19.38 s 重新枚举、attach 成功）。
- 串口实时复测 DDIC 恢复：`echo 1 > /sys/bus/spi/devices/spi0.0/sky_reinit; echo REINIT_SENT` →
  ```
  [   68.546085] nt36xxx-ml spi0.0: Touch IC fw loaded ok
  [   69.414309] sky-m19: DDIC display bit cleared (pm=98), display on ret=0
  ```
  → 串口会话中实时看到：触摸 MCU 再启动 → DDIC display 位被清 → 0.87 s 后面板驱动自动恢复。
- 重启前绕法步骤（全部经串口 shell 执行，输入与输出均在串口日志里）：
  ```
  root@sky:~# for d in /sys/bus/spi/drivers/*; do case "$d" in *nt36*|*novatek*|*nvt*) echo spi0.0 > "$d/unbind" && echo "UNBOUND $d";; esac; done
  UNBOUND /sys/bus/spi/drivers/nt36xxx-ml
  root@sky:~# echo 4 > /sys/class/graphics/fb0/blank && echo FB_BLANK_4_DONE
  FB_BLANK_4_DONE
  root@sky:~# sync; echo ==== REBOOT_PREP_DONE ====
  ==== REBOOT_PREP_DONE ====
  root@sky:~# echo ==== REBOOT_NOW ====
  ==== REBOOT_NOW ====
  root@sky:~# reboot -f
  ```
  随后串口通道消失（`events.log`: `[19:38:51] ACM closed` = 设备重启），主机端 `adb devices` 在约 42 s 后出现 `fca0f6c74737 device`，`sys.boot_completed=1` → **重启 hang 绕法在冷启动路径上成立（无需长按电源键）**。
- 冷启动同轮其它核对（SSH `devcold.sh`，journal/dmesg 持久化）：`sky-adsp`/`sky-wifi`/`sky-usb-ncm`/`ssh.socket`/`serial-getty@ttyGS0`/`systemd-timesyncd` 全部 active、无 failed units；`sky-wifi-load.log` 完整走完（WPSS → wlan_firmware_service → icnss2 → WLAN FW ready 0x487 → wlan → wlan0 up → power_save off）；`/sys/class/udc/a600000.usb/state = configured`；`usb0` 192.168.7.1/24；`wlan0` 存在（未配 SSID → DOWN/NO-CARRIER，符合留空模板预期）；`wlan: Loading driver v2.0.9.17N +PANIC_ON_BUG`（43.54 s）。

结论：**v4 正常版冷启动**下，触摸后 DDIC 自动恢复、ADSP 后 USB 掉线→分级恢复→重新枚举、以及「unbind 触摸 + `fb0/blank=4` + `reboot -f`」的安全重启绕法全部成立。

---

## 9. 复现 / 构建 / 部署命令

```powershell
# 内核增量构建 + initramfs + 4G boot 镜像（WSL 内，缓存树复用）
wsl -d debian-trixie -- bash /mnt/d/redmi125g/tools/build-sky-debian.sh --initramfs-only --boot-image
# 低地址回退镜像
wsl -d debian-trixie -- bash /mnt/d/redmi125g/tools/build-sky-debian.sh --initramfs-only --boot-image --m1-compatible
# 全量 rootfs（带 SSH 公钥）+ boot 镜像（缓存 base 后很快）
wsl -d debian-trixie -- bash /mnt/d/redmi125g/tools/build-sky-debian.sh --authorized-key /mnt/c/Users/orange/.ssh/id_ed25519.pub --boot-image
# masked 调试变体
wsl -d debian-trixie -- bash /mnt/d/redmi125g/out/tmp/make-masked-images.sh
# 只重编/导出 WLAN 模块（不碰 Image/DTB）
wsl -d debian-trixie -- bash /mnt/d/redmi125g/tools/build-sky.sh --modules-only
```

```powershell
# 临时启动（不刷写 boot 分区）
adb reboot bootloader
fastboot boot D:\redmi125g\out\sky-debian\sky-debian-boot-v4.img
# USB 接入 WSL + DHCP + SSH
usbipd attach --wsl debian-trixie --busid 4-1
wsl -d debian-trixie -- bash /mnt/d/redmi125g/out/tmp/wsl-dhcp.sh
wsl -d debian-trixie -- bash /mnt/d/redmi125g/out/tmp/ssh-dev.sh /mnt/d/redmi125g/out/tmp/devfinal_clean.sh
# 部署 rootfs（设备在 Linux 且 SSH 可用时）
wsl -d debian-trixie -- bash /mnt/d/redmi125g/out/tmp/deploy-rootfs.sh
```

辅助脚本都在 `out/tmp/`：`wsl-dhcp.sh`、`ssh-dev.sh`、`deploy-rootfs.sh`、`make-masked-images.sh`、`acm-test*.py`、`dev*.sh`（诊断/验证）、`serial-capture.py`、`serial-send.py` 等。

---

## 10. git 状态（未提交）

已修改（tracked）：
- `.gitignore`（+ `firmware/`、`backup/`）
- `kernel/README.md`（WSL 构建章节）
- `kernel/drivers/panel/panel-xiaomi-m19.c`（DDIC 健康检查）
- `kernel/patches/0003-dpu-dsc-sm4450-output-buffer-size.patch`（补丁上下文）
- `tools/install-rootfs.sh`（排除 `./debian`）

未跟踪（untracked，建议后续决定是否入库）：
- `docs/debian-bringup.zh.md`、`docs/handoff-debian-sky.zh.md`、`docs/debian-sky-changes-summary.zh.md`、`docs/coldboot-20261226/`
- `dts/sky-wifi-snapshot-4g.patch`
- `initramfs/debian/{init,rescue,switch-root.c}`
- `kernel/patches-build/{0001-rocknix-linux-7.3.patch,0002-wire-sky-drivers.patch}`（构建中间产物，可能应 gitignore 而非入库）
- `rootfs/debian/**`（服务/脚本/配置）
- `tools/build-sky.sh`、`tools/build-sky-debian.sh`

（`out/`、`firmware/`、`backup/` 已在 `.gitignore` 或已被忽略，不入库。）
