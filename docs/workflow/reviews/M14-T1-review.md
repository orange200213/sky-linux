# M14-T1 验收报告（Operator）

日期：2026-12-27 16:4x。任务包：`docs/workflow/briefs/M14-T1-kernel-media-venus-config-gdsc.md`。
Codex 交付：`tools/build-sky.sh`（+8 行：媒体 Kconfig `--enable` 列表 + verify 符号列表）。

## 结论：✅ 通过（唯一「未交付项」经核实本来就不需要）

| 项 | 结果 | 证据 |
|---|---|---|
| `tools/build-sky.sh` 媒体配置 | ✅ | 构建（`--initramfs-only --boot-image`）通过，verify 全过 |
| `.config` 实际值 | ✅ | `MEDIA_SUPPORT=y`、`MEDIA_SUPPORT_FILTER=y`、`MEDIA_PLATFORM_SUPPORT=y`、`MEDIA_PLATFORM_DRIVERS=y`、`MEDIA_CONTROLLER=y`、`VIDEO_DEV=y`、`V4L_MEM2MEM_DRIVERS=y`、`VIDEO_QCOM_VENUS=y`（`VIDEO_QCOM_IRIS` 未开）、`V4L2_MEM2MEM_DEV=y`、`VIDEOBUF2_DMA_CONTIG=y`、`QCOM_MDT_LOADER=y`、`QCOM_SCM=y`、`QCOM_PAS=y`、`SM_GCC_4450=y`、`QCOM_GDSC=y`、`PM_GENERIC_DOMAINS_OF=y` |
| 上机启动（新内核 16:44 构建，boot sha `3d78a3d4…`） | ✅ | 启动正常、WiFi SSH 通；dmesg：`mc: Linux media interface: v0.10`、`videodev: Linux video capture interface: v2.00`；无新增错误/无 deferred probe 新增 |
| **gcc-sm4450 视频 GDSC（brief §2 要的 dtsi 补丁）** | ✅（**无需补丁**） | 主线 qcom 时钟驱动自己按 ID 注册 GDSC：`/sys/devices/genpd_provider/` 下已有 `gcc_venus_gdsc`、`gcc_vcodec0_gdsc`；`/sys/kernel/debug/pm_genpd/` 也列出两个。**不需要**在 sm4450.dtsi 里加 `gdsc@...` 子节点。消费方写法：`power-domains = <&gcc GCC_VENUS_GDSC>, <&gcc GCC_VCODEC0_GDSC>;`（`qcom,sm4450-gcc.h`: `GCC_VCODEC0_GDSC=3`、`GCC_VENUS_GDSC=4`） |
| `dts/sm4450-xiaomi-sky.dts` 未动（按 brief 要求） | ✅ | 无变化 |
| 顶层 `kernel/patches-build/*.patch` 未动、无新增 `0017`（原本要的补丁取消） | ✅ | extra/ 仍止于 0016 |

> 更正（Operator 原 brief 的判断有误）：`gcc-sm4450.c` 里 `gcc_vcodec0_gdsc`（gdscr 0xb6044）与
> `gcc_venus_gdsc`（gdscr 0xb6020）通过 `qcom_cc_really_probe` 的 `.gdscs` 注册成 genpd provider，
> 不是靠 DT 子节点。所以 T1 没有遗留问题。

## 对 T2 的影响（brief 已更新）
- DTS 里 `power-domains` 直接写 `<&gcc GCC_VENUS_GDSC>, <&gcc GCC_VCODEC0_GDSC>`，`power-domain-names = "venus", "vcodec0"`；
  不再需要「T1 补丁里的 gdsc label」。
- 不再有 `0017` 补丁（编号空出来了，T2 的 venus 补丁仍按 brief 用 `0018` 也行，或改 `0017`——保持 `0018` 免得和 brief 里其它引用混乱）。
- 其它 T2 内容不变（venus 驱动加 `qcom,sm4450-venus`/`sm4450_res` + DTS `video-codec@aa00000` + 固件校验）。

## 附：T1 关键日志（摘）
```
$ grep -E '^CONFIG_(MEDIA_SUPPORT|VIDEO_DEV|V4L_MEM2MEM_DRIVERS|VIDEO_QCOM_VENUS|V4L2_MEM2MEM_DEV|VIDEOBUF2_DMA_CONTIG|QCOM_MDT_LOADER|QCOM_SCM|QCOM_PAS|QCOM_GDSC)=' .config
CONFIG_MEDIA_SUPPORT=y ... CONFIG_VIDEO_QCOM_VENUS=y ...
dmesg: [0.043954] mc: Linux media interface: v0.10
       [0.043965] videodev: Linux video capture interface: v2.00
       [0.000000] OF: reserved mem: 0x86c00000..0x872fffff (7168 KiB) video@86c00000
/dev/video* 目前还没有（预期：T2 加 venus DTS 节点后才会出现）
genpd: /sys/devices/genpd_provider/gcc_venus_gdsc, gcc_vcodec0_gdsc
```
