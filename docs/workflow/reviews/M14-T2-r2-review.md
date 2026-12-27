# M14-T2-r2 验收报告（Operator）：HFI Gen2 协议不匹配已坐实

日期：2026-12-27 17:1x。Codex 交付：`kernel/patches-build/extra/0020-media-venus-trace-sm4450-hfi-reply.patch`
（临时诊断 `T2r2`：读前/复制后 16 dword 对比、Gen2 候选头解析、SFR 输出、shutdown/释放时间）。

## 结论：✅ 诊断完成，**根因确认 = 固件说 HFI Gen2，而主线 venus 驱动发的是旧 HFI（4XX）**；进 T2-r3

- 补丁 dry-run（`--fuzz=0`）通过；`--initramfs-only --boot-image` 构建通过（17:15，boot sha `d5ea8fee…`）；
  上机正常（WiFi SSH 通，无其它回归）。

## 上机日志（关键，T2r2 16 dwords：pending 与 copied 完全一致）

```
[0.334576] T2r2 SYS_INIT tx=0000000c 00010001 00000001        <- 旧 HFI 的 12B SYS_INIT（size=12, type=0x10001, arch=1）
[0.335409] T2r2 pending [00] 00000040 00000000 00000000 000210ce
[0.335456] T2r2 pending [04] 00113ad0 00113ad0 00005128 00000001
[0.335491] T2r2 pending [08] 00000020 05000003 00000008 00000000
[0.335524] T2r2 pending [12] 00000000 00000000 00005190 0000020e
[0.335560] T2r2 copied  [00..0f] （同上，一致）
[0.335691] T2r2 Gen2 candidate header_id=0x0 type=0x5000003 flags=0x8 packet_id=0x0
[0.335727] T2r2 possible Gen2 system error
[0.335754] T2r2 SFR=QC_IMAGE_VERSION_STRING=video-firmware.2.6-466e8c1821b7bcb40f3030213432bebb5cf37d1a
                   Err_Fatal - VenusHostDriver.c:1225:5bfba:113af0:0
[0.335851] T2r1 msg type=0x0 bytes=64
[0.335879] T2r2 unhandled hdr=00000040 00000000
[1.342961] T2r1 SYS_INIT timeout ... cmds=4 kicks=4 irqs=2 msgs=1
[1.343354] T2r1 hfi_core_init=-110 error=0x0
[1.355464] T2r2 shutdown tz=1 ret=0
[1.356070] T2r2 queue and SFR DMA buffers released
[1.356302] probe with driver qcom-venus failed with error -110
[1.616018] arm-smmu ... context fault iova=0xb81eec00 ... cbfrsynra=0x800, cb=9（多条，0xb81e…~0xb824…）
```

### 解读（按 Gen2 布局，索引从 0）
| dword | 值 | 含义 |
|---|---|---|
| [0] | 0x40 | 总长 64 B |
| [1] | 0 | session_id（Gen2 第二 dword 是 session_id → 旧驱动当成 pkt_type，所以看到 "type=0"） |
| [7] | 1 | num_packets |
| [8] | 0x20 | 子包长 32 B |
| [9] | **0x05000003** | 实际 opcode = Gen2 `HFI_SYS_ERROR_FATAL` |
| [10] | 0x8 | flags（系统错误位） |
| [14..15] | 0x5190 / 0x20e | 错误附加信息（帧/行号之类） |

- SFR 串直接给出固件侧死因：`QC_IMAGE_VERSION_STRING=video-firmware.2.6-466e8c1821b7bcb40f3030213432bebb5cf37d1a`
  + **`Err_Fatal - VenusHostDriver.c:1225:5bfba:113af0:0`** → 固件收到不认识的 SYS_INIT（旧 12B/0x00010001）后
  回 `HFI_SYS_ERROR_FATAL` 并停住（所以 cmd[2..4] 再也不被读）。
- 与 Codex 查到的 Ravelin 下游定义吻合：SM4450 = **HFI Gen2**（SYS_INIT 0x01000001、68B 包；IMAGE_VERSION
  0x03000001；32B 包头 + 32B 包体；初始化顺序 SYS_INIT → IMAGE_VERSION → Debug → Power Control）。

### SMMU fault（从 Venus 排查路径移除）✅
- `cbfrsynra=0x800 / 0xc00`，按板级 DTS/原厂 DT：**MDSS** 的 SID=0x800、mask=0x402（0x800/0xc00 都匹配），
  Venus 的 SID=0x1980/mask=0x20 不匹配；故障 iova 全在 ABL splash 预留区 `0xb8000000–0xbaafffff`；
  `docs/gpu-handoff/HANDOFF.md` 第 89 行也记过开 Venus 之前的同类 fault → **与 Venus 无关（显示路径遗留）**。
- probe 失败清理干净：`T2r2 shutdown tz=1 ret=0`、`queue and SFR DMA buffers released`。

## 结论后的动作
- **T2-r3**（`docs/workflow/briefs/M14-T2-r3-venus-hfi-gen2.md`）：实现/移植 HFI Gen2，使 `qcom-venus` probe
  走通（先拿到 `/dev/video*` 节点），再往解码会话命令推进。
- 0020/0019 是临时诊断：T2-r3 落地时把 trace 收进正式补丁或回退（由 Codex 在补丁里说明）。
