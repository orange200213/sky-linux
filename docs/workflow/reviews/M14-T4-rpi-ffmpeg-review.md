# M14-T4（rpi-ffmpeg）验收报告（Operator）：✅ 通过 —— Firefox 通过 V4L2-M2M/DRM_PRIME 使用 venus 硬解 H.264 8-bit；已烘焙进 rootfs

日期：2026-12-28 09:0x。目标：安装 rpi-ffmpeg（jc-kynesim FFmpeg 7.1.6 + v4l2_m2m + DRM_PRIME），让 Firefox 用上
`/dev/video1` 硬解；可用后烘焙进 rootfs。

## 结论：✅ 通过（Firefox 端到端硬解成功，rootfs 已烘焙、部署并验证）
- Firefox RDD 进程通过 FSBroker 打开 `/dev/video1` → **`V4L2 FFmpeg init successful` / `Requesting pixel format DRM PRIME`** →
  硬解帧（firefox 日志 `V4L2 Got one frame output pts=…` 大量、RDD CPU ~8%（软解时 26%））→ **截图确认画面正确**
  （`docs/m14-video/logs/20261228-0904-firefox-hwdec-screenshot.png`，testsrc2 彩条正常显示，无绿边/花屏）。
- 烘焙后（重启新 rootfs，**不手动设任何环境变量**，直接 `/usr/bin/firefox-esr file://…test.html`）：
  `T2r5 OPEN sid=… AVC 640x368 → START port1 → PSC coded=640x368 crop=0,0,0,8 → PSC done ret=0 → START port2 → DPB count=5
  bytes=819200 → DONE type=1/2`（循环播放 7 次会话均正常），`/proc/<RDD>/fd/28 -> /dev/video1`，`runtime_status=active`，
  dmesg 无错误；同屏 `MemTotal 3,386,968 kB`（3.3 GB，已恢复）。

## 做了什么
1. **交叉编译 rpi-ffmpeg 7.1.6**（WSL x86_64 → arm64，`tools/build-rpi-ffmpeg.sh`）：
   - 源：`jc-kynesim/rpi-ffmpeg` 分支 **`test/7.1.6/main`**（正好匹配 Debian trixie ffmpeg 7.1.6 ABI：
     `libavcodec.so.61.19.101`、`libavformat.so.61.7.103`、`libavutil.so.59.39.100`、`libavfilter.so.10.5.100`、
     `libswscale.so.8.3.100`、`libswresample.so.5.3.100`、`libavdevice.so.61.3.100`）。
   - 配置：`--arch=aarch64 --target-os=linux --cross-prefix=aarch64-linux-gnu- --enable-shared --disable-static
     --disable-doc --disable-ffplay --disable-autodetect --pkg-config=pkg-config --enable-libdrm --enable-v4l2-m2m`
     （WSL 装 `libdrm-dev:arm64`）；`h264_v4l2m2m` 暴露 `drm_prime nv12 yuv420p` + `hwaccel drm`。
   - 安装 `/opt/ffmpeg-venus`（bin+lib ~20 MB），打包 `out/rpi-ffmpeg/ffmpeg-venus-arm64.tar.gz`（10.5 MB，sha 前缀 `abf2d376464d`）。
2. **第一次 Firefox 测试**（手动 `LD_LIBRARY_PATH=/opt/ffmpeg-venus/lib`）：
   - Firefox 日志：`Initialising V4L2-DRM FFmpeg decoder` → `V4L2 codec h264_v4l2m2m` → `Choosing FFmpeg pixel format for V4L2
     video decoding.` → **`Requesting pixel format DRM PRIME`** → `V4L2 FFmpeg init successful` → `IsHardwareAccelerated=true`；
   - 但首帧失败：`avcodec_send_packet error: Input/output error (-5)`。dmesg：
     `T2r5 OPEN sid=40000003 AVC 128x128` → `PSC coded=640x368` → **`venus gen2 PSC out of range … out=128x128` → -ERANGE →
     session error 1001**，随后 Firefox 自动回退软解。
   - 原因：rpi-ffmpeg 的 `v4l2_decode_init()` 把 OUTPUT S_FMT 宽高设 0（让驱动经 PSC 上报），本驱动 Gen2 的
     `scratch()`/DPB 按**初始 S_FMT 提示**分配（`settings_change()` 有 `PSC 不得大于初始 out_width/out_height` 的范围保护），
     0 → 默认 128×128 → 640×368 越界。
3. **rpi-ffmpeg 小补丁**（`tools/rpi-ffmpeg-sky-dims.patch`，1 文件 1 处）：`v4l2_decode_init()` 把
   `avctx->coded_width/height`（缺省回退 `avctx->width/height`）传给 OUTPUT/CAPTURE S_FMT 宽高。
   Firefox 的 `InitHWCodecContext()` 已设 `mCodecContext->width/height = mInfo.mImage`（640×360）→ 驱动 `settings_change()`
   范围检查通过（640×368 == ALIGN16(360)）→ 硬解成功。
4. **烘焙进 rootfs**（`tools/build-sky-debian.sh`）：
   - 解包 `out/rpi-ffmpeg/ffmpeg-venus-arm64.tar.gz` 到 `/opt/ffmpeg-venus`；
   - **`/usr/bin/firefox-esr` 换成包装脚本**（源 `rootfs/debian/usr/local/bin/firefox-venus`，同内容也装
     `/usr/local/bin/firefox-venus`）：`LD_LIBRARY_PATH=/opt/ffmpeg-venus/lib` 后 `exec /usr/lib/firefox-esr/firefox-esr "$@"`；
     RDD 进程经 FSBroker 继承环境并 dlopen `/opt/ffmpeg-venus/lib/libavcodec.so.61`（实测 sandbox 允许）；
   - `firefox-esr.desktop` 的 `Exec` 改为 `/usr/bin/firefox-esr %u`（原为 `/usr/lib/firefox-esr/firefox-esr`）；
   - 顺手把之前「开机默认输出=耳机导致没声」也持久化修掉：`/etc/xdg/autostart/sky-audio-speaker.desktop` +
     `/usr/local/bin/sky-audio-speaker`（XFCE 登录后等待 pipewire 就绪，`pactl set-card-profile alsa_card.platform-sound Speaker`）。
     验证：自动登录后 `pactl list cards` → **`Active Profile: Speaker`** ✓。
   - 重打 rootfs：`709,123,044 B`（09:07，`Installed rpi-ffmpeg overlay ffmpeg-venus-arm64.tar.gz (abf2d376464d)`），
     boot img sha `49a06e07…`（09:06，内核同 0027 + DTS 4GB 内存修复）；部署（`OLD=skyroot.old-20261228-090752`）→ 重启上机验证。

## 烘焙后实测（`docs/m14-video/logs/20261228-0910-t4-firefox-hwdec-baked.txt`）
- 文件：`/opt/ffmpeg-venus/lib/libavcodec.so.61.19.101`、`/usr/bin/firefox-esr`（500 B 包装脚本）、
  `/usr/local/bin/firefox-venus`、`/etc/xdg/autostart/sky-audio-speaker.desktop`、desktop `Exec=/usr/bin/firefox-esr %u`。
- 直接 `firefox-esr file:///tmp/m14-h264/test.html`（无环境变量）→ venus 被 Firefox 使用：
  `PSC: 7  START cap: 7  DONE type2: 28  DONE type1: 35`；`/proc/…/fd/28 -> /dev/video1`；无 session error/over range。
- Firefox 日志：`V4L2 Got one frame output pts=…`（循环 60 帧多次）；截图见上。
- 之前验证日志：`20261228-0902-t4-firefox-v4l2-test.txt`（首次：PSC out of range）、
  `20261228-0903-t4-firefox-v4l2-test3.txt`（打补丁后：硬解成功）。

## 限制 / 待办（记录在案）
- **仅 H.264 8-bit**：venus Gen2 后端目前只实现 H.264；网页 VP9/AV1/HEVC 视频 Firefox 会回退软解（要等 HEVC/VP9 实现或浏览器侧软解）。
- **驱动侧仍有限制**：Gen2 要求初始 OUTPUT S_FMT ≥ 实际 coded 尺寸（`scratch()` 按初始提示分配；PSC 越界 -ERANGE）。本次靠
  rpi-ffmpeg 补丁解决 Firefox；其它不设 OUTPUT 尺寸的程序（如 rpi-ffmpeg CLI 不带尺寸、部分播放器）仍会触发 `PSC out of range`。
  **建议下一轮交 Gemini（驱动 0028）**：支持 PSC 尺寸大于初始 S_FMT（PSC 时重分配/最大化 scratch+DPB），使任意标准用户态都能用。
- rpi-ffmpeg 构建用 `--disable-autodetect`（无外部库：无 libx264/libdav1d/vaapi 等；原生解码器齐全，Firefox 解码/AAC 正常；
  系统 `ffmpeg` 仍为 Debian 原版，供 CLI/编码用）。
- 只在 Firefox 测了 640×360 2 s H.264 片段（循环）与截图；未测 720p/1080p Firefox 播放、长跑/功耗、多标签并发。
- 备份：`backup/m14/20261228-rpi-ffmpeg/`（ffmpeg-venus tar、rootfs tar、boot img、SHA256SUMS）。
