# M14-T2-r5：实现 venus Gen2 会话命令，让 /dev/video1 (decoder) 能跑 H.264/HEVC 解码

## 目标
T2-r4 已让 probe 完整通过：`/dev/video0`=qcom-venus-encoder、`/dev/video1`=qcom-venus-decoder，
`hfi_core_init=0`、`codecs=5`、`dec=0x6002 enc=0x2002`（见 `docs/workflow/reviews/M14-T2-r4-review.md`）。
本轮：给 venus 的 SM4450 Gen2 后端补上**会话与缓冲区层**的 Gen2 命令/响应，使 V4L2 m2m decoder
（`/dev/video1`）能真正解码 H.264（先做 8-bit，HEVC/10-bit 可后续）——目标是用 `v4l2-ctl`/FFmpeg
或一个最小 V4L2 m2m 测试程序解出第一帧（解码后 CAPTURE 队列出 NV12/实际帧）。

## 已有基础（都别推倒重来）
- 0018（sm4450_res + DT）、0019/0020（trancing）、0021（Gen2 后端：SYS_INIT/IMAGE_VERSION/Debug/
  Power Control/PC_PREP + SYS_INIT_DONE/version 响应）、0022（SFR_ADDR 的 LX 位、短应答、错误处理）。
- Gen2 包头（已与树内 iris 核对一致）：
  `struct iris_hfi_header { size; session_id; header_id; reserved[4]; num_packets; }`（32B）
  `struct iris_hfi_packet { size; type; flags; payload_info; port; packet_id; reserved[2]; payload[]; }`（32B 起）
  系统级命令：SYS_INIT=0x01000001、IMAGE_VERSION=0x03000001、Debug=0x0300000a、Power=0x03000002、
  PC_PREP=0x01000002；固件回复 flags bit0=SUCCESS、bit3=SYSTEM_ERROR（0x8）、bit2=SESSION_ERROR。
- venus 侧已有 V4L2 m2m 上层（`vdec.c`/`venc.c`/`hfi_cmds.c`/`hfi_msgs.c`/`hfi_parser.c`）与
  旧 HFI 1xx/4xx 路径（**不能改坏**）。本轮要做的：在 SM4450/Gen2 模式下，把 venus 的会话命令/响应
  翻译成 Gen2 线格式（或在 venus 内补一套 Gen2 会话实现），并接通能力表(已加载 codecs=5) + 会话事件。

## 关键参考（树内 + 用户提供的 dragon-q6a）
1. **树内主线 iris 的完整 Gen2 协议实现**（最直接、同源）：
   - `drivers/media/platform/qcom/iris/iris_hfi_gen2_command.c`（各会话命令组包：session init/close、
     set property（如 HFI_PROP_*）、buffer 设置/队列、start/stop、flush 等；`NUM_SYS_INIT_PACKETS` 等常量）
   - `drivers/media/platform/qcom/iris/iris_hfi_gen2_response.c`（响应/事件解析：SESSION 响应、
     HFI_SYS_ERROR_*、HFI_EVENT_*、buffer done…）
   - `iris_hfi_gen2_defines.h`（全部 opcode / property id / 错误码 / flags / 缓冲区类型）
   - `iris_hfi_gen2_packet.h`（`iris_hfi_header`/`iris_hfi_packet`/`iris_hfi_buffer` 布局）
   - `iris_hfi_queue.c`（msg 队列读取格式）
   - 平台差异注意：iris 是 VPU2/3/4 寄存器模型（`iris_vpu2.c` 等），而我们继续用 venus 的
     AR50-Lite/V6 寄存器层（`venus_assign_register_offsets` + `hfi_venus.c`），**只借用 Gen2 协议层**。
2. **用户提供的 MarcHT91/dragon-q6a（Radxa Dragon Q6A / QCS6490, 7.3.1 内核, 主线 iris + HFI Gen2
   固件 `vpu20_p1_gen2_s6.mbn`）**：
   - 本地副本：WSL `/root/m14-ref/dragon-q6a`，`D:\redmi125g\out\tmp\ref\dragon-q6a`。
   - `kodi-iris/README.md`：如何用 V4L2 m2m 解码（FFmpeg/rpi-ffmpeg + DRM PRIME）、Gen1/Gen2 差异、
     DT 需要 `firmware-name`/`iris-iova`（仅当走 iris 驱动时）、Kodi 设置。
   - `kodi-iris/patches/0001..0006`：rpi-ffmpeg 8.0.1 的 v4l2_m2m decoder 适配 iris 的补丁
     （drain 后重开、P010/10-bit、空 capture buffer、8-bit-only quirk）→ 后续用户态测试/调优参考。
   - `kodi-iris/tests/gen-media.sh`（生成 H.264/HEVC/VP9 360p–4K 测试片）、`run-matrix.sh`（软硬解
     framemd5 对比）、`abi-check.sh`。
   - `kodi-iris/docs/`、`board/`、`audio/` 与视频无关，可忽略。
   - 注意：它是 QCS6490/VPU2.0 不是 SM4450/AR50-Lite；不要照搬 VPU2 假设/寄存器，只借协议与用户态经验。
3. venus 现状：probe 后已注册 `/dev/video0/1`，但 Gen2 会话命令还没实现（目前返回 -EOPNOTSUPP，
   见 0021 说明），所以现在打开/解码必然失败。

## 建议分工（按 Codex 自己的计划来，回报里写清步骤）
- 第 1 步：能力表（`hfi_parser.c` 已解析 codecs=5 静态能力表）→ vdec 枚举到的格式/属性是否齐全
  （`V4L2_PIX_FMT_H264` CAPTURE/SOURCE、/dev/video1 `v4l2-ctl --list-formats-out/-in` 能看出）；
- 第 2 步：实现 decoder 会话最小命令集：
  session init（Gen2 HFI_CMD_SESSION_INIT? 见 iris）/ set 必需 property（帧尺寸、码流格式 H.264、
  bitrate/mode 等按 iris Gen2 + 下游 AR50-Lite 定义）/ input buffer setup + out buf / output buffer
  (internal DPB、OUTPUT/ CAPTURE) setup / session start / 喂一帧 H.264 IDR/关键帧 + EOS / 取 CAPTURE buffer /
  session stop/close；以及 buffer done / session 事件响应处理（`hfi_msgs.c` 或新的 Gen2 响应路径）。
- 第 3 步：用最小 V4L2 m2m 用户态（`v4l-utils` 的 `v4l2-ctl` 或一个自写小 C：`V4L2_MEMORY_MMAP` 或
  request API；venus vdec 是 V4L2 m2m 无 request API（看 vdec.c），用普通 m2m ioctl 即可）验证；
  若需要我们能先在台上装用户态工具（rootfs 包需加 `v4l-utils`+`ffmpeg`，约 14 分钟重打 rootfs，见 T3）。
  可以先在 dmesg 里验证：打开 /dev/video1、设置 H.264、分配 buffer、会话 START 是否成功（有 T2r5 trace）。

## 约束
- 补丁 `kernel/patches-build/extra/0023-*.patch` 起（或直接扩 0021/0022，但补丁需
  `patch -p1 --dry-run --forward --fuzz=0` 过；venus 子目录 `KCFLAGS=-Werror` 编过；不碰 DTS/固件/构建脚本）。
- **保持旧平台（HFI 1xx/4xx）路径不变**；Gen2 只在 SM4450 资源上启用。
- 0019–0022 的 `T2r*` 诊断是临时的：本轮可继续用，但请在回报里说明哪些保留/收窄（probe 稳定后
  建议把每次 probe 的逐行 dump 收成 1–2 行摘要或默认关掉，留开关/调试模块参数）。
- 不碰设备、不跑全量构建；调试打印按阶段限速。

## 验收
- Operator 上机：
  - `/dev/video1`（decoder）`v4l2-ctl --list-formats-out` / `--list-formats-in` 能看到 H.264 等格式；
  - 喂一个 H.264 测试码流能完成一次解码（CAPTURE 出帧 / buffer done 正常，无 HFI 错误、无 SMMU fault）；
  - WiFi/BT/触摸/显示无回归；
  - 若本轮只到“会话能 start、但还没出帧”，dmesg 要有清楚的 T2r5 阶段日志说明卡点。

## 回报（按 docs/workflow/CODEX-OPERATOR-HANDOFF.md §5 格式；注明是否需要在 rootfs 里加 v4l-utils/ffmpeg）
