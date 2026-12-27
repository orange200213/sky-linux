# M14-T2-r5-r1 验收报告（Operator）：✅ 通过 —— 根因修复生效，**H.264 硬解首帧 PASS（逐字节一致）**，不再挂死

日期：2026-12-27 21:0x。编码：**Gemini**（接手第一轮）。交付：
`kernel/patches-build/extra/0024-media-venus-sm4450-gen2-vcodec-power-and-trace.patch`
（改 `venus/{pm_helpers.c,hfi_venus.c,hfi_gen2_dec.c,vdec.c}`，全部以 hfi_gen2 门控；未动测试程序、DTS、构建脚本）。

## 结论：✅ 通过（定位 + 修复 + 出首帧，一次过）
- 补丁 dry-run（`--fuzz=0`）通过；`--initramfs-only --boot-image` 构建通过（21:0x，boot sha `30881bc1…`，
  日志 `Applying extra patch 0024`）。
- 设备原在 fastboot → `fastboot boot` 上机 → WiFi/BT/触摸/显示无回归；probe 正常：
  `T2r6 preset 0xb0080 0x3 -> 0x0`、`T2r3 IMAGE_VERSION video-firmware.2.6-…`、
  `T2r3 Gen2 probe complete dec=0x6002 enc=0x2002`、`/dev/video0`=qcom-venus-encoder、`/dev/video1`=qcom-venus-decoder。

## 测试程序输出（`docs/m14-video/logs/20261227-2100-firstframe-run2.txt`）
```
driver=qcom-venus card=Qualcomm Venus video decoder
OUTPUT H264
CAPTURE NV12
OUTPUT allocated 4 buffers, 491520 bytes each
STREAMON OUTPUT, 1191 bytes Annex B SPS/PPS/IDR
SOURCE_CHANGE NV12 320x256 stride=384
CAPTURE allocated 18 buffers, 147456 bytes each
STREAMON CAPTURE, then DRAIN
CAPTURE index=0 used=147456 offset=0 flags=0x4001
OUTPUT returned index=0 flags=0x4001
PASS NV12 320x256 differing bytes=0
RC=0
```
→ **收到 SOURCE_CHANGE（NV12 320x256 stride=384）→ capture 出帧（used=147456）→ 与 FFmpeg 软解参考帧
逐字节比对 122880 字节差异 0 → PASS**，程序正常退出（`RC=0`），**内核不再挂死**。
（完整 dmesg：`docs/m14-video/logs/20261227-2100-firstframe-dmesg-stream.txt`，81 KB。）

## 关键日志（T2r6 诊断）
```
T2r6 preset 0xb0080 0x3 -> 0x0
T2r6 resume gen2 dbg=0 pwr=0
T2r6 vcodec0 ON hwmode=0 pwr_stat=0x3 pwr_ctrl=0x0 clk_cfg=0x0
... T2r5 QBUF / T2r6 msg/pkt ... 收到 0x100000c(PSC)/0x1000009(buffer done) 等 ...
T2r5 DONE sid=40000001 type=1 index=0 used=0 flags=0x0          <- 输入 buffer done
T2r6 pkt[0] type=0x1000009 ... port=2 ... d0=0x2 d1=0x0
T2r5 DONE sid=40000001 type=2 index=0 used=147456 flags=0x0     <- 输出帧 done（147456 = 320x384? stride 对齐）
T2r6 pkt[1] type=0x3000162 flags=0x1 pinfo=0x1 port=2 bytes=4 d0=0x1   <- 尾随事件
... 清理：...
T2r6 write pre/post sid=0x40000001 op=0x1000006 port=1 ret=0   (STOP BS)
T2r6 write pre/post ... op=0x1000006 port=2 ret=0              (STOP CAPTURE)
T2r6 write pre/post ... op=0x1000004 ret=0                     (CLOSE)
T2r5 STOP/CLOSE ret=0
T2r6 vcodec0 OFF hwmode=0 pwr_stat=0x5 pwr_ctrl=0x1
T2r6 vdec_close exit
```
- 没有任何 panic/Oops/BUG、没有 `Err_Fatal`、没有 venus SMMU fault。

## Gemini 定位的根因（本轮已由结果验证）
1. 0x1000003/0x100000b/0x1000005 = `HFI_CMD_OPEN` / `HFI_CMD_SUBSCRIBE_MODE`(×2) / `HFI_CMD_START`(port1)，
   回包 `flags=0x1` 成功；上一轮那里没有死锁。
2. **真正的挂死**：`vdec_close → … → venus_gen2_dec_close → stop_port → send_cmd(CMD_STOP) → venus_gen2_write →
   venus_soft_int() 写 0xaa0a0150` —— 这是 close 时 APPS 对 Venus 的第一笔 MMIO；但 **VCODEC0 已被驱动提前断电**，
   视频子系统总线锁死 → CPU/NoC 硬挂死（无 panic）。
3. **为什么提前断电 / 为什么没 PSC（同源）**：`gcc_vcodec0_gdsc` 只有 `HW_CTRL` 没有 `HW_CTRL_TRIGGER`
   → `dev_pm_genpd_set_hwmode()` 返回 `-EOPNOTSUPP`，`pm_helpers.c` 的 legacy 分支在
   `poweron_coreid()` 末尾（开完 VCODEC0 之后）又调 `vcodec_control_v4(core, VIDC_CORE_ID_1, false)`，
   把 0xb0094 写成 1 并等 0xb0090 BIT(1) 清零 → **START/QBUF 之前 VCODEC0 就被关了**；
   而固件侧 IFPC=0（probe 时发过 `HFI_PROP_INTRA_FRAME_POWER_COLLAPSE=0`，runtime resume 后没重发），
   收到码流后访问已断电的 VCODEC0 硬件 → 卡死（既没有 PSC 也没有 buffer done）。
   另外 vendor DT 的 `qcom,reg-presets = <0xb0080 0x00 0x03>` 没配置；`vdec_gen2_start()` 在
   `venus_pm_acquire_core()` 之前就发了 CMD_OPEN。
4. **0024 修复**：Gen2 下 `poweron_coreid()` 跳过结尾 `vcodec_control_v4(..., false)`（会话期间保持 VCODEC0 上电，
   退出时 `poweroff_coreid()` 正常关闭）；`venus_set_registers()` 对 Gen2 清 0xb0080[1:0]；
   `venus_resume()` 成功后重发 GEN2_DEBUG/GEN2_POWER；`venus_flush_debug_queue()` 对 Gen2 加长度上界并打印固件日志；
   `vdec_gen2_start()` 把 `venus_pm_acquire_core()` 提前到 `venus_helper_session_init()` 之前。

## 遗留 / 下一步
- 0024 里大量 `T2r6` 临时打印（T2r1/T2r2/T2r5 也还在）：**功能稳定后统一收窄/清理**（保留可在需要时打开的
  `trace_probe` 或模块参数开关）。
- 这轮只验证了 H.264 **8-bit**、单帧 320×256、单会话一次；未做：HEVC/VP9/10-bit、编码会话、
  连续播放/动态分辨率/seek（当前 STREAMOFF 结束会话）、更大会话（1080p/4K）压力、长跑稳定性/功耗。
- 用户态：rootfs 仍没有 `v4l-utils`/`ffmpeg`/播放器；下一步（T3）加工具做真实视频解码/播放与功耗对比。
- 建议下一轮（T2-r6）：先做多帧/连续播放（多帧 H.264、STREAMON 后多次 QBUF、EOS/flush/seek 行为），
  再 HEVC/10-bit，再清理调试打印。
