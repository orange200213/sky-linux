# M14-T2-r6-r1（接手：Gemini）— 第二次会话（Pass 2）失败：无 PSC → STOP/CLOSE -110 → session error

> **自包含任务包**（无需旧对话）。角色：**你=改 venus 驱动/测试程序/文档**；**Operator=构建/上机/抓日志/改 rootfs/git**。
> 上一轮 T2-r6（你的 0025）已上机：打印清理 ✅、Pass 1 单会话 24 帧多帧 H.264 8-bit ✅、浏览器调研 ✅；
> 唯一卡点 = **同一内核里第二次 open→decode（Pass 2）失败**。

## 1. 现场（Operator 实测，boot sha `913b53a0…`，0025 已打）
### 测试程序输出（`out/tmp/m14-t2-r6/venus-multiframe /dev/video1`）
```
[pass 1] SOURCE_CHANGE NV12 320x256 stride=384
[pass 1] OUTPUT=4 bufs CAPTURE=8 bufs (147456 B each)
[pass 1] decoded=24/24 out_done=24 cap_reused=22 eos_ev=0 mismatches=0 elapsed=167ms
probe-only open/QUERYCAP/close ok (driver=qcom-venus)
FAIL no POLLPRI for SOURCE_CHANGE
RC=1
```
（Pass 1 完全正常：24 帧逐帧 SHA-256 一致；注意 `eos_ev=0`，你报告里期望 1。）

### trace_probe=1 的 dmesg（`docs/m14-video/logs/20261227-2138-multiframe-trace-dmesg.txt`，全量 273 行）
Pass 1（sid=40000003）：
```
open by venus-multifram[1118]
T2r6 preset 0xb0080 0x3 -> 0x0
T2r6 resume gen2 dbg=0 pwr=0
T2r6 FWDBG ... HFI_PROP_INTRA_FRAME_POWER_COLLAPSE: 0 / HFI_CMD_POWER_COLLAPSE ...
T2r6 vcodec0 ON hwmode=0 pwr_stat=0x3 pwr_ctrl=0x0 clk_cfg=0x0
T2r5 OPEN sid=40000003 ... tx ... START port=1 scratch=5
T2r5 QBUF sid=40000003 type=1 index=0 size=491520 used=6891
rx 0x1000003 / 0x100000b ×2 / 0x1000005 / 0x100000c(PSC) / ... 24× DONE type=2 ...
T2r5 DRAIN sid=40000003              <- 之后只 26 ms 就 stop_streaming/close
STOP port=1 ret=0 / STOP port=2 ret=0 / CLOSE ret=0 / vcodec0 OFF / vdec_close exit
```
中间：`open by venus-multifram` → probe-only close（静音、无 vcodec0 ON/OFF）→ 再 open（Pass 2）
Pass 2（sid=40000004）：
```
open by venus-multifram[1118]
T2r6 vcodec0 ON hwmode=0 pwr_stat=0x3 pwr_ctrl=0x0 clk_cfg=0x0    <- ★ 没有 T2r6 preset / T2r6 resume gen2 / FWDBG GEN2_DEBUG/POWER
T2r5 OPEN sid=40000004 AVC 320x256 ; tx ... ; START sid=40000004 port=1 scratch=5
T2r5 QBUF sid=40000004 type=1 index=0 size=491520 used=6891
T2r5 rx sid=40000004 op=0x1000003 port=0 flags=0x1
T2r5 rx sid=40000004 op=0x100000b port=1 flags=0x1   (×2)
T2r5 rx sid=40000004 op=0x1000005 port=1 flags=0x1
<-- 5 秒内没有任何 rx（无 0x100000c PSC、无 buffer done）→ 程序 FAIL 超时
vdec_close enter gen2=1 → stop_streaming type=10 → gen2_release sid=40000004 out=1 cap=0
write pre/post op=0x1000006 port=1 ret=0 → venus gen2 STOP sid=40000004 port=1 ret=-110
write pre/post op=0x1000004 port=0 ret=0 → venus gen2 CLOSE sid=40000004 port=0 ret=-110
dec: event session error 0
close recovery: preset 0xb0080 0x0 -> 0x0 | invalid setting for UC_REGION | failed to reset venus core
  | T2r3 Gen2 response failed (-22) | T2r4 SFR=Init SFR msg, NOT an error | System error ... recovery failed to resume HFI
下次 recovery: preset 0xb0080 0x3 -> 0x0 | venus firmware: 14:video-firmware.2.6-... | system error has occurred (recovered)
```
- 对照：Pass 1 有 `T2r6 preset` + `T2r6 resume gen2 dbg=0 pwr=0` + FWDBG（走 `venus_resume()` hfi resume + 重发
  GEN2_DEBUG/GEN2_POWER）；**Pass 2 没有**（只 `vcodec0 ON`）。
- Operator 侧已修好环境：rootfs 已重打（含 `/lib/firmware/qcom/venus-7.0/venus.mbn`），现在 recovery 能成功
  （第一轮测试时 rootfs 缺固件导致 recovery 循环失败，那是 rootfs 旧了，不是本次要你修的；但 recovery 首次尝试
  的 `invalid setting for UC_REGION`/`failed to reset venus core` 请顺手看一下是否次生问题）。

## 2. 要做的
1. **修 Pass 2（第二次 open→decode 失败）**——核心。重点排查方向（不限于）：
   a. **runtime PM / hfi resume 是否被调用**：Pass 2 没有 `T2r6 preset`/`T2r6 resume gen2`/FWDBG，说明
      `venus_resume()`（hfi_core_resume + 重发 GEN2_DEBUG/GEN2_POWER + `venus_set_registers`）没走或走了没打印。
      查 0025 的 `vdec_close()` / `vdec_stop_streaming()` 里「`inst->gen2 == NULL` 时跳过 `vdec_pm_get/put`」的
      probe-only 优化是否影响了 runtime PM 引用计数/状态（比如 probe-only open/close 后计数不平衡；
      Pass1 close 是否真的把 core runtime suspend 了？Pass2 open 时 `pm_runtime_get_sync` 有没有触发
      `venus_resume`？`inst->gen2` 在 start 前是 NULL 会不会误导 close/stop 的跳过逻辑？）。建议用 trace_probe
      在 `vdec_open/close/start/stop` + `venus_pm_get/put` + `venus_resume/suspend` 打出 pm 状态/usage_count。
   b. **Pass1 的 DRAIN/EOS 没完成（`eos_ev=0`）**：DRAIN(0x1000007) ack 后 26 ms 就 STOP/CLOSE；LAST capture
      buffer/EOS 没等到（`HFI_BUF_FW_FLAG_LAST=BIT(28)` 的 0 字节 capture buffer）。固件可能还在 draining 状态就
      被 STOP/CLOSE，导致下一会话异常。请：
      - 确认 DRAIN 的正确语义（固件什么时候回 LAST/EOS 的 0 字节 capture buffer；driver 要把 EOS 事件（V4L2
        `V4L2_EVENT_EOS`）报给用户态，测试程序在 STOP/CLOSE 前等 EOS（只等 24 帧 + EOS）；
      - 如果固件其实不要求在 DRAIN 后等 LAST，也要让 `eos_ev=1`（程序与你报告里的期望一致）；
      - 并验证即使不等 EOS 直接 STOP/CLOSE，下一次会话也应能起来（更稳）。
   c. **recovery 路径**：`invalid setting for UC_REGION` / `failed to reset venus core` / `T2r3 Gen2 response failed (-22)`
      / 首次 `recovery failed to resume HFI`（第二次成功）：看 recovery（`venus_sys_error_handler` → `venus_shutdown`/
      `venus_boot`/`hfi_core_resume`）里寄存器 preset 0xb0080 与 UC_REGION（`venus_set_registers`/`hfi_core_resume`
      顺序）是否有问题，或只是上面 b 引发的次生；若难修，至少保证一次 recovery 成功。
2. **测试程序**：`tools/m14-venus-multiframe.c` 按上述调整（等 EOS、Pass2 判定）；重编
   `out/tmp/m14-t2-r6/venus-multiframe`。若需要更多次重复（例如 3 次 pass）也加上。
3. 保持 `trace_probe` 默认静音（`venus_core.trace_probe=false`；错误/警告保留）；可再补 pm/resume 的 debug
   （trace_probe 下）。保留现有 0018–0025 成果，不要破坏 Pass 1 单帧/多帧与旧平台 HFI 1xx/4xx。

## 3. 约束 / 红线（同前）
- 不碰设备、不 commit/push、不跑全量构建；缓存树 `/root/sky-build/linux-7.3-2d2255712702` 只增量。
- 补丁放 `kernel/patches-build/extra/`，编号 **0026** 起（或扩 0025；对含 0018..0025 的树
  `patch -p1 --dry-run --forward --fuzz=0` 过）；venus `KCFLAGS=-Werror` 编译过。
- 只改 `drivers/media/platform/qcom/venus/*`、`tools/*`、`docs/*`；不改 DTS/固件/构建脚本/顶层 patches。
- 不修改 rootfs（Operator 做）。

## 4. 自测（不需要设备）
```bash
cd /root/sky-build/linux-7.3-2d2255712702
patch -p1 --dry-run --forward --fuzz=0 < /mnt/d/redmi125g/kernel/patches-build/extra/0026-xxx.patch
make ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- KCFLAGS=-Werror drivers/media/platform/qcom/venus/ 2>&1 | tail -20
aarch64-linux-gnu-gcc -O2 -static -Wall -Wextra -Werror -o /mnt/d/redmi125g/out/tmp/m14-t2-r6/venus-multiframe \
    /mnt/d/redmi125g/tools/m14-venus-multiframe.c
```

## 5. Operator 验收
- 审 diff → `--initramfs-only --boot-image` → `fastboot boot` → 上机（`trace_probe` 默认 N；先跑多帧）→
  期望程序输出：
  ```
  [pass 1] ... decoded=24/24 ... mismatches=0 ... (eos_ev=1 期望)
  probe-only open/QUERYCAP/close ok (driver=qcom-venus)
  [pass 2] ... decoded=24/24 ... mismatches=0 ...
  PASS multiframe 24 frames x2 runs differing bytes=0
  RC=0
  ```
  dmesg（trace off）：无 T2r 刷屏、无 venus 错误（无 STOP/CLOSE -110、无 session error/recovery）；无挂死；
  WiFi/BT/触摸/显示无回归。
- 若仍失败：Operator 会把 `trace_probe=1` 的全量 dmesg 抓回（崩溃则走 pstore 流程）。
- 通过后 Operator 做 T3（rootfs 包：`v4l-utils ffmpeg libavcodec-extra61 mpv gstreamer1.0-tools
  gstreamer1.0-plugins-base gstreamer1.0-plugins-good gstreamer1.0-plugins-bad` 等，按 `docs/m14-video/BROWSER-HWDEC.md`）
  并按 `tools/m14-play-h264.sh` 验证 ffmpeg/mpv/GStreamer 硬解播放。

## 6. 交付物 / 回报模板
交付：补丁 `0026-*.patch` + 更新后的 `tools/m14-venus-multiframe.c` 与 `out/tmp/m14-t2-r6/venus-multiframe`。
```
结果：Pass2 修复（通过/部分/失败）+ eos_ev 处理 + recovery 检查
改动文件：
  - A/M kernel/patches-build/extra/0026-xxx.patch
  - M tools/m14-venus-multiframe.c（+ out/tmp/m14-t2-r6/venus-multiframe）
根因/改动说明：
  - Pass2 无 PSC 的根因：...（pm 计数/venus_resume/DRAIN 不完整/...，依据 trace 行）
  - eos_ev 处理：...
  - recovery 的 UC_REGION/reset 结论：...
自测：dry-run / venus -Werror / 测试程序编译
需要 Operator 上机验证的点：期望输出与 dmesg 关键字
风险 / 未决：
```

## 7. 参考速查
| 内容 | 路径 |
|---|---|
| 上轮验收（本报告） | `docs/workflow/reviews/M14-T2-r6-review.md` |
| 更早：单帧 PASS / 挂死分析 | `docs/workflow/reviews/M14-T2-r5-r1-review.md`、`M14-T2-r5-review.md` |
| Pass2 全量 trace（trace_probe=1） | `docs/m14-video/logs/20261227-2138-multiframe-trace-dmesg.txt`（+ `-run.txt`） |
| trace off 静音验证日志 | `docs/m14-video/logs/20261227-2132/2137-multiframe-*` |
| 浏览器/T3 调研（你上轮写的） | `docs/m14-video/BROWSER-HWDEC.md`、`tools/m14-play-h264.sh` |
| M14 现状 | `docs/m14-video/HANDOFF.md`、`PLAN.md` |
| 现有补丁 | `kernel/patches-build/extra/0018..0025-*.patch` |
| 树内 iris Gen2 参考 | `drivers/media/platform/qcom/iris/iris_hfi_gen2*` |
| 工作流/验收清单 | `docs/workflow/README.md`、`docs/workflow/CHECKLIST.md` |
