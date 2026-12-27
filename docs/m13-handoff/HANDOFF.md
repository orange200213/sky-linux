# M13（电源与稳定性）交接 / 现状

日期：2026-12-27。关联文档：`docs/m13-handoff/PLAN.md`（范围）、
`docs/m13-handoff/NOTES-2026-12-27-wdt-pstore-reboot.md`（看门狗 / pstore / reboot 调查）、
`tools/m13-power-monitor.sh`、`docs/m13-handoff/logs/`。

## 已验证 ✅

1. **功耗基线（放电四点）**：空载 1.80 W、桌面空闲 1.82 W、`vkmark --run-forever` 2.77 W、
   `glmark2-es2` 2.89 W；温度正常无降频（日志 `logs/20261227-1438-*`、`-1441-*`）。
   读数口径：放电时 `battery voltage_now × current_now`（带符号）；`power_now` 不可用。
2. **pstore / ramoops**：2 MiB 已注册；`systemd-pstore.service` 把 `/sys/fs/pstore/*` 归档到
   `/var/lib/systemd/pstore/`；曾抓到一次 panic 现场（`logs/20261227-1558-pstore-panic-wdtboot.txt`）。
3. **硬件看门狗不可用**：SM4450 APSS WDT 归 Gunyah hypervisor，Linux 一读 0x17410000 就
   synchronous external abort → panic。已回退（无 DT 节点、无 `CONFIG_QCOM_WDT`）。
   自动恢复目前靠 `panic=15`（已验证有效）。
4. **`reboot -f` / 正常重启**：`device_shutdown` 全程走完（`logs/20261227-1501-pstore-panic.txt`）。
5. **`systemctl reboot` 卡死已解决**：禁用 ttyGS0/ACM 串口控制台（initramfs gadget 只留 NCM、
   去掉 `console=ttyGS0`、mask `serial-getty@ttyGS0.service`、删 autologin override）后：
   0.5 s 网络停、系统关机阶段 1.67 s、34 s 到 Android adb；无 timeout/卡住 job
   （`logs/20261227-1602-*`、`20261227-1605-shutdown-span.txt`）。
6. **suspend/resume（s2idle）**：`echo s2idle > /sys/power/mem_sleep; echo mem > /sys/power/state`
   成功（`suspend_stats success=1 fail=0`），**电源键唤醒成功**；唤醒后 WiFi 自动重连、
   蓝牙 hci0 仍 UP、声卡/触摸/显示正常（`logs/20261227-1618-s2idle-pwrkey-wake.txt`）。
   修复过程：
   - `kernel/patches-build/extra/0016-bt-qca-skip-ibs-suspend-for-wcn3950.patch`：
     WCN3950 的 IBS 永久禁用，`qca_suspend()` 却把 `QCA_IBS_DISABLED` 当“固件下载中”等 3 s 超时 →
     `-ETIMEDOUT` → 整个 suspend 失败。改为 WCN3950 直接返回 0。
   - `CONFIG_POWER_RESET_QCOM_PON=y`（原为 `=m` 没进 rootfs → `qcom-pon` 不 probe →
     `pwrkey/resin` 子设备不创建 → 电源键不是输入设备/唤醒源）；DTS `&pon_pwrkey { wakeup-source; }`。
     → `pmic_pwrkey`（KEY_POWER，wakeup=enabled）与 `pmic_resin`（KEY_VOLUMEDOWN）出现。
7. **`sky-reboot-fastboot`**（`systemctl --reboot-argument=bootloader reboot`）：8 s 进 fastboot ✅。

## 待办 / 未完全验证 ⚠

- **deep 挂起（`mem_sleep=deep`）**：拔掉 USB 线时 `dwc3-qcom a600000.usb: dwc3_qcom_pm_suspend
  返回 -11`（`dwc3_gadget_suspend`→`dwc3_gadget_run_stop(false)` 等 DEVCTRLHLT 超时 → `-EAGAIN`）
  → suspend 失败（`logs/20261227-1620-deep-attempt.txt`）。
  已加 rootfs 睡眠钩子 `/usr/lib/systemd/system-sleep/sky-usb-gadget`：suspend 前解绑 UDC，
  resume 后重新绑定 UDC 并重启 `sky-usb-ncm.service`。**新 rootfs 已部署、钩子已就位（755），
  但 deep 挂起 + 钩子还没实测**（下一步：拔线 → `systemctl suspend`（先 `echo deep > mem_sleep`）
  → 电源键唤醒 → 看 `suspend_stats` 与 `dmesg`）。
- **deep 耗电测量**：待 deep 可用后，用 `charge_counter`(µAh) + 电压在 60–120 s 挂起前后差值估算 mW。
- **软件看门狗**：`CONFIG_DETECT_HUNG_TASK` / `SOFTLOCKUP_DETECTOR` 等目前**没开**（可选：
  开 `hung_task`/`softlockup` + `*_panic=1` 配合 `panic=15` 做卡死自动重启；`HARDLOCKUP` 在 arm64
  需 pseudo-NMI/SDEI，未开）。
- **长时间稳定性 soak**：30–60 分钟混合负载（vkmark + 音频 + WiFi + BT 扫描）还没跑。
- **CPU/GPU DVFS 余项**：devfreq `Couldn't update frequency transition information` 提示等小告警。
- `sky-reboot-android` / `sky-reboot-fastboot` 里旧的「unbind 触摸 + blank fb」绕法仍保留（可日后删）。

## 备注：与桌面环境 (DE) 的关系

- 上面这些（suspend/resume、电源键唤醒、关机/重启）都是 **内核 / systemd / 输入层**的行为，与 XFCE 无关。
- 唯一与 DE 有关的是：按电源键唤醒后屏幕上出现 XFCE 的**关机/注销菜单**——那是 `xfce4-power-manager`
  收到 KEY_POWER 的标准桌面行为。以后如果换 **Wayland 移动桌面**（Phosh / Plasma Mobile 等），
  KEY_POWER 的处理和锁屏/挂起策略会由对应的 compositor/会话管理接管，体验更接近手机。
- Wayland DE 移植**已搁置**（先做 M14 视频解码）。
