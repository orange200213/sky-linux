# M14 视频硬件解码（Venus / HFI Gen2）现状交接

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
