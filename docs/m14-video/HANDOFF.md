# M14 视频硬件解码（Venus / HFI Gen2）现状交接

> 2026-12-28 已将 Firefox VP9 两项修复固化到完整 Debian rootfs。解包核对通过，搭配 #93。见 [镜像与回滚记录](../workflow/reviews/M14-vp9-rootfs.md)。

> 2026-12-28 VP9 S3-r4 通过。#93（0032）上系统 FFmpeg、mpv 指定 v4l2m2m-copy、私有 rpi-FFmpeg 均与 720p/1080p 参考各 60/60 帧一致，Firefox 两组均零丢帧。S3 本地矩阵通过。 [验收](../workflow/reviews/M14-T5-vp9-s3-r4-review.md)

> 2026-12-28 Firefox VP9 Profile 0 本地 720p/1080p 硬解通过，各 60/60、零丢帧。私有 rpi 库修复空 CAPTURE 与首包 extradata。默认系统 FFmpeg/mpv 仍为 64/44 帧，见 S3-r4。 [验收](../workflow/reviews/M14-T5-vp9-s3-r3-review.md)

> 2026-12-28 0031 已在 #92 通过，720p/1080p 直接解码各 180/180。Firefox 初始化后 -2 并软解，rpi-FFmpeg 将非 LAST 空 CAPTURE 当成 EOS。下一步执行 S3-r3。 [验收](../workflow/reviews/M14-T5-vp9-s3-r2-review.md)

> 2026-12-28 VP9 S3-r1 诊断通过，S3 仍阻塞。#91（0030）实测 720p/1080p BIN 分别短缺 1,536,000/3,760,128 B，720p 首包前 START 已报资源不足。640×360 和 H.264 回归通过。下一步按 S3-r2 交付 0031 单独修正 BIN。 [验收](../workflow/reviews/M14-T5-vp9-s3-r1-review.md)

> **2026-12-28 11:55 更新（VP9 阶段 3 首轮 Operator 验收）**：S3 尚未通过。有效的 720p/1080p SEF 素材均在 Venus HFI START 阶段收到 `type=0x1000005 flags=0x4`，没有 SOURCE_CHANGE。rpi-ffmpeg / 系统 FFmpeg 0 帧；mpv 退回软件。Firefox RDD 确实请求 `vp9_v4l2m2m` 与 DRM_PRIME，但遇到同一 session error 后使用 VP9 软件解码，采样没有 `/dev/video1` fd。失败后 640×360 VP9 恢复 PASS，H.264 multiframe/FFmpeg/GStreamer 回归全 PASS；trace 已恢复 N，无 SYS_ERROR/WD_TIMEOUT/hang。没有重编内核或重启。完整证据见 `docs/workflow/reviews/M14-T5-vp9-s3-review.md` 与 `docs/m14-video/logs/20261228-1155-t5-vp9-s3-operator-verify.txt`。需将日志交回 Gemini 定位，修复并复测前不能宣称 Firefox VP9 硬解可用。

> **2026-12-28 11:25 更新（VP9 阶段 2 补充验收）**：阶段 2 **✅ 完整通过**。`auto-alt-ref 6` 两遍编码在 320×256 / 640×360 均生成真实 `show_existing_frame`；两种素材各 60 帧完成 3-pass 位精确（180/180 hashes）。packer 构造的 Annex-B 双可见子帧流含 44 个 IVF records、60 个可见帧、16 个 multi-shown superframe；Venus 单 pass 实测 `decoded=60/60 out_done=44/44 matched=60 mismatches=0 dup_ts=16`，哈希 60/60。设备 FFmpeg 软件解码与原始 NV12 reference 位精确一致。Profile 2 拒绝/P0 恢复和 H.264 回归沿用已通过结果；`trace_probe=N`，最终 dmesg 错误关键词无输出。阶段 2 不需重编内核或重启。真 DRC（分辨率/crop/min-count 上升）留作后续独立工作。详见 `docs/workflow/reviews/M14-T5-vp9-s2-review.md` 和 `docs/m14-video/logs/20261228-1125-t5-vp9-s2-sef-supplement.txt`。下一步进入 VP9 阶段 3（720p/1080p + FFmpeg/mpv/Firefox VP9）。


> **2026-12-28 09:1x 更新（T4-rpi-ffmpeg）**：**Firefox 已可用 venus 硬解 H.264 8-bit**——交叉编译 jc-kynesim/rpi-ffmpeg 7.1.6（`/opt/ffmpeg-venus`，`libavcodec.so.61.19.101` 与 Debian 同 ABI；`--enable-libdrm --enable-v4l2-m2m`），补丁 `tools/rpi-ffmpeg-sky-dims.patch`（把 avctx 宽高传给 OUTPUT S_FMT，绕开 Gen2 的 PSC≤初始 S_FMT 范围保护）；rootfs 烘焙：`/usr/bin/firefox-esr` 换成包装脚本（`LD_LIBRARY_PATH=/opt/ffmpeg-venus/lib`，RDD 经 FSBroker 继承并 dlopen）、desktop Exec 更新、`sky-audio-speaker` 登录自动切 Speaker。实测：Firefox 日志 `Initialising V4L2-DRM` → `Requesting pixel format DRM PRIME` → `V4L2 FFmpeg init successful` → `V4L2 Got one frame output`；dmesg `PSC/START cap/DPB/DONE type1/2` 循环；截图画面正确；RDD CPU ~8%（软解 26%）。另：DTS 4 GB 五段内存已恢复（`MemTotal 3,386,968 kB`，`SwapTotal 3.3 GB`），修复了 12-26 `b7d08d9` 丢 hunk / `1fc507b` 迁移 full DTS 时把低内存占位带回来的回归。限制：驱动仅 H.264 8-bit（网页 VP9/AV1/HEVC 仍软解）；Gen2 仍要求初始 OUTPUT S_FMT ≥ coded（待 Gemini 0028 支持 PSC 越界重分配）。详见 `docs/workflow/reviews/M14-T4-rpi-ffmpeg-review.md`。


> **2026-12-27 22:4x 更新（T3-r1，0027）**：**官方 Debian `ffmpeg h264_v4l2m2m` 与 `mpv --hwdec=v4l2m2m-copy` 直接硬解 H.264 8-bit 已打通**——640×360 与 1280×720 位精确 60 帧（`m14-play-h264.sh test` 全 PASS；ffmpeg 连跑 5×/3× 稳定 60 帧、tb=1/30）；mpv 日志 `Using hardware decoding (v4l2m2m-copy)`、`VO: [null] 640x360 nv12`/`1280x720 nv12`；GStreamer 位精确 60/60；`venus-multiframe` 3 pass 回归 PASS；trace 默认静音、无错误/无挂死。0027 做法：Gen2 的 `vdec_check_src_change()` 在已 STREAMON(OUTPUT) 且已入队首包时等 `inst->reconf_wait` ≤250 ms（拿到真实后-PSC 格式），capture `STREAMON` 防御性同样等待；保持 `pix_mp.height = ALIGN(h,32)` + COMPOSE crop（FFmpeg 用 `capture->width/height` 作可见框、UV 偏移按 `bytesperline*pix_mp.height`，所以不能把 pix_mp.height 改成可见高度，否则 FFmpeg/GStreamer UV 错位）。rpi-ffmpeg 仅在后续零拷贝（`mpv --hwdec=v4l2m2m` / Firefox DRM_PRIME）才需要。


> **2026-12-27 22:2x 更新（T3 用户态）**：rootfs 已重打并部署（+`v4l-utils ffmpeg libavcodec-extra61 mpv gstreamer1.0-tools/plugins-base/plugins-good/plugins-bad`，备份 `backup/m14/20261227-T3/`）。实测：**GStreamer `v4l2h264dec` 硬解 H.264 8-bit 位精确 PASS（60/60 帧，640×360 裁剪内容逐字节一致）**；**Debian 官方 `ffmpeg h264_v4l2m2m` 与 `mpv --hwdec=v4l2m2m-copy` 稳定 0 帧** —— 根因：FFmpeg 7.1 `v4l2_receive_frame→v4l2_try_start` 在 PSC 前 `G_FMT(CAPTURE)` 得到 `-EINVAL`（主线 venus `vdec_check_src_change` 正常行为）即丢包，60 包跑完 PSC 还没到；strace 放慢后完整解码 60 帧（证明驱动/PSC 正常）。详见 `docs/workflow/reviews/M14-T3-review.md`、状态快照 `docs/STATE-20261227.md`。下一步 T3-r1：驱动侧让 G_FMT/STREAMON(capture) 兼容（或 rpi-ffmpeg，同时解锁 Firefox DRM_PRIME）。


> **2026-12-27 21:5x 更新（T2-r6-r1，0026）**：**多帧/多次会话 H.264 8-bit 硬解全部通过**——`tools/m14-venus-multiframe.c` 3 次 pass（首跑 / 关闭后 3.9 ms 热复用 / sleep 3 s autosuspend 后冷唤醒）均 `decoded=24/24 eos_ev=1 mismatches=0`，`PASS multiframe 24 frames x3 runs differing bytes=0 RC=0`；`trace_probe` 默认静音（0 条 T2r），无挂死/无错误。0026 修复：VCODEC0 电源绑定到 `core_power_v4()`（Gen2 下 `poweron/off_coreid` 不再单独给 VCODEC0 上下电——此前热复用窗口内会把运行中的 VCODEC0 冷复位导致固件卡死）；recovery 时 dev_dec runtime PM 释放顺序修正；测试程序补 `VIDIOC_DQEVENT` 排空 + `V4L2_EVENT_EOS` 断言。**下一步 T3 用户态**（见 `docs/m14-video/BROWSER-HWDEC.md`）：rootfs 加 `v4l-utils ffmpeg libavcodec-extra61 mpv gstreamer1.0-tools/plugins-base/plugins-good/plugins-bad`，用 `tools/m14-play-h264.sh` 验证 ffmpeg `h264_v4l2m2m` / `mpv --hwdec=v4l2m2m-copy` / GStreamer `v4l2h264dec`。


> **2026-12-27 21:4x 更新（T2-r6，0025）**：打印清理完成（`venus_core.trace_probe` 默认 false，开机只有 2–3 行摘要）；**单会话多帧 H.264 8-bit 硬解通过**（`tools/m14-venus-multiframe.c`：24 帧 320×256，`decoded=24/24 mismatches=0 cap_reused=22`，`elapsed=167ms`）；浏览器/T3 调研见 `docs/m14-video/BROWSER-HWDEC.md`（不写 VA-API 桥；Debian ffmpeg `h264_v4l2m2m` / `mpv --hwdec=v4l2m2m-copy` / GStreamer `v4l2h264dec` 立即可用；Firefox 需 libavcodec61 + rpi-ffmpeg DRM_PRIME；Chromium 需 GN `use_v4l2_codec`）。**当前卡点：同一内核第二次会话（Pass 2）失败** —— OPEN/SUBSCRIBE/START 有 ack、QBUF 已发，但固件不发 PSC，5 s 后 close 时 STOP/CLOSE 超时 -110 → session error/recovery；trace 显示 Pass 2 没有走 `venus_resume()` 的 `preset`/`resume gen2`/FWDBG（只有 `vcodec0 ON`），且 Pass 1 `eos_ev=0`（DRAIN 后没等 LAST/EOS 就 STOP/CLOSE）。另：rootfs 已重打（含 `/lib/firmware/qcom/venus-7.0/venus.mbn`），recovery 现在可以成功。下一步 T2-r6-r1（`docs/workflow/briefs/M14-T2-r6-r1-venus-gen2-second-session.md`）。

日期：2026-12-27（晚）。相关：`docs/m14-video/PLAN.md`（调研与计划）、
`docs/workflow/reviews/M14-T2*-review.md`（各轮验收记录）、`docs/m14-video/logs/`、
`docs/workflow/briefs/M14-T2*.md`（给 Codex 的任务包）。

## 一句话状态（2026-12-27 21:0x 更新）
**H.264 8-bit 硬件解码已打通**：venus Gen2 在 SM4450 上 probe 成功（`/dev/video0` encoder / `/dev/video1` decoder），
`tools/m14-venus-first-frame.c` 跑通：收到 SOURCE_CHANGE（NV12 320×256 stride=384）→ 出帧（used=147456）→
与 FFmpeg 软解参考帧**逐字节一致（`PASS NV12 320x256 differing bytes=0`）**，清理退出正常、**不再挂死**。
（T2-r5 时的挂死根因 = Gen2 下 `poweron_coreid()` 末尾把 VCODEC0 GDSC 提前断电（legacy `vcodec_control_v4(..., false)`），
固件 IFPC=0 却在解码时访问已断电的 VCODEC0 → 总线锁死；Gemini 0024 修复：Gen2 跳过该断电、清 0xb0080[1:0] preset、
resume 重发 debug/power、`venus_pm_acquire_core()` 提前到 session_init 前。详见 `docs/workflow/reviews/M14-T2-r5-r1-review.md`。）

## 已打通（上机验收）✅
1. **硬件与固件**
   - SM4450 vidc 是 AR50-Lite（V6 寄存器模型），`video_mem` 7 MiB 保留区；
   - 固件 `qcom/venus-7.0/venus.mbn`（从 Android `/vendor/firmware/venus_v7.mbn` 拉出，
     内嵌版本 `video-firmware.2.6-466e8c…`；`venus.mbn`/`venus_v6.mbn` 可加载段与它完全一致）；
   - 固件要求 **HFI Gen2**（与主线 iris 同族），旧 HFI（0x00010001/12B SYS_INIT）会被回
     `HFI_SYS_ERROR_FATAL (0x05000003)` + `Err_Fatal - VenusHostDriver.c:1225`。
2. **内核（补丁 0018–0023，均 `kernel/patches-build/extra/`）**
   - 0018：venus 加 `qcom,sm4450-venus` / `sm4450_res`（AR50_LITE + HFI Gen2 标识；`max_fw_size=7 MiB`）；
     DTS `video-codec@aa00000`（5 路 gcc 时钟、`power-domains = <&gcc GCC_VENUS_GDSC>, <&gcc GCC_VCODEC0_GDSC>,
     <&rpmhpd RPMHPD_CX>`、OPP 133/240/365/384 MHz、`video-mem`/`cpu-cfg` icc、`iommus = <&apps_smmu 0x1980 0x20>`、
     `memory-region = <&video_mem>`、`firmware-name`；并开启 `video_aggre_noc`）；
   - 0019/0020：诊断（`T2r1`/`T2r2`）；
   - 0021：venus 内 **Gen2 协议后端**（`hfi_gen2.c/h`）：SYS_INIT 68B(0x01000001)、IMAGE_VERSION 64B(0x03000001)、
     Debug 104B(0x0300000a)、Power Control 68B(0x03000002)、PC_PREP 64B(0x01000002)、SYS_INIT_DONE 解析、
     HFI_SYS_ERROR 识别；
   - 0022：**关键修复 `SFR_ADDR` 加 `VIDEO_ARCH_LX=1` 位**（`0xdfbff000 → 0xdfbff001`）——加了这个位后固件才
     正常回标准 Gen2 应答（此前回的是 4×28B 的协议错误事件 `[28,0x21001,…]`）；短应答/错误处理；
   - 0023：**Gen2 H.264 解码会话**（session OPEN/CO DEC/SECURE/HEADER、分辨率/裁剪/工作模式/stride/scanline
     属性、内部缓冲 PERSIST/BIN/COMV/NON_COMV/LINE/DPB、输入端 START+QBUF、PSC/SOURCE_CHANGE/RESUME、
     输出端 START+CAPTURE QBUF+buffer done、DRAIN/STOP/CLOSE、错误与过期会话过滤）；
     0019–0022 的逐包诊断改为默认关闭（`trace_probe` 参数），新增 `T2r5` 会话日志。
3. **probe 结果（T2-r4，boot `06714aa0`）**
   - `hfi_core_init=0`、`firmware_check=0`、`codecs=5`、`dec=0x6002 enc=0x2002`、
     `PC_PREP` + `runtime put=0`（电源折叠正常）；
   - `/dev/video0` = `qcom-venus-encoder`，`/dev/video1` = `qcom-venus-decoder`。
4. **测试程序**：`tools/m14-venus-first-frame.c`（内嵌 320×256 H.264 Constrained Baseline 单帧彩条
   + FFmpeg 软解 NV12 参考帧；逐字节比对 122880 个有效 NV12 字节），预编译在
   `out/tmp/m14-t2-r5/venus-first-frame`（ARM64 静态）。**rootfs 暂不需要 v4l-utils/ffmpeg。**

## 历史卡点（T2-r5，已在 T2-r5-r1 修复 ✅）
- 程序侧全过：`OUTPUT H264` / `CAPTURE NV12` / 4×491520 B OUTPUT 缓冲 / `STREAMON OUTPUT`（写入 1191 B
  Annex-B SPS/PPS/IDR）/ `QBUF type=1 index=0 used=1191`。
- 内核 `T2r5` 日志：OPEN + 20 余条 tx 全 `ret=0`；固件回 4 条 `flags=0x1` 应答（`op=0x1000003`、
  `0x100000b`×2、`0x1000005`）后**再无输出**。
- 固件**没有发 SOURCE_CHANGE / 输入 buffer done** → 程序 `FAIL waiting for SOURCE_CHANGE`。
- 随后**内核硬挂死**：SSH/WiFi 全断、console 停在最后一条 `rx op=0x1000005`、无任何 panic/Oops/BUG 行、
  `panic=15` 未触发（是挂死不是 panic），需手动重启。两次运行一致。
- 崩溃现场抓取流程（已验证）：崩溃 → 手动进 fastboot → `fastboot boot sky-debian-boot-v4.img`（**不经 Android**）
  → 读 `/var/lib/systemd/pstore/console-ramoops-0`（上次崩溃全量 console；如果先进了 Android 会被覆盖/失效）。
  本次日志：`docs/m14-video/logs/20261227-1810-console-ramoops-crashed-boot.txt`。
- 待办（下一轮 T2-r5-r1，brief 已写好）：定位挂死点（rx handler / 清理路径打印、边界检查、锁序检查）；
  查清为何没有 SOURCE_CHANGE（对照 iris Gen2/下游 Ravelin 会话流程与 0x100000b/0x1000005 的含义）。

## 未做 / 后续
- HEVC / VP9 / 10-bit、编码会话；连续播放/动态分辨率/seek（当前 STREAMOFF 会结束固件会话）；
- 用户态：rootfs 加 `v4l-utils`/`ffmpeg`（或 rpi-ffmpeg + DRM PRIME，参考 `out/tmp/ref/dragon-q6a/kodi-iris/`
  的 patches 与测试脚本）做真实播放/功耗测试；
- 0019–0023 的临时 `T2r*` 诊断在功能稳定后收窄/清理；
- 参考仓库：`MarcHT91/dragon-q6a`（QCS6490/VPU2.0 + 主线 iris + HFI Gen2）在
  `D:\redmi125g\out\tmp\ref\dragon-q6a`（WSL `/root/m14-ref/dragon-q6a`）。

## 附：Firefox 卡顿排查（2026-12-27 晚，0024 内核）
- 现象：Firefox 打开页面卡住/反应很慢。
- 结论：**不是 venus 在解码**——`/dev/video0/1` 无进程占用、venus `runtime_status=suspended`、无 T2r5 解码会话日志；
  无 OOM、无 GPU/IOMMU 新 fault、温度 23–25°C、CPU 频率正常。
- 但发现两个与 venus 相关的「副作用」：
  1. 有东西（时间上对应 **Firefox 启动**：t≈343/344s，疑似 libwebrtc 枚举 V4L2 摄像头）会 open/close
     `/dev/video1` 两次 → 每次触发 venus runtime resume（重发 GEN2_DEBUG/GEN2_POWER），close 时刷
     `T2r6 FWDBG`（dmesg 见 `venus_flush_debug_queue: 197 callbacks suppressed`、`HFI_CMD_POWER_COLLAPSE`）。
     因 bootargs `loglevel=7 ignore_loglevel`，这些临时 `dev_info` 全进 console(tty0/fbcon)+journald+ramoops，
     在 1.1 GB RAM 的机器上是额外开销 → 卡顿放大器。**待办：把 T2r*/T2r6 临时打印降级/收掉（dev_dbg 或
     trace_probe 开关）**；可在 open 打印 `current->comm` 确认调用者；远期可让 open 不立刻 runtime resume。
  2. 真正的 Firefox 慢证据（`/home/sky/.xsession-errors`）：
     `[GFX1-]: Calling WaitFlushedEvent::Run: is delayed: 10094`、`RemoveRenderer::Run: is delayed: 7123`、
     `Couldn't sanitize GL_RENDERER "FD613"`、`GL_EXT_shader_texture_lod unsupported in fragment shader`
     （GL/WebRender 在 freedreno Xorg 下卡顿），以及 `no decoder found for audio/mp4a-latm`（AAC 解码缺失）。
     资源：RAM 仅 1157 MB、zram swap 已用 185 MB、loadavg ~1.7 → Firefox 多进程吃紧。
- 另：Firefox **不走** v4l2m2m（它用自带/ffmpeg 软解或 VA-API），网页视频播放本身与 venus 无关；
  要用 venus 硬解需等 T3 用户态（ffmpeg v4l2_m2m / rpi-ffmpeg）。
