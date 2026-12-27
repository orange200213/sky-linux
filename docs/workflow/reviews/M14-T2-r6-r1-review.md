# M14-T2-r6-r1 验收报告（Operator）：✅ 通过 —— 多帧 H.264 8-bit 连续 3 次解码（含热复用 + 冷唤醒）全 PASS

日期：2026-12-27 21:4x。编码：**Gemini**（接手第 3 轮）。交付：
`kernel/patches-build/extra/0026-media-venus-sm4450-gen2-vcodec-core-power-and-recovery.patch`
（改 `venus/{pm_helpers.c,hfi_gen2.h,hfi_gen2_dec.c,hfi_venus.c,vdec.c}`，全部 hfi_gen2 门控）+
`tools/m14-venus-multiframe.c` 更新（EOS 事件断言 + sleep 3s + Pass 3）+ 重编 `out/tmp/m14-t2-r6/venus-multiframe`（776 KB）。

## 结论：✅ 通过（Pass 1/2/3 全过，eos_ev=1，无挂死/无错误/无刷屏）
- 补丁 dry-run（`--fuzz=0`）通过；`--initramfs-only --boot-image` 构建通过（boot sha `43caf6db…`）；
  上机后 probe 正常：`non legacy binding` / `venus firmware: 14:video-firmware.2.6-…` /
  `venus Gen2 ready (dec=0x6002 enc=0x2002)`；`/dev/video0` encoder、`/dev/video1` decoder 在；
  WiFi/BT 正常；无挂死。

## 测试程序输出（trace_probe 默认 N；`docs/m14-video/logs/20261227-2149-multiframe-run.txt`）
```
[pass 1] SOURCE_CHANGE NV12 320x256 stride=384
[pass 1] OUTPUT=4 bufs CAPTURE=8 bufs (147456 B each)
[pass 1] decoded=24/24 out_done=24 cap_reused=22 eos_ev=1 mismatches=0 elapsed=168ms
probe-only open/QUERYCAP/close ok (driver=qcom-venus)
[pass 2] SOURCE_CHANGE NV12 320x256 stride=384
[pass 2] OUTPUT=4 bufs CAPTURE=8 bufs (147456 B each)
[pass 2] decoded=24/24 out_done=24 cap_reused=22 eos_ev=1 mismatches=0 elapsed=164ms
sleeping 3s to exercise runtime suspend -> cold resume...
[pass 3] SOURCE_CHANGE NV12 320x256 stride=384
[pass 3] OUTPUT=4 bufs CAPTURE=8 bufs (147456 B each)
[pass 3] decoded=24/24 out_done=24 cap_reused=22 eos_ev=1 mismatches=0 elapsed=168ms
PASS multiframe 24 frames x3 runs differing bytes=0
RC=0
```
- Pass 1（首次会话）、Pass 2（关闭后 3.9 ms 热复用）、Pass 3（3 s 空闲 autosuspend 冷唤醒后）三次全部
  24/24 帧、逐帧 SHA-256 与软解一致、`eos_ev=1`（V4L2_EVENT_EOS 断言通过）、CAPTURE 8 缓冲复用 22 次。
- dmesg（trace off）：**0 条 T2r**、无 venus 错误（无 STOP/CLOSE -110、无 session error/recovery、无挂死）。
- 日志：`20261227-2149-multiframe-{run,dmesg-stream}.txt`。

## trace_probe=1 复核（`docs/m14-video/logs/20261227-2149-multiframe-trace-dmesg.txt`）
```
[40.755] open by venus-multifram[1053]
[40.758] T2r6 vcodec0 ON hwmode=0 pwr_stat=0x3 pwr_ctrl=0x0 clk_cfg=0x3     <- Pass 1 冷启动
[40.758] T2r6 preset 0xb0080 0x3 -> 0x0
[40.760] T2r6 resume gen2 dbg=0 pwr=0
[40.769] T2r6 PSC done sid=40000004 ret=0 ; [40.92-40.93] STOP/CLOSE sid=40000004 ret=0
[40.934] open by venus-multifram (probe-only) ; [40.934] open by ...        <- Pass 2 热复用（无 vcodec0 ON/preset/resume）
[40.944] T2r6 PSC done sid=40000005 ret=0 ; [41.10-41.10] STOP/CLOSE sid=40000005 ret=0
[43.610] T2r6 vcodec0 OFF hwmode=0 pwr_stat=0x5 pwr_ctrl=0x1                <- sleep(3) 期间 autosuspend（VCODEC0 随 venus GDSC 断电）
[44.109] open by venus-multifram
[44.112] T2r6 vcodec0 ON ... ; [44.113] T2r6 preset 0xb0080 0x3 -> 0x0 ; [44.114] T2r6 resume gen2 dbg=0 pwr=0   <- Pass 3 冷唤醒
[44.123] T2r6 PSC done sid=40000006 ret=0 ; [44.28-44.28] STOP/CLOSE sid=40000006 ret=0
```
与 Gemini 的预期完全一致：热复用（Pass 2）不再背着固件给 VCODEC0 断电；空闲 2 s autosuspend 时
VCODEC0 随 venus GDSC 干净断电（43.61s），冷唤醒（Pass 3）随 core 一起上电并重发 preset/debug/power；
全程无 session error / recovery。

## 根因与修复（Gemini，已由结果验证）
1. **Pass 2 失败根因**：Pass 1 关闭时 `poweroff_coreid()` 主动把 `gcc_vcodec0_gdsc` 断电（而 core 因
   dev_dec 2000 ms autosuspend 并未 runtime suspend，固件仍在跑）；3.9 ms 后 Pass 2 的 `poweron_coreid()`
   又把 VCODEC0 上电 → 等于在 IFPC=0 的运行中固件背后把 VCODEC0 冷复位 → 固件回完 CPU 类命令
   （OPEN/SUBSCRIBE/START）后一访问 VCODEC0 就卡死（无 PSC）。
   修复：Gen2 的 VCODEC0 上/下电绑定到 `core_power_v4()`（`gen2_vcodec0_power_on/off`），
   `poweron_coreid()/poweroff_coreid()` 对 Gen2 直接返回 0 → VCODEC0 生命周期与 venus GDSC / 固件严格一致。
2. **`eos_ev=0`** 是测试程序竞态：内层 DQBUF 拿到 LAST 后直接 break，没有再把已入队的 `V4L2_EVENT_EOS` 读出来；
   已修（退出主循环后排空 `VIDIOC_DQEVENT` 并加 `check(got_eos_ev == 1)` 断言）+ 增加 sleep 3s + Pass 3 冷唤醒验证。
3. **recovery 首次 `invalid setting for UC_REGION` / `failed to reset venus core`**：`venus_gen2_dec_close()` 在
   仍持有 dev_dec runtime PM 引用（2 s autosuspend）时就 `flush_delayed_work(&core->work)`，导致
   `venus_sys_error_handler()` 里 `pm_runtime_put_sync(core->dev)` 关不掉 `gcc_venus_gdsc`（寄存器保留脏状态）；
   已修：dev_dec runtime PM 由 `vdec_gen2_start/release` 独占、超时 close 延迟释放句柄由 release 先触发
   EVT_SYS_ERROR + `pm_runtime_put_sync_suspend(dev_dec)` 再 flush recovery（本轮 PASS 未再触发 recovery，属预防性修复）。

## 现状 / 下一步
- **H.264 8-bit 硬件解码已稳定可用**：单帧、单会话多帧（24 帧）、多次会话（热复用 + 冷唤醒）全部位精确通过，
  默认日志干净。
- 下一步 **T3 用户态**（按 `docs/m14-video/BROWSER-HWDEC.md`）：Operator 在 rootfs 加包
  （`v4l-utils ffmpeg libavcodec-extra61 mpv gstreamer1.0-tools gstreamer1.0-plugins-base
  gstreamer1.0-plugins-good gstreamer1.0-plugins-bad`，~14 分钟重打 rootfs）→ 用 `tools/m14-play-h264.sh`
  验证 `ffmpeg h264_v4l2m2m` / `mpv --hwdec=v4l2m2m-copy` / GStreamer `v4l2h264dec` 真实硬解播放；
  浏览器（Firefox 需 libavcodec61 + rpi-ffmpeg DRM_PRIME；Chromium 需 GN `use_v4l2_codec`）随后评估。
- 未做：HEVC/VP9/10-bit、编码会话、更高分辨率（720p/1080p）、B 帧重排、中途分辨率切换、seek（不重开会话）。
