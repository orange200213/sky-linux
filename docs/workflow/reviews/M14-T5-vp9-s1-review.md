# M14-T5（VP9 阶段 1）验收报告（Operator）：✅ 通过 —— VP9 Profile 0 单帧硬解位精确 PASS；VP9 控件/枚举/Firefox 探测就绪；H.264 零回归

日期：2026-12-28 10:0x。编码：**Gemini**。交付：
`kernel/patches-build/extra/0028-media-venus-sm4450-gen2-vp9-decode.patch`（改 `vdec.c` / `vdec_ctrls.c` / `hfi_gen2_dec.c`）+
`tools/m14-venus-vp9.c` + 预编译 `out/tmp/m14-t5/venus-vp9`（691 KB ARM64 静态）。

## 结论：✅ 通过（一次过）
- 补丁 dry-run（`--fuzz=0`，3 文件）通过；`--initramfs-only --boot-image` 构建通过（v4 boot sha `f23929a4…`）；
  上机 probe 正常。
- **构建树说明（重要）**：因 top-level patch 经 `git checkout -- .` 归一化（CRLF→LF），`build-sky.sh` 的 `patch_id` 变为
  `a691d75e841b`；已把 `/root/sky-build/linux-7.3-a691d75e841b` 做成 **指向缓存树 `linux-7.3-2d2255712702` 的符号链接**，
  构建仍走增量（秒级），不要删链接/缓存树（详见 `docs/workflow/OPERATOR-HANDOFF.md`）。构建日志：`Applying extra patch 0028-…` ✓。

## 验收结果（日志 `docs/m14-video/logs/20261228-1000-t5-vp9-s1-verify.txt`）
### 1) 枚举 / 控件 / Firefox 探测
- `v4l2-ctl -d /dev/video1 --list-formats-out`：`'H264'` + **`'VP90' (VP9, compressed, dyn-resolution)`** ✓
- `v4l2test -d /dev/video1`：`V4L2_OUTPUT_FMTS: H264 VP90`、`V4L2_SUPPORTED TRUE` ✓（→ Firefox `UseVP9HwDecode`）
- `v4l2-ctl --list-ctrls-menus`：**`vp9_profile: min=0 max=0`（仅 Profile 0）** ✓；`vp9_level` 正常（max 8，LEVEL_5_0）。

### 2) 单帧 VP9 Profile 0（320×256，libvpx-vp9 生成 IVF + 软解参考 NV12）
- trace_probe=1：`[pass 1] SOURCE_CHANGE NV12 320x256 stride=384 scanlines=256 vis=320x256`、`OUTPUT=4 CAPTURE=12`、
  `decoded=1/1 out_done=1 eos_ev=1 matched=1 mismatches=0 elapsed=41ms` →
  **`PASS codec=vp9 res=320x256 frames=1/1 pass=1/1 sha256_match=1/1`**（RC=0）。
- dmesg（trace，关键行）：
  ```
  T2r5 OPEN sid=40000001 VP9 320x256
  T2r5 SCRATCH_VP9 sid=40000001 persist=9268992 bin=5652480 line=80128
  T2r5 START sid=40000001 port=1 scratch=3
  T2r5 PSC sid=40000001 coded=320x256 crop=0,0,0,0 min=11 prof=0 lvl=8 bd=0x80008
  T2r6 PSC done sid=40000001 ret=0
  T2r5 START sid=40000001 port=2 scratch=3
  T2r5 DPB count=11 bytes=352256
  T2r5 DRAIN → DONE type=2 idx=0 used=0（flush）→ DONE type=1 idx=0 → DONE type=2 idx=0 used=147456
  → DONE type=2 idx=1 used=0 flags=0x10000000(LAST) → STOP/CLOSE ret=0
  ```
  `session error: 0  out of range: 0  insufficient: 0  sys_error: 0` ✓。
  → 确认设计结论：VP9 仅 **3 个内部缓冲**（PERSIST 9,268,992 + BIN 5,652,480 + LINE 80,128，**无 COMV/NON_COMV**），
    固件首次 PSC 直接报 **min=11**（DPB 11 张），`bd=0x80008`、`prof=0`、`lvl=8`，与预期一致。
- trace_probe=0 再跑：同样 PASS；`T2r lines with trace off: 0`、`total new dmesg lines: 0` ✓。

### 3) H.264 回归（全部通过）
- `venus-multiframe /dev/video1`：3 pass 全 PASS（`decoded=24/24 cap_reused=22 eos_ev=1 mismatches=0`，167/168/171 ms）。
- `m14-play-h264.sh test`：`PASS ffmpeg h264_v4l2m2m bit-exact`（640×360 / 1280×720，各 60 帧）、`PASS gst v4l2h264dec` ×2，`PLAY_RC=0`。
- 最终 dmesg：0 条 T2r、无 venus 错误/异常。

## 备注 / 后续
- 本轮只测单帧与 320×256；**阶段 2**（多帧 I+P、alt-ref/superframe、640×360、热复用/冷唤醒 3-pass、Profile 2 拒绝）→ 补丁 `0029`；
  **阶段 3**（720p/1080p、ffmpeg `vp9_v4l2m2m`/mpv、Firefox WebM VP9 端到端；GStreamer `v4l2vp9dec` 在 trixie 不存在可跳过）。
- 已知未做：VP9 流内 DRC（二次 PSC / 动态重分配）、驱动 `PSC > 初始 S_FMT` 通用兼容（rpi-ffmpeg 已有 dims 补丁）。
- 备份：`backup/m14/20261228-vp9-s1/`（boot img / Image / dtb / 0028 patch / venus-vp9 / SHA256SUMS）。
- Operator 全面交接文档：`docs/workflow/OPERATOR-HANDOFF.md`。
