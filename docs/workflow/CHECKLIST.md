# Operator 每轮验收清单（M14 / venus 及后续轮次通用）

每轮编码 agent 交付后，Operator 按下面顺序验收，并把结果写进 `docs/workflow/reviews/<轮次>-review.md`、
更新 `docs/workflow/README.md` 台账、提交推送。

## 0. 交付物检查（本地/WSL，不碰设备）
- [ ] `git status --short` / `git diff`：只动了允许的文件（venus 驱动、`kernel/patches-build/extra/`、
      必要时 `dts/sm4450-xiaomi-sky.dts`、`tools/`、构建脚本要说明）；顶层 `kernel/patches-build/*.patch` 未动。
- [ ] 新补丁编号递增、命名清晰（`00NN-...patch`），文件头 Subject/说明齐全。
- [ ] 补丁 dry-run：
      `cd /root/sky-build/linux-7.3-2d2255712702 && patch -p1 --dry-run --forward --fuzz=0 < /mnt/d/redmi125g/kernel/patches-build/extra/00NN-xxx.patch`
- [ ] 若是测试程序改动：`out/tmp/m14-t2-r5/venus-first-frame` 重新编译过且是 AArch64 静态（`file` 看）。
- [ ] 若 agent 说需要改 `build-sky.sh` / DTS / 构建参数：确认后再改并记录原因。

## 1. 构建（WSL）
- [ ] 增量构建（最常用，~1–2 分钟）：
      `wsl.exe -d debian-trixie -- bash -c 'bash /mnt/d/redmi125g/tools/build-sky-debian.sh --authorized-key /mnt/c/Users/orange/.ssh/id_ed25519.pub --initramfs-only --boot-image'`
      （改了 `rootfs/debian/**` 脚本或要用新固件文件 → 用不带 `--initramfs-only` 的全量，~3–4 分钟；
      改 rootfs 包列表 → mmdebstrap ~14 分钟，尽量攒一起。）
- [ ] 记下 `out/sky-debian/sky-debian-boot-v4.img` 的 sha256 与时间（写进 review）。

## 2. 上机（设备）
- [ ] 设备当前在 Linux：`ssh root@192.168.1.186 'reboot -f'` → 等 Android adb → `adb reboot bootloader` →
      `fastboot boot D:\redmi125g\out\sky-debian\sky-debian-boot-v4.img` → `out/tmp/m11-wait-ssh.sh` 等 SSH。
      （设备在 Android 时：直接 `adb reboot bootloader` + `fastboot boot`；USB 要在 Windows 侧可见。）
- [ ] 上机确认无回归：`uname -r`、`/sys/class/video4linux/video*/name`（encoder=/dev/video0、decoder=/dev/video1）、
      WiFi（`ip -4 addr show wlan0` 有 192.168.1.186）、BT（`bluetoothctl list`）、触摸/显示（屏幕正常、能操作）。
- [ ] 跑本轮测试（如首帧）：
      `cat out/tmp/m14-t2-r5/venus-first-frame | ssh ... 'cat > /tmp/venus-first-frame && chmod +x ...'`
      并同时 `ssh ... 'dmesg -w' > docs/m14-video/logs/<ts>-dmesg-stream.txt &` 实时抓日志，
      再 `ssh ... 'cd /tmp && timeout 20 /tmp/venus-first-frame /dev/video1; echo RC=$?'`。
- [ ] 抓 dmesg 关键字：`venus|T2r[0-9]|HFI|Err_Fatal|context fault|BUG|Oops|panic`，存 `docs/m14-video/logs/`。

## 3. 若崩溃/挂死：pstore 抓取证（关键流程，已验证）
1. 挂死后**不要进 Android**（Android 启动会覆盖/失效 pstore 里的 ramoops 数据）。
2. 用户手动进 fastboot → Operator `fastboot boot D:\redmi125g\out\sky-debian\sky-debian-boot-v4.img`。
3. SSH 上去读：`/var/lib/systemd/pstore/console-ramoops-0`（上次崩溃启动的完整 console；systemd-pstore 归档的），
   存到 `docs/m14-video/logs/<ts>-console-ramoops-<名字>.txt`。
4. 同时 `dmesg | grep -iE 'ramoops|pstore'` 看是否 `found existing invalid buffer`（有的话说明缓冲头损坏/被覆盖）。
5. 若需要更硬的证据（挂死无 printk）：让 Operator 在 `build-sky.sh` 临时开
   `CONFIG_SOFTLOCKUP_DETECTOR`/`CONFIG_DETECT_HUNG_TASK`，bootargs 加 `softlockup_panic=1 hung_task_panic=1`
   （挂死会变 panic + backtrace → pstore 可抓），之后记得回退。

## 4. 判定与记录
- [ ] 写 `docs/workflow/reviews/<轮次>-review.md`：结论（✅/⚠️/❌）、上机日志关键行原文、证据文件路径、
      下一步；更新 `docs/workflow/README.md` 台账（轮次/补丁/报告/结果）。
- [ ] `git add -A && git commit && git push origin main`（信息写清：轮次 + 结果 + 补丁号）。
- [ ] 如有下一轮：写新的 `docs/workflow/briefs/<下一轮>.md`（自包含），交给编码 agent。

## 5. 常用速查
| 用途 | 命令/路径 |
|---|---|
| 构建（内核/initrd/boot） | `build-sky-debian.sh --authorized-key ... --initramfs-only --boot-image` |
| 构建（含 rootfs） | 同上去掉 `--initramfs-only` |
| boot 镜像 | `D:\redmi125g\out\sky-debian\sky-debian-boot-v4.img` |
| 等 SSH | `wsl … bash /mnt/d/redmi125g/out/tmp/m11-wait-ssh.sh`（目标 192.168.1.186，静态 IP+钉死 MAC 02:11:22:33:44:77） |
| 设备 SSH | `ssh -i /root/.ssh/id_ed25519 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/root/.ssh/known_hosts_sky root@192.168.1.186`（换 rootfs 后 host key 会变：`ssh-keygen -R` 清掉） |
| 首帧测试 | `tools/m14-venus-first-frame.c` → `out/tmp/m14-t2-r5/venus-first-frame`（`/dev/video1`） |
| 崩溃日志 | `/var/lib/systemd/pstore/console-ramoops-0`（上次启动 console） |
| 死规则 | 别读 `/sys/kernel/debug/gpio`/`gpioinfo`（hang）；别刷 `boot_a/b`（只 `fastboot boot`）；缓存树只增量 |
| 引号坑 | PowerShell 调 `wsl bash -c '…$var…'` 会被吃变量 → 一律写脚本文件再 `wsl bash /mnt/d/redmi125g/out/tmp/xxx.sh` |
