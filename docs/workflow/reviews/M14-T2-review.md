# M14-T2 验收报告（Operator）

日期：2026-12-27 16:5x。任务包：`docs/workflow/briefs/M14-T2-venus-sm4450-res-dts-vidc.md`。
Codex 交付：`kernel/patches-build/extra/0018-media-venus-add-sm4450.patch`、`dts/sm4450-xiaomi-sky.dts`（+58/-1）、
`tools/build-sky-debian.sh`（venus 固件进 initrd + 校验列表）。

## 结论：⚠️ **代码已落地、前半段全通，但 probe 在 HFI 初始化超时（-110）→ 暂不通过，进 T2-r1**

### 已通过的部分 ✅
| 项 | 结果 | 证据 |
|---|---|---|
| 补丁 0018 dry-run | ✅ | `patch -p1 --dry-run --forward` rc=0（4 个文件：binding yaml、venus/core.c、core.h、firmware.c） |
| 构建（`--initramfs-only --boot-image`） | ✅ | dtb 编译通过（含 venus 节点）、内核/Image 16:54 构建、initrd 里带 `qcom/venus-7.0/venus.mbn`（boot sha `9f5b2899…`） |
| DTS 解析 / 驱动匹配 | ✅ | `[0.299632] qcom-venus aa00000.video-codec: non legacy binding` |
| iommu / 时钟 / 电源域 / icc 资源 | ✅ | iommu group 4 已加；sysfs supplier 有 `100000.clock-controller`(gcc GDSC/时钟) 与 `17a00000.rsc:power-controller`(rpmhpd CX)；`1760000.interconnect`(video_aggre_noc) 已 enable；probe 期间 `gcc_video_venus_ctl_clk rate=133333398 en=1`（最低 OPP 生效）、`gcc_venus_ctl_axi_clk en=1`、`gcc_video_throttle_core_clk en=1` |
| 固件加载 / PAS auth / firmware_cfg / hfi_core_resume | ✅（推断） | 这些步骤都没有打印错误，且失败点的时间戳差 ≈ 1.09 s 正好等于 `hfi.c:65` 的 `TIMEOUT = msecs_to_jiffies(1000)`；`venus_boot`（qcom_mdt_load + `qcom_scm_pas_auth_and_reset(VENUS_PAS_ID=9)`）返回 0 |
| 无新增 dmesg 错误（smmu fault / scm / iommu 等） | ✅ | `dmesg | grep -iE 'iommu|smmu|fault|scm|pas'` 只有通用启动行 |

### 失败点 ❌
```
[    0.299632] qcom-venus aa00000.video-codec: non legacy binding
[    1.389247] qcom-venus aa00000.video-codec: probe with driver qcom-venus failed with error -110
```
- -110 = -ETIMEDOUT，时间差 1.09 s ≈ `hfi.c` `hfi_core_init()` 里 `wait_for_completion_timeout(&core->done, 1000 ms)`：
  `venus_probe` 顺序 `venus_firmware_init → venus_boot → venus_firmware_cfg → hfi_core_resume → hfi_core_init`；
  `hfi_core_init` 调 `core->ops->core_init()`（`venus_core_init`：写 `HFI_CMD_SYS_INIT` + `SYS_IMAGE_VERSION` +
  default properties 到 cmdq）后等固件回 `HFI_MSG_SYS_INIT`（`hfi_msgs.c:285` `complete(&core->done)`；
  我们没设 `.min_fw`，所以 SYS_INIT 完成即 complete，不需等版本）。
- → **固件没有在 1 s 内回 SYS_INIT**（或中断/消息队列没到 AP）。
- `/dev/video*` 还不存在（probe 失败 + `venus_shutdown` 清理：genpd 回到 `off-0`、时钟 gate 复位，正常）。
- 说明：probe 失败后 IRQ 被释放，设备上看不到 `/proc/interrupts` 里 venus 行，无法判断 ISR 是否进过——需要仪器化（见 T2-r1）。

## 已核实的小事实（供 T2-r1 参考）
- qcm2290 资源（`qcm2290_res`）是 6 个时钟（core/iface/bus/throttle/vcodec0_core/vcodec0_bus），**但 gcc-sm4450 驱动没有注册
  `GCC_VIDEO_AHB_CLK(139)`/`GCC_VIDEO_XO_CLK(144)` 时钟对象**（只在 `gcc_sm4450_probe` 里 `qcom_branch_set_clk_en`
  直接开了 branch 0x42004/0x42018）→ Codex 只写 5 个时钟（缺 iface）是对的（`res.clks={"core","bus","throttle"}`）。
- Codex 的 `cp_start=0, cp_size=0x25800000, cp_nonpixel_start=0x1000000, cp_nonpixel_size=0x24800000`
  与主线 `sc7280_res` 一模一样（不是照 qcm2290 的 0x70800000）——可作后续对比变量。
- `core->done` 的 complete 点：`hfi_msgs.c:285`（SYS_INIT 完成，无 min_fw 时）、339（有 min_fw 版本检查）、
  370（release resource）、383（ping）。
- 失败的 probe 不会 defer（无 `deferred probe pending` 行）。

## 结论后的动作
- 进入 **T2-r1**（见 `docs/workflow/briefs/M14-T2-r1-venus-hfi-init-timeout.md`）：先加最小调试打印定位
  “固件到底跑到哪/ISR 有没有进/消息有没有回”，再按结果调参数（firmware 文件、cp 范围、iface/寄存器、video-firmware 子节点等）。
