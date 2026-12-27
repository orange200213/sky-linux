# M14 视频硬件解码（Venus / AR50-Lite）调研与计划

日期：2026-12-27 初始调研。目标：SM4450「Redmi 12 5G sky」用主线视频驱动硬解 H.264/HEVC。

## 1. 现状
- 内核配置里媒体栈**没开**：`CONFIG_MEDIA_SUPPORT is not set`（所以没有 `/dev/video*`、`/dev/media*`）。
- rootfs 里没有任何视频用户态工具：`ffmpeg` / `gst-launch-1.0` / `mpv` / `v4l2-ctl` 全都 MISSING；
  dpkg 只有 libav* 基础库（libavif 等）。→ 需要加 rootfs 包（见 §4）。
- 固件：从 Android `/vendor/firmware/` 拉到了：
  - `venus_v7.mbn`（1 860 200 B，ELF）← 原厂 DT `vidc,firmware-name = "venus_v7"` 指的就是它；
    已放进 `firmware/qcom/venus-7.0/venus.mbn`（= venus_v7.mbn，sha256 `c5063e82…`）；
  - 参考备用（在 `out/tmp/m14-fw/refs/`，未装进 rootfs）：`venus.mbn` / `venus_v6.mbn`
    （1 853 012 B）、`vpu20_1v.mbn`（2 024 040 B，iris/vpu2 系列）。
  - 原厂 `vpu20_4v.*`（split mdt）也在 `/vendor/firmware`，但本机原厂 DT 用的是 `venus_v7`。

## 2. 原厂 DT 的 vidc 节点（`out/tmp/android-live.dts` 20411 起）
```
qcom,vidc@aa00000 {
    compatible = "qcom,msm-vidc", "qcom,msm-vidc-ravelin", "qcom,msm-vidc-ar50lt";
    reg = <0xaa00000 0xf0000>;  interrupts = <GIC_SPI 0xae LEVEL_HIGH>;  pas-id = <9>;
    memory-region = <video_mem>;
    vidc,firmware-name = "venus_v7";
    clocks (gcc): "core_clk" 0x87, "bus_clk" 0x7e, "core0_clk" 0x81,
                  "core0_bus_clk" 0x7d, "throttle_clk" 0x80, "video_clk_src" 0x82;
    clock-configs  <0 0 0 0 0 1>, allowed-clock-rates <0x7f27450 0xe4e1c00 0x15c17540 0x16e36000>;
    bus-range-kbps <0x3e8 0x3e8 0x3e8 0x632ea0>;
    interconnects: "venus-cnoc" <...0x227>, "venus-ddr" <...0x200>;
    supplies: venus-supply, venus-core0-supply (gdsc);
    context banks: non_secure iommus <&apps_smmu 0x1980 0x20> (pool 0x25800000+0xba800000),
                   sec_non_pixel 0x1984 0x20 (0x1000000+0x24800000),
                   sec_bitstream 0x1981 0x04 (0x500000+0xdfb00000),
                   sec_pixel 0x1983 0x00;
}
```
（原厂固件/驱动是 msm_vidc；主线对应 **venus** 驱动，AR50-Lite 世代：`VPU_VERSION_AR50_LITE` +
`HFI_VERSION_4XX`，寄存器偏移走 V6 base —— 与 qcm2290 最像。）

## 3. 主线内核需要做的
1. **Kconfig**（`tools/build-sky.sh` 的 `--enable` + verify）：
   `MEDIA_SUPPORT=y`、`MEDIA_PLATFORM_SUPPORT=y`、`MEDIA_CONTROLLER=y`（按 Kconfig 依赖）、
   `VIDEO_DEV=y`、`V4L_MEM2MEM_DRIVERS=y`、`VIDEO_QCOM_VENUS=y`（会自动 select
   `V4L2_MEM2MEM_DEV`/`VIDEOBUF2_DMA_CONTIG`/`QCOM_MDT_LOADER`/`QCOM_SCM`/`QCOM_PAS`；
   确认 `QCOM_PAS`/`QCOM_MDT_LOADER` 已满足）。注意：`VIDEO_QCOM_IRIS` 与 venus 同选时
   venus 的 `of_match` 会隐藏 sc7280/sm8250（我们不用这些 compatible，无影响）。
2. **gcc-sm4450 的 GDSC**：`drivers/clk/qcom/gcc-sm4450.c` 里已有视频时钟
   （`gcc_video_venus_clk_src`、`gcc_video_venus_ctl_clk`、`gcc_video_vcodec0_sys_clk`、
   `gcc_vcodec0_axi_clk`、`gcc_venus_ctl_axi_clk`、`gcc_video_throttle_core_clk`、
   `gcc_qmip_video_vcodec_ahb_clk`）与两个 GDSC（`gcc_vcodec0_gdsc`、`gcc_venus_gdsc`，
   定义约 2588–2610 行，复位 `GCC_VIDEO_BCR` 等也在），**但 sm4450.dtsi 的 gcc 节点没有 GDSC 子节点**
   （grep `gdsc` 为空）→ 需要 patch sm4450.dtsi（或我们的 dts）加：
   ```
   gcc_vcodec0_gdsc: gdsc@b6040? { compatible = "qcom,sm4450-vcodec0-gdsc"; ... }
   ```
   （用 `gcc-sm4450.c` 里的 offset 与 dt-bindings `qcom,sm4450-gcc.h` 的 `GCC_VCODEC0_GDSC`/`GCC_VENUS_GDSC`；
   若 dtsi 里不能加就写成 dts overlay 补丁 —— 用 `kernel/patches-build/extra/0017-*.patch` 改 dtsi。）
3. **rpmhpd**：`rpmhpd.c` 的 sm4450 列表只有 CX/CX_AO/EBI/LCX/LMX/MSS/MX，**没有 MMCX**；
   venus（sc7180/qcm2290 风格）只需要 GDSC 电源域 "venus"+"vcodec0" + `opp-pmdomain = "cx"` ✓（不需要 mmcx）。
4. **venus 驱动加 SM4450**：
   - 在 `venus_dt_match` 加 `{ .compatible = "qcom,sm4450-venus", .data = &sm4450_res }`；
   - 新 `sm4450_res`（先照抄 `qcm2290_res`：`VPU_VERSION_AR50_LITE`、`HFI_VERSION_4XX`、1 vpp pipe、
     `dma_mask 0xe0000000-1`、`cp_start=0, cp_size=0x70800000, cp_nonpixel_start=0x1000000,
     cp_nonpixel_size=0x24800000`（与原厂 context-bank 池一致））；
     时钟名按主线绑定：`clks = {"core","iface","bus"}` + `vcodec0_clks = {"vcodec0_core","vcodec0_bus"}`
     （或含 "throttle"——按 sc7180/qcm2290 写法，DT 里名字自定）；
     `freq_tbl` 按原厂 allowed-clock-rates（133.3M / 240M / 365M / 384M，计算精确值）与
     `bw_tbl_dec/enc`（`num_vpp_pipes=1`、`max_load=352800` 先试 qcm2290 的值，逐步调）；
     `fwname = "qcom/venus-7.0/venus.mbn"`（或 DT `firmware-name` 覆盖）；
     `min_fw`（qcm2290 的固件最低版本检查可能不适用 → 先不给或换成 NULL 试试）。
   - 若 HFI 握手失败：对照原厂 `venus_v7` 的 HFI 版本再调 `hfi_platform`/`hfi_versions`。
5. **DTS（sky）**：加 `venus: video-codec@aa00000`（reg 0xaa00000 0xf0000、`interrupts = <GIC_SPI 174 …>`、
   `memory-region = <&video_mem>`（我们 dts 已有 `video_mem: video@86c00000` 7 MiB）、
   clocks/clock-names（对照 gcc-sm4450 的 video clk）、`power-domains = <&gcc GCC_VENUS_GDSC>, <&gcc GCC_VCODEC0_GDSC>`、
   `power-domain-names = "venus", "vcodec0"`、`opp-pmdomain`/`required-opps`（cx）、
   `iommus = <&apps_smmu 0x1980 0x20>`、`interconnects`（venus-cnoc / venus-ddr，用 sm4450 的 icc 节点名）、
   `firmware-name = "qcom/venus-7.0/venus.mbn"`。
   NOTE: IOMMU 的 `apps_smmu` 里这些 sid（0x1980 等）是否已有对应 `qcom,sm4450-smmu-500` 的 SID 表（
   `CONFIG_QCOM_IOMMU`/`arm-smmu-qcom` 直接按 DT 的 iommus 值即可，不需要额外表；但 stream id 需在
   apps_smmu 的 `qcom,stream-id-range`/`#iommu-cells` 范围内）。
6. **固件安装**：`build-sky-debian.sh` 的固件校验列表加 `qcom/venus-7.0/venus.mbn`。

## 4. 用户态（需要改 rootfs 包列表 → mmdebstrap ~14 分钟）
- 最小验证：`v4l-utils`（`v4l2-ctl --list-devices`、`v4l2-ctl -d /dev/video0 --list-formats-out`、
  `v4l2-compliance`）。
- 解码播放候选：
  - `ffmpeg`（Debian 的 ffmpeg 带 `h264_v4l2m2m` / `hevc_v4l2m2m`（V4L2 stateful m2m）——先确认
    `ffmpeg -hwaccels`/`-decoders | grep v4l2m2m`）；
  - `gstreamer1.0-tools` + `gstreamer1.0-plugins-base` + `gstreamer1.0-plugins-bad`
    （`v4l2h264dec`/`v4l2h265dec` stateful；注意 `v4l2codecs` 是 stateless，venus 是 stateful）；
  - `mpv`（`--hwdec=v4l2m2m` 走 ffmpeg）。
- 需要准备测试视频（H.264 720p/1080p、HEVC）；可用 `ffmpeg` 生成或用现成 mp4。

## 5. 分步计划
1. [已做] 拉固件：`venus_v7.mbn`（+ 备用 venus/v6/vpu20）已从 Android pull 到本机；
   `firmware/qcom/venus-7.0/venus.mbn` 就位。
2. 内核：开 MEDIA/VENUS 配置；patch `gcc-sm4450` GDSC（sm4450.dtsi）+ venus 驱动加
   `qcom,sm4450-venus`（基于 qcm2290_res）；DTS 加 vidc 节点；固件校验加 venus.mbn。
   先只验证 **probe 成功 / `/dev/video0` 出现 / 固件加载与 HFI 初始化**（不要求立刻出帧）。
3. 用户态：rootfs 加 `v4l-utils`（+ ffmpeg 或 gstreamer），重打 rootfs。
4. 调通解码：`v4l2-ctl` → `ffmpeg -hwaccel v4l2m2m` / `gst-launch v4l2h264dec` 播 H.264/HEVC；
   对比 CPU 占用与功耗（`tools/m13-power-monitor.sh`），失败时查 dmesg（HFI 版本/时钟/GDSC/IOMMU/固件版本校验）。
5. 文档 + 提交（M14/M15 视频解码）。
