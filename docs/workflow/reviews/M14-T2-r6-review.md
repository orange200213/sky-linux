# M14-T2-r6 验收报告（Operator）：⚠️ 部分通过 —— 打印清理 ✅、单会话 24 帧多帧硬解 ✅、浏览器调研 ✅；
# 但**第二次会话（Pass 2）失败**（无 PSC → STOP/CLOSE -110 → session error/recovery）

日期：2026-12-27 21:3x。编码：**Gemini**（接手第 2 轮）。交付：
- `kernel/patches-build/extra/0025-media-venus-sm4450-gen2-multiframe-and-trace-cleanup.patch`（8 个 venus 文件）
- `tools/m14-venus-multiframe.c`（24 帧 320×256 Baseline H.264 8-bit + 24 帧 NV12 SHA-256 参考）、
  `out/tmp/m14-t2-r6/venus-multiframe`（775 KB）
- `docs/m14-video/BROWSER-HWDEC.md`、`tools/m14-play-h264.sh`

## 结论：⚠️ 部分通过
| 项 | 结果 | 说明 |
|---|---|---|
| 补丁 dry-run / 构建 | ✅ | `--fuzz=0` 过；`--initramfs-only --boot-image` 通过（boot sha `913b53a0…`） |
| 打印清理（默认静音） | ✅ | 开机 dmesg **0 条 `T2r*`**；venus 只剩 3 行：`non legacy binding`、`venus firmware: …`、`venus Gen2 ready (dec=0x6002 enc=0x2002)`；`trace_probe` 默认 `N`，`echo Y > /sys/module/venus_core/parameters/trace_probe` 可热开（能看到 `open by venus-multifram[1118]` 及 T2r5/T2r6/FWDBG），`echo N` 可关 |
| Pass 1 多帧 H.264 8-bit | ✅ | `[pass 1] SOURCE_CHANGE NV12 320x256 stride=384`、`OUTPUT=4 CAPTURE=8 bufs (147456 B)`、**`decoded=24/24 out_done=24 cap_reused=22 eos_ev=0 mismatches=0 elapsed=167ms`**（24 帧逐帧 SHA-256 与 FFmpeg 软解一致，CAPTURE 8 缓冲循环复用） |
| probe-only open/QUERYCAP/close | ✅ | 静音、不触发 venus resume（副作用修复生效） |
| **Pass 2（第二次 open→decode）** | ❌ | 程序 `FAIL no POLLPRI for SOURCE_CHANGE`（RC=1）；5 s 后 close：`venus gen2 STOP sid=40000004 port=1 ret=-110`、`CLOSE … ret=-110`、`dec: event session error 0` → recovery（见下） |
| eos_ev | ⚠️ | 程序/报告期望 `eos_ev=1`，实测 Pass1 `eos_ev=0`（DRAIN 后 LAST/EOS 事件没到就 STOP/CLOSE 了） |
| 浏览器调研 / T3 清单 | ✅ | `docs/m14-video/BROWSER-HWDEC.md`：结论明确（不写 VA-API 桥；Debian 官方 `ffmpeg h264_v4l2m2m` / `mpv --hwdec=v4l2m2m-copy` / GStreamer `v4l2h264dec`（在 plugins-good）；Firefox 需 `libavcodec61` + rpi-ffmpeg DRM_PRIME + EGL modifier；Chromium 需 GN `use_v4l2_codec=true` 重构）；`tools/m14-play-h264.sh` 语法 OK |
| 回归 | ✅ | probe `/dev/video0/1` 正常、WiFi/BT 正常、无挂死 |

## 上机日志要点
- Pass 1（`docs/m14-video/logs/20261227-2138-multiframe-trace-dmesg.txt`，trace_probe=1）：
  第一次会话（sid=40000003）正常：`T2r6 preset 0xb0080 0x3 -> 0x0` → `T2r6 resume gen2 dbg=0 pwr=0` →
  FWDBG `HFI_PROP_INTRA_FRAME_POWER_COLLAPSE: 0` / `GEN2_DEBUG`/`GEN2_POWER` → `vcodec0 ON` → OPEN/START →
  QBUF(6891B) → OPEN/SUBSCRIBE×2/START ack → `rx 0x100000c`(PSC) → PSC done → capture start → 24× `DONE type=2`
  → `DRAIN`（26 ms 后 Stop/Close：`STOP port=1/2 ret=0`、`CLOSE ret=0`、`vcodec0 OFF`）→ 干净。
- Pass 2（sid=40000004）trace（同文件）：
  ```
  open by venus-multifram[1118]
  T2r6 vcodec0 ON hwmode=0 pwr_stat=0x3 pwr_ctrl=0x0 clk_cfg=0x0     <- 注意：没有 T2r6 preset / T2r6 resume gen2 / FWDBG GEN2_DEBUG/POWER
  T2r5 OPEN sid=40000004 AVC 320x256 ; tx ...; T2r5 START sid=40000004 port=1 scratch=5
  T2r5 QBUF sid=40000004 type=1 index=0 size=491520 used=6891
  T2r5 rx sid=40000004 op=0x1000003 port=0 flags=0x1
  T2r5 rx sid=40000004 op=0x100000b port=1 flags=0x1   (×2)
  T2r5 rx sid=40000004 op=0x1000005 port=1 flags=0x1
  <-- 之后 5 秒没有任何 rx（无 0x100000c PSC、无 buffer done）
  vdec_close enter gen2=1 → write STOP port1 → venus gen2 STOP ... ret=-110
  → write CLOSE → venus gen2 CLOSE ... ret=-110 → dec: event session error 0
  → close recovery: preset 0xb0080 0x0 -> 0x0 | invalid setting for UC_REGION | failed to reset venus core
    | T2r3 Gen2 response failed (-22) | System error ... recovery failed to resume HFI
  → 下次 recovery: preset 0xb0080 0x3 -> 0x0 | venus firmware: … | system error has occurred (recovered)  ✅
  ```
- **关键对比**：Pass 1 在 `vcodec0 ON` 之前有 `T2r6 preset` + `T2r6 resume gen2 dbg=0 pwr=0` + FWDBG（说明走了
  `venus_resume()` 的 hfi resume + 重发 GEN2_DEBUG/GEN2_POWER）；**Pass 2 没有这些行**（只 `vcodec0 ON`）。
  → 第二次会话没有经过 `venus_resume()` 的 hfi 重初始化/重发 debug+power（疑似 0025 的
  `vdec_close()/vdec_stop_streaming()`「`inst->gen2 == NULL` 时跳过 `vdec_pm_get/put`」改变了 runtime PM
  引用计数/状态，或 Pass1 的 DRAIN 未完成（`eos_ev=0`）+ 立即 STOP/CLOSE 让固件状态没复位）。
- **Operator 侧已修**：第一次测试失败后的 recovery 循环因 rootfs 里没有 `/lib/firmware/qcom/venus-7.0/venus.mbn`
  （之前只装在 initrd 里）而无限失败；已重打 rootfs（21:35，含该固件）并部署 → 现在 recovery 可成功
  （`system error has occurred (recovered)`）。**下一轮不需要再动 rootfs。**
- 日志：`20261227-2132/2137-multiframe-{run,dmesg-stream}.txt`（trace off，run 输出/静音验证）、
  `20261227-2138-multiframe-trace-{run,dmesg}.txt`（trace_probe=1 全量，Pass2 证据）。

## 下一步：T2-r6-r1（见 `docs/workflow/briefs/M14-T2-r6-r1-venus-gen2-second-session.md`）
- 修「同一内核里第二次 open→decode 失败」（PSC 不来 → STOP/CLOSE 超时 → session error）；
- 处理 `eos_ev=0`（DRAIN→LAST/EOS 语义，以及测试程序应在 STOP/CLOSE 前等 EOS）；
- 看 recovery 首次 `invalid setting for UC_REGION` / `failed to reset venus core` 是否次生/可修；
- 保持 trace_probe 默认静音；修好后 Operator 重跑多帧（期望 `PASS multiframe 24 frames x2 runs differing bytes=0`）。
- T3（rootfs 加 `v4l-utils ffmpeg libavcodec-extra61 mpv gstreamer1.0-*` 等）等 T2-r6-r1 通过后再做。
