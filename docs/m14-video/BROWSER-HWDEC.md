# M14-T3：SM4450（Redmi 12 5G `sky`）H.264 8-bit 硬件解码用户态与浏览器路径调研

> **实测补充（2026-12-27 T3，见 `docs/workflow/reviews/M14-T3-review.md`）**：本机 Debian 7.1.6 官方 `ffmpeg -c:v h264_v4l2m2m` 与 `mpv --hwdec=v4l2m2m-copy` **实测不可用**（稳定 0 帧；FFmpeg 上游 v4l2_m2m 在 PSC 之前对 `G_FMT(CAPTURE)=-EINVAL` 的处理时序竞态；strace 放慢后可完整解码）。**实测可用**：GStreamer `v4l2h264dec`（`gst-launch-1.0 filesrc … ! qtdemux ! h264parse ! v4l2h264dec ! videoconvert ! video/x-raw,format=NV12 ! filesink` 位精确 60/60 帧）。因此「最小立即可用」应改为 GStreamer；ffmpeg/mpv/Firefox 路径需 rpi-ffmpeg（v4l2_m2m 修复 + DRM_PRIME）或驱动侧兼容 workaround。


日期：2026-12-27。硬件与内核基线：SM4450 AR50-Lite VPU + 主线 `qcom-venus` HFI Gen2 后端（`/dev/video1` = `qcom-venus-decoder`，`V4L2_CAP_VIDEO_M2M_MPLANE`，**stateful** V4L2 M2M，输出线性 `NV12`，输入 Annex-B `H264` 8-bit）。

---

## 一、核心结论（一句话）

1. **T3 最小立即可落地 H.264 8-bit 硬解验证路径（无需自编译、直接用 Debian Trixie 官方包）**：
   - CLI / 逐帧校验：`ffmpeg`（`7:7.1.6-0+deb13u1`，内置 `h264_v4l2m2m`）；
   - 播放器硬解：`mpv --hwdec=v4l2m2m-copy`（Debian Trixie `mpv 0.40.0` + `libavcodec61`）以及 GStreamer `v4l2h264dec`（位于 **`gstreamer1.0-plugins-good`**，而非 `bad`）；
2. **让浏览器（Firefox / Chromium）原生硬解 H.264 8-bit 缺什么**：
   - **不需要也不推荐**写 `VA-API → stateful V4L2 M2M` 桥接驱动（VA-API 是 stateless slice 参数接口，而 Venus 是 stateful Annex-B 码流接口，强行转译需重建 SPS/PPS/slice header，维护成本高且上游无现成驱动；`libva-v4l2-request` 仅适用于 stateless Request API）。
   - **Firefox（`firefox-esr 153.x`）**：原生已有 V4L2-M2M 路径（Bugzilla [#1833354](https://bugzilla.mozilla.org/show_bug.cgi?id=1833354)、[#1965646](https://bugzilla.mozilla.org/show_bug.cgi?id=1965646)，`dom/media/platforms/ffmpeg/FFmpegVideoDecoder.cpp::InitV4L2Decoder()`），通过动态加载系统 `libavcodec` 调用 `h264_v4l2m2m`，但要求输出 **`AV_PIX_FMT_DRM_PRIME`（DMA-BUF 零拷贝）**。当前缺少两块拼图：
     1. rootfs 未安装 `libavcodec61`（导致连 AAC 软解 `audio/mp4a-latm` 也缺失）；
     2. Debian 上游 `libavcodec61`（FFmpeg 7.1.6）的 `h264_v4l2m2m` 仅输出 CPU 映射 `AV_PIX_FMT_NV12`，不含 `DRM_PRIME` 零拷贝补丁——需要像 `out/tmp/ref/dragon-q6a/kodi-iris` 那样编译 ABI 兼容的 **`jc-kynesim/rpi-ffmpeg`**（`libavcodec61` / FFmpeg 7.1 分支）放到 `/opt/ffmpeg-venus` 并用 `LD_LIBRARY_PATH` 覆盖，同时解决 Xorg/EGL 下 freedreno A613 的 DMABUF 线性 modifier（`DRM_FORMAT_MOD_LINEAR`）导入与 WebRender 卡顿（或切 Wayland）。
   - **Chromium（`chromium 156.x`）**：不链接系统 FFmpeg（自带 `libavcodec`、`libopenh264-8`）。上游原生 stateful V4L2 解码器（`media/gpu/v4l2/V4L2StatefulVideoDecoder`）需编译期开启 GN 参数 `use_v4l2_codec = true`（以及运行时 `--enable-features=AcceleratedVideoDecoder,AcceleratedVideoDecodeLinuxGL,AcceleratedVideoDecodeLinuxZeroCopyGL --ignore-gpu-blocklist` + 推荐 Wayland/EGL）。标准 Debian `arm64` 包是否编入 `use_v4l2_codec` 需装包后实测 `chrome://gpu` 或 `strings` 确认；若未编入，同样需重编 Chromium（1.1 GB RAM 机子上不实用，优先级远低于 `mpv`/`GStreamer`/`rpi-ffmpeg`）。

---

## 二、Debian Trixie（13）软件包核实依据

以下数据来自本机 WSL `debian-trixie` `apt-cache show` / `apt-cache search`（与 `tools/build-sky-debian.sh` 使用同一 Trixie 源）及 `tools/build-sky-debian.sh` 现状：

| 软件包 | Trixie 版本 | 关键依赖 / 实测依据 |
|---|---|---|
| `firefox-esr` | `153.9.0esr-1~deb13u1` | `Recommends: libavcodec63 \| ... \| libavcodec61 \| libavcodec-extra61`；**动态 `dlopen` 系统 `libavcodec`**。当前 `build-sky-debian.sh` 用 `mmdebstrap --variant=minbase` 不装 Recommends，导致 rootfs 缺少 `libavcodec61`（也是 `.xsession-errors` 报 `no decoder found for audio/mp4a-latm` 的直接原因）。 |
| `chromium` | `156.0.8078.159-1~deb13u1` | `Depends:` 含 `libopenh264-8`, `libdav1d7`, `libgbm1` 等，**不依赖系统 `libavcodec`**。 |
| `ffmpeg` / `libavcodec61` | `7:7.1.6-0+deb13u1` | Debian 标准构建已启用 V4L2 M2M，内置 `h264_v4l2m2m` 解码器（输出 `nv12`）；**不含** `DRM_PRIME` 零拷贝补丁（上游 FFmpeg 7.1 尚未合入 `rpi-ffmpeg` 的 `v4l2_m2m` DRM PRIME 输出）。 |
| `mpv` | `0.40.0-3+deb13u1` | 链接 `libavcodec61 (>= 7:7.1)`, `libdrm2`, `libegl1`, `libgbm1`, `libplacebo349`；原生支持 `--hwdec=v4l2m2m-copy`（配合 Debian `libavcodec61` 立即可用）和 `--hwdec=v4l2m2m`（配合 `rpi-ffmpeg` DRM PRIME 零拷贝）。 |
| `gstreamer1.0-plugins-good` | `1.26.2-1+deb13u3` | **提供 `libgstvideo4linux2.so` → stateful `v4l2h264dec`**（注意：stateful `v4l2h264dec` 在 **`good`** 里；`gstreamer1.0-plugins-bad` 里的 `v4l2codecs` 插件提供的是 stateless `v4l2slh264dec`，不适用于 Venus stateful 驱动）。 |
| `gstreamer1.0-plugins-bad` | `1.26.2-3+deb13u4` | 提供 `h264parse`（位于 `videoparsersbad`）等解析器，mp4/mkv 解封装送 `v4l2h264dec` 前通常需要 `h264parse`。 |
| `gstreamer1.0-tools` | `1.26.2-2` | 提供 `gst-launch-1.0`、`gst-inspect-1.0`。 |
| `v4l-utils` | `1.30.1-1` | 提供 `v4l2-ctl`，用于枚举 `/dev/video1` 格式与能力。 |
| `libva2` / `va-driver-all` | `2.22.0-3` | Trixie 源内仅包含 `mesa-va-drivers` / `intel-media-va-driver` / `i965-va-driver`，**没有任何 VA-API → V4L2 stateful 驱动**（freedreno 也不提供视频解码 VA-API）。 |

---

## 三、候选硬解验证与播放方案对比（按落地优先级）

### 方案 A（推荐首选，T3 立即验收）：`ffmpeg` `h264_v4l2m2m` CLI 校验
- **包**：`v4l-utils`, `ffmpeg`（自动拉取 `libavcodec61`）
- **验证命令**（已封装在 `tools/m14-play-h264.sh`）：
  ```bash
  # 1. 确认解码器已编译且设备可见
  v4l2-ctl --list-devices
  ffmpeg -hide_banner -decoders | grep h264_v4l2m2m

  # 2. 生成 640x360 & 1280x720 8-bit Baseline/Main H.264 测试片
  ffmpeg -hide_banner -y -f lavfi -i testsrc2=size=1280x720:rate=30:duration=4 \
      -pix_fmt yuv420p -c:v libx264 -profile:v baseline -bf 0 -g 30 /tmp/test_720p.mp4

  # 3. 硬件解码并做 bit-exact framemd5 对比（参考 dragon-q6a/kodi-iris/tests/bitexact.sh）
  ffmpeg -hide_banner -v error -c:v h264         -i /tmp/test_720p.mp4 -pix_fmt nv12 -f framemd5 /tmp/sw.md5
  ffmpeg -hide_banner -v error -c:v h264_v4l2m2m -i /tmp/test_720p.mp4 -pix_fmt nv12 -f framemd5 /tmp/hw.md5
  diff -u /tmp/sw.md5 /tmp/hw.md5 && echo "PASS bit-exact"
  ```
- **预期结果**：`diff` 零差异；配合 `echo 1 | sudo tee /sys/module/venus_core/parameters/trace_probe` 可在 `dmesg` 看到 `open by ffmpeg[...]`、`T2r5 OPEN`、`T2r5 PSC`、`T2r5 DONE`；`cat /sys/devices/platform/soc@0/aa00000.video-codec/power/runtime_status` 在解码时变为 `active`，结束后回到 `suspended`。

### 方案 B（推荐桌面播放器，T3 立即验收）：`mpv --hwdec=v4l2m2m-copy`
- **包**：`mpv`（依赖 `libavcodec61`）
- **播放命令**：
  ```bash
  # X11 桌面下立即可用（先走 copy 路径避开 Xorg/EGL DMABUF 兼容坑）
  mpv --hwdec=v4l2m2m-copy --msg-level=vd=v /tmp/test_720p.mp4
  ```
- **确认走硬解的证据**：
  1. `mpv` 日志出现 `Using hardware decoding (v4l2m2m-copy)` 及 `h264_v4l2m2m`；
  2. 播放期间 `fuser -v /dev/video1` 或 `lsof /dev/video1` 显示 `mpv` 占用 `/dev/video1`；
  3. 开启 `trace_probe=1` 后 `dmesg` 出现 `open by mpv[...]`；
  4. 对比 `--hwdec=no` 与 `--hwdec=v4l2m2m-copy` 的 `top`/`pidstat` CPU 占用（720p/1080p 明显下降）。

### 方案 C（零拷贝直出 / 管线测试，T3 可同步验证）：GStreamer `v4l2h264dec`
- **包**：`gstreamer1.0-tools`, `gstreamer1.0-plugins-base`, `gstreamer1.0-plugins-good`, `gstreamer1.0-plugins-bad`
- **验证与播放命令**：
  ```bash
  gst-inspect-1.0 v4l2h264dec

  # 无显示纯硬解吞吐测试
  gst-launch-1.0 filesrc location=/tmp/test_720p.mp4 ! qtdemux ! h264parse ! \
      v4l2h264dec ! fakesink

  # X11 窗口播放（glimagesink 可尝试 DMABUF/EGL，若 Xorg/A613 异常退回 xvimagesink/ximagesink）
  gst-launch-1.0 filesrc location=/tmp/test_720p.mp4 ! qtdemux ! h264parse ! \
      v4l2h264dec ! videoconvert ! ximagesink
  ```
- **备注**：GStreamer 的 `v4l2h264dec` 原生支持 `VIDIOC_EXPBUF`（DMABUF）输出，后续接 `glimagesink` / `kmssink` / Wayland `waylandsink` 无需 `rpi-ffmpeg` 即可测零拷贝。

### 方案 D（进阶：零拷贝 DRM PRIME → Firefox / mpv / Kodi，T3b/T4）
参考本仓库本地镜像 `out/tmp/ref/dragon-q6a/kodi-iris/`（QCS6490 + 主线 iris HFI Gen2 + Mesa freedreno 实测架构）：
1. **编译 `jc-kynesim/rpi-ffmpeg` 匹配 Debian Trixie `libavcodec61`（FFmpeg 7.1.x）** 安装到 `/opt/ffmpeg-venus`，不替换系统包，通过 `LD_LIBRARY_PATH=/opt/ffmpeg-venus/lib` 注入给 `mpv`、`kodi` 或 `firefox-esr`。
2. **注意 `dragon-q6a` 已踩过的两个坑（SM4450 同为 freedreno + Gen2，几乎必然遇到）**：
   - `FF_V4L2_QUIRK_REOPEN_AFTER_DRAIN`（`dragon-q6a/kodi-iris/patches/0005`）：seek 前 drain 后需重开会话（与我们当前 `STREAMOFF` 关闭 Gen2 会话语义吻合）；
   - **EGL 线性 modifier shim**（`dragon-q6a/kodi-iris/shim/egl_linear_shim.c`）：向 freedreno Mesa 导入线性 NV12 DMABUF 时必须带 `DRM_FORMAT_MOD_LINEAR`，否则 `eglCreateImageKHR` 报 `0x3003`。
3. **针对 Firefox 的额外前置条件**：
   - 先装 `libavcodec61`（可顺带修掉 AAC 缺失），再测 `MOZ_ENABLE_V4L2=1 MOZ_LOG="PlatformDecoderModule:5" firefox-esr` 确认 Debian Trixie arm64 的 `firefox-esr 153` 是否编译开启了 `MOZ_ENABLE_V4L2`；
   - `about:config` 设置 `media.hardware-video-decoding.force-enabled = true`（若需避免内置软解 `ffvpx` 抢占，可按需测试 `media.ffvpx.enabled = false`）；
   - 若使用 `rpi-ffmpeg` DRM PRIME，需确保 capture buffer 数足够（≥20–32，避免 WebRender 持有 DMABUF 导致 V4L2 capture 队列饥饿；SM4450 H.264 驱动目前返回 `fw_min_cnt=18`，`REQBUFS` 已允许用户态申请到 `VIDEO_MAX_FRAME=32`）；
   - **内存约束提醒**：设备仅 **1157 MB RAM**，Firefox 多进程本身吃紧且 Xorg 下 Adreno 613 WebRender 存在 `WaitFlushedEvent::Run` 延迟；日常观影/测试强烈建议优先用轻量级 `mpv` 或 `gst-launch-1.0`，浏览器硬解作为 T4 专项（并考虑 Wayland 替代 Xorg 以改善 EGL/DMABUF 合成）。

---

## 四、给 Operator 的 T3 rootfs 加包清单与验收步骤

### 1. 建议加入 `tools/build-sky-debian.sh` 的最小包清单（T3）
```text
v4l-utils
ffmpeg
libavcodec-extra61
mpv
gstreamer1.0-tools
gstreamer1.0-plugins-base
gstreamer1.0-plugins-good
gstreamer1.0-plugins-bad
```
说明：
- `libavcodec-extra61`（或 `ffmpeg` 自带的 `libavcodec61`）同时解决 Firefox 的 `audio/mp4a-latm`（AAC）软解缺失，并把 `h264_v4l2m2m` 装进系统；
- 若想尽量控制 rootfs 体积（1.1 GB RAM 设备），**最小验证集合**可只加 `v4l-utils,ffmpeg,mpv`（~80 MB 左右）；需要测 GStreamer `v4l2h264dec` 时再加上 `gstreamer1.0-tools,gstreamer1.0-plugins-base,gstreamer1.0-plugins-good,gstreamer1.0-plugins-bad`；
- **不需要**安装 `libva*` / `vainfo` / `mesa-va-drivers`（对 Venus stateful M2M 无用）。

### 2. 重打 rootfs 后的 T3 实测命令
将 `tools/m14-play-h264.sh` 传到设备运行：
```bash
bash /tmp/m14-play-h264.sh check      # 查设备节点、ffmpeg/gst/mpv 能力
bash /tmp/m14-play-h264.sh test       # 生成 360p+720p H.264 8-bit 并跑 ffmpeg h264_v4l2m2m bit-exact 校验 + gst fakesink
bash /tmp/m14-play-h264.sh play /tmp/m14-h264/test_720p.mp4   # 用 mpv --hwdec=v4l2m2m-copy 播放
```
如需在 dmesg 观察硬解调用者与逐包详情（默认已静音）：
```bash
echo 1 | sudo tee /sys/module/venus_core/parameters/trace_probe
# ... 运行测试后关闭 ...
echo 0 | sudo tee /sys/module/venus_core/parameters/trace_probe
```
顺带检查 Firefox 是否带 `MOZ_ENABLE_V4L2`：
```bash
MOZ_ENABLE_V4L2=1 MOZ_LOG="PlatformDecoderModule:5" firefox-esr --headless about:support 2>&1 | grep -iE 'v4l2|ffmpeg|libavcodec' | head -30
```
