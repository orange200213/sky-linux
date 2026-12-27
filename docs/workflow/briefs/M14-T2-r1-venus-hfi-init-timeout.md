# M14-T2-r1：定位 venus probe 的 HFI SYS_INIT 超时（-110）

## 目标
找出 `qcom-venus aa00000.video-codec: probe ... failed with error -110` 的原因：是固件没起来、HFI 消息没回、
还是中断没到/寄存器模型不对；并给出最小修正使 probe 通过（或至少把失败点缩到确定的一步）。

## 已知现场（Operator 实测，2026-12-27 16:56，boot sha `9f5b2899…`）
```
[    0.299632] qcom-venus aa00000.video-codec: non legacy binding
[    1.389247] qcom-venus aa00000.video-codec: probe with driver qcom-venus failed with error -110
```
- 时间差 1.09 s ≈ `hfi.c` `hfi_core_init()` 的 1000 ms `wait_for_completion_timeout(&core->done)` 超时。
  即：DT 解析 ✔、iommu group 4 ✔、clocks/power-domains/interconnect 都已 attach（sysfs supplier 可见）、
  `venus_firmware_init`(use_tz=true，无 video-firmware 子节点) → `venus_boot`（`request_firmware`
  `qcom/venus-7.0/venus.mbn` + `qcom_mdt_load` via PAS 9 + `qcom_scm_pas_auth_and_reset`）→ `venus_firmware_cfg`
  → `hfi_core_resume` 都**没报错**；卡在 `hfi_core_init`：`venus_core_init()` 往 cmdq 写了
  `HFI_CMD_SYS_INIT` + `SYS_IMAGE_VERSION` + default properties，等固件回 `HFI_MSG_SYS_INIT`
  （`hfi_msgs.c:285 complete(&core->done)`，我们没设 `.min_fw`）。
- probe 期间时钟实测：`gcc_video_venus_ctl_clk rate=133333398 en=1`（最低 OPP）、`gcc_venus_ctl_axi_clk en=1`、
  `gcc_video_throttle_core_clk en=1`、`gcc_video_vcodec0_sys_clk en=0`（probe 失败后清理，genpd 回 `off-0`）。
- 无 smmu/iommu fault、无 scm/pas 报错；无 deferred probe。
- 设备上当前跑的就是 T2 内核；改完由 Operator 构建（`--initramfs-only --boot-image` 1–2 分钟）并上机抓 dmesg。

## 第一步（必做）：加最小可观测性（临时调试也可以，回报里注明哪些是临时的）
在补丁 `0018`（或新增 `0019`）里加 `dev_info`（`loglevel=7 ignore_loglevel`，dmesg 能看到）：
1. `venus_boot`（`firmware.c`）：firmware 加载成功后打印 `mem_phys/mem_size/fw_size`、`use_tz`、
   `qcom_scm_pas_auth_and_reset` 返回值；`venus_firmware_cfg` 返回点。
2. `venus_hfi_power_on` / `hfi_core_resume`（`hfi_venus.c`）：打印出 `hdev->power_enabled`、队列地址/大小
   （`queues[0..N].mem_dma` 等）与寄存器 `WRAPPER_INTR_STATUS`/`CPU_CS_SCIACMDARG0` 读到的值（用 `readl`）。
3. `venus_core_init`（`hfi_venus.c`）：写 cmdq 前后各打印一次（写入的 pkt 数、`hdev->iface_cmdq` 状态）。
4. `venus_isr`（`hfi_venus.c`）：进入时打印 `dev_info(dev, "venus isr status=0x%08x\n", status)`（或计数），
   确认中断有没有来；`venus_isr_thread` 里每读出一条 msg 打印 opcode（`hfi_process_msg_packet` 前打印 header 的 msg id）。
5. `hfi_process_msg_packet` 或 `hfi_sys_init_done`：打印收到的消息类型（若 ISR 有进但消息类型不对，就能看出来）。

目标：Operator 一次上机就能回答——(a) 固件 auth 是否成功 (b) 寄存器/节拍是否像固件在跑 (c) ISR 是否触发
(d) 收到什么 HFI 消息 (e) 是否 HFI 版本/协议不匹配。

## 第二步（可在同一轮里并行准备、按第一步结果选择启用）：候选项列表
回报里给出你的判断与优先级：
1. **固件文件**：`out/tmp/m14-fw/refs/` 里有 `venus.mbn`/`venus_v6.mbn`（1 853 012 B，和 `venus.mbn` 相同）
   与 `vpu20_1v.mbn`（2 024 040 B，iris/vpu2 风格）。可让 DTS `firmware-name` 或临时把
   `firmware/qcom/venus-7.0/venus.mbn` 换成 `venus_v6.mbn` 试（不用改代码时 Operator 可直接换文件）。
   若认为 venus_v7 与主线 `HFI_VERSION_4XX` 不匹配，请说明依据。
2. **`cp_*` 范围**：`sm4450_res.cp_size=0x25800000`（照 sc7280_res）vs qcm2290 的 `0x70800000`；
   `qcom_scm_mem_protect_video_var` 调用参数是否影响固件初始化。
3. **`video-firmware` 子节点**（`use_tz=false` 路径，sc7180-trogdor 有：`video-firmware { iommus = <...>; }`）
   是否需要（如果第一步显示 SCM/PAS 那步就有问题）。
4. **时钟/电源域**：是否需要在 `venus_core_init` 前把 core clk 提到更高 OPP / 打开 vcodec0 时钟；
   `res.clks` 是否应包含 "iface"（注意 gcc-sm4450 没注册 `GCC_VIDEO_AHB_CLK` 时钟对象，只在 probe 里
   直接开 branch；如果一定要 iface，得在 gcc-sm4450 驱动补注册或换方案，请在回报里说明）。
5. **IOMMU specifier**：原厂 <&apps_smmu 0x1980 0x20>（单条，non_secure_cb）；sm6115 主线是两条
   `<&apps_smmu 0x860 0x0>, <&apps_smmu 0x880 0x0>`（venus 的 firmware/queues 与 decoder 两路）。
   是否 sm4450 需要 2 条或 mask 不同（原厂 secure 域 sb 有 0x1984/0x1981/0x1983，主线不用）？
6. **HFI 队列/寄存器模型**：若 ISR 无中断、寄存器值明显不对（例如 `WRAPPER_INTR_STATUS` 读回 0x0 或 0xffffffff），
   检查 SM4450 的 vidc 是否仍是 AR50-Lite V6 偏移（`venus_assign_register_offsets` 的 `IS_AR50_LITE` 分支）。

## 约束
- 不碰设备、不跑全量构建；补丁对缓存树 `patch -p1 --dry-run --forward` 过、dtb/驱动目标编译过。
- 调试打印尽量集中在 venus 驱动（`drivers/media/platform/qcom/venus/*.c`）；如果改了 DTS，只改
  `dts/sm4450-xiaomi-sky.dts`。
- 回报里写清楚：**哪些打印/改动是临时的**（Operator 验证后会回退或保留）。

## 验收标准
- 第一步：Operator 上机 dmesg 拿到上面 (a)–(e) 的信息（贴回给你）；
- 若已顺手给出修复：上机 `qcom-venus` probe 成功、`/dev/video*` 出现（`ls /dev/video*`）、
  无 `-110`；否则回报里给出基于日志的下一步方案。

## 回报（按 docs/workflow/CODEX-OPERATOR-HANDOFF.md §5 格式）
