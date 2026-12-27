# M14-T2-r4：解析固件的 28 字节短应答（[28, 0x21001, …] × 4），打通 probe

## 目标
T2-r3 的 Gen2 发送已被固件接受（4 条命令全部被消费、无 Fatal），但固件回的 4 条 **28 字节（7 dword）**
消息不被 `venus_gen2_response()` 接受（`len < sizeof(struct venus_gen2_header)` → `-EBADMSG`）。
本轮：把这 28 字节消息的格式搞清楚并让 response 解析器（及后续 codec 能力获取）工作，
目标 probe 成功 + `/dev/video*` 出现。

## 现场（Operator 上机，boot sha `665ef14f…`；完整见 `docs/workflow/reviews/M14-T2-r3-review.md`）
```
T2r1 q0 ... rd=76 wr=76                  # 固件消费了 4 条 Gen2 命令（SYS_INIT 68B / VERSION 64B / Debug 104B / Power 68B）
T2r1 q1 ... rd=0 wr=28                   # 固件写了 28 dwords = 112 B = 4 × 28 B
T2r1 pending msg word1=0x21001 bytes=28  # 第 1 条：word[0]=28, word[1]=0x21001
T2r3 Gen2 response failed (-74)          # -EBADMSG
T2r3 SYS_INIT done ret=-74 codecs=0
T2r1 q1 ... rd=7 wr=28                   # 驱动只读了 7 dwords；剩余 21 dwords = 3 条同长消息（第 2 条开头也是 [28, 0x21001]）
T2r1 hfi_core_init=-5 error=0x1
probe with driver qcom-venus failed with error -5
```
- 4 条命令的 tx 参数：`type=0x1000001 flags=0x7 bytes=68`、`type=0x3000001 flags=0xb bytes=64`、
  `type=0x300000a flags=0x0 bytes=104 count=2`、`type=0x3000002 flags=0x0 bytes=68`。
- 之前 T2-r2 的 Fatal 包是 64B（16 dwords，含 32B Gen2 header + 32B subpacket）——说明固件**能**发 32B-header
  Gen2 消息；这次是 28B 短消息，需要判断是：
  (a) 下游 Gen2 的 **response** 短格式（例如 `{u32 size; u32 type; ...}` + 5 个 dword payload）；
  (b) `0x21001` = 某个 event / notify；
  (c) 其他。

## 要做的
1. **完整 dump 4 条消息的 7 个 dword**（在 0020/0021 的 trace 上改：msgq 里按顺序把每条消息 7 dwords 都打出来，
   例如 `T2r4 msg[0] = x x x x x x x`；顺便打印 `len`、`hdr->size`、`hdr->num_packets` 读取位置，
   确认是不是 4 条同样长度、各条 word[1..6] 是否相同/不同）。
2. **按下游 Gen2 定义解析**：查下游 Ravelin/Gen2 的 response 结构（HFI message header / 响应 message id 列表，
   比如 SYS_INIT_DONE、SYS_IMAGE_VERSION_DONE、DEBUG/POWER 响应、EVENT_NOTIFY 各自的数值），确定
   `0x21001` 对应什么、7 个 dword 的字段；然后改 `venus_gen2_response()`：
   - 支持这种短应答（不要因为 <32B 就 -EBADMSG）；
   - 把 SYS_INIT 的响应正确映射到 `hfi_sys_init_done`（codecs/能力表）并 `complete(&core->done)`；
   - 若某条是 event/error（比如 0x21001 是 EVENT_NOTIFY 且后面是 event_id），按对应路径处理（SYS_ERROR 要打印）；
   - 若 VERSION 响应带固件版本字符串，也解析/打印（`venus_firmware_check` 用 core->venus_ver）。
3. 让 probe 继续往下走：`venus_firmware_check`、`venus_add_dynamic_nodes`、`venus_enumerate_codecs`
   （确认 HFI_VERSION_GEN2 下不会去发旧会话命令；如果它也要发 Gen2 会话命令，先说明并给出最小实现/或临时合理跳过）。
4. 如果 28B 解析后 firmware 回的仍是错误包（比如 SYS_ERROR），把 SFR/错误码打印出来再判断。

## 约束
- 只改 venus 驱动 / 补丁（`kernel/patches-build/extra/0022-*.patch` 或继续在 0021 里，但补丁要能
  `patch -p1 --dry-run --forward --fuzz=0` 过；venus `KCFLAGS=-Werror` 编过；不碰 DTS/固件/构建脚本）。
- 保留 0019/0020 的核心诊断或收窄；不要破坏 venus 对旧平台（HFI 1xx/4xx）的路径。
- 不碰设备；调试打印按阶段限速，方便 Operator 一次上机读全。

## 验收
- Operator 上机 dmesg：
  - `T2r4 msg[...]` 4 条完整 dword；
  - 若修好：无 `-EBADMSG`/`-5`，`hfi_core_init=0`、`firmware_check=0`、`/dev/video*` 出现
    （`/sys/class/video4linux/video*/name` 能看到 qcom-venus-decoder/encoder）；
  - 否则 dmesg 能看出卡在哪一步（含新 trace）。

## 回报（按 docs/workflow/CODEX-OPERATOR-HANDOFF.md §5 格式）
