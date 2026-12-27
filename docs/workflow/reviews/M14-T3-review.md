# M14-T3 验收报告（Operator）：rootfs 加视频用户态包并重打部署；GStreamer `v4l2h264dec` 硬解 **60 帧位精确 PASS**；
# Debian 官方 `ffmpeg h264_v4l2m2m` / `mpv --hwdec=v4l2m2m-copy` **稳定失败（0 帧）**，根因已定位（FFmpeg v4l2_m2m 对 `G_FMT=-EINVAL` 的处理）

日期：2026-12-27 22:0x–22:2x。执行：**Operator**（rootfs 包列表修改、重打、部署、上机验证与根因分析）。

## 1. rootfs 改动 / 构建 / 部署
- `tools/build-sky-debian.sh` 新增（M14 T3 用户态）：
  ```
  packages+=,v4l-utils,ffmpeg,libavcodec-extra61,mpv
  packages+=,gstreamer1.0-tools,gstreamer1.0-plugins-base,gstreamer1.0-plugins-good,gstreamer1.0-plugins-bad
  ```
- 全量重打（mmdebstrap ~16 min）：rootfs tar 698,607,079 B（22:08）、boot image sha `d275ddbe…`（21:52，内核同 0026）；
  部署 22:09（`OLD=skyroot.old-20261227-220916`）→ `reboot -f` → fastboot boot → SSH 正常（uptime 16s）。
- 包已装（`backup/m14/20261227-T3/dpkg-installed.txt`，885 包）：`ffmpeg 7:7.1.6-0+deb13u1`、`libavcodec-extra61 7:7.1.6`、
  `mpv 0.40.0-3+deb13u1`、`v4l-utils 1.30.1-1`、`gstreamer1.0-tools 1.26.2-2`、`plugins-base/good 1.26.2-1+deb13u3`、
  `plugins-bad 1.26.2-3+deb13u4`。
- **已备份 T3 产物**（移动硬盘空间足够）：`backup/m14/20261227-T3/` — `sky-debian-boot-v4-T3.img`、
  `sky-debian-rootfs-arm64-T3.tar.zst`、`sky-debian-initramfs-T3.cpio.gz`、`kernel/{Image,dtb,.config,Module.symvers,kernelrelease}`、
  `dpkg-installed.txt`、`SHA256SUMS`。

## 2. 上机结果
### 2.1 能力检查（`tools/m14-play-h264.sh check`，日志 `docs/m14-video/logs/20261227-2211-t3-play-h264.txt`）
- `v4l2-ctl --list-devices`：`Qualcomm Venus video decoder: /dev/video1`、`encoder: /dev/video0`；
  `/dev/video1` CAPTURE=`NV12`，OUTPUT=`H264`（dyn-resolution）。
- `ffmpeg -decoders`：`h264_v4l2m2m` 等 9 个 v4l2m2m 解码器在。
- `gst-inspect-1.0 v4l2h264dec`：`V4L2 H264 Decoder`（Plugin `video4linux2` = `gstreamer1.0-plugins-good`，v1.26.2）。
- `mpv 0.40.0` 在；`trace_probe=N`。

### 2.2 GStreamer `v4l2h264dec`：✅ **位精确 PASS（60/60 帧）**
```
gst-launch-1.0 -q filesrc location=test_640x360.mp4 ! qtdemux ! h264parse ! v4l2h264dec \
    ! videoconvert ! video/x-raw,format=NV12 ! filesink location=gst.nv12      → rc=0
```
- 产物 22,118,400 B = 60 帧 × 368,640 B（640×384×1.5，buffer 带对齐填充）。
- 与 `ffmpeg -c:v h264` 软解 raw NV12（60 帧 × 345,600 B = 640×360）逐帧比对：
  **每帧前 345,600 B（640×360 裁剪后的 Y+UV，Gst 已应用裁剪）与软解完全一致，其后 23,040 B 为 0 填充 → 60/60 帧 0 差异**。
  （日志 `20261227-2216-t3-gst-verify.txt`、`20261227-2216-t3-gst-crop-compare.txt`：`frames with cropped-content-in-front layout matching: 60 /60`）
- 说明：GStreamer stateful `v4l2h264dec` + venus Gen2 真实硬解可用（解码→`videoconvert`→NV12→文件）。

### 2.3 FFmpeg（Debian 7.1.6）`h264_v4l2m2m`：❌ 稳定失败（0 帧）
- `ffmpeg -v error -y -c:v h264_v4l2m2m -i test_640x360.mp4 -pix_fmt nv12 -f framemd5 out.md5`：
  **6/6 次 `rc=0 frames=0`**（`20261227-2213-t3-ffmpeg-loop.txt`；`h264_v4l2m2m` 头 `#tb 0: 1/15360`、无帧）。
- ffmpeg debug（`20261227-2213-t3-ffmpeg-debug.txt`）：`output: H264 16 buffers initialized: 0640x0360 …` 后
  `VIDIOC_G_FMT ioctl`（WARNING）**重复 56+3 次** → `[in#0] EOF while reading input` → 0 帧；
  从未打印 `capture … initialized`（capture 队列没建起来）。
- venus trace（trace_probe=1，失败现场，`20261227-2214-t3-ffmpeg-fail-fulltrace.txt`）：
  ```
  open by ffmpeg[2123] → vcodec0 ON → preset 0xb0080 0x3->0x0 → resume gen2 → pm_get → OPEN sid=40000011 AVC 640x368
  → START port=1 → rx OPEN/SUBSCRIBE×2/START ack → rx 0x100000c(PSC) → PSC sid=40000011 coded=640x368 crop=0,0,0,8 min=5 → PSC done ret=0
  → QBUF type=1 ×16（ffmpeg 灌入16个输出缓冲）→ **DONE type=1: 0, DONE type=2: 0, 无 capture 启动**
  → stop_streaming/STOP/CLOSE（未发 DRAIN）→ 干净退出（无错误/无挂死）
  ```
- **对照（strace 放慢时序后成功）**：`strace -f -e trace=ioctl ffmpeg …` 同命令完整解码 60 帧
  （`20261227-2212-t3-ffmpeg-venus-trace.txt`：PSC → capture START/reconfig → 60× DONE type=2 → DRAIN → LAST；
  ioctl 统计 `20261227-2212-t3-ffmpeg-strace-ioctl.txt`：QBUF 140 / DQBUF 105 / DQEVENT 2；退出 0）。

**根因（FFmpeg 上游 7.1 `libavcodec/v4l2_m2m_dec.c` × 主线 venus 语义的时序竞态）**：
- FFmpeg `v4l2_receive_frame()`：enqueue 一个输出包后调 `v4l2_try_start()`；`v4l2_try_start()` 在 STREAMON(OUTPUT) 后
  立刻 `VIDIOC_G_FMT(CAPTURE)`，**失败即 `goto fail`（丢包，ret=0）**，只有下一次 receive 才重试。
- 驱动（主线 venus `vdec_check_src_change()`）：app 若订阅 `V4L2_EVENT_SOURCE_CHANGE` 且 `codec_state==INIT` 且
  `!reconfig`（即固件尚未发 PSC）→ `G_FMT(CAPTURE)` 返回 `-EINVAL`；而 PSC 需要固件先处理第一包（实测 OPEN→PSC ~10 ms）。
- 无 strace 时 FFmpeg 在 <10 ms 内把 60 个包全部跑完（G_FMT 一直 EINVAL，每次丢包），PSC 到达前就 EOF 关流 → 0 帧；
  strace 放慢后 PSC 先到、G_FMT 成功 → 完整解码。**驱动 PSC/SOURCE_CHANGE 处理本身正常**（我们的测试程序、GStreamer、
  放慢后的 ffmpeg 都解出位精确帧）。
- 结论：Debian 官方 ffmpeg（上游 v4l2_m2m）在 venus 这类「先要首包才出 SOURCE_CHANGE」的 stateful 解码器上不可靠；
  rpi-ffmpeg（jc-kynesim，dragon-q6a 用的就是它）对 SOURCE_CHANGE/EINVAL 做了完整重试与 DRM_PRIME 支持。

### 2.4 `mpv --hwdec=v4l2m2m-copy`：❌ 失败（同一 FFmpeg v4l2_m2m 解码器）
- `mpv --no-audio --vo=null --hwdec=v4l2m2m-copy --frames=10 …`：debug 里 `[ffmpeg/video] h264_v4l2m2m: VIDIOC_G_FMT ioctl` 刷屏，
  `Exiting... (Errors when loading file)`（`20261227-2213-t3-ffmpeg-loop.txt`）。
- 可切换 GStreamer 后端播放（`gst-launch … ! v4l2h264dec ! videoconvert ! ximagesink`）或等 rpi-ffmpeg。

### 2.5 其它
- dmesg（trace off 正常解码后）：无 venus 错误、无挂死；`T2r` 行只来自前面 trace_probe=1 的诊断。
- `tools/m14-play-h264.sh` 小修（Operator）：`gst-inspect-1.0 v4l2h264dec | head` 在 `pipefail` 下误报 unavailable → 改用
  `gst-inspect >/dev/null 2>&1` 判断；`verify_clip` 的 ffmpeg `framemd5` 补 `-y`；`do_test` 不再首次失败即中止（收集后返回）；
  gst 段改为 `v4l2h264dec ! videoconvert ! NV12 ! filesink` 落 raw 文件 + fakesink；ffmpeg 失败处加注释指向本报告。

## 3. 结论 / 下一步
- ✅ T3 rootfs（v4l-utils/ffmpeg/libavcodec-extra61/mpv/gstreamer1.0-*）已装并上机；**GStreamer `v4l2h264dec` 硬解 H.264 8-bit
  位精确通过（60/60 帧）**。
- ❌ 官方 Debian `ffmpeg h264_v4l2m2m` 与 `mpv --hwdec=v4l2m2m-copy` 不可用（上游 v4l2_m2m 的 SOURCE_CHANGE/EINVAL 时序问题）。
- 待定方向（下一轮，建议交 Gemini 写代码/方案）：
  1. **驱动侧兼容 workaround**（让官方 ffmpeg/mpv 直接可用）：Gen2 下 `G_FMT(CAPTURE)` 在未出 PSC 时返回当前格式而不是
     `-EINVAL`（并/或 capture `STREAMON` 等待 reconfig 到上限 ~200 ms），让 ffmpeg `try_start` 能通过；需回归我们的
     测试程序/GStreamer、检查 v4l2-compliance；顺带确认像素格式/stride/crop 上报一致。
  2. **用户态 rpi-ffmpeg**：为 Debian trixie arm64 构建 rpi-ffmpeg（v4l2_m2m 修复 + DRM_PRIME 零拷贝）——同时是 Firefox 硬解
     （`BROWSER-HWDEC.md`：libavcodec61 已在 + rpi-ffmpeg DRM_PRIME + EGL modifier）与 `mpv --hwdec=v4l2m2m` 零拷贝的前置。
  3. 浏览器路径：Firefox 装 libavcodec61 已具备（trixie ffmpeg 已拉入），但需 rpi-ffmpeg 的 DRM_PRIME；Chromium 需 GN
     `use_v4l2_codec=true` 构建。
- 日志：`docs/m14-video/logs/20261227-2211-t3-play-h264.txt`、`-2212-t3-ffmpeg-{strace-ioctl,venus-trace}.txt`、
  `-2213-t3-{test-retry,ffmpeg-loop,ffmpeg-debug}.txt`、`-2214-t3-ffmpeg-fail-fulltrace.txt`、
  `-2216-t3-gst-verify.txt`、`-2216-t3-gst-crop-compare.txt`。
- 备份/状态：`backup/m14/20261227-T3/`、`docs/STATE-20261227.md`。
