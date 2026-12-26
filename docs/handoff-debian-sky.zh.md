# sky 真机启动与调试交接

## 可用基线

- 手机是 Redmi 12 5G（SM4450，Android ADB 识别为 `river_jp`），原厂版本 `V816.0.13.0.UMWJPXM`，测试时槽位为 `a`。
- 真机已用 `fastboot boot` 临时启动 [低地址内存版](../out/sky-debian/sky-debian-lowbank-boot-v4.img)。SSH 回读为 `7.3.0-sky aarch64`、Debian 13、PID 1 为 systemd、根挂载为 `/dev/sda21[/skyroot] ext4`。所有真机测试均未刷写启动分区。
- `linuxroot` 是 GPT 标签，对应 `/dev/sda21`。Android `userdata` 仍对应 `/dev/sda20`。救援模式从 ACM 进入后，已用 ext4 的 `ro,noload` 只读挂载 `sda21`，确认 `skyroot/etc/sky-debian` 和 systemd 可执行文件存在。
- 真机 NCM 的手机地址为 `192.168.7.1/24`，WSL 通过 DHCP 拿到 `192.168.7.47`。Windows 的 ACM 可用，NCM 报 Code 28。USB/IP 已共享 `1d6b:0104`，测试时总线为 `4-1`，重插后以 `usbipd list` 为准。设备处于 `Shared` 时须重新执行 `usbipd attach --wsl --busid <busid>`，并确认 WSL 网卡已拿到地址。
- 真机已验证 ACM 救援、公钥 SSH 和切根。本阶段未启用 Wi‑Fi。启动、部署和 USB 登录流程见 [Debian 调试文档](debian-bringup.zh.md)。

## 内核缓存

WSL 发行版为 `debian-trixie`，VHDX 位于 `D:\wsl\ext4.vhdx`。内核构建树约 2.7 GiB，源码缓存约 620 MiB，位于：

```text
/root/sky-build/linux-7.3-2d2255712702
/root/sky-build/downloads
/root/sky-debian
```

构建树包含 `.config`、`vmlinux`、`Module.symvers` 和编译中间文件。当前内核配置内嵌 `/mnt/d/redmi125g/out/sky-debian/sky-debian-initramfs.cpio.gz`。日常重编保持默认 `SKY_BUILD_DIR`，并保留 `--m1-compatible`：

```powershell
wsl -d debian-trixie -- bash /mnt/d/redmi125g/tools/build-sky-debian.sh --initramfs-only --boot-image --m1-compatible
```

该命令只重建用于启动的文件。需要重做 Debian 根文件系统时，用 `--authorized-key /mnt/c/Users/orange/.ssh/id_ed25519.pub` 替代 `--initramfs-only`。部署时选择 `sky-debian-lowbank-boot-v4.img`。

已将同一 initramfs 交给 `tools/build-sky.sh --kernel-only` 做增量验证，输出导向独立目录。验证期间没有编译或链接动作，导出的 `Image` 与 `Module.symvers` 和交付版本逐字节一致。日志位于 WSL 的 `/root/sky-debian/cache-check.q7YHBD/verify.log`。

## 启动标记与观测

原仓库的 M1 标记补丁从 `mm_core_init()` 返回后开始画色块。以下为本次在其前面加的检查点，以及使用相同内核切换内存描述的对照。诊断镜像在 `out/sky-debian/diagnostic/`。 [M1 记录](https://github.com/orange200213/sky-linux/blob/main/docs/m1-mainline-kernel-boot.md) · [原始色块补丁](https://github.com/orange200213/sky-linux/blob/main/kernel/patches-debug/0001-init-main-framebuffer-progress-markers.patch)

| 镜像 | 标记顺序 | 真机观测 |
| --- | --- | --- |
| `sky-debian-fb-rescue-v4.img` | 保留 ABL framebuffer，停用 MDSS，强制进入救援 | shim 输出 `LINUX jumping`，未枚举 Linux USB。照片显示 EL1、MMU 关闭，Image 加载到 `0xc0000000`，DTB 到 `0xc2a00000`。 |
| `sky-debian-entry-probe-v4.img` | 红：进入 `primary_entry`；绿：`__pi_create_init_idmap()` 返回；蓝：`__cpu_setup()` 返回 | 红、绿、蓝全部出现。 |
| `sky-debian-mmu-probe-v4.img` | 白：`__enable_mmu()` 返回；黄：`__pi_early_map_kernel()` 返回；紫：`early_ioremap_init()` 返回；橙：`setup_machine_fdt()` 返回 | 最后标记为橙色。 |
| `sky-debian-setup-probe-v4.img` | 第一排从左到右记录 `dynamic_scs_init`、恢复 DAIF、卸载 idmap、`arm64_memblock_init`、`paging_init`、`bootmem_init`、资源注册、`arm64_rsi_init`、MPIDR 哈希和 `setup_arch` 返回。第二排依次记录 `mm_core_init`、`console_init`、`do_basic_setup` 和 `wait_for_initramfs` 返回。 | 第一排 10 块，第二排 0 块。最早缺失的是 `mm_core_init()` 返回后的标记，尚未定位到单条失败指令。 |
| `sky-debian-lowbank-probe-v4.img` | 沿用上一镜像的内核，只把 DTB 的 RAM 描述改为 M1 的 `0x80000000 + 0x68e00000` | 出现 Linux 日志并枚举 ACM/NCM，成功进入救援。 |

已交付的低地址内存版保留启动器 framebuffer，约有 1.13 GiB 的 Linux 可用内存。高地址内存段的具体故障尚未查明。诊断用的临时代码已经从内核缓存源码中恢复。

## 接手续调

使用低地址内存版作为可回退的真机基线。若下一步走 Wi‑Fi，按仓库记录验证 WPSS、`wlan_firmware_service`、`icnss2` 和 `wlan` 的顺序，固件与模块和本次启动的内核配套。若下一步是蓝牙、摄像头或传感器，先通过 SSH 记录对应的设备树节点、固件加载信息和 `journalctl -k -b`，在当前 USB 通道上做单项对照。

---

## 2026-12-26 晚 当前状态（用户暂时离开时的存档）

### 设备状态

- **设备当前在 Android 中**（19:40 左右通过下面的“安全重启”流程回到 Android，ADB 正常；boot 分区未刷写）。
- **重启 hang 的规律与绕法**（19:05 之后多次实测）：只要触摸驱动 IRQ 活跃（正常运行）或面板 DDIC 健康检查在工作，直接 `reboot -f` 会卡住（USB/ADB 全消失，只能长按电源键 10–15 秒）。**先 `echo spi0.0 > /sys/bus/spi/drivers/nt36xxx-ml/unbind`，再 `echo 4 > /sys/class/graphics/fb0/blank`，等 1 秒后 `sync; reboot -f`**，就能在 17–19 秒内正常回到 Android（多次验证成功）。
- `boot_a` / `boot_b` 仍为原厂 Android，**未刷写**；备份在 `D:\redmi125g\backup\boot_a-stock-android-20261226-164503.img`、`boot_b-current-20261226-164503.img`（sha256 `9888E195…`）。用户要求：**只 `fastboot boot` 临时验证，不刷写 boot 分区**。
- `/dev/sda21` 的 `skyroot` 已更新为最新 Debian rootfs（18:00 构建，tar sha256 `bfe6f54cb00ae1f7…`）；旧目录保留为 `skyroot.old-20261226-170408`、`-171620`、`-173412`、`-180055` 等。
- 内核缓存 `/root/sky-build/linux-7.3-2d2255712702`（约 2.7 GiB）完整保留，所有内核改动均为增量编译（只重编改动的对象 + 链接）。**不要全量重编或删除缓存**。

### 已解决 / 已完成

1. **4GB 多段内存**：`dts/sky-wifi-snapshot-4g.patch` 原先只有 4 段且 `0x8_40000000` 段与 `0x8_7cd00000` 段重叠（还漏了 `0x8_00000000` 段）。已按真机 Android `/proc/device-tree/memory/reg` 改成 5 段：
   `0x80000000+0x68e00000`、`0xf1300000+0xed00000`、`0x8_00000000+0x3fe00000`、`0x8_40000000+0x3c700000`、`0x8_7cd00000+0x1e00000`。
   真机启动后 `MemTotal` = 3382888 kB（约 3.3 GB），`systemd`、USB NCM/SSH、触摸驱动 probe、显示都能起来。
2. **wlan.ko 编译状态**：`tools/build-sky.sh --modules-only` 对缓存内核树增量验证通过（只跑 MODPOST，未重编模块）。4 个模块为 AArch64，`vermagic = 7.3.0-sky SMP preempt aarch64`，`wlan.ko depends icnss2`、`icnss2 depends wlan_firmware_service`，所有未定义符号都在内核 `Module.symvers`（sha256 `2616bf43…`，与 `out/sky-debian/kernel/Module.symvers` 相同）或彼此导出中。产物在 `out/sky/wifi/`。
3. **内核配置与 DTB 增量修正**：
   - `tools/build-sky.sh` 打开 `CONFIG_BATTERY_QCOM_BATTMGR=y`（原来缺 M6 电源驱动）并增加 `--modules-only`。
   - `dts/sky-wifi-snapshot-4g.patch` 增加 `vreg_panel_1p8` 的 `regulator-always-on`（修掉 31.7 秒的 `vreg_panel_1p8: disabling`）与 4GB 内存修正。
   - initramfs 内放 `/lib/firmware/novatek/nt36672c.bin`（选中触控驱动在 probe 时同步 `request_firmware`，必须在 initramfs 里）。FW 来自本机 `/vendor/firmware/novatek_ts_fw.bin`，sha256 `87dba28e…`（FW 0x18）已校验。
4. **rootfs 集成**（`rootfs/debian/` + `tools/build-sky-debian.sh`，已部署到 `/dev/sda21`）：
   - 固件：`/lib/firmware/qcom/sm4450/xiaomi-sky/{adsp.mdt,adsp.b00..b39,b41,wpss.mdt,wpss.mbn,wpss.b00..b08,b10}`、`/lib/firmware/adrastea/{regdb.bin,bdwlant_jp.bin,bdwlant_cn.bin}`、`/lib/firmware/wlan/qca_cld/WCNSS_qcom_cfg.ini`、`/lib/firmware/novatek/nt36672c.bin`。本机 `D:\redmi125g\firmware\`（已加入 `.gitignore`，不入库；`SHA256SUMS` 在目录里）。ADSP/wpss 来自设备 `/vendor/firmware_mnt/image/`，校验值与文档一致。
   - 模块：`/lib/modules/7.3.0-sky/extra/*.ko`。**刻意不生成 `modules.dep`/`modules.alias`**：有 `modules.alias` 时 udev 会经 `qcom,icnss` OF modalias 在 3 秒左右自动加载 `icnss2`+`wlan_firmware_service`，导致 `sky-wifi-load.sh` 误判“已加载”而跳过 `wlan.ko`；现在由 loader 用 `insmod` 按顺序加载。
   - 新软件包：`wpasupplicant`、`iw`、`rfkill`、`systemd-timesyncd`（旧 base 缓存保留，新包集用 `base-<hash>` 目录）。
   - 新服务：`sky-adsp.service`（启动 ADSP；支持 `sky.noadsp=1`；日志 `/var/log/sky-adsp.log`；启动后重绑 UDC 并重启 `sky-usb-ncm`）、`sky-wifi.service`（20 s 后启动，含 in-progress 标记 + pstore 崩溃跳过保护；支持 `sky.nowifi=1`；日志 `/var/log/sky-wifi-load.log`）、`serial-getty@ttyGS0.service`、`systemd-timesyncd.service`（NTP=ntp.aliyun.com）。`/etc/wpa_supplicant/wpa_supplicant.conf` 按用户要求**留空模板**。
   - 打包脚本 `tools/build-sky-debian.sh` 增加 `--firmware-dir`、`--modules-dir`，检查触控固件 hash、模块 vermagic、AArch64；`--boot-image` 产出 4G 版镜像，`--m1-compatible` 产出低地址内存回退版。

### 产物（`D:\redmi125g\out\sky-debian`）

| 文件 | 说明 | sha256 |
|---|---|---|
| `sky-debian-boot-v4.img` | 最终 4G 正常版（19:30 构建，干净内核 `#31`：触摸调试已移除，含 DDIC 恢复 + `sky-adsp` 分级 USB 恢复 + 串口自动登录 rootfs） | `7b29ad2ee472968b…` |
| `sky-debian-boot-v4-safe.img` | 同一最终内核（19:25 构建）+ `systemd.mask=sky-wifi.service systemd.mask=sky-adsp.service` | `002a1380b5ab7352…` |
| `sky-debian-boot-v4-nowifi.img` | 同上 + `systemd.mask=sky-wifi.service`（仅 ADSP） | `cfac08fcde64bcb6…` |
| `sky-debian-lowbank-boot-v4.img` | 低地址内存回退版（19:25 构建，同一内核） | `a8e6cc396a5f4e09…` |
| `sky-debian-rootfs-arm64.tar.zst` | 最终集成 rootfs（19:30 构建，已部署到 sda21，sha256 `47eda75f70014b23…`；旧目录保留到 `skyroot.old-20261226-193034` 等） | `47eda75f70014b23…` |
| `sky-debian-initramfs.cpio.gz` | 含触控固件的 initramfs | `d1d9e258275a268d…` |

### 正在定位的问题

#### A. 触摸初始化后屏幕黑/灰（最重要）

现象与证据：

- 面板驱动/背光驱动都在（`DRM_MSM=y`、`DRM_PANEL_XIAOMI_M19=y`、`BACKLIGHT_KTD3136=y`）；黑屏后 `drm` 仍为 `enabled/On`、`ktd3136-backlight` brightness=1024、bl_power=0、所有显示相关 regulator 仍开启，无 DSI/panel/regulator 报错，内核存活。
- 触摸驱动在 probe 后 14 s 首次初始化：`sky-step: work start`（约 15.07 s）→ 固件写入 → `sky-fwinfo`（约 15.77 s）→ 写 `BOOT_RDY` 让触控 MCU 运行（约 15.75 s）→ `sky-first[0..53]` 轮询 → 16.11 s 首帧 `0x77`。**屏幕在 `BOOT_RDY` 之后约 0.15 s（~15.90 s，`sky-first[21]` 处）黑掉**。
- 实验 A：去掉 `pm_runtime_disable/enable(ts->dev)` → 仍黑（排除 runtime PM）。
- 实验 B：**不写 `BOOT_RDY`**（触控 MCU 留在 bootloader、不运行固件）→ 屏幕一直亮（确认是触控 MCU 运行固件/开始扫描导致显示熄灭，而不是 SPI 轮询本身）。
- 触摸驱动 unbind 后，`echo 4 > /sys/class/graphics/fb0/blank; echo 0 > ...` 完成一次真正的面板 disable/unprepare + prepare/enable，屏幕恢复并**一直保持**；但驱动仍 bound 时，`panel_enabled` 会按原厂逻辑 40 ms 后重刷触摸固件 → MCU 再启动 → 立刻又黑。
- 已在黑屏状态读 KTD3136 背光芯片寄存器（`i2cget -f -y 1 0x36 <reg>`，基线亮屏与黑屏**完全一致**：`0x02=0xc9`、`0x06=0x9b`、`0x08=0x13`、`0x09=0x5f`），重写 `brightness=1024` 也无效 → **背光芯片没有被复位**，问题在面板 DDIC/DSI 本身（黑屏后 DRM 仍 `enabled/On`、`fb0/blank=4` 为常态、`gpioinfo` 显示 gpio92 panel reset、gpio97 regulator-panel-1p8、gpio6 背光 enable 均为 output）。
- 从黑屏状态 `reboot -f` 会卡死（见上），从亮屏 Test B 状态重启正常，进一步提示黑屏后 DDIC 处于异常/不可响应状态。
- 已在面板驱动加入 `sky_dcs` 只读 sysfs 调试属性（读取 DCS 0x04 id、0x0A power mode、0xC0），编进 18:33/18:36 的镜像；下次黑屏后 `cat` 它即可区分：若返回 `pm=9c` 且读成功 → DDIC 仍正常、是 DPU/DSI 视频流被停；若读失败或 power mode 异常 → DDIC 被复位。
- 怀疑：面板/触控共用 1.8 V 轨（`vreg_panel_1p8`，gpio97，父 `vreg_l21b_1p8`，均为 always-on/HPM 1800 mV）在触控 MCU 启动瞬间掉压导致 DDIC 复位；与 2026-11-06 已验证镜像的差异尚未查明（那份镜像屏幕不会黑）。

下一步实验（用户回来后）：

1. 用**正常触摸**的镜像（`sky-debian-boot-v4-safe.img`，18:36，含 `sky_dcs`）启动，等 ~16 s 黑屏后 SSH 进去：
   - `find /sys -name sky_dcs` 找到面板 DSI 设备的属性并 `cat` 它：看 DDIC 是否响应、power mode 是多少；
   - 若 DDIC 可读且 `pm=9c`：说明是 DPU/DSI 视频流被停（查 DPU/DSI 中断、DPU 寄存器/时钟、ICC 等）；若不可读/power mode 异常：DDIC 被复位（供电或 reset）。
2. 若确认是触控 MCU 启动瞬间的复位：候选修法是让触摸驱动在首次固件下载完成后**不触发触摸重刷地**重新初始化面板（例如改 `panel_enabled/panel_disabling` 的 SUSPEND/重刷逻辑，配合一次 DRM modeset 或直接调用面板复位序列），或在 DTS/供电上找差异化原因（对比 2026-11-06 已验证镜像的 DTB/config）。
3. 临时可用回退：安全模式镜像（mask 两个服务且触摸 unbind 后屏幕正常）或禁用触摸。

触摸驱动当前 `kernel/drivers/touchscreen/nt36xxx/nt36xxx_core.c` 带调试日志（`sky-step:` / `sky-first` / 每轮 `sky-state`），恢复干净版本：`git checkout -- kernel/drivers/touchscreen/nt36xxx/nt36xxx_core.c`；调试 diff 副本在 `out/tmp/touch-instr.patch`。

#### B. 启动 ADSP 后 USB 从主机消失

- 在安全模式下手动 `echo start > /sys/class/remoteproc/remoteproc0/state`：ADSP 起来（`remote processor adsp is now up`、`PDR msm/adsp/charger_pd`、`qcom_battmgr` 出现）后约 1.6 s，`/dev/ttyGS0` 被 deactivate，主机端 USB 设备消失；内核本身继续运行（journal 可写到 300 s）。与 `wlan.ko` 无关（屏蔽 `sky-wifi` 也复现）。
- `sky-adsp` 里已加“ADSP 起来后 3 s 重绑 UDC + 重启 sky-usb-ncm”，旧 rootfs（udev 自动加载 icnss2）下日志显示“USB gadget rebound to a600000.usb”且命令返回成功，但主机仍未看到设备；之后把 rootfs 改成不生成 depmod 元数据并重新部署，**还没有用该新 rootfs 重测** `sky-debian-boot-v4-nowifi.img`。
- 下一步：用新 rootfs 启动 `sky-debian-boot-v4-nowifi.img`（ADSP 启用、WiFi 屏蔽），看 USB 是否仍掉；若仍掉：
  - 试更彻底的重置（`echo a600000.usb > /sys/bus/platform/drivers/dwc3-qcom/unbind` → 绑定回去 → 重绑 UDC）；
  - 对比 ADSP 启动后 `pmic_glink` / `qcom_battmgr` / ADSP 充电固件是否改了 USB/Type-C 状态（`cat /sys/class/power_supply/*/uevent`、`typec` class）；
  - 若根因在 ADSP 充电固件与 mainline 交互，临时让 `sky-adsp.service` 不默认启用（rootfs 里仍带固件/服务，用户可手动 `systemctl start sky-adsp` 或在 cmdline 去掉 mask 测试），保证默认启动时 USB/SSH 可用。

### 复现/继续用到的命令

```powershell
# 临时启动安全镜像（不刷写）
adb reboot bootloader
fastboot boot D:\redmi125g\out\sky-debian\sky-debian-boot-v4-safe.img
usbipd attach --wsl debian-trixie --busid 4-1
wsl -d debian-trixie -- bash /mnt/d/redmi125g/out/tmp/wsl-dhcp.sh
wsl -d debian-trixie -- bash /mnt/d/redmi125g/out/tmp/ssh-dev.sh /mnt/d/redmi125g/out/tmp/devtimeline.sh

# 离线重建（WSL，全部增量，勿删缓存）
wsl -d debian-trixie -- bash /mnt/d/redmi125g/tools/build-sky-debian.sh --initramfs-only --boot-image
wsl -d debian-trixie -- bash /mnt/d/redmi125g/out/tmp/make-masked-images.sh
wsl -d debian-trixie -- bash /mnt/d/redmi125g/tools/build-sky-debian.sh --authorized-key /mnt/c/Users/orange/.ssh/id_ed25519.pub --boot-image
wsl -d debian-trixie -- bash /mnt/d/redmi125g/out/tmp/deploy-rootfs.sh     # 设备在 Linux 且 SSH 可用时部署 rootfs
```

辅助脚本都在 `out/tmp/`（`ssh-dev.sh`、`deploy-rootfs.sh`、`wsl-dhcp.sh`、`make-masked-images.sh`、`verify-*.sh` 等）。注意：**不要读 `/sys/kernel/debug/gpio`**（TLMM XPU 保护寄存器会触发 synchronous external abort，之前在 boot -2 触发过一次 oops）；也不要在 ADSP 未起时依赖 `qcom_battmgr`。

---

## 2026-12-26 19:40 最终结果（上面的“下一步实验”已全部完成）

### A. 触摸后黑屏：根因已确认并修复

- 用面板驱动的 `sky_dcs` 调试读回确认：黑屏时 DDIC **没有复位**（`id=[c0 11 00]`、`C0=03` 原样），但 DCS 0x0A 电源模式从 `0x9c` 变成 `0x98` —— 即 MIPI DCS 的 **DISPLAY 位（bit2, 0x04）被清零**（display off），而 DPU/DSI 视频流和背光芯片 KTD3136 都正常（KTD 寄存器亮/黑完全一致）。
- 通过 `sky_dcs_on` 调试属性手动补发一次 DCS 0x29（Display On）：模式回到 `0x9c`，屏幕立即恢复；之后触摸 MCU 继续运行也不会再掉。
- **最终修复**（`kernel/drivers/panel/panel-xiaomi-m19.c`）：面板驱动增加 DDIC 健康检查延迟工作 `m19_health_work`（`m19_enable` 成功后每 1 s 读一次 DCS 0x0A；若 DISPLAY 位为 0 就自动重发 `mipi_dsi_dcs_set_display_on()` 并打印 `sky-m19: DDIC display bit cleared (pm=98), display on ret=0`；`m19_disable`/`m19_unprepare` 时 `cancel_delayed_work_sync`）。工作用 `devm_delayed_work_autocancel` 管理，触摸驱动的调试日志与面板的 `sky_dcs*` 调试属性已全部移除（最终 `#31` 内核）。
- 实测：每次启动触摸 MCU 运行后约 0.45–0.6 s 自动恢复（日志只有一条 `DDIC display bit cleared`），屏幕保持亮着；之后不会再触发。

### B. ADSP 启动后 USB 消失：绕法已找到并集成

- 原因链：ADSP 启动 → 约 1.5 s 后 USB gadget 掉回 `default`/`not attached`（主机端设备消失）；单纯重绑 UDC 无效。
- **修复**（`rootfs/debian/usr/local/sbin/sky-adsp` 的 `rebind_usb()`）：ADSP running 后依次尝试并记录 `/sys/class/udc/a600000.usb/state`：
  1. UDC 解绑/重绑（失败，仍 `default`）；
  2. 重绑 HS PHY（`qcom-snps-hs-femto-v2-phy` 的 `88e3000.phy` unbind/bind → `not attached`）；
  3. 重绑 `dwc3-qcom`（`a600000.usb` unbind/bind）+ 重新写入 configfs UDC → 恢复；
  4. 重启 `sky-usb-ncm.service`（udhcpd）。
  最终状态 `configured`，主机重新枚举、SSH 正常（实测约启动后 13–18 s USB 恢复，`sky-adsp.log` 有每步状态）。
- 同时验证了 `qcom_battmgr`：ADSP 起来后电池/充电正常（`qcom-battmgr-bat`: STATUS=Full、CAPACITY=100；`qcom-battmgr-usb`: ONLINE=1、5.2 V / 210–265 mA），`qcom-battmgr-wls` 也在。

### C. 串口（ACM / COM3）控制台

- 设备端 `serial-getty@ttyGS0.service` 运行 agetty；WSL 侧为 `/dev/ttyACM0`，Windows 侧不 attach usbipd 时为 COM3。
- 按用户选择配置为**串口自动登录 root（免密码）**：`rootfs/debian/etc/systemd/system/serial-getty@ttyGS0.service.d/10-sky-autologin.conf`
  ```
  [Service]
  ExecStart=
  ExecStart=-/sbin/agetty --noreset --noclear --autologin root --keep-baud 115200,57600,38400,9600 - ${TERM}
  ```
  注意不能保留 Debian 原版 `-o '-- \\u'`，否则 `--autologin` 不生效反而问密码。
- 实测：WSL 打开 `/dev/ttyACM0` 发命令得到 `root@sky:~#` 与 `ACM_OK_2`。SSH 仍只允许公钥（`/root/.ssh/authorized_keys`），root 密码保持锁定。

### 最终验证（真机 `fastboot boot out/sky-debian/sky-debian-boot-v4.img`，内核 `7.3.0-sky #31`）

- 启动流程：gadget 约 5 s 出现 → ADSP 启动（4.0 s `remote processor adsp is now up`）→ 6 s 左右 USB 掉 → 分级重绑 → 约 18 s USB 恢复并一直稳定；SSH 可用。
- `systemctl is-active`：`sky-adsp`、`sky-wifi`、`sky-usb-ncm`、`ssh.socket`、`serial-getty@ttyGS0`、`systemd-timesyncd` 全部 active；`systemctl --failed` 为空。
- 触摸：16.12 s `Touch IC fw loaded ok`，16.61 s DDIC 自动恢复，屏幕保持正常。
- Wi-Fi：`sky-wifi-load.log` 显示 WPSS running → `wlan_firmware_service` → `icnss2` → `WLAN FW is ready: 0x487` → `wlan` loaded → `wlan0 up`、power_save off；`lsmod` 三个模块（wlan/icnss2/wlan_firmware_service）；`wlan0` 已存在（因 `/etc/wpa_supplicant/wpa_supplicant.conf` 按用户要求留空模板，未配置 SSID，未关联）。
- 触摸驱动 `nt36xxx_core.c` 已用 `git checkout` 还原为干净版本（无 `sky-step`/`sky-first` 调试日志）；最终改动只有面板驱动的 DDIC 健康检查（`git diff kernel/drivers/panel/panel-xiaomi-m19.c` 53 行新增）。
- 设备最后已通过“安全重启”（unbind 触摸 + `fb0/blank=4` + `reboot -f`）回到 Android，boot 分区未刷写。

### 交付产物（`D:\redmi125g\out\sky-debian`）

- `sky-debian-boot-v4.img`（19:30，sha256 `7b29ad2e…`）— 4G 正常版，临时启动用：`fastboot boot D:\redmi125g\out\sky-debian\sky-debian-boot-v4.img`
- `sky-debian-boot-v4-safe.img`（`002a1380…`）/ `sky-debian-boot-v4-nowifi.img`（`cfac08fc…`）— 调试变体
- `sky-debian-lowbank-boot-v4.img`（`a8e6cc39…`）— 低地址内存回退版
- `sky-debian-rootfs-arm64.tar.zst`（`47eda75f…`，已部署到 `/dev/sda21` 的 `skyroot`，旧 rootfs 保留为 `skyroot.old-20261226-*`）
- `sky-debian-initramfs.cpio.gz`（`d1d9e258…`）
- `out/sky/wifi/*.ko`（`wlan.ko` `2c0c62cb…`、`icnss2.ko` `96c38bc2…`、`wlan_firmware_service.ko` `c33f7847…`、`cnss_utils.ko` `669bd1ca…`，vermagic `7.3.0-sky SMP preempt aarch64`）
- 备份：`backup/boot_a-stock-android-20261226-164503.img`、`backup/boot_b-current-20261226-164503.img`（sha256 `9888E195…`，未改动）
- 命令行开关：`sky.noadsp=1` 跳过 ADSP 启动、`sky.nowifi=1` 跳过 Wi-Fi 加载；`sky-debian-boot-v4-safe.img` 是两者都 mask 的版本。
- 工作区未提交改动：`kernel/drivers/panel/panel-xiaomi-m19.c`（DDIC 恢复）、`kernel/README.md`、`.gitignore`、`kernel/patches/0003-*.patch`、`tools/install-rootfs.sh`；未跟踪：`dts/sky-wifi-snapshot-4g.patch`、`initramfs/debian/`、`rootfs/debian/`、`tools/build-sky-debian.sh`、`tools/build-sky.sh`、`docs/debian-bringup.zh.md`、`docs/handoff-debian-sky.zh.md`、`kernel/patches-build/`。

> 2026-12-26 19:39 补充：已用 `sky-debian-boot-v4.img` 做过一次**冷启动复测**（全程抓 ttyGS0/ACM 串口日志，含重启前 unbind 触摸 + `fb0/blank=4` 的输出），确认冷启动路径上「触摸初始化 → DDIC 自动恢复（16.58 s）」「ADSP 启动 → USB 掉线 → 分级恢复 → 重新枚举（t+19.38 s）」「安全重启绕法 → Android 回来（无需长按电源）」全部成立。完整改动清单、原理与冷启动证据见 `docs/debian-sky-changes-summary.zh.md`（证据原始日志在 `docs/coldboot-20261226/`）。
