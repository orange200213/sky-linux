# M13 现场笔记（2026-12-27 15:0x–15:5x）：看门狗 / pstore / reboot hang

（在转去覆盖 M8/M9 之前做的 M13 调查；改动已回退/保留情况见文末。）

## 1. pstore / ramoops：可用 ✅
* DTS 已有 `ramoops@97700000`（2 MiB：record 0x20000、console 1 MiB、pmsg 0x40000）；开机 dmesg：
  `pstore: Registered ramoops as persistent store backend`、`printk: legacy console [ramoops-1] enabled`、
  `ramoops: using 0x200000@0x97700000`。
* **systemd-pstore.service 会把 `/sys/fs/pstore/*` 移到 `/var/lib/systemd/pstore/`**（所以直接看 `/sys/fs/pstore`
  是空的，要查归档目录）。
* 端到端验证：一次内核 panic（见下）后，`/var/lib/systemd/pstore/console-ramoops-0` 里拿到了 panic 现场日志
  （`Internal error: synchronous external abort ... pc : qcom_wdt_probe ... Kernel panic - not syncing: Attempted
  to kill init!`、`Rebooting in 15 seconds..`），证明 `panic=15` + ramoops console + systemd 归档全通。
  注意：console 记录是环形缓冲，新 boot 的 `loglevel=7 ignore_loglevel` 日志会很快覆盖旧内容 → 记录会有
  字符损坏（见 `logs/20261227-1558-pstore-panic-wdtboot.txt`）；建议以后降 loglevel 或 `pstore.compress=none`。

## 2. 硬件看门狗（APSS WDT @ 0x17410000）：Linux 不能碰 ❌
* 照原厂 DT（`qcom,wdt@17410000`）加了个 `compatible = "qcom,kpss-wdt"` 节点 + `CONFIG_QCOM_WDT=y`，
  开机在 `qcom_wdt_probe+0x35c` 触发 **synchronous external abort**（第一次 MMIO 读就总线错误）→ panic。
* 这与上游 2026-11 的 sm8750/sm8650 情形一致：**APSS watchdog 归 hypervisor 所有**，Linux 节点要标
  `status = "reserved"`（我们直接不加节点）。→ 结论：主线拿不到硬件 watchdog，掉 0x17410000 方案。
  已回退：DTS 节点、`--enable QCOM_WDT` 都删了（`kernel/patches-build/extra/` 里也没有相关补丁）。
* 备选软方案（未做）：开 `CONFIG_DETECT_HUNG_TASK` / `SOFTLOCKUP_DETECTOR` / `HARDLOCKUP_DETECTOR`（当前都没开）
  + `hung_task_panic`/`softlockup_panic` + `panic=15` 做“卡死自动重启”。

## 3. `reboot -f` / `reboot: Restarting system`：现在能正常走完 ✅
* 用临时调试补丁（`dev_info(dev, "device_shutdown: enter\n")` + cmdline `initcall_debug`；补丁 0016 已删除、
  cmdline 已去掉 `initcall_debug`）抓 `reboot -f`：`device_shutdown()` 从第一个设备一直打印到
  `PM: Calling ledtrig_cpu_syscore_shutdown` / `irq_gc_shutdown` / `printk_kthreads_shutdown` →
  `reboot: Restarting system`，**无卡住**，随后正常进 Android。日志：`logs/20261227-1501-pstore-panic.txt`。
* 也就是说早年需要 unbind 触摸 + blank fb 的「`reboot -f` hang」在当前内核已不复现（至少一次干净通过；
  若要移除 `sky-reboot-*` 里的绕法，可多测几次再删）。

## 4. `systemctl reboot`（graceful）偶发卡死 / 固定慢 ~60 s：指向 `serial-getty@ttyGS0`
* 14:51 一次 `sky-reboot-fastboot`（`systemctl --reboot-argument=bootloader reboot`）卡 >10 min：WiFi ping 通、
  TCP 22 能建连但无 banner（PID1 阻塞在内核 reboot 路径），屏幕还在刷 wlan 日志；用户长按电源键才恢复。
* 15:02 同类 shutdown 约 60 s 后才进 fastboot：journal 里 systemd 在 `06:04:20` 打出
  `Stopping serial-getty@ttyGS0.service` 后再无 systemd 日志，直到 ~60 s 后重启——该 getty 带
  `--autologin root`，ttyGS0 上是交互式 root shell（`login -- root` / `-bash`），交互 bash 忽略 SIGTERM，
  systemd 要等 stop 超时再 SIGKILL。
* 后续修法（未做）：给 `serial-getty@ttyGS0.service` 加 drop-in `TimeoutStopSec=2`（或去掉 autologin/改造
  sky-reboot 脚本），再看 graceful reboot 是否还偶发卡死。

## 5. 功耗读数（之前已完成，记录在此）
* `qcom-battmgr-bat power_now` 恒 ~60 W（ADSP 原始值，不可用）；`charge_control_*` 未暴露；
  `input_current_limit` 写了无效。可用：电池放电 `voltage_now × current_now`（带符号）与充电输入
  `qcom-battmgr-usb` 的 `V×I`；工具 `tools/m13-power-monitor.sh`；四点基线见 `docs/m13-handoff/PLAN.md`。

## 6. 回退/保留清单
* 已删除：`kernel/patches-build/extra/0016-debug-trace-device-shutdown.patch`（临时调试）。
* 已回退：DTS watchdog 节点、`build-sky.sh` 的 `--enable QCOM_WDT` 与 verify、bootargs 的 `initcall_debug`。
* 保留：`docs/m13-handoff/PLAN.md`、`tools/m13-power-monitor.sh`、`logs/20261227-1558-pstore-panic-wdtboot.txt`、
  `logs/20261227-1501-pstore-panic.txt`。
