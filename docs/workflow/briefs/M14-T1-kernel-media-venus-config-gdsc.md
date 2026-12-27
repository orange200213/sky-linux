# M14-T1：内核媒体配置 + gcc-sm4450 视频 GDSC 子节点

## 目标
让内核具备 `CONFIG_VIDEO_QCOM_VENUS` 编译条件，并在 `sm4450.dtsi` 里补上 gcc 的两个视频 GDSC 子节点
（`GCC_VCODEC0_GDSC`、`GCC_VENUS_GDSC`），为 T2 的 venus DTS 节点做准备。

## 背景 / 现状
- 看 `docs/m14-video/PLAN.md`（§2 原厂 DT vidc 节点、§3 主线缺口）。
- 当前 `CONFIG_MEDIA_SUPPORT is not set`；`tools/build-sky.sh` 的 `--enable` 列表里没有媒体项。
- `drivers/clk/qcom/gcc-sm4450.c` 已有视频时钟与两个 GDSC：
  - GDSC 定义在约 2588–2610 行：`gcc_vcodec0_gdsc`、`gcc_venus_gdsc`（`[GCC_VCODEC0_GDSC]`/
    `[GCC_VENUS_GDSC]` 在 `gcc_sm4450_desc` 的 gdscs 数组，约 2758–2759 行）；
  - 时钟：`gcc_video_venus_clk_src`、`gcc_video_venus_ctl_clk`、`gcc_video_vcodec0_sys_clk`、
    `gcc_vcodec0_axi_clk`、`gcc_venus_ctl_axi_clk`、`gcc_video_throttle_core_clk`、`gcc_qmip_video_vcodec_ahb_clk`；
  - 头文件 `include/dt-bindings/clock/qcom,sm4450-gcc.h` 里有 `GCC_VENUS_GDSC`/`GCC_VCODEC0_GDSC` 与各 clk id。
- **但** `arch/arm64/boot/dts/qcom/sm4450.dtsi` 的 `gcc: clock-controller@100000` 节点**没有任何 gdsc 子节点**
  （`grep gdsc sm4450.dtsi` 为空；参考 `sm8450.dtsi`/`sc7280.dtsi`/`sm6350.dtsi` 里 gdsc 子节点写法：
  ```
  gcc_vcodec0_gdsc: gdsc@b6040 { compatible = "qcom,sm4450-vcodec0-gdsc"; ... };
  ```
  ——具体 offset/名字取自 `gcc-sm4450.c` 里 `gcc_vcodec0_gdsc`/`gcc_venus_gdsc` 结构的 `reg`/`name` 与 `gdsc_ops`/父电源域；
  注意 `#power-domain-cells = <1>` 已在 gcc 节点里，子节点要带 `reg`）。
- rpmhpd 的 sm4450 列表只有 CX/CX_AO/EBI/LCX/LMX/MSS/MX（没有 MMCX；venus 的 sc7180/qcm2290 风格只需要
  gdsc "venus"/"vcodec0" + `opp-pmdomain = "cx"`，不需要 mmcx）。
- 固件：`firmware/qcom/venus-7.0/venus.mbn`（原厂 `venus_v7.mbn`）已就位（firmware/ 不入 git）。

## 要改的文件
1. `tools/build-sky.sh`
   - `--enable` 列表（及 verify 列表）加需要的配置：先按 7.3 树里 Kconfig 确认依赖，目标至少
     `MEDIA_SUPPORT=y`、`MEDIA_PLATFORM_SUPPORT=y`、`MEDIA_CONTROLLER=y`、`VIDEO_DEV=y`、
     `V4L_MEM2MEM_DRIVERS=y`、`VIDEO_QCOM_VENUS=y`（并确认其 select 的
     `V4L2_MEM2MEM_DEV`/`VIDEOBUF2_DMA_CONTIG`/`QCOM_MDT_LOADER`/`QCOM_SCM`/`QCOM_PAS` 满足；
     不要开 `VIDEO_QCOM_IRIS`，否则 venus 的 sc7280/sm8250 match 会隐藏——我们不需要它们）。
   - verify 列表加上要验证的符号（`MEDIA_SUPPORT VIDEO_DEV VIDEO_QCOM_VENUS` 等）。
2. 新补丁 `kernel/patches-build/extra/0017-arm64-dts-qcom-sm4450-add-video-gdscs.patch`
   —— 改 `/root/sky-build/linux-7.3-2d2255712702/arch/arm64/boot/dts/qcom/sm4450.dtsi`：
   在 `gcc` 节点下加 `gcc_vcodec0_gdsc` 与 `gcc_venus_gdsc`（名字/label 自定，供 T2 的 DTS 引用），
   compatible 用 `gcc-sm4450.c` 驱动已匹配的 `"qcom,sm4450-vcodec0-gdsc"`/`"qcom,sm4450-venus-gdsc"`？
   —— **需按 `gcc-sm4450.c` 里 gdsc 结构的 name 与 qcom gdsc 驱动的匹配方式确认**（如驱动用 `name`
   匹配，DT node name 应与之一致，参考 `sm8450.dtsi` gdsc 节点写法）。
   - 也检查 gcc 节点是否需要加 `protected-clocks`/无；不需要。

## 约束
- 只改上面两个文件；不碰顶层 `kernel/patches-build/*.patch`；不删/不 clean 缓存树。
- 补丁要对已打补丁的树 `patch -p1 --dry-run --forward` 通过（在 WSL 里跑）。
- 不要动设备相关的东西（Operator 负责构建上机）；不要改 `dts/sm4450-xiaomi-sky.dts`（T2 再改）。
- 参考/确认用：`sm8450.dtsi`、`sm6350.dtsi`、`sc7280.dtsi`、`sm4450.dtsi`、`gcc-sm4450.c`、
  `include/dt-bindings/clock/qcom,sm4450-gcc.h`。

## 验收标准（Codex 自测）
- `patch -p1 --dry-run --forward` 通过；
- 把补丁先应用到缓存树后 `make -C /root/sky-build/linux-7.3-2d2255712702 ARCH=arm64
  CROSS_COMPILE=aarch64-linux-gnu- qcom/sm4450-xiaomi-sky.dtb` 通过（应用后请保留在树里或告诉 Operator 需要打）；
- `bash -n tools/build-sky.sh` 通过；`grep -n 'MEDIA_SUPPORT\|VIDEO_QCOM_VENUS' tools/build-sky.sh` 结果贴回报。

## 回报（按 docs/workflow/CODEX-OPERATOR-HANDOFF.md §5 的格式）
