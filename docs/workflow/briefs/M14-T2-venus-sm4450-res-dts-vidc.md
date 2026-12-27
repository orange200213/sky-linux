# M14-T2：venus 驱动加 SM4450 资源 + DTS 加 video-codec@aa00000 节点

## 目标
1) 主线 `venus` 驱动认识 SM4450（新增 `qcom,sm4450-venus` + 一份 `sm4450_res`，先照 qcm2290_res）；
2) `dts/sm4450-xiaomi-sky.dts` 加 vidc 节点（`&soc` 下 `video-codec@aa00000`），固件校验加 venus.mbn。
验收目标：上机后 `dmesg` 里 `qcom-venus`/`venus` probe 走通、`/dev/video0` 等出现。

## 背景 / 现状（先读 `docs/m14-video/PLAN.md`）
- 原厂 DT（`out/tmp/android-live.dts` 约 20411 行）：
  - `qcom,vidc@aa00000`，`compatible = "qcom,msm-vidc","qcom,msm-vidc-ravelin","qcom,msm-vidc-ar50lt"`
    → 主线对应 **venus 驱动 AR50-Lite（VPU_VERSION_AR50_LITE / HFI_VERSION_4XX，寄存器 V6 base）**，跟 **qcm2290** 最像；
  - `reg = <0xaa00000 0xf0000>`、`interrupts = <GIC_SPI 0xae IRQ_TYPE_LEVEL_HIGH>`（174）、`pas-id = <9>`；
  - `memory-region = <&video_mem>`（我们 `dts/sm4450-xiaomi-sky.dts` 已有 `video_mem: video@86c00000` 7 MiB）；
  - 原厂 gcc 时钟（id → `include/dt-bindings/clock/qcom,sm4450-gcc.h` 名）：
    core_clk 0x87=**135?**/**核对**：头文件里 `GCC_VIDEO_VENUS_CTL_CLK=143`、`GCC_VIDEO_VCODEC0_SYS_CLK=141`、
    `GCC_VIDEO_VENUS_CLK_SRC=142`、`GCC_VCODEC0_AXI_CLK=137`、`GCC_VENUS_CTL_AXI_CLK=138`、
    `GCC_VIDEO_THROTTLE_CORE_CLK=140`、`GCC_VIDEO_AHB_CLK=139`、`GCC_QMIP_VIDEO_VCODEC_AHB_CLK=67`
    （数字 0x87/0x7e/0x81/0x7d/0x80/0x82 是原厂 clock-id，映射到主线名请对照 gcc-sm4450.c 与头文件确认）；
  - 原厂 allowed-clock-rates `<0x7f27450 0xe4e1c00 0x15c17540 0x16e36000>`；bus-range-kbps max `0x632ea0`；
  - GDSC：`venus-supply`、`venus-core0-supply` → 对应 T1 的两个 gcc GDSC（power-domains "venus"/"vcodec0"）；
  - IOMMU：`iommus = <&apps_smmu 0x1980 0x20>`（非安全域）；其它安全域 sids（0x1984/0x1981/0x1983）主线 venus 暂不用；
  - interconnect（主线 venus 用 `devm_of_icc_get(dev, "video-mem")` 与 `"cpu-cfg"`，见 `venus/core.c:396-400`）：
    原厂是 `"venus-cnoc"`、`"venus-ddr"`（sm4450 icc 节点在 `sm4450.dtsi`；**需确认能否映射**、
    或先不写 interconnects 看驱动是否要求必需 → `icc_set_bw` 对 NULL path 会怎样需确认，必要时用现有 icc 节点）。
- 固件：`firmware/qcom/venus-7.0/venus.mbn`（= 原厂 `venus_v7.mbn`，1 860 200 B，sha256 `c5063e82…`）已就位。
- 内核参考：`drivers/media/platform/qcom/venus/core.c` 的 `qcm2290_res`（约 1141–1171 行，字段最全，
  `.clks = {"core","iface","bus","throttle"}`、`.vcodec0_clks = {"vcodec0_core","vcodec0_bus"}`、
  `.vcodec_pmdomains = {"venus","vcodec0"}`、`.opp_pmdomain = {"cx"}`、`max_load=352800`、`num_vpp_pipes=1`、
  `cp_start=0, cp_size=0x70800000, cp_nonpixel_start=0x1000000, cp_nonpixel_size=0x24800000`、
  `dma_mask=0xe0000000-1`、`fwname="qcom/venus-6.0/venus.mbn"`、`min_fw=&min_fw`）。
- Binding 参考：`Documentation/devicetree/bindings/media/qcom,sc7180-venus.yaml`（power-domain-names
  `venus`,`vcodec0`,`cx`；clock-names `core`,`iface`,`bus`,`vcodec0_core`,`vcodec0_bus`；qcm2290 的 yaml 可多 `throttle`）；
  `qcom,venus-common.yaml`。若新 compatible `qcom,sm4450-venus` 需要 DT schema，可在同一补丁里给
  `qcom,sc7180-venus.yaml` 或其他 yaml 加 enum（非必须但建议，dtbs_check 不跑也无妨）。

## 要改的文件
1. 新补丁 `kernel/patches-build/extra/0018-media-venus-add-sm4450.patch`（改缓存的 7.3 树
   `/root/sky-build/linux-7.3-2d2255712702`）：
   - `drivers/media/platform/qcom/venus/core.c`：加 `sm4450_res`（先复制 `qcm2290_res` 改：
     `.fwname = "qcom/venus-7.0/venus.mbn"`；`.min_fw` 先去掉/或保留并观察；频率表/bw 表可先沿用
     qcm2290 或按原厂 rates 调整——在回报里写明你选了什么），`venus_dt_match` 加
     `{ .compatible = "qcom,sm4450-venus", .data = &sm4450_res }`；
   - 如需小改 `venus` 其他文件（hfi/平台选择）请在回报里说明原因。
2. `dts/sm4450-xiaomi-sky.dts`：在 `&soc { ... }` 里（`wifi` 节点附近即可）加：
   ```
   venus: video-codec@aa00000 {
       compatible = "qcom,sm4450-venus";
       reg = <0x0 0xaa00000 0x0 0xf0000>;
       interrupts = <GIC_SPI 174 IRQ_TYPE_LEVEL_HIGH>;
       memory-region = <&video_mem>;
       clocks = <&gcc GCC_VIDEO_VENUS_CTL_CLK>, <&gcc GCC_VIDEO_AHB_CLK>, <&gcc GCC_VENUS_CTL_AXI_CLK>,
                <&gcc GCC_VIDEO_VCODEC0_SYS_CLK>, <&gcc GCC_VCODEC0_AXI_CLK>, <&gcc GCC_VIDEO_THROTTLE_CORE_CLK>;
       clock-names = "core", "iface", "bus", "vcodec0_core", "vcodec0_bus", "throttle";
       power-domains = <&gcc GCC_VENUS_GDSC>, <&gcc GCC_VCODEC0_GDSC>;   /* T1 已验证：两个 GDSC 由 gcc-sm4450 驱动按 ID 注册（genpd provider 存在），无需 dtsi 补丁 */
       power-domain-names = "venus", "vcodec0";
       /* 需按 binding + venus/core.c 确认是否需要 opp-pmdomain/required-opps (cx) 以及 icc；先给最小可 probe 集 */
       iommus = <&apps_smmu 0x1980 0x20>;
       firmware-name = "qcom/venus-7.0/venus.mbn";
       status = "okay";
   };
   ```
   （上面的 clocks/names 映射以 gcc-sm4450.c 驱动实际注册的 clk 名为准，**请先核对**再写；
   `power-domains = <&gcc GCC_VENUS_GDSC>, <&gcc GCC_VCODEC0_GDSC>;`（头文件 `qcom,sm4450-gcc.h`：
   `GCC_VCODEC0_GDSC=3`、`GCC_VENUS_GDSC=4`）——T1 已验收：gcc-sm4450 驱动自己注册这两个 GDSC
   （`/sys/devices/genpd_provider/gcc_venus_gdsc`、`gcc_vcodec0_gdsc` 已在设备上出现），**不需要** dtsi gdsc 补丁。）
3. `tools/build-sky-debian.sh`：固件校验 for 循环列表加 `qcom/venus-7.0/venus.mbn`。

## 约束
- 只改以上文件；不碰设备、不跑全量构建；不删缓存树；顶层 `kernel/patches-build/*.patch` 不动。
- 补丁要能 `patch -p1 --dry-run --forward` 过；改完 DTS 用
  `make -C /root/sky-build/linux-7.3-2d2255712702 ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- qcom/sm4450-xiaomi-sky.dtb`
  编译验证；venus 驱动改动用单目标编译验证（`... drivers/media/platform/qcom/venus/core.o` 或 `M=`）。
- 依赖 T1 的 Kconfig（已验收落地）；GDSC 无需补丁（见上）。

## 验收标准
- Codex 自测：补丁 dry-run OK；dtb 编译过；venus `core.o` 编译过；`bash -n tools/build-sky-debian.sh`。
- Operator 上机期望（写进回报，方便 Operator 对照）：
  - `dmesg | grep -iE 'venus|qcom-venus'`：probe 成功、加载 `qcom/venus-7.0/venus.mbn` 无 `-ENOENT`/`-EINVAL`；
  - `ls /dev/video*` 出现 `video-decoder`/`video-encoder` 节点；`v4l2-ctl --list-devices`（等 T3 装工具后）。

## 回报（按 docs/workflow/CODEX-OPERATOR-HANDOFF.md §5 格式）
