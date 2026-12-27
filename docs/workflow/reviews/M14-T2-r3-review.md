# M14-T2-r3 验收报告（Operator）：Gen2 命令已被固件接受；卡在 28 字节短应答格式

日期：2026-12-27 17:3x。Codex 交付：`kernel/patches-build/extra/0021-media-venus-sm4450-hfi-gen2.patch`
（方案 A：venus 内加 SM4450 Gen2 后端；新增 `hfi_gen2.c/h`，改 venus 10 文件，+397/-9；保留 0019/0020 诊断）。

## 结论：⚠️ 大幅推进 —— Gen2 TX 成功（固件不再报 Fatal、命令全部被消费），
## 但固件回的是一条/几条 **28 字节短消息**（`[0]=28, [1]=0x21001`），
## 不是 Codex 解析器预期的 32B-Gen2-header 格式 → `-EBADMSG(-74)` → `hfi_core_init=-5`；进 T2-r4

- 补丁 dry-run（`--fuzz=0`）通过；`--initramfs-only --boot-image` 构建通过（17:29，boot sha `665ef14f…`）；
  上机正常（WiFi/BT/触摸/显示无回归；`/dev/video*` 还没出）。

## 上机日志（关键）
```
[0.351145] T2r1 before Gen2 SYS_INIT ...
[0.351420] T2r1 cmd[1] type=0x1000001 bytes=68 kick=1    <- Gen2 SYS_INIT
[0.351471] T2r3 tx hdr=0 id=0 type=0x1000001 flags=0x7 count=1 bytes=68 ret=0
[0.351532] T2r1 cmd[2] type=0x3000001 bytes=64 kick=1    <- Gen2 IMAGE_VERSION
[0.351581] T2r3 tx hdr=1 id=1 type=0x3000001 flags=0xb count=1 bytes=64 ret=0
[0.351641] T2r1 cmd[3] type=0x300000a bytes=104 kick=1   <- Gen2 Debug（2 个属性）
[0.351691] T2r3 tx hdr=2 id=2 type=0x300000a flags=0x0 count=2 bytes=104 ret=0
[0.351752] T2r1 cmd[4] type=0x3000002 bytes=68 kick=1    <- Gen2 Power Control
[0.351801] T2r3 tx hdr=3 id=4 type=0x3000002 flags=0x0 count=1 bytes=68 ret=0
[0.351861] T2r1 after Gen2 commands ...
[0.351934] T2r1 q0 ... rd=76 wr=76                       <- ★ 固件把 76 dwords 的 4 条 Gen2 命令全部读走！
[0.351999] T2r1 q1 ... rd=0 wr=28                        <- 固件往 msgq 写了 28 dwords(112 B)
[0.352062] T2r1 pending msg word1=0x21001 bytes=28       <- 头 2 个 dword：size=28, 0x21001
[0.352183] T2r3 Gen2 response failed (-74)               <- -EBADMSG（解析器要求 32B Gen2 header + num_packets）
[0.352242] T2r3 SYS_INIT done ret=-74 codecs=0
[0.353204] T2r1 completed ...
[0.353601] T2r1 q1 ... rd=7 wr=28                        <- 驱动只消费了 7 dwords(28 B)，还剩 21 dwords
[0.353680] T2r1 pending msg word1=0x21001 bytes=28       <- 下一条还是 [28, 0x21001, ...]
[0.353817] T2r1 hfi_core_init=-5 error=0x1
[0.366537] probe with driver qcom-venus failed with error -5
```

## 解读
1. **Gen2 TX 完全正确**：固件把 4 条 Gen2 命令（SYS_INIT 0x01000001/68B、IMAGE_VERSION 0x03000001/64B、
   Debug 0x0300000a/104B、Power Control 0x03000002/68B）全部消费（cmdq rd=76/76），
   不再出现 T2-r2 的 `HFI_SYS_ERROR_FATAL`/`Err_Fatal`。✅
2. **固件回包是短格式**：msgq 共 28 dwords（112 B）= 4 × 28 B（每条 7 dwords）；
   每条开头 `[0]=28 (size), [1]=0x21001, ...` —— 比 Gen2 的 32 B 头还短，所以
   `venus_gen2_response()` 的 `len < sizeof(gen2_header) → -EBADMSG`。
   `0x21001` 恰好也是主线旧 HFI 里 `HFI_MSG_EVENT_NOTIFY` 的值，需看后面 5 个 dword 才能判定
   它到底是「Gen2/下游的 SYS_INIT_DONE 短应答」、「event notify」还是别的（每条 7 dwords 内容可能不同：
   4 条对应 4 个命令的响应）。
3. `hfi_core_init=-5 error=0x1`：`core->error=1` 是解析失败路径留下的，不是固件报错。
4. probe 失败清理正常（`T2r2 shutdown tz=1 ret=0`、buffers released）。

## 下一步（T2-r4）
- 把 msgq 里 **全部 4 条 28 字节消息的 7 个 dword** 完整 dump（每条一行/两行）；
  以及 `venus_gen2_response()` 收到的 `len` 与读到的前几个字段。
- 按下游 Gen2 定义确认 28B 短应答的格式（是否 `{u32 size; u32 type; ...}` 的 response header、
  7 dwords 的字段含义，`0x21001` 对应哪个 message id、4 条是否同型不同值），修 `venus_gen2_response()`
  按此格式解析 SYS_INIT_DONE（codecs 数从哪来）→ 继续走 `venus_firmware_check` / codec 枚举 / `/dev/video*`。
- `venus_enumerate_codecs()` 对 HFI 1XX 才建临时会话（Codex 已核实），HFI_VERSION_GEN2 下也要确认它是否跳过会话。
