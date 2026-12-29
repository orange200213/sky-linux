# Operator 全面交接手册（2026-12-28 10:1x，VP9 阶段 1 验收通过后）

> **2026-12-29 更新** · M15 T1–T4-B 已验收。Xfce 自动旋转任务暂停，下一轮请先读 [niri / niri-tablet 交接 prompt](../m15-sensors/HANDOFF.md)。下方的 M14 进度及设备路径为历史记录。

> 给下一个 prompt / 另一个 AI agent 当 Operator 用。把「环境、红线、构建、上机、抓日志、验收、任务分配、当前进度、坑」一次写清。
> 配套文档：`docs/workflow/README.md`（台账+角色）、`docs/workflow/CHECKLIST.md`（验收清单）、`docs/STATE-20261227.md`（状态快照）、
> `docs/m14-video/{HANDOFF,PLAN,VP9-DESIGN,HEVC8-DESIGN,BROWSER-HWDEC}.md`、各 `docs/workflow/{briefs,reviews}/*`。

---

## 0. 角色与工作流（用户设定，必须遵守）
- **用户 = bridge/决策者**：把 brief 贴给编码 agent，把回报贴回 Operator；决定方向（如 HEVC→VP9 转向、DTS 内存修复）。
- **编码 agent（Gemini，早期 Codex）= 只写代码/补丁/设计，自测（dry-run、交叉编译、静态编译），不碰设备、不 commit/push、不跑全量构建**。
  它的工作目录就是仓库（D:\redmi125g / WSL /mnt/d/redmi125g）与内核缓存树。
- **Operator（我/你）= 唯一能：改 rootfs 包列表/构建脚本、跑构建、操作设备（reboot/fastboot/adb/ssh）、抓日志、上机验收、
  写验收报告/台账/README/状态文档、commit & push、备份、写下一轮 brief。**
- 一轮流程：Operator 写 brief（自包含！编码 agent 新会话看不到历史）→ 用户贴给 agent → agent 回报 →
  Operator 验收（审 diff → dry-run → 构建 → 上机 → 跑测试抓日志）→ 写 `reviews/<轮次>-review.md` → 更新
  `docs/workflow/README.md` 台账 + `HANDOFF.md` + `README.md`（M14 行）+ `STATE` → commit & push → 写下一轮 brief。
- 目录：
  - brief：`docs/workflow/briefs/M14-<轮次>-<slug>.md`；review：`docs/workflow/reviews/M14-<轮次>-review.md`
  - 日志：`docs/m14-video/logs/<YYYYMMDD-HHMM>-<tag>.txt`
  - 补丁：`kernel/patches-build/extra/NNNN-media-venus-...patch`（当前到 **0028**，下一个 **0029**）
  - 工具：`tools/`（m14-venus-first-frame.c / m14-venus-multiframe.c / m14-venus-vp9.c / m14-vp9-pack-superframe.py / m14-play-h264.sh /
    build-sky-debian.sh / build-rpi-ffmpeg.sh / rpi-ffmpeg-sky-dims.patch）；预编译产物 `out/tmp/m14-*/`
  - 备份：`backup/m14/<日期-标签>/`（`backup/` 与 `out/` 被 .gitignore，不入库）

## 1. 环境速查
| 项 | 值 |
|---|---|
| 工作区 | Windows `D:\redmi125g` = WSL `/mnt/d/redmi125g`（移动硬盘，空闲 200+ GB，不要担心空间、不要删旧备份） |
| WSL | `debian-trixie`（x86_64；有 `aarch64-linux-gnu-gcc`、qemu-user binfmt、已装 `libdrm-dev:arm64`） |
| 设备 | Redmi 12 5G「sky」SM4450（AR50-Lite）；ADB 序列号 `fca0f6c74737`；Android 侧有 Magisk root（`/debug_ramdisk/su`） |
| 设备 Linux SSH | `ssh -i /root/.ssh/id_ed25519 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/root/.ssh/known_hosts_sky root@192.168.1.186`（wlan0 静态 192.168.1.186/24，MAC 02:11:22:33:44:77） |
| rootfs 位置 | 设备 `/dev/sda21`（`skyroot`；部署脚本会留 `skyroot.old-<ts>`） |
| boot 分区 | **绝对不刷 boot**（原厂 Android boot_a/b 在 `backup/` 有备份）。只用 `fastboot boot` 临时启动 `out/sky-debian/sky-debian-boot-v4.img` |
| 内核缓存树 | `/root/sky-build/linux-7.3-2d2255712702`（**绝不能删，只能增量**；现含 `0018..0028` 已打） |
| 重要：新 hash 符号链接 | `build-sky.sh` 的 `patch_id` 依赖 `kernel/patches/000[123]-*.patch`+`kernel/patches-build/*.patch` 字节哈希。2026-12-28 归一化行尾（LF）后 hash 变 `a691d75e841b`；已建 **符号链接** `/root/sky-build/linux-7.3-a691d75e841b -> linux-7.3-2d2255712702`，所以仍增量。**不要删这个链接；如丢了就重建 `ln -s linux-7.3-2d2255712702 linux-7.3-a691d75e841b`**；不要动 top-level `kernel/patches-build/000*.patch`（改它 → 新 hash → 新树全量编 30 分钟） |
| 电源/唤醒 | `CONFIG_POWER_RESET_QCOM_PON` + `&pon_pwrkey { wakeup-source; }`；s2idle 挂起 + 电源键唤醒可用；deep suspend 未完成（dwc3 -EAGAIN） |
| USB | 设备 USB 走 Windows 侧（usbipd 4-1 Shared 未 attach WSL）；COM3 串口已禁用（ttyGS0/ACM 已移除）；USB 仅 NCM gadget 给 rootfs 提供 SSH（WiFi SSH 是主通道） |
| 时间 | 设备时钟靠 NTP（systemd-timesyncd）同步；`date` 可能漂到 2026-12-28 |

## 2. 红线 / 严禁（踩了会很难恢复）
1. **不删内核缓存树** `/root/sky-build/linux-7.3-2d2255712702`；不 `make clean`；不重编全量（会 30+ 分钟）。
2. **不刷 boot 分区**；只用 `fastboot boot out/sky-debian/sky-debian-boot-v4.img`。不要 `fastboot flash boot`。
3. **不读 `/sys/kernel/debug/gpio`、不跑 `gpioinfo`**（TLXPU 挂死，之前踩过）。
4. **崩溃/挂死后不要进 Android**（会冲掉 pstore）；走 §6 取证流程。
5. **不要把大二进制/缓存/固件提交 git**：`backup/`、`out/`、`firmware/` 已 .gitignore；日志（文本/png ≤ 几百 KB）可提交到 docs。
6. 不改 `kernel/patches-build/000*.patch`（顶层，影响 patch_id）；新补丁只放 `kernel/patches-build/extra/NNNN-*.patch`（NNNN 递增，当前 0028 已用）。
7. DTS 改 `dts/sm4450-xiaomi-sky.dts`（`build-sky.sh` 因含 `#include` 直接采用它；`dts/sky-wifi-snapshot-4g.patch` 是旧 fallback，别依赖）。
   同时改 `tools/mksky_dts.py`（生成器留档，避免再生回退）。**内存节点必须保留 5 段**（见 §8 DTS 回归教训）。
8. 编码 agent 的补丁：先 `patch -p1 --dry-run --forward --fuzz=0` 再构建；`venus` 必须 `KCFLAGS=-Werror` 过；
   构建时 `build-sky.sh` 会自动对 extra/*.patch 做 dry-run 并应用未打的（已打的自动跳过）。
9. venus 驱动 legacy HFI 1xx/4xx 路径不要改坏（新代码一律 `inst->core->res->hfi_gen2` 门控）。
10. `venus_core.trace_probe` 默认 `N`（静音）；验收完 `trace_probe=0` 并确认 dmesg 0 条 `T2r`；错误路径保留 `dev_err/dev_warn_ratelimited`。
11. 不要动系统 ffmpeg（Debian 原版供 CLI/编码）；rpi-ffmpeg 只在 `/opt/ffmpeg-venus` 由 Firefox 包装脚本使用。
12. rootfs 重新部署后 host key 变：`ssh-keygen -f /root/.ssh/known_hosts_sky -R 192.168.1.186`（`m11-wait-ssh.sh` 已含）。
13. 别覆盖设备上的 NM 配置（`deploy-rootfs-wifi.sh` 会保留 `/etc/NetworkManager/system-connections/TP-Link_FD895G.nmconnection`，输出 `NM_PRESERVED`）。
14. 用户设备正在用时（如测试 Firefox）要 reboot 前先确认/告知（会中断会话）。

## 3. 构建流程（WSL，常用 2 条）
```bash
# A) 只重编内核+initrd+boot image（~1–2 分钟，最常用；改驱动/DTS/补丁后用）
wsl.exe -d debian-trixie -- bash -c 'bash /mnt/d/redmi125g/tools/build-sky-debian.sh \
  --authorized-key /mnt/c/Users/orange/.ssh/id_ed25519.pub --initramfs-only --boot-image'
# B) 全量：rootfs+内核+initrd+boot（rootfs 包列表/overlay 改动后；base 缓存命中时 ~2 分钟，新包表 ~16 分钟）
wsl.exe -d debian-trixie -- bash -c 'bash /mnt/d/redmi125g/tools/build-sky-debian.sh \
  --authorized-key /mnt/c/Users/orange/.ssh/id_ed25519.pub --boot-image'
```
- 产物：`out/sky-debian/sky-debian-boot-v4.img`（记 sha256）、`out/sky-debian/sky-debian-rootfs-arm64.tar.zst`、`out/sky-debian/kernel/{Image,sm4450-xiaomi-sky.dtb}`。
- `build-sky.sh` 关键行为：`patches=("$repo"/kernel/patches/000[123]-*.patch "$repo"/kernel/patches-build/*.patch)` 计算 `patch_id`
  → `kernel=$work/linux-7.3-${patch_id:0:12}`；extra/*.patch 不计入 hash，在构建时逐个 dry-run 并应用；DTS 用 `dts/sm4450-xiaomi-sky.dts`；
  配置 `kernel/configs/sky-m1.config`。
- rootfs 构建（`build-sky-debian.sh` 内）：`packages=...`（含用到的包；当前含 v4l-utils/ffmpeg/libavcodec-extra61/mpv/gstreamer1.0-*）；
  base 缓存 `/root/sky-debian/base-<hash>`（包表不变则复用）；覆盖 `rootfs/debian/**`（逐文件 `tr -d '\r'` 拷进 rootfs，所以 CRLF 无碍）；
  安装固件 `firmware/`→`/lib/firmware`（含 `qcom/venus-7.0/venus.mbn`）；Mesa 覆盖 `out/mesa/mesa-26.3.3-arm64.tar.gz` →
  解包到 `/`（`usr/lib/aarch64-linux-gnu/...`）；**rpi-ffmpeg 覆盖** `out/rpi-ffmpeg/ffmpeg-venus-arm64.tar.gz` → `/opt/ffmpeg-venus`，
  并把 `/usr/bin/firefox-esr` 换成包装脚本（`rootfs/debian/usr/local/bin/firefox-venus`，设 `LD_LIBRARY_PATH=/opt/ffmpeg-venus/lib`），
  `firefox-esr.desktop` Exec 改为 `/usr/bin/firefox-esr %u`；autostart `sky-audio-speaker`（登录后 `pactl set-card-profile ... Speaker`）。
- 若改了 rpi-ffmpeg 源码/补丁：`tools/build-rpi-ffmpeg.sh`（WSL 交叉编译 → `/opt/ffmpeg-venus` + `out/rpi-ffmpeg/*.tar.gz`；先 `dpkg --add-architecture arm64 && apt-get install libdrm-dev:arm64`，已有）。

## 4. 上机 / 部署 / 测试（常用命令）
### 4.1 部署 rootfs（新 rootfs tar 后，设备需在 Linux 上、WiFi SSH 通）
```bash
wsl.exe -d debian-trixie -- bash /mnt/d/redmi125g/out/tmp/deploy-rootfs-wifi.sh   # 输出 NM_PRESERVED + OLD=skyroot.old-<ts>
```
（脚本逻辑：tar 流送到设备解到新 `/dev/sda21/skyroot`，保留 NM 连接，留旧目录。）

### 4.2 重启到新内核（标准流程）
```powershell
# 1) 让 Linux reboot -f（回 Android）
wsl.exe -d debian-trixie -- bash -c 'ssh -i /root/.ssh/id_ed25519 -o StrictHostKeyChecking=no -o UserKnownHostsFile=/root/.ssh/known_hosts_sky root@192.168.1.186 reboot -f'
# 2) 等 Android adb → 进 bootloader → fastboot boot（不刷写）
& C:\Users\orange\bin\adb\adb.exe reboot bootloader; Start-Sleep 5
& C:\Users\orange\bin\adb\fastboot.exe boot D:\redmi125g\out\sky-debian\sky-debian-boot-v4.img
# 3) 清 host key（换 rootfs 后）并等 SSH
wsl.exe -d debian-trixie -- bash -c 'ssh-keygen -f /root/.ssh/known_hosts_sky -R 192.168.1.186 >/dev/null 2>&1; bash /mnt/d/redmi125g/out/tmp/m11-wait-ssh.sh'
```
- 设备卡死/黑屏：长按电源 10–15 s 强制关机再开；或在 Linux 上先 `echo spi0.0 > /sys/bus/spi/drivers/nt36xxx-ml/unbind; echo 4 > /sys/class/graphics/fb0/blank; sync; reboot -f`（旧 touch 驱动时代经验，现一般不需要）。
- 设备在 fastboot：直接 `fastboot boot out/sky-debian/sky-debian-boot-v4.img`。
- 每次构建后记 boot sha（review 里写）；备份 `backup/m14/<日期-标签>/{boot img,Image,dtb,patch,SHA256SUMS}`。

### 4.3 设备端测试/验证常用
- **venus 探测/调试开关**：`cat /sys/module/venus_core/parameters/trace_probe`（默认 `N`）；
  `echo Y > /sys/module/venus_core/parameters/trace_probe` 热开（`echo N` 关）。trace 行前缀 `T2r5`/`T2r6`（`dec->gen2` 存在时）；
  开 trace 后 `dmesg -c >/dev/null` 再跑，再 `dmesg` 抓；**验收完一定关掉并确认 `dmesg | grep -c T2r` = 0**。
- **H.264 CLI 验收**：`bash /tmp/m14-play-h264.sh test /tmp/m14-h264`（生成 640×360/1280×720 2s 片段；
  `ffmpeg h264_v4l2m2m` framemd5 位精确对比 ×2；GStreamer `v4l2h264dec` 原始 NV12 dump；最后看 `All T3 ... passed`）。
- **H.264 多帧/多会话回归**：`/tmp/venus-multiframe /dev/video1` → 3 pass（`PASS multiframe 24 frames x3 runs differing bytes=0`；
  `out/tmp/m14-t2-r6/venus-multiframe`，3 pass 含 3s sleep 冷唤醒）。
- **VP9（阶段 1 起）**：`out/tmp/m14-t5/venus-vp9`；素材生成
  `ffmpeg -f lavfi -i "testsrc2=size=320x256:rate=30:duration=0.1" -frames:v 1 -c:v libvpx-vp9 -profile:v 0 -pix_fmt yuv420p -g 30 -auto-alt-ref 0 -f ivf clip.ivf`
  与参考 `ffmpeg -c:v vp9 -i clip.ivf -pix_fmt nv12 -f rawvideo ref.nv12`；
  跑 `/tmp/venus-vp9 /dev/video1 clip.ivf ref.nv12 320 256 --frames 1 --passes 1` → `PASS codec=vp9 res=320x256 frames=1/1 pass=1/1 sha256_match=1/1`。
- **v4l2 状态**：`v4l2-ctl -d /dev/video1 --list-formats-out`（现 H264+VP90）、`--list-ctrls-menus | grep -i vp9`（vp9_profile max=0）、
  `/usr/lib/firefox-esr/v4l2test -d /dev/video1`（`V4L2_OUTPUT_FMTS: H264 VP90`）。
- **Firefox 硬解（H.264 已验证）**：正常用已烘焙 `/usr/bin/firefox-esr`（包装脚本自动设 `LD_LIBRARY_PATH`）。
  自动化测试：在 `/tmp/m14-h264/` 放 `test.html`（`<video autoplay muted loop src="test_640x360.mp4">`），
  `setsid sudo -u sky env DISPLAY=:0 XDG_RUNTIME_DIR=/run/user/1000 DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus sh -c 'exec /usr/bin/firefox-esr file:///tmp/m14-h264/test.html > /tmp/ff.log 2>&1' </dev/null >/dev/null 2>&1 &`，
  `trace_probe=1` 后看 dmesg 是否有 `open by FSBroker…` / `T2r5 OPEN … AVC` / `DONE type=2`；日志加 `MOZ_LOG="FFmpegVideo:5" MOZ_LOG_FILE=/tmp/fflog.txt` 可看
  `Initialising V4L2-DRM` / `Requesting pixel format DRM PRIME` / `V4L2 FFmpeg init successful` / `V4L2 Got one frame output`。
  注意：**不要用 `pkill -f firefox-esr`**（`-f` 会匹配到 ssh 命令行自身把会话杀掉）；用 `pkill -u sky -x firefox-esr`。
  截图：`DISPLAY=:0 XAUTHORITY=/var/run/lightdm/root/:0 XDG_RUNTIME_DIR=/run/user/1000 xfce4-screenshooter -f -s /tmp/shot.png`，取回用 `read_image` 看（`describe_image` 在此环境报 baseURL 错）。
- **声音**：PipeWire/WirePlumber；声卡 `sm4450-sky`，verb `HiFi`=耳机（包默认高优先级）/`Speaker`=喇叭；autostart `sky-audio-speaker` 登录后自动切 Speaker。
  手动：`sudo -u sky XDG_RUNTIME_DIR=/run/user/1000 pactl set-card-profile alsa_card.platform-sound Speaker`；`pactl set-sink-volume @DEFAULT_SINK@ 65%`。
  Firefox 播放卡顿排查时：`free -m`、`ps -eo pid,pcpu,pmem,rss,stat,comm --sort=-pcpu | head`、`vmstat 1 3`、`/home/sky/.xsession-errors`。
- **WiFi/BT/触摸/显示回归**：`ip -4 addr show wlan0`（192.168.1.186）、`bluetoothctl list`（`FC:5B:8C:CD:10:A7 sky`）、
  `dmesg | grep -iE 'nt36xxx|sky-m19'`（`Touch IC fw loaded ok`、`sky-m19: mode 1080x2460@90`、`DDIC display bit cleared… display on ret=0`）、`/dev/video0|1` 名称。
- **内存**：`grep -E 'MemTotal|SwapTotal' /proc/meminfo` 应为 ~3,386,968 kB / 3,386,364 kB（zram=ram）。

## 5. WSL / PowerShell 操作坑（高频）
- **PowerShell 会吞 `$var`**：内联 `wsl bash -c '… $B …'` 里 `$B` 常被 PS 清空 → 一律把复杂命令写成脚本文件（`out/tmp/*.sh`）再 `wsl bash /mnt/d/redmi125g/out/tmp/xxx.sh`。
- 不要写 `wsl.exe … | tail`（PS 没有 tail）；重定向也放脚本里（PowerShell `> /mnt/...` 会当成本地路径 `D:\mnt\...`）。
- `pkill -f <pattern>` 会匹配到通过 ssh 传入的脚本命令行本身 → 用 `-x`（comm 精确名）或脚本文件方式（comm=bash）。
- ssh 流式抓 dmesg：`( timeout 120 ssh … 'dmesg -w' > 本地文件 ) &`，跑完 `kill` 后台 ssh；或直接 `dmesg -c` + 跑 + `dmesg > file` 再 `ssh cat` 取回。
- 设备上是 **busybox 风格小工具集**：无 `strings`/`awk` 某些语法等；复杂分析拉到 WSL 做（例如 `python3` 在 WSL 有，设备不一定）。
- 写文档/脚本用 python 脚本文件（避免 PS 引号/`$` 坑）；`git commit` 从 PowerShell 做（`cd D:\redmi125g; git add -A; git commit …; git push origin main`）。
- **git 行尾**：Windows git 有 autocrlf → 提交时有 `LF will be replaced by CRLF` 警告（无害）；若 `git status` 突然出现大量 "M"（全行变动），是行尾变动，**在 WSL 里 `cd /mnt/d/redmi125g && git checkout -- .` 即可还原**（内容不变），再继续；**注意**：这样归一会改变 top-level patch 字节 → `patch_id` 变化（已用 symlink 兜住，见 §1）。

## 6. 崩溃 / 挂死取证流程（重要）
1. 若内核挂死/黑屏：长按电源 10–15 s 关机；**不要进 Android**（会覆盖 pstore/ramoops）。
2. 人工进 fastboot（音量键+电源 或 已配置的 key combo；用户/操作者手动）→ `fastboot boot out/sky-debian/sky-debian-boot-v4.img` → 等 SSH。
3. 读 `/var/lib/systemd/pstore/console-ramoops-0`（上次崩溃启动的完整 console，systemd-pstore 归档）→ 复制到 `docs/…/logs/<ts>-console-ramoops-crashed-boot.txt` 并 grep 最后 100 行。
4. 把关键日志（含 `trace_probe=1` 的 `T2r5/T2r6/FWDBG`）写进 brief 回给编码 agent。

## 7. 编码 agent 补丁验收清单（每轮照做）
1. 看 `git status`（应只多出补丁/工具/文档）；读补丁 diff 摘要（改了哪些文件/函数、是否 Gen2 门控、是否动 legacy）。
2. `patch -p1 --dry-run --forward --fuzz=0 < extra/NNNN-*.patch`（在缓存树目录；`0028` 已打，新补丁 0029 应干净应用）。
3. 构建 `--initramfs-only --boot-image`（日志里应有 `Applying extra patch 0029-…`）；记 boot sha。
4. 上机：probe 正常（3 行摘要、`/dev/video0/1`、`trace_probe=N`）、跑新功能测试（trace_probe=1 抓关键行 + 确认无 `session error/out of range/insufficient/SYS_ERROR`）→ trace_probe=0 复跑（确认 0 条 T2r）→ **H.264 回归**（venus-multiframe 3-pass + `m14-play-h264.sh test` + Firefox H.264 可选）→ 抓最终 dmesg 确认无错误/挂死。
5. 写 `reviews/...`、更新台账/README/HANDOFF/STATE、备份、commit/push；写下一轮 brief。

## 8. 历史回归教训（必须知道）
- **DTS 内存回归（已修）**：4 GB 五段内存修复最初只在 `dts/sky-wifi-snapshot-4g.patch`（旧 fallback 路径）。`b7d08d9` 重排 patch 时删掉了 memory hunk；`1fc507b` 迁移成完整 `dts/sm4450-xiaomi-sky.dts` 时又从“精简 patch”生成 → 低内存占位 `0x68e00000` 回来（MemTotal 1.13 GB，持续到 12-27 晚），导致 Firefox 卡顿严重。
  修复：`dts/sm4450-xiaomi-sky.dts` 末尾 memory 节点 5 段（`c2d0345`），并同步 `tools/mksky_dts.py`；**不要再丢**：
  `0x80000000+0x68e00000`、`0xf1300000+0xed00000`、`0x8_00000000+0x3fe00000`、`0x8_40000000+0x3c700000`、`0x8_7cd00000+0x1e00000`。
- **venus VCODEC0 电源（0024/0026）**：Gen2 会话期间 VCODEC0 必须保持上电（`poweron_coreid/poweroff_coreid` 对 Gen2 no-op，VCODEC0 电源绑定 `core_power_v4()`）；否则固件卡死 / close 时 MMIO 挂死。
- **venus G_FMT/incoming PSC（0027）**：Debian 官方 ffmpeg 7.1.6 在 PSC 前 `G_FMT(CAPTURE)` 会收到 `-EINVAL` 而丢包（0 帧）；0027 让 Gen2 在已 STREAMON(OUTPUT)+已入队首包时等 `reconf_wait` ≤250 ms，capture STREAMON 也防御等；保持 `pix_mp.height=ALIGN(h,32)`+COMPOSE crop（改小会让 FFmpeg/GStreamer UV 错位）。
- **rpi-ffmpeg/Firefox**：Firefox 的 V4L2 解码走 `vp9/h264_v4l2m2m` + `AV_PIX_FMT_DRM_PRIME`；Stock Debian ffmpeg 的 v4l2m2m 无 DRM_PRIME 且有时序问题 → 用 jc-kynesim/rpi-ffmpeg 7.1.6（`/opt/ffmpeg-venus`，`tools/rpi-ffmpeg-sky-dims.patch` 把 avctx 宽高传给 OUTPUT S_FMT 以满足驱动 PSC 范围检查）；`/usr/bin/firefox-esr` 包装脚本注入 `LD_LIBRARY_PATH`。
- **驱动限制**：Gen2 `scratch()`/DPB 按初始 OUTPUT S_FMT 提示分配；`settings_change()` 要求 PSC coded ≤ ALIGN16(初始 out_width/out_height)（否则 `-ERANGE`）。rpi-ffmpeg 已补 dims；其它 app（rpi-ffmpeg CLI 无 dims 等）仍会踩 → 后续可做「PSC > 初始 S_FMT 动态重分配」驱动兼容（未做）。
- **VP9（0028）**：不开 COMV/NON_COMV（PERSIST 9268992 内嵌）+ BIN 5652480 + LINE 80128；固件 PSC 首次报 min=11/DPB 11；`vp9_profile` 仅 Profile 0（Gen2 收紧；legacy 不动）。
- **HEVC**：设计留档（`docs/m14-video/HEVC8-DESIGN.md`），固件有 SKU fuse 检查串（`HEVC is not supported in this core`，未实测），上限 1080p；**AV1 固件不支持**；VP9/HEVC 10-bit 均不做。
- **Firefox 卡顿经验**：1.1 GB 内存 + zram 会 swap 风暴；3.3 GB 恢复后流畅；Firefox GL/WebRender 曾报 `Couldn't sanitize GL_RENDERER "FD613"`（Mesa 26.3.3 后较好）；排查看 `free -m`/`vmstat 1 3`/`top`/`xsession-errors`；Firefox 占用 `/dev/video1` 说明在硬解（`runtime_status=active`、`T2r5` 行，需 trace_probe 或观察 `/proc/<pid>/fd`）。

## 9. 当前进度（2026-12-28 S3-r4）
VP9 S3-r4 通过。#93（0032）上系统 FFmpeg、mpv 指定 v4l2m2m-copy、私有 rpi-FFmpeg 均与 720p/1080p 参考各 60/60 帧一致，Firefox 两组均零丢帧。S3 本地矩阵通过。
手机临时启动 #93，trace_probe=N。设备 /root/m14-s3r1/r4/，备份 backup/m14/20261228-vp9-s3-r4/。见 reviews/M14-T5-vp9-s3-r4-review.md。

2026-12-28 已将完整 rootfs（SHA-256 前缀 0e30ea8a9262）部署到 linuxroot:/skyroot，搭配 #93 boot（34e49ac765b2）完成启动和视频回归。Wi-Fi、SSH 主机密钥和授权已保留。旧树位于 linuxroot:/skyroot.old-20261228-pre-vp9。见 [镜像记录](reviews/M14-vp9-rootfs.md)。

### 历史 S3-r3
Firefox VP9 Profile 0 本地 720p/1080p 硬解通过，各 60/60、零丢帧。私有 rpi 库修复空 CAPTURE 与首包 extradata。默认系统 FFmpeg/mpv 仍为 64/44 帧，见 S3-r4。
#92，trace_probe=N。手机私有库和 out/rpi-ffmpeg 包已更新，完整 rootfs 镜像待重建，勿用旧镜像覆盖。见 reviews/M14-T5-vp9-s3-r3-review.md。

### 历史 S3-r2
0031 已在 #92 通过，720p/1080p 直接解码各 180/180。Firefox 初始化后 -2 并软解，rpi-FFmpeg 将非 LAST 空 CAPTURE 当成 EOS。下一步执行 S3-r3。
手机运行 #92，trace_probe=N。设备 /root/m14-s3r1/r2，备份 backup/m14/20261228-vp9-s3-r2/。见 briefs/M14-T5-vp9-s3-r3.md。

### 历史 S3-r1
VP9 S3-r1 诊断通过，S3 仍阻塞。#91（0030）实测 720p/1080p BIN 分别短缺 1,536,000/3,760,128 B，720p 首包前 START 已报资源不足。640×360 和 H.264 回归通过。下一步按 S3-r2 交付 0031 单独修正 BIN。
设备当前运行 #91，trace_probe=N，素材和脚本在 /root/m14-s3r1。后续用 reboot -f → Android → adb reboot bootloader → fastboot boot。详见 briefs/M14-T5-vp9-s3-r2.md。

### 已完成并验收
- M1–M13（启动/显示/触摸/USB/供电/ADSP/WiFi/BT/音频/GPU/挂起等，见 `README.md` 与各 handoff）。
- **M14 H.264 8-bit**：Venus Gen2 单帧/多帧/多会话热复用+冷唤醒位精确；Debian ffmpeg、mpv、GStreamer、Firefox（rpi-ffmpeg + DRM_PRIME）均已验收；3.3 GB RAM + zram。
- **VP9 阶段 1（0028）**：Profile 0 单帧 320×256 位精确，`VP90` 枚举、profile menu 仅 0、PERSIST/BIN/LINE 配方与 PSC min=11 已实测。
- **VP9 阶段 2（0029）通过**：I+P 320×256 24 帧×3；320×256 与 640×360 两种含真实 `show_existing_frame` 的多层 Alt-Ref 素材各 60 帧×3 均位精确；Annex-B 合成双可见子帧流单 ETB→多 FBD 实测 `44 ETB / 60 shown / dup_ts=16` 且 60/60 哈希通过。P2 10-bit 受控拒绝后 P0 恢复，H.264 multiframe / FFmpeg / GStreamer 回归全 PASS。详见 `docs/workflow/reviews/M14-T5-vp9-s2-review.md` 与两份 VP9 阶段 2 日志。
- 素材生成教训：设备 FFmpeg 7.1.6 `libvpx-vp9 -auto-alt-ref` 需两遍编码；`auto-alt-ref 6` 产生真实 SEF，旧 `auto-alt-ref 1` 只产隐藏 alt-ref。真 DRC 仍按设计返回 `-ERANGE`，列为后续独立工作。
- **VP9 阶段 3 首轮验收未通过**：新生成的 1280×720 / 1920×1080 SEF 素材通过软件 reference 生成与 IVF `--require-sef` 检查，但设备在 HFI START 返回错误 `type=0x1000005 flags=0x4`，未到 SOURCE_CHANGE。rpi-ffmpeg / 系统 FFmpeg 0 帧；Firefox 尝试 V4L2/DRM_PRIME 后退回软件 VP9；mpv 的硬解尝试也退回软件。失败后 640×360 VP9 仍通过，H.264 multiframe / FFmpeg / GStreamer 回归全 PASS。没有 SYS_ERROR、WD_TIMEOUT 或挂死。详见 `docs/workflow/reviews/M14-T5-vp9-s3-review.md` 与 `docs/m14-video/logs/20261228-1155-t5-vp9-s3-operator-verify.txt`。
- 构建 0029 的 boot SHA-256：`e33cbf5a2f6799b5806dcf6a416d6997d7caffdcb680d4c5cff0f6478abfa710`；备份 `backup/m14/20261228-vp9-s2/`。

### S3 首轮历史状态（已由 r1 更新）
- 首轮设备运行 0029 内核（`Linux sky 7.3.0-sky #90`）+ T4-rpi rootfs；启动方式为 `fastboot boot`，没有刷写 boot；`trace_probe=N`。上机确认 `H264 VP90`、`vp9_profile max=0`、Firefox `v4l2test` 支持 VP9。
- `/tmp/m14-vp9-s3` 内有 720p/1080p IVF、WebM、NV12 reference 与测试日志；`/tmp/m14-t5/venus-vp9` SHA 与仓库二进制一致。设备测试结束后无 Firefox/测试进程，`trace_probe=N`。
- 下一步：把 S3 HFI START 错误和 Firefox/FFmpeg 证据交给 Gemini 定位。若确认需改内核，提交 0030 最小 VP9 Gen2 修复；之后重做 720p/1080p 直接解码、FFmpeg/Firefox 与 H.264 回归。DRC 保持独立范围。
- 可选后续仍包括：VP9 DRC（PSC coded 尺寸超初始 S_FMT 的动态重分配）、HEVC 8-bit SKU fuse 实测、编码、seek/功耗测试。
## 10. 关键路径索引
| 内容 | 路径 |
|---|---|
| 工作流台账（轮次/角色）| `docs/workflow/README.md` |
| 验收清单 | `docs/workflow/CHECKLIST.md` |
| 状态快照 | `docs/STATE-20261227.md`（含 §1–§9 各里程碑追加） |
| M14 总览 | `docs/m14-video/HANDOFF.md`、`PLAN.md`、`BROWSER-HWDEC.md`、`VP9-DESIGN.md`、`HEVC8-DESIGN.md` |
| 设计/验收报告 | `docs/workflow/reviews/M14-T*-review.md` |
| 本轮（T5-VP9-S1）| `docs/workflow/reviews/M14-T5-vp9-s1-review.md`、`docs/workflow/briefs/M14-T5-vp9-s1.md`、日志 `docs/m14-video/logs/20261228-1000-t5-vp9-s1-verify.txt` |
| 驱动补丁 | `kernel/patches-build/extra/0018..0028-*.patch` |
| 工具 | `tools/m14-venus-{first-frame,multiframe,vp9}.c`、`tools/m14-vp9-pack-superframe.py`、`tools/m14-play-h264.sh`、`tools/build-{sky,sky-debian,rpi-ffmpeg}.sh`、`tools/rpi-ffmpeg-sky-dims.patch` |
| rootfs 覆盖文件 | `rootfs/debian/**`（含 `usr/local/bin/{firefox-venus,sky-audio-speaker}`、`etc/xdg/autostart/sky-audio-speaker.desktop`、UCM/WirePlumber 配置） |
| 临时脚本（WSL 侧）| `out/tmp/*.sh`（例如 `deploy-rootfs-wifi.sh`、`m11-wait-ssh.sh`、`m14-*-run.sh`、`m14-backup-*.sh`） |
| 备份 | `backup/m14/<日期-标签>/`（boot img、rootfs tar、Image、dtb、patch、SHA256SUMS） |
