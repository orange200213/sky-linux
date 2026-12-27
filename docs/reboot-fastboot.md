# 从 Debian 直接重启到 fastboot（不经过 Android）

结论（2026-12-27 在 Redmi 12 5G / SM4450 / Xiaomi ABL 上实测）：

**用 PMK8350 SDAM 的 reboot-reason 里存 0x02（FASTBOOT_MODE）。主线内核自带的
`nvmem-reboot-mode` + `qcom-spmi-sdam` 已经能写它；用户态执行
`systemctl --reboot-argument=bootloader reboot` 即可从 Debian 直接进 fastboot。**

## 走过的弯路（不要用）

* 往 `misc`（`/dev/disk/by-partlabel/misc` = `sda3`）偏移 0 的 BCB 命令字段写
  `bootonce-bootloader`（Android `adb reboot bootloader` 留下的就是这个字符串），
  然后 `reboot -f`：**这台 Xiaomi ABL 不理会**。两次实测（带 `sync`/`oflag=dsync`
  并 drop_caches 回读验证）都回到了 Android：`logs/20261227-1212-bcb-reboot-test.txt`、
  `logs/20261227-1216-bcb-reboot-test2.txt`。
* `reboot -f` / `sky-reboot-android` 只是普通重启（PSCI SYSTEM_RESET），ABL 走正常启动
  → boot_a（Android）。

## 实际机制

* Qualcomm 现代平台把 "reboot reason" 存在 PMIC：这里 PMK8350 的 SDAM2
  （SPMI 0x7100）偏移 `0x48` 的 bitfield（`bits = <1 7>`），
  `0x02` = FASTBOOT_MODE，`0x01` = RECOVERY。
  Linux 里是 nvmem cell：
  `/sys/devices/platform/soc@0/c400000.spmi/spmi-0/0-00/c400000.spmi:pmic@0:nvram@7100/spmi_sdam2/cells/reboot-reason@48,1`
* 主线的 DT 已经有全部节点（`arch/arm64/boot/dts/qcom/pmk8350.dtsi`，我们的 sky DTS
  include 了它）：
  ```dts
  / {
      reboot-mode {
          compatible = "nvmem-reboot-mode";
          nvmem-cells = <&reboot_reason>;
          nvmem-cell-names = "reboot-mode";
          mode-recovery = <0x01>;
          mode-bootloader = <0x02>;
      };
  };
  ...
  pmk8350_sdam_2: nvram@7100 {
      compatible = "qcom,spmi-sdam";
      ...
      reboot_reason: reboot-reason@48 { reg = <0x48 0x1>; bits = <1 7>; };
  };
  ```
* 需要的驱动：`CONFIG_NVMEM_REBOOT_MODE` 与 `CONFIG_NVMEM_SPMI_SDAM`。
  之前它们是 `=m`，而 rootfs 只带了 `wlan.ko`，模块没装 → 驱动没生效。
  现在 `tools/build-sky.sh` 里显式 `--enable` 并加入 verify 列表（builtin `=y`）。
* 用户态触发：`systemctl --reboot-argument=bootloader reboot`
  （systemd 257 支持 `--reboot-argument=ARG`）→ systemd 用
  `reboot(LINUX_REBOOT_CMD_RESTART2, "bootloader")` → `reboot-mode` 的 notifier 匹配
  `mode-bootloader` → 把 `0x02` 写进 nvmem cell（`printk` 里可见 `reboot-mode` 设备
  `/sys/class/reboot-mode/nvmem-reboot-mode/reboot_modes` = `recovery bootloader`）→
  PSCI reset → ABL 读 PMIC reboot reason = FASTBOOT → 直接停在 fastboot。
* ABL 消费后会清掉该值：`fastboot boot <linux.img>` 回到 Debian 后再读 cell 是 `0x00`
  （所以之后 `sky-reboot-android` 普通重启仍然回 Android，不会被粘住）。

## 用法

```sh
# 在 Debian 里（root）：
sky-reboot-fastboot            # = unbind Novatek touch + blank fb + sync + systemctl --reboot-argument=bootloader reboot
# 等 ~30-60 秒（systemd 关机/会话退出），主机上：
fastboot devices               # 应显示 fca0f6c74737 fastboot
fastboot boot out/sky-debian/sky-debian-boot-v4.img
```

脚本：`rootfs/debian/usr/local/sbin/sky-reboot-fastboot`（rootfs 里已有；
旧 rootfs 也可 `ssh ... 'cat > /usr/local/sbin/sky-reboot-fastboot'` 安装）。

## 备注

* `systemd` 实际 stop 序列很快（journal 里从第一条 Stopping 到 Shutting down 不到 1 秒）；
  命令发出到真正 reset 的几十秒是 systemd 计划关机 / logind 会话收尾 / SSH 会话离开的时间。
  期间手机屏幕（fbcon 控制台）因 cmdline 有 `loglevel=7 ignore_loglevel`，会把内核日志全打上去：
  wlan 驱动每 6 秒一条的 `hdd_is_rcpi_applicable: mac addr is different from bssid connected`
  会刷屏（纯属噪声；降低 loglevel 或关掉该 wlan 日志即可，不影响功能）。
* `fastboot reboot bootloader` 在 fastboot 里可再次回到 fastboot；`fastboot reboot` 回 Android。
* 实测记录：`docs/audio-handoff/logs/20261227-1221-reboot-to-fastboot-test.txt`（第一次
  `systemctl --reboot-argument=bootloader` 成功）、`20261227-reboot-mode-check.txt`
  （reboot-mode/reboot_modes/nvmem cell）、`20261227-photo-diag.txt`（console 刷屏确认）。
