# M14-T2-r2：搞清 venus 固件回的 64B `type=0` 消息 + SMMU fault（iova 0xb82xxxxx）

## 目标
基于 T2-r1 的现场（见 `docs/workflow/reviews/M14-T2-r1-review.md`），回答两件事并给出修复/下一步：
1. 固件在读完 `HFI_CMD_SYS_INIT` 后写进 msgq 的 **64 字节、`pkt_type=0x0`** 消息到底是什么；
2. probe 失败后出现的 **SMMU context fault（cb=9, iova 0xb825a600…, sid 0x800/0xc00）** 是谁在访问什么。

## 已知现场（摘要，完整日志见 review）
- 固件加载/PAS auth/protect/boot poll 全部 ret=0；hw version `0x40440150`；`SYS_INIT` cmd(0x10001,12B) 被固件读走
  （cmdq rd=3/18）；msgq 收到一条 64B 消息，`hfi_pkt_hdr {size=64, pkt_type=0x0}` → `hfi_process_msg_packet`
  不识别 → 不 complete → 1 s 后 `hfi_core_init=-110`；之后固件不再读 cmd[2..4]（IMAGE_VERSION + 2×SET_PROPERTY）。
- ISR 正常（2 次，`WRAPPER_INTR_STATUS=0x4`）。
- probe 失败清理后 ~0.25 s：`arm-smmu 15000000.iommu: Unhandled context fault: fsr=0x402, iova=0xb825a600,
  fsynr=0x510021, cbfrsynra=0x800, cb=9`（多条，iova 0xb825a600/0xb8298a00/0xb82a6100/0xb82b1e00/0xb82b6c00，
  cbfrsynra 有 0x800 与 0xc00）。
- 主线上消息头布局：`struct hfi_pkt_hdr { u32 size; u32 pkt_type; }`（hfi_helper.h:1288），
  预期 SYS_INIT 响应是 `HFI_MSG_SYS_INIT (0x20001)`（handler 表里对应 `hfi_sys_init_done`），event 是
  `HFI_MSG_EVENT_NOTIFY (0x21001)`、`HFI_EVENT_SYS_ERROR = 0x1`。

## 要做的
1. **把 64B 消息完整打出来**（在现有 0019 的 trace 上加，或补个 0020）：msgq 里 `words[rd .. rd+15]` 的
   16 个 dword 全部 hex dump（一行 4 个也行），以及 `hfi_process_msg_packet` 不识别时的 `hdr` 原样。
   如果消息还没被驱动读走就 dump（pending），读走后再 dump 一次（确认没变）。
   —— 目标：看 16 个 dword 里的模式（是否像 `HFI_MSG_EVENT_NOTIFY` 但 type/字段位置不同，或像
   一个别的协议/错误包，或像旧/新版本 HFI 的 sys_init_done 结构）。
2. **分析固件期望**（代码层）：对比 `pkt_sys_init` / `HFI_VIDEO_ARCH_OX` / `venus_sys_set_default_properties`
   发送顺序与内容，和 vendor 驱动（msm_vidc，AR50 lite）的 SYS_INIT 序列是否有差异（例如 SYS_INIT 响应前
   不该先发 IMAGE_VERSION？`arch` 值不同？需要先发某些 property？）；检查 HFI 版本/固件版本
   （`venus_v7` 内嵌版本 `video-firmware.2.6-466e8c…`）与主线 `HFI_VERSION_4XX` 的兼容性假设，给出依据。
3. **SMMU fault 定位**：
   - cb=9 是哪个 SID 的 context bank？（`apps_smmu` 节点 + sm4450 的 SID 映射；我们的 venus iommus 是
     `<&apps_smmu 0x1980 0x20>`；`cbfrsynra=0x800/0xc00` 对应哪个 stream id？）
   - iova 0xb82xxxxx 落在谁的地址空间？是不是 venus 固件（例如固件按它自己的地址布局访问 table/queue/
     shared memory）；对比驱动给的 IOVA（queue 0xdfc000c0、表 0xdfc00000、sfr 0xdfbff000）。
   - 这些 fault 是在 probe 失败清理（`venus_shutdown` / `qcom_pas_shutdown`）期间还是之后？是否因为
     固件还在跑而驱动已经拆了 IOMMU 映射 / 或固件用错地址。需不需要在 probe 失败路径加 trace 或用
     `qcom_scm` 状态确认固件已停。
4. 如果 1–3 已能看出修法（例如需要不同的 SYS_INIT 载荷/顺序、或 msg header 解析、或内存映射修正），
   给出最小修复补丁（编号 0020 起，仍放 `kernel/patches-build/extra/`）。

## 约束
- 只改 venus 驱动 / dts（如需）/ 补丁；不碰设备、不跑全量构建；补丁 dry-run 过、venus 子目录 `-Werror` 编译过。
- 临时 trace 保留在 0019（可继续加），把新诊断放新补丁或 0019 增补都行，回报里写清楚。
- 不要改固件文件内容（如需换 `venus_v6.mbn` 之类，先说明理由，Operator 手动换）。

## 验收
- Operator 上机 dmesg：拿到 64B 消息 16 dwords 原文 + cb=9 归属线索；
- 若能直接修好：`qcom-venus` probe 成功、`/dev/video*` 出现；否则给出下一步。

## 回报（按 docs/workflow/CODEX-OPERATOR-HANDOFF.md §5 格式）
