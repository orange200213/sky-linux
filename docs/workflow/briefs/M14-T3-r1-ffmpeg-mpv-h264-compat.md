# M14-T3-r1（接手：Gemini）— 让 Debian 官方 `ffmpeg h264_v4l2m2m` 与 `mpv --hwdec=v4l2m2m-copy` 直接硬解 H.264 8-bit

> **自包含任务包**（新会话无需读旧对话）。角色：**你=改 venus 驱动（+ 可选文档/方案）/ 不改 rootfs**；
> **Operator=构建/上机/抓日志/改 rootfs/git**。目标：**官方 Debian ffmpeg（7.1.6）`h264_v4l2m2m` 和 mpv 直接可用**，
> 同时不破坏现有 H.264 成果与 GStreamer。AV1 不支持；VP9/编码本轮不碰。

## 0. 一句话背景
H.264 8-bit 驱动解码已稳定：`tools/m14-venus-multiframe.c` 3 次 pass（首跑/热复用/冷唤醒）位精确；
**GStreamer `v4l2h264dec` 位精确 60/60 帧**；但 **Debian 官方 `ffmpeg -c:v h264_v4l2m2m` 与 `mpv --hwdec=v4l2m2m-copy` 稳定 0 帧**。
根因已定位（见 §1），需要你做**驱动侧兼容 workaround**（首选）让官方 ffmpeg/mpv 直接跑通。

## 1. 现场与根因（Operator 已定位）
- 设备：Redmi 12 5G「sky」SM4450；仓库 `D:\redmi125g`（WSL `/mnt/d/redmi125g`）；内核缓存树
  `/root/sky-build/linux-7.3-2d2255712702`（**只增量，不许 clean/删**；当前树含 `0018..0026`）。
- rootfs 现状（T3，已部署）：`ffmpeg 7:7.1.6-0+deb13u1`、`libavcodec-extra61`、`mpv 0.40.0`、`v4l-utils 1.30.1`、
  `gstreamer1.0-tools/plugins-base/plugins-good/plugins-bad`（1.26.2）。**你不需要改 rootfs**。
- venus 驱动：`drivers/media/platform/qcom/venus/`（AR50-Lite + HFI Gen2 后端，补丁 `0018..0026`）：
  - `hfi_gen2.c/h`（HFI Gen2 核心/命令/包）、`hfi_gen2_dec.c/h`（H.264 8-bit 解码会话：OPEN/START/SUBSCRIBE/
    PROP/BUFFER/DRAIN/STOP/CLOSE、PSC(settings_change)、buffer_done）；
  - `vdec.c`（Gen2 分支：`vdec_gen2_start/release`、`vdec_check_src_change`（主线 venus 原逻辑）、格式协商、
    `vdec_s_fmt/g_fmt`）、`pm_helpers.c`（VCODEC0 电源绑定 `core_power_v4`）、`hfi_venus.c`、`vdec.c` 的 0025/0026 改动；
  - 模块参数 `venus_core.trace_probe`（默认 `N`，`echo Y > /sys/module/venus_core/parameters/trace_probe` 热开；
  错误路径 `dev_err/dev_warn` 保留）。**保持默认静音**。
- 测试工具/脚本：`tools/m14-venus-multiframe.c`（24 帧 320×256 Baseline H.264 8-bit + 逐帧 NV12 SHA-256；
  `out/tmp/m14-t2-r6/venus-multiframe`）、`tools/m14-venus-first-frame.c`、
  `tools/m14-play-h264.sh`（`check` / `test [dir]` / `play` / `gst`；`test` 会用 ffmpeg 生成 640x360 与
  1280x720 的 2 s H.264 8-bit baseline 剪辑，分别跑 ffmpeg `h264_v4l2m2m` framemd5 与软解对比 + GStreamer `v4l2h264dec`）。
- **官方 ffmpeg 失败现场**（日志 `docs/m14-video/logs/`，见 §7）：
  - 6/6 次 `ffmpeg -v error -y -c:v h264_v4l2m2m -i test_640x360.mp4 -pix_fmt nv12 -f framemd5 out.md5` →
    `rc=0` 但 `frames=0`（只写头 `#tb 0: 1/15360`）。
  - ffmpeg debug（`20261227-2213-t3-ffmpeg-debug.txt`）：`output: H264 16 buffers initialized: 0640x0360, sizeimage 01474560`
    → `VIDIOC_G_FMT ioctl`（WARNING）重复 56+3 次 → `[in#0] EOF while reading input` → 0 帧；从未出现
    `capture … initialized`。
  - venus trace（`20261227-2214-t3-ffmpeg-fail-fulltrace.txt`）：驱动侧一切正常——
    `OPEN sid=… AVC 640x368` → `START port=1` → ack OPEN/SUBSCRIBE×2/START → **`0x100000c`(PSC) → `PSC coded=640x368
    crop=0,0,0,8 min=5 → PSC done ret=0`** → `QBUF type=1 ×16` → **DONE 0**（无 capture START、无 port=2）→
    ffmpeg 直接 STOP/CLOSE（未发 DRAIN）→ 干净退出（无错误无挂死）。
  - **strace 放慢后成功**：`strace -f -e trace=ioctl` 下同命令完整解码 60 帧
    （`20261227-2212-t3-ffmpeg-venus-trace.txt`：PSC → capture START/reconfig → 60× DONE type=2 → DRAIN → LAST；
    `20261227-2212-t3-ffmpeg-strace-ioctl.txt`：QBUF 140 / DQBUF 105 / DQEVENT 2；`S_SELECTION = ENOTTY`）。
  - **根因（FFmpeg 上游 `libavcodec/v4l2_m2m_dec.c`（n7.1，源码在 WSL `/root/m14-ref/ffmpeg/`）× 主线 venus 语义）**：
    - FFmpeg `v4l2_receive_frame()`：enqueue 一个输出包后调 `v4l2_try_start()`；`v4l2_try_start()` 在
      STREAMON(OUTPUT) 后**立刻** `ioctl(VIDIOC_G_FMT, CAPTURE)`；**只要它失败就 `goto fail`（丢包，ret 被置 0）**，
      下一次 receive 才重试（`libavcodec/v4l2_m2m_dec.c: v4l2_receive_frame/v4l2_try_start`）。
    - 主线 venus `vdec_check_src_change()`（`vdec.c`）：app 订阅 `V4L2_EVENT_SOURCE_CHANGE` 且
      `codec_state == VENUS_DEC_STATE_INIT` 且 `!inst->reconfig`（即固件尚未发 PSC）→ **`G_FMT(CAPTURE)` 返回 `-EINVAL`**。
      PSC 需要固件先收到首包（实测 OPEN→PSC ~10 ms）。
    - 无 strace 时 FFmpeg 在 <10 ms 内把 60 个包全跑完（G_FMT 每次 `-EINVAL` → 丢包/失败），PSC 到达前就 EOF 关流 → 0 帧；
      strace 放慢后 PSC 先到 → 完整解码。**驱动 PSC/SOURCE_CHANGE 处理本身正常**（我们的工具、GStreamer、放慢后的
      ffmpeg 都位精确解出）。
- mpv `--hwdec=v4l2m2m-copy` 用同一 FFmpeg v4l2_m2m 解码器，同样失败。
- 参考：`docs/workflow/reviews/M14-T3-review.md`、`docs/m14-video/BROWSER-HWDEC.md`、`docs/STATE-20261227.md`。

## 2. 目标与验收标准（Operator 上机）
**目标**：官方 Debian `ffmpeg h264_v4l2m2m` 与 `mpv --hwdec=v4l2m2m-copy` 在 `/dev/video1` 上直接硬解 H.264 8-bit，
位精确 / 可正常播放；且不回归现有功能。
验收（Operator 跑 `tools/m14-play-h264.sh test /tmp/m14-h264` 与 `mpv ...`）：
1. `PASS ffmpeg h264_v4l2m2m bit-exact: /tmp/m14-h264/test_640x360.mp4 (60 frames)`（帧尺寸/像素与软解一致！见 §3.3）；
   1280x720 同样 PASS（若 720p 驱动有额外问题也需修）。
2. GStreamer `v4l2h264dec` 仍 PASS（且内容位精确，当前是 60/60 帧；别破坏它的裁剪/填充约定）。
3. `mpv --no-audio --vo=null --hwdec=v4l2m2m-copy --frames=<N> <file>` 正常解出 N 帧不报错
   （`Using hardware decoding (v4l2m2m-copy)`；可加 `--msg-level=vd=v` 看日志）。
4. `tools/m14-venus-multiframe /dev/video1` 仍 3 次 pass 全 PASS（`PASS multiframe 24 frames x3 runs differing bytes=0`），
   无挂死/无 venus 错误、`trace_probe` 默认仍静音（0 条 T2r 刷屏）、WiFi/BT/显示无回归。
5. dmesg 正常解码无 `venus ... err/fail`；如触发 recovery 也要能自愈。

## 3. 建议方向（自行判断取舍，给出依据）
### 3.1 兼容 G_FMT（核心）
- Gen2 下让 `VIDIOC_G_FMT(CAPTURE)` 在「已订阅 SOURCE_CHANGE、`codec_state==INIT`、尚未 PSC」时**不返回 `-EINVAL`**，
  而是返回一个当前可用的 CAPTURE 格式（NV12，尺寸 = 当前 `inst->out_width/out_height` 或其对齐值，见 3.3 的裁剪问题），
  使 FFmpeg `v4l2_try_start()` 的 G_FMT 成功 → 它会继续 `S_SELECTION`（ENOTTY 可忽略）→ `ff_v4l2_context_init(capture)`
  （S_FMT/REQBUFS/QBUF/STREAMON capture）。
- 注意：主线 `vdec_check_src_change()` 还影响「不支持 events 的老 app」路径；改 Gen2 时把 legacy HFI 1xx/4xx 逻辑保持原样
  （用 `inst->core->res->hfi_gen2` 门控）。检查我们的 `tools/m14-venus-*.c`、GStreamer 是否依赖原来 G_FMT=-EINVAL 的语义
  （它们都是等 POLLPRI + DQEVENT 后再 G_FMT/S_FMT；改成直接可读应无害，但要实测）。
### 3.2 capture STREAMON 等 PSC（`vdec_gen2_start(capture=true)`）
- 当前 `vdec_gen2_start(inst, true)` 要求 `inst->streamon_out && inst->reconfig`，否则 `-EPIPE`。FFmpeg 会在 PSC 到达前就
  `STREAMON(CAPTURE)`：建议改成 `wait_event_timeout(&inst->reconf_wait, inst->reconfig, msecs_to_jiffies(200~500))`
  （可重试/返回 `-EAGAIN` 或 `-ERESTARTSYS` 需看 ffmpeg 能不能处理；目的是让已入队的输入包触发固件 PSC 后继续），
  随后 `venus_gen2_dec_start(inst, true)` 用真实 `dec->width/height`。
- 同时检查 `vdec_gen2_start(capture)` 里 `venus_helper_process_initial_cap_bufs()`、`inst->width/height` 与
  `setup_raw()`（`inst->width == dec->width(ALIGN16)`、`inst->height == lines(ALIGN32)`、pixfmt NV12）是否匹配 FFmpeg
  传下来的 S_FMT（FFmpeg 会用 G_FMT 得到的宽高再 S_FMT；见 §3.3）。
### 3.3 输出尺寸 / 裁剪（ffmpeg 位精确的关键）
- FFmpeg 的 `test` 用 **framemd5** 与软解比对：软解帧 640×360（可见尺寸）；硬件当前解码器内部是 coded 640×368（`ALIGN16`）
  / lines 384（`ALIGN32`），PSC 报 `coded=640x368 crop=0,0,0,8`（可见 640×360）。
- FFmpeg 走 `VIDIOC_S_SELECTION`（我们目前 ENOTTY）→ 再用 `capture->format.width/height`；若我们只提供 640×384，
  ffmpeg 输出帧将是 640×384 → framemd5 尺寸不同 → 不 PASS；mpv 播放窗口也可能显示带填充。
- 可选方案（选一并说明）：
  a. G_FMT/S_FMT/`vdec_g_fmt` 对 Gen2 报**可见尺寸**（`inst->out_width × inst->out_height`，PSC 后为可见宽高 640×360），
     并让内部 buffer/stride 用 lines/对齐尺寸（`bytesperline`/`sizeimage` 按对齐，或让 vb2 的 plane size 足够），
     注意 V4L2 约定 `bytesperline` 可大于宽度；
  b. 实现 `VIDIOC_G_SELECTION/S_SELECTION`（V4L2_SEL_TGT_CROP/COMPOSE）上报 crop=8 底边 → FFmpeg `v4l2_try_start`
     会读回并 `capture->height=360`；
  c. 若 GStreamer 依赖现有「G_FMT 给 640×384 + 内容 640×360 在前 345600 B」行为，改后需回归验证 gst（必要时同时修 driver/gst 期望）。
- GStreamer 现状参考：`20261227-2216-t3-gst-crop-compare.txt`（gst 输出每帧 368640 B，前 345600 B = 640×360 内容
  与软解逐字节一致 + 23040 B 零填充）。
### 3.4 备选用户态（若 3.1–3.3 驱动 workaround 仍有无法解决的 FFmpeg 限制）
- 给出 **rpi-ffmpeg（jc-kynesim，7.1/8.x）** 方案：为 Debian trixie arm64 构建/替换 `libavcodec` 的可行性、与 Debian 包共存方式
  （LD_LIBRARY_PATH / 替换 libavcodec61）、mpv 与 Firefox（DRM_PRIME 零拷贝）收益、估时/风险。只写方案，不做 rootfs 改动。
- 不要为此改 ffmpeg 源码打包进 rootfs（除非你评估后强烈建议且 Operator 同意）。

## 4. 约束 / 红线（同前）
- 不碰设备、不 commit/push、不跑全量构建；缓存树 `/root/sky-build/linux-7.3-2d2255712702` 只增量。
- 补丁放 `kernel/patches-build/extra/`，编号 **0027** 起（对含 0018..0026 的树 `patch -p1 --dry-run --forward --fuzz=0` 过）；
  venus `KCFLAGS=-Werror` 编译过；只改 `drivers/media/platform/qcom/venus/*`、`tools/*`、`docs/*`；
  不改 DTS/固件/构建脚本/顶层 patches/rootfs。
- 不破坏 legacy HFI 1xx/4xx 与现有 Gen2 功能（单帧/多帧/多会话/热复用/冷唤醒/GStreamer）；`trace_probe` 默认静音、
  错误 `dev_err/dev_warn` 保留。

## 5. 自测（无需设备）
```bash
cd /root/sky-build/linux-7.3-2d2255712702
patch -p1 --dry-run --forward --fuzz=0 < /mnt/d/redmi125g/kernel/patches-build/extra/0027-xxx.patch
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- KCFLAGS=-Werror drivers/media/platform/qcom/venus/ 2>&1 | tail -20
```
（若改测试/脚本：`aarch64-linux-gnu-gcc -O2 -static -Wall -Wextra -Werror ...`；`bash -n tools/m14-play-h264.sh`。）
FFmpeg 7.1.6 源码参考在 WSL `/root/m14-ref/ffmpeg/`（`v4l2_m2m_dec.c`、`v4l2_m2m.c`、`v4l2_context.c`）。

## 6. Operator 验收流程
- 审 diff → `bash /mnt/d/redmi125g/tools/build-sky-debian.sh --authorized-key /mnt/c/Users/orange/.ssh/id_ed25519.pub --initramfs-only --boot-image`
  → `fastboot boot out/sky-debian/sky-debian-boot-v4.img` → 上机 → 上传 `tools/m14-play-h264.sh` → `test /tmp/m14-h264`
  → 单跑 `ffmpeg h264_v4l2m2m`（640x360/1280x720，`-v error` 与 debug）、`mpv --hwdec=v4l2m2m-copy`（`--vo=null`
  与 Xorg 下窗口）、`gst`、`venus-multiframe` 3 次 pass → 抓 dmesg（trace 默认 N 应 0 条 T2r/无错误/无挂死）。
- 若挂死：崩溃后**不进 Android** → 手动 fastboot → `fastboot boot` → 读 `/var/lib/systemd/pstore/console-ramoops-0`。
- 若失败：Operator 会 `trace_probe=1` 重跑并保存全量 dmesg 回给你。

## 7. 参考速查
| 内容 | 路径 |
|---|---|
| T3 验收报告（根因/证据） | `docs/workflow/reviews/M14-T3-review.md` |
| T3 日志：ffmpeg 失败 trace / debug / strace 成功 | `docs/m14-video/logs/20261227-2214-t3-ffmpeg-fail-fulltrace.txt`、`20261227-2213-t3-ffmpeg-debug.txt`、`20261227-2212-t3-ffmpeg-venus-trace.txt`、`20261227-2212-t3-ffmpeg-strace-ioctl.txt` |
| T3 日志：ffmpeg 6 连败 / gst 位精确 | `20261227-2213-t3-ffmpeg-loop.txt`、`20261227-2216-t3-gst-{verify,crop-compare}.txt` |
| 多帧 3 pass PASS（0026） | `docs/workflow/reviews/M14-T2-r6-r1-review.md`、`logs/20261227-2149-multiframe-*` |
| FFmpeg 7.1 源码（v4l2_m2m） | WSL `/root/m14-ref/ffmpeg/{v4l2_m2m.c,v4l2_m2m_dec.c,v4l2_context.c}` |
| 驱动补丁 | `kernel/patches-build/extra/0018..0026-*.patch`；树内 `drivers/media/platform/qcom/venus/{hfi_gen2*.c,vdec.c,pm_helpers.c}` |
| 测试脚本/工具 | `tools/m14-play-h264.sh`、`tools/m14-venus-multiframe.c`、`out/tmp/m14-t2-r6/venus-multiframe` |
| 状态/备份 | `docs/STATE-20261227.md`、`backup/m14/20261227-T3/` |
| 主线 iris Gen2 参考 | `drivers/media/platform/qcom/iris/iris_hfi_gen2*` |
| M14 文档 | `docs/m14-video/{HANDOFF,PLAN,BROWSER-HWDEC}.md` |

## 8. 交付物 / 回报模板
交付：
- 内核补丁 `kernel/patches-build/extra/0027-*.patch`（+ 如改了 `tools/m14-venus-*.c` 或 `m14-play-h264.sh`）；
- 如做了 rpi-ffmpeg 方案评估：写入 `docs/m14-video/BROWSER-HWDEC.md` 或回报里；
```
结果：官方 ffmpeg h264_v4l2m2m（640x360 / 1280x720）与 mpv（通过/部分/失败）+ 现有功能回归
改动文件：
  - A/M kernel/patches-build/extra/0027-xxx.patch（说明）
  - （可选）M tools/...
关键实现：
  - G_FMT/STREAMON(capture)/尺寸裁剪 各改了什么、为什么（引用 FFmpeg 代码行/驱动函数）
  - 对 gst/我们的多帧测试/老 app 路径的影响评估
  - 若做了 rpi-ffmpeg 方案：结论/估时/风险
自测：dry-run / venus -Werror 结果
需要 Operator 上机验证的点：期望输出（PASS 行/帧数/mpv 日志关键字）与 dmesg 关键字
风险 / 未决：
```
