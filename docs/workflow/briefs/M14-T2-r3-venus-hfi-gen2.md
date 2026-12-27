# M14-T2-r3：让 venus 驱动支持 SM4450 的 HFI Gen2（先 probe 成功 → /dev/video*）

## 目标
SM4450 的 venus 固件是 **HFI Gen2**（已坐实，见 `docs/workflow/reviews/M14-T2-r2-review.md`）。
本轮目标：把 Gen2 协议接进内核，让 `qcom-venus aa00000.video-codec` **probe 成功**、
`/dev/video*`（video-decoder / video-encoder）出现、无 `-110`、无 `HFI_SYS_ERROR_FATAL`。
（解码会话/取帧放下一轮；本轮先让 core 初始化与 codec 枚举/hfi_core_init 走通。）

## 已确认的事实（可当契约）
1. **固件**：`video-firmware.2.6-466e8c…`（`firmware/qcom/venus-7.0/venus.mbn`）。
2. **Gen2 报文（从 T2r2 实际抓包 + 下游 Ravelin 定义）**：
   - 消息头：总长 `[0]`、session_id `[1]`、…、num_packets `[7]`；每个子包有 `[8] size=0x20`、
     `[9] opcode`、`[10] flags`（0x8=系统错误）、`[11]`；头部合计 32B，子包 32B 起；
   - 实测固件回复（64B）：`40 00 00 00 | 00 00 00 00 | 00 00 00 00 | ce 10 02 00 | d0 3a 11 00 | d0 3a 11 00 |
     28 51 00 00 | 01 00 00 00 | 20 00 00 00 | 03 00 00 05 | 08 00 00 00 | 00 00 00 00 | 00 00 00 00 |
     00 00 00 00 | 90 51 00 00 | 0e 02 00 00`，opcode=**0x05000003**=`HFI_SYS_ERROR_FATAL`，flags=0x8；
   - 下游 Ravelin（`VENUS_VERSION_AR50LT_V2`）的命令：SYS_INIT opcode **0x01000001**、包体 68B；
     IMAGE_VERSION **0x03000001**；消息头 32B + 包体 32B；
     下游初始化顺序：**SYS_INIT → IMAGE_VERSION → Debug → Power Control**（主线旧 HFI 顺序是
     SYS_INIT → IMAGE_VERSION → 若干 SET_PROPERTY；Gen2 的 debug/power control 对应下游的命令/属性）。
3. **主线参考实现（树里就有）**：`drivers/media/platform/qcom/iris/` 是 HFI **Gen2** 驱动
   （`iris_hfi_gen2.c`、`iris_hfi_gen2_command.c`、`iris_hfi_gen2_packet.c`、`iris_hfi_gen2_response.c`、
   `iris_hfi_gen2_defines.h`、`iris_hfi_common.c`）——Gen2 包头/opcode/响应解析可直接参考/复用。
4. **硬件模型**：SM4450 vidc 是 AR50-Lite 寄存器模型（`VPU_VERSION_AR50_LITE`，V6 基址），
   T2r1 已证明 boot poll / 队列 / SFR / ISR 全部工作正常；**只是协议层不对**。
5. 现有代码：0018（sm4450_res + DT）、0019/0020（临时 trace）。主线 venus 的 HFI 入口在
   `hfi_venus.c`（`venus_core_init` 等）、`hfi.c`（`hfi_core_init` 等 completion）、
   `hfi_msgs.c`（`hfi_process_msg_packet` + `handlers[]` + 各 `hfi_*_done` 解析器）、`hfi_helper.h`（结构/opcode）。
   寄存器层（venus_hfi_write/read queue、soft_int、isr）不用动。

## 设计选择（请先评估，在回报里给结论再动手）
**方案 A（推荐先看）**：在 venus 驱动里加一个 **Gen2 协议后端**：
   - 在 `venus_resources`/新字段标 `hfi_version = HFI_VERSION_GEN2`（或新枚举）或按 compatible 判定；
   - 发送侧：包头/opcode/包体用 Gen2 格式（可把 venus 的 `struct hfi_*_pkt` 通过一层转换写入 cmdq，
     或为 Gen2 写独立组包函数）；接收侧：`hfi_process_msg_packet` 前先按 Gen2 解出 (session/opcode/flags/
     子包)，再把结果映射回 venus 的 handler（SYS_INIT_DONE、SESSION 响应、EVENT_NOTIFY/SYS_ERROR…）；
   - 本轮至少覆盖：SYS_INIT、SYS_IMAGE_VERSION、debug/power-control（若必需）、SYS_INIT 响应、
     HFI_SYS_ERROR_FATAL 识别（打印/报错）、以及 `venus_probe` 后续会用到的：
     `venus_firmware_check`（版本来自 IMAGE_VERSION 响应）、`venus_enumerate_codecs`（会建临时 session：
     SESSION_INIT / GET_PROPERTY / SESSION_END 等，见 `core.c` 与 `hfi_msgs.c`）。
**方案 B**：评估把 SM4450 接到主线 **iris** 驱动（`iris_platform_*.h` + `iris_hfi_gen2*`），
   看它的寄存器/vpu2/vpu3x 抽象是否能直接吃 AR50-Lite（V6 base）+ sm4450_res；若改动更小也可选，
   但注意 iris 目前无 venus 的 `VPU_VERSION_AR50_LITE` 寄存器布局（`venus_assign_register_offsets`）——
   需要说明如何适配。不要为了“借 Gen2”硬改 iris 导致 venus 回归。

（可以先用最小功能：让 probe 走到 `pm_runtime_put_sync` 成功、`/dev/video*` 出现；
  `venus_enumerate_codecs` 等如果涉及很多会话命令，可核对它实际发哪些命令后在回报里列清单。）

## 要改的文件（预计）
- 新补丁 `kernel/patches-build/extra/0021-*.patch`（venus 驱动 Gen2 支持；可包含对 0019/0020 trace 的收编/清理说明）。
- 可能 `dts/sm4450-xiaomi-sky.dts`（若 Gen2 需要不同属性/顺序，如 power-domain/clock 需求变化，先说明）。
- 不改固件内容；不改 `tools/build-sky-debian.sh` 固件路径（除非固件名要变）。

## 约束
- 不碰设备、不跑全量构建；补丁对缓存树 `patch -p1 --dry-run --forward --fuzz=0` 过；
  `venus` 子目录 `KCFLAGS=-Werror` 编译过；DTS 若有改动需 dtb 编译过。
- 保留 0019/0020 里的 trace 或按需收窄（回报里写清哪些保留、哪些删除）；不要破坏 venus 对其它平台
  （msm8916/8996/sdm845/sc7180/qcm2290/sm8250/sc7280）的既有 HFI 4xx/1xx 路径（编译层面至少不坏，
  行为上不能把旧路径改坏）。
- 调试打印沿用 `dev_info` 且尽量按阶段限速，方便 Operator 一次上机读取。

## 验收标准
- Operator 上机：
  - dmesg 出现 `qcom-venus ... probe` 成功（无 `-110`、无 `HFI_SYS_ERROR_FATAL` 的 `Err_Fatal` SFR）；
  - `ls /dev/video*` 出现 decoder/encoder 节点（`video-decoder` / `video-encoder`）；
  - WiFi/BT/触摸/显示无回归（回归要在上机里明显可见）；
- 若本轮只能做到一部分：dmesg 要能看出卡在 Gen2 哪一步（已新增对应 trace）。

## 回报（按 docs/workflow/CODEX-OPERATOR-HANDOFF.md §5 格式；附上方案 A/B 选择理由）
