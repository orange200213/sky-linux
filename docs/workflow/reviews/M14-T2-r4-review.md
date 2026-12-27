# M14-T2-r4 验收报告（Operator）：✅ 通过 —— Gen2 probe 完整成功，/dev/video0/1 出现

日期：2026-12-27 17:4x。Codex 交付：`kernel/patches-build/extra/0022-media-venus-sm4450-gen2-replies.patch`
（SFR_ADDR 加 `VIDEO_ARCH_LX=1` 架构标记、28B EVENT_NOTIFY/短格式 SYS_INIT_DONE/版本属性响应、逐条 7-dword 打印、错误后继续读完同批消息等；+143/-17，3 个文件）。

## 结论：✅ 通过 —— **根因 = SFR_ADDR 缺 LX 架构标记**；修复后固件回的是标准 Gen2 应答

- 补丁 dry-run（`--fuzz=0`）通过；`--initramfs-only --boot-image` 构建通过（17:41，boot sha `06714aa0…`）；
  上机无外设回归（WiFi/BT/触摸/显示正常）。

## 上机日志（关键）
```
[0.291079] T2r4 SFR_ADDR=0xdfbff001 dma=0xdfbff000 arch=LX          <- ★ 修复点（之前写 0xdfbff000，缺 LX 位）
[0.323109] T2r1 cmd[1] type=0x1000001 bytes=68 kick=1               <- Gen2 SYS_INIT
[0.323464] T2r1 cmd[2] type=0x3000001 bytes=64 kick=1               <- IMAGE_VERSION
[0.323817] T2r1 cmd[3] type=0x300000a bytes=104 kick=1              <- Debug
[0.324177] T2r1 cmd[4] type=0x3000002 bytes=68 kick=1               <- Power Control
[0.324769] T2r1 q0 ... rd=76 wr=76                                  <- 4 条命令全部被消费
[0.324967] T2r1 q1 ... rd=0 wr=64                                   <- msgq：64 dwords，标准 Gen2 应答
[0.325771] T2r2 pending [00] 00000040 00000000 00000000 00000000
           [04] 00000000 00000000 00000000 00000001
           [08] 00000020 01000001 00000001 00000000
           [12] 00000000 00000000 00000000 00000000
           => Gen2: size=0x40, num_packets=1, type=0x1000001 (SYS_INIT), flags=0x1 (SUCCESS)  ← SYS_INIT_DONE！
[0.326061] T2r4 msg[1] = 000000c0 ... size=192 -> Gen2 type=0x3000001 flags=0x1 (IMAGE_VERSION 成功应答)
[0.326164] T2r3 IMAGE_VERSION 14:video-firmware.2.6-466e8c1821b7bcb40f3030213432bebb5cf37d1a  PROD :pwlabld48
[0.326208] T2r4 drained=2 init_ack=1 pending=1 ret=0
[0.326243] T2r3 SYS_INIT done ret=0 codecs=5
[0.326494] T2r1 hfi_core_init=0 error=0x0
[0.326521] T2r3 firmware_check=0
[0.326850] T2r3 dynamic nodes=0
[0.329705] qcom-venus-encoder ...: T2r3 registered qcom-venus-encoder /dev/video0
[0.332390] qcom-venus-decoder ...: T2r3 registered qcom-venus-decoder /dev/video1
[0.332614] T2r3 populate=0
[0.332760] T2r1 cmd[5] type=0x1000002 bytes=64 kick=1               <- PC_PREP
[0.332908] T2r3 tx hdr=4 id=5 type=0x1000002 flags=0x0 count=1 bytes=64 ret=0
[0.333072] T2r3 PC_READY poll=0
[0.333424] T2r1 PAS remote_state resume=0 raw=0                     <- 电源折叠 shutdown 正常
[0.334365] T2r1 runtime put=0
[0.334539] T2r3 Gen2 probe complete dec=0x6002 enc=0x2002
```
设备节点：
```
/dev/video0 -> qcom-venus-encoder
/dev/video1 -> qcom-venus-decoder
```
- 没有 `-110`、没有 `Err_Fatal`、没有 venus 相关 SMMU fault。
- 上一轮的 4×28B `[28,0x21001,...]` 短消息**消失**（确实如 Codex 假设：那批是"没设 LX 时固件逐条回报的协议错误事件"）。

## 里程碑意义
**M14-T2 阶段目标达成**：venus 驱动已用 HFI Gen2 协议与 SM4450 固件完成 core 初始化、
版本读取、能力表加载（codecs=5）、动态节点注册、PC_PREP/电源折叠，V4L2 解码/编码节点已出现。
- 0019–0022 中的 `T2r*` 诊断仍然是临时打印（probe 稳定后应收窄/移除，见 T2-r5 说明）。

## 下一步（T2-r5，见 `docs/workflow/briefs/M14-T2-r5-venus-gen2-session-decode.md`）
- 实现 **Gen2 会话命令**（session init/close、set properties、buffer setup/queue、start/stop、
  flush、buffer done/event 处理等），让 `/dev/video1`（decoder）真正能跑 H.264/HEVC 解码；
- 参考树内主线 iris 的 Gen2 实现（`iris_hfi_gen2_command.c` / `iris_hfi_gen2_response.c` /
  `iris_hfi_gen2_defines.h`）与用户提供的 `MarcHT91/dragon-q6a`（用户态参考：rpi-ffmpeg v4l2_m2m +
  DRM PRIME 补丁、测试素材/脚本）。
