# M14-T3-r1 验收报告（Operator）：✅ 通过 —— 官方 Debian `ffmpeg h264_v4l2m2m` 与 `mpv --hwdec=v4l2m2m-copy` 直接硬解通过（640×360 / 1280×720 位精确 60 帧）

日期：2026-12-27 22:3x。编码：**Gemini**（T3-r1）。交付：
`kernel/patches-build/extra/0027-media-venus-sm4450-gen2-ffmpeg-compat.patch`
（改 `venus/{hfi_gen2.h,hfi_gen2_dec.c,vdec.c}`，全部 Gen2 门控；未改 tools/DTS/固件/rootfs/构建脚本）+
rpi-ffmpeg 方案评估（写入回报/brief §3.4）。

## 结论：✅ 通过（目标全达成，无回归）
- 补丁 dry-run（`--fuzz=0`，3 文件）通过；`--initramfs-only --boot-image` 构建通过（v4 boot sha `e91c2635…`，22:34；
  已备份 `backup/m14/20261227-T3/boot-0027/`）；上机 probe 正常（`non legacy binding` / `venus firmware: 14:video-firmware.2.6-…` /
  `venus Gen2 ready (dec=0x6002 enc=0x2002)`）；`trace_probe=N`。

## 测试结果（日志 `docs/m14-video/logs/20261227-2236-t3r1-verify.txt`）
### 1) `tools/m14-play-h264.sh test /tmp/m14-h264`（fresh dir）：`TEST_RC=0`
```
PASS ffmpeg h264_v4l2m2m bit-exact: /tmp/m14-h264/test_640x360.mp4 (60 frames)
PASS gst v4l2h264dec: /tmp/m14-h264/test_640x360.mp4
PASS ffmpeg h264_v4l2m2m bit-exact: /tmp/m14-h264/test_1280x720.mp4 (60 frames)
PASS gst v4l2h264dec: /tmp/m14-h264/test_1280x720.mp4
=== All T3 H.264 8-bit CLI checks passed ===
```
### 2) ffmpeg 稳定性（此前 6/6 次 0 帧，现在）
```
640x360  x5: rc=0 frames=60 tb=#tb 0: 1/30   （全部 5/5）
1280x720 x3: rc=0 frames=60                 （全部 3/3）
```
→ 不再出现 0 帧竞态，时间基 1/30 与软解一致（此前失败时 `#tb 1/15360`）。
### 3) mpv `--hwdec=v4l2m2m-copy`（`--vo=null --frames=30 --msg-level=vd=v,vo=v,ffmpeg=v`）
```
[vd] Using underlying hw-decoder 'h264_v4l2m2m'
[ffmpeg/video] h264_v4l2m2m: Using device /dev/video1
[ffmpeg/video] h264_v4l2m2m: driver 'qcom-venus' on card 'Qualcomm Venus video decoder' in mplane mode
Using hardware decoding (v4l2m2m-copy).
VO: [null] 640x360 nv12      /  VO: [null] 1280x720 nv12
Exiting... (End of file)   rc=0    （两个分辨率均无 VIDIOC_G_FMT 告警/无报错）
```
### 4) GStreamer 位精确回归（640×360，`20261227-2236-t3-gst-crop-compare2.txt`）
```
gst bytes=22118400 frames=60 buf_frame=368640 (640x384); sw bytes=20736000 frames=60 frame=345600 (640x360)
frames compared=60 cropped-content mismatches=0 pad_zero=True
RESULT: PASS gst v4l2h264dec bit-exact (640x360 content at frame front, 23040B zero pad)
```
（注：22:16 的旧比较日志用错了 UV 偏移假设，已用正确布局重跑/更正。）
### 5) 多帧/多次会话回归
```
[pass 1] decoded=24/24 out_done=24 cap_reused=22 eos_ev=1 mismatches=0 elapsed=164ms
probe-only open/QUERYCAP/close ok (driver=qcom-venus)
[pass 2] decoded=24/24 ... elapsed=164ms
sleeping 3s to exercise runtime suspend -> cold resume...
[pass 3] decoded=24/24 ... elapsed=169ms
PASS multiframe 24 frames x3 runs differing bytes=0   MF_RC=0
```
### 6) dmesg / 状态
- trace_probe=N：**0 条 `T2r`**、无 venus err/fail、无 session error/recovery、无挂死；WiFi SSH 正常；`runtime_status: active`（刚跑完，未到 autosuspend 延迟）。

## Gemini 的实现（已由结果证实，接受）
- **核心**：Gen2 下 `vdec_check_src_change()` 在「已 STREAMON(OUTPUT) 且已入队至少一帧 bitstream」
  （新增 `venus_gen2_dec_input_queued()`，在 `venus_gen2_dec_queue()` 成功入队 BUF_BS 后置位）时，调
  `vdec_gen2_wait_reconf()` 等待 `inst->reconf_wait` 最多 250 ms（PSC、EVT_SESSION_ERROR/系统错误、`vdec_gen2_release()`
  都会 `wake_up_all`；可被信号中断 `-ERESTARTSYS`）；`vdec_g_fmt()` 等待后在 `inst->lock` 下快照 `fmt_cap/width/height/色彩`。
  → FFmpeg `v4l2_try_start()` 的 `G_FMT(CAPTURE)` 直接拿到**真实后-PSC 格式**，第 0 包即成功，0 丢包；随后 FFmpeg 的
  `v4l2_handle_event()` 发现分辨率没变，只发空操作 `DECODER_CMD START`，不触发 reinit。
- **防御性**：`vdec_gen2_start(capture=true)` 在 `!inst->reconfig` 且已有输入入队时同样等 ≤250 ms（释放 `inst->lock` 后等待、
  重锁复检 `gen2/streamon_out/reconfig/!session_error/!sys_error`，超时仍 `-EPIPE` 且不拆 OUTPUT 会话）。
- **尺寸/裁剪为什么没改**：保持 `pix_mp.height = ALIGN(h,32)`（640×384 / 1280×736）与 COMPOSE crop（640×360 / 1280×720）——
  FFmpeg 用 `capture->width/height`（可见尺寸）做输出 frame 尺寸、用 `bytesperline * pix_mp.height` 算 NV12 UV 偏移；
  若把 pix_mp.height 改成可见高度，FFmpeg 与 GStreamer 的 UV 都会错位。`S_SELECTION` 维持 `-ENOTTY`（FFmpeg 忽略并沿用
  capture->width/height）。720p 参数（dec 1280×720、stride 1280、lines 736、nv12 1,413,120 B、set_stage=1）已核对。
- **兼容性**：legacy HFI 1xx/4xx 零改动；GStreamer/我们的测试先等 POLLPRI 再 G_FMT（`reconfig` 已 true，等待不触发、0 延迟）；
  `v4l2-ctl`/probe 的 G_FMT 在 STREAMON 前不等待；首包无 SPS/IDR 时 250 ms 超时返 `-EINVAL` 由 FFmpeg 下一包重试。
- **rpi-ffmpeg 评估（接受）**：T3 不需要替换系统 FFmpeg；仅后续零拷贝（`mpv --hwdec=v4l2m2m` 需 DRM_PRIME）或 Firefox
  `MOZ_ENABLE_V4L2=1` 硬解才需要 jc-kynesim/rpi-ffmpeg（7.1 分支，装 `/opt/ffmpeg-venus` + `LD_LIBRARY_PATH` 共存），另需
  freedreno A613 线性 NV12 DMABUF 的 EGL modifier 处理，建议作为后续专项。

## 遗留 / 未做（记录在案）
- 未测（本轮不需要，后续按需）：Xorg 窗口下 mpv 画面目检（本轮 `--vo=null`）、1080p/B 帧/seek/DRC 压测、长跑与功耗。
- 限制（Gemini 已说明）：元数据无 coded_width/height 的容器、实际分辨率大于初始 S_FMT（scratch `-ERANGE` 保护）、
  中途 DRC（FFmpeg reinit → STREAMOFF 会拆 Gen2 会话）仍未支持。
- HEVC 8-bit 解码：T4-design（Gemini 只读设计）进行中；VP9/编码/10-bit 本轮不做；AV1 固件不支持。

## 下一步
1. 等 T4-design（`docs/m14-video/HEVC8-DESIGN.md`）回报 → Operator 审设计 → 开 HEVC 8-bit 实现轮次。
2. 可选（按用户目标）：Xorg 下 mpv/GStreamer 播放窗口目检 + 1080p/长跑；后续浏览器（rpi-ffmpeg/DRM_PRIME）专项。
