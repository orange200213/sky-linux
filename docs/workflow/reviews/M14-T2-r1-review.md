# M14-T2-r1 验收报告（Operator 上机日志 + 解读）

日期：2026-12-27 17:0x。Codex 交付：`kernel/patches-build/extra/0019-media-venus-trace-sm4450-hfi-init.patch`
（临时诊断，统一关键字 `T2r1`；保留 0018/DTS/固件/时钟/IOMMU/超时原值）。

## 验收结论：✅ 诊断补丁有效，已拿到完整失败现场；**根因未定，进 T2-r2**

- 补丁 dry-run（`--fuzz=0`）通过；`--initramfs-only --boot-image` 构建通过（17:04，boot sha `0d383720…`）；
  上机启动正常（WiFi SSH 通、无其它回归）。
- 原来的 `-110` 复现，时间线（dmesg 原文，`[   T]` 为秒）：

```
[0.307944] qcom-venus aa00000.video-codec: non legacy binding
[0.311207] qcom-venus ...: T2r1 runtime get=0 irq=173
[0.311447] qcom-venus ...: T2r1 firmware_init=0 tz=1
[0.337028] qcom-venus ...: T2r1 MDT qcom/venus-7.0/venus.mbn ret=0 phys=0x86c00000 mem=0x700000 fw=0x700000 tz=1
[0.345261] qcom-venus ...: T2r1 PAS auth_and_reset ret=0
[0.345408] qcom-venus ...: T2r1 protect cp=0x0+0x25800000 nonpixel=0x1000000+0x24800000 ret=0
[0.345463] qcom-venus ...: T2r1 firmware_cfg=0
[0.345584] qcom-venus ...: T2r1 PAS remote_state resume=1 raw=0
[0.374763] qcom-venus ...: T2r1 isr status=00000004               <- 中断 1（boot 期间）
[0.376564] qcom-venus ...: T2r1 boot poll ret=0 tries=30 arg0=40000001 intr=00000000
[0.376713] qcom-venus ...: T2r1 hw=40440150 table=0xdfc00000 bytes=2461696 shared=3145728 sfr=0xdfbff000
[0.376831] qcom-venus ...: T2r1 resume ret=0 power=1 suspended=0
[0.376924] T2r1 before SYS_INIT power=1 arg0=40000001 intr=0 mask=0 cmds=0 kicks=0 irqs=1 msgs=0
[0.377043] T2r1 q0 dma=0xdfc000c0 bytes=819200 status=1 rd=0 wr=0  rx=1 tx=0 drop=0
[0.377147] T2r1 q1 dma=0xdfcc80c0 bytes=819200 status=1 rd=0 wr=0  rx=1 tx=0 drop=0
[0.377250] T2r1 q2 dma=0xdfd900c0 bytes=819200 status=1 rd=0 wr=0  rx=0 tx=0 drop=0
[0.377354] T2r1 cmd[1] type=0x10001 bytes=12 kick=1     <- SYS_INIT
[0.377435] T2r1 cmd[2] type=0x10006 bytes=16 kick=1     <- SYS_IMAGE_VERSION
[0.377516] T2r1 cmd[3] type=0x10005 bytes=24 kick=1     <- SET_PROPERTY
[0.377596] T2r1 cmd[4] type=0x10005 bytes=20 kick=1     <- SET_PROPERTY
[0.377674] T2r1 after commands power=1 arg0=00000001 intr=0 mask=0 cmds=4 kicks=4 irqs=1 msgs=0
[0.377787] T2r1 q0 ... rd=3  wr=18 rx=0 tx=0 drop=0        <- 固件只读走了 cmd[1]（12B=3 dwords）！
[0.377890] T2r1 q1 ... rd=0  wr=16 rx=1 tx=0 drop=0        <- 固件往 msgq 写了 16 dwords（64B）
[0.377931] T2r1 isr status=00000004                        <- 中断 2
[0.377987] T2r1 pending msg type=0x0 bytes=64              <- 64B 消息头：size=64, pkt_type=0x0（！！）
[0.378078] T2r1 msg type=0x0 bytes=64                      <- 驱动读走，hfi_process_msg_packet 不认，直接丢掉
[0.378100] T2r1 q2 ... rd=0 wr=0
[1.407199] T2r1 SYS_INIT timeout power=1 arg0=00000003 intr=0 mask=0 cmds=4 kicks=4 irqs=2 msgs=1
[1.407350] T2r1 q0 ... rd=3  wr=18                         <- 1 秒后 cmd[2..4] 仍没被读走
[1.407459] T2r1 q1 ... rd=16 wr=16
[1.407670] qcom-venus ...: T2r1 hfi_core_init=-110 error=0x0
[1.422345] qcom-venus aa00000.video-codec: probe with driver qcom-venus failed with error -110
[1.668132] arm-smmu 15000000.iommu: Unhandled context fault: fsr=0x402, iova=0xb825a600, fsynr=0x510021, cbfrsynra=0x800, cb=9
[1.668198] arm-smmu 15000000.iommu: Unhandled context fault: fsr=0x402, iova=0xb8298a00, fsynr=0x510021, cbfrsynra=0x800, cb=9
[1.668247] arm-smmu 15000000.iommu: Unhandled context fault: fsr=0x402, iova=0xb82a6100, fsynr=0x510021, cbfrsynra=0xc00, cb=9
[1.668302] arm-smmu 15000000.iommu: Unhandled context fault: fsr=0x402, iova=0xb82b1e00, fsynr=0x510021, cbfrsynra=0x800, cb=9
[1.668662] arm-smmu 15000000.iommu: Unhandled context fault: fsr=0x402, iova=0xb82b6c00, fsynr=0x510021, cbfrsynra=0x800, cb=9
```
（Codex 的 `T2r1 SYS_INIT fw_err=...` 这行**没有出现** → `hfi_sys_init_done` 没被调用，因为消息 type 不认识。
`/dev/video*` 仍未出现。）

## 从日志能确定的
1. **一切准备都成功**：固件加载（`qcom/venus-7.0/venus.mbn`，phys 0x86c00000，7 MiB）、PAS auth_and_reset=0、
   mem protect=0、firmware_cfg=0、boot poll ret=0（30 次轮询，hw version `0x40440150`）、
   队列/SFR 表都建立（q0/q1/q2 dma=0xdfc000c0/0xdfcc80c0/0xdfd900c0，各 800 KiB，表 0xdfc00000 2.4 MiB）。
2. **中断路由是通的**：ISR 进了 2 次，`WRAPPER_INTR_STATUS=0x4`（AR50_LITE 的 `WRAPPER_INTR_STATUS_A2H_MASK` 位）。
3. **固件确实在跑、且能通过 SMMU 读命令队列**：cmdq `rd` 从 0→3，正好是 cmd[1]（SYS_INIT，12 字节=3 dwords）。
4. **固件回应了一条 64 字节消息，但头是 `pkt_type=0x0`**（`hfi_pkt_hdr` 布局 `{size, pkt_type}`，size=64 正常，
   type 是 0）→ 驱动 `hfi_process_msg_packet` 找不到 handler，返回 0，不 complete `core->done` → 超时 -110。
   之后固件**不再读** cmd[2..4]（1 秒后 cmdq rd 仍是 3）。
5. **probe 失败清理后 ~0.25 s 出现 SMMU context faults**：cb=9，iova 都在 `0xb82xxxxx`（0xb825a600/0xb8298a00/
   0xb82a6100/0xb82b1e00/0xb82b6c00），`cbfrsynra=0x800/0xc00`（stream id），`fsr=0x402`。
   这些地址不在驱动给 venus 的 IOVA（0xdfc…/0xdfd…）里——像是固件侧还在用另一套地址访问（待查）。

## 待解问题（给 T2-r2）
- 那条 `pkt_type=0` 的 64 字节消息**原始 16 个 dword** 内容是什么？（现在的 trace 只打了头 2 个 dword）
- 固件为什么只读走 SYS_INIT 就写回一条消息、然后停住？是 SYS_INIT 内容不被接受、还是它报错了、
  还是有别的期望顺序（比如先别写 IMAGE_VERSION / 属性命令）？
- SMMU fault（cb=9 / iova 0xb82xxxxx / sid 0x800,0xc00）是谁发的？是固件还是别的设备？
