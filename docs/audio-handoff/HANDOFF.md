# M11 音频 Handoff — WCD937x + LPASS AudioReach + SoundWire + AW87xxx PA

状态：**准备完成，尚未开始改代码**（2026-12-26）。基础：M9 蓝牙、M10 桌面（Debian 13 + Xfce，
NetworkManager + zram）已完成；设备通过 `fastboot boot out/sky-debian/sky-debian-boot-v4.img`
启动（`boot_a`/`boot_b` 仍为原厂 Android，**不刷写**）。

相关文件：`docs/audio-handoff/vendor-audio-nodes.dts`（原厂 DT 音频节点摘录）、
`docs/audio-handoff/WORKFLOW.md`（operator/Codex 分工与流程）、
`docs/audio-handoff/NEXT-PROMPT-codex.md`（给 Codex 的第一份任务书）、
`tools/audio-check.sh`（设备端探测脚本）、`dts/sm4450-xiaomi-sky.dts`（完整板级 DTS，
已从 patch 模式迁移为文件，可直接编辑）、`tools/build-sky.sh`（内核配置/构建）、
`tools/build-sky-debian.sh`（rootfs 包）。

---

## 0. 结论（TL;DR）

* **Codec**：WCD9370（SoundWire 版，vendor DT `qcom,wcd937x-codec` / 两个 slave
  `qcom,wcd937x-rx-slave`、`wcd937x-tx-slave`；输出 HPH（3.5mm 耳机+MBHC 耳机检测）+ 麦克风
  ADC / DMIC；**不负责喇叭**）。
* **喇叭智能 PA**：AWINIC **AW87xxx**（vendor `awinic,aw87xxx_pa`，**I2C1 = i2c@984000 地址
  0x58**，`aw-rx-port-id = <0x4000>`、`aw-rx-topo-id = <0x1000ff01>`，调音文件
  `aw87xxx_acf.bin`（本仓库尚无）；原厂另有第二供应商 foursemi `fs15xx@34`（同样 I2C1）。
  主线**没有** aw87xxx 驱动 → 喇叭要后续单独写最小驱动（见 §5 Phase 3）。
* **SoC 音频子系统**：LPASS AudioReach（ADSP 固件内，GPR；`qcom,q6apm` / `qcom,q6prm` /
  `qcom,q6apm-dais` / `qcom,q6apm-lpass-dais` / `qcom,q6prm-lpass-clocks`），LPASS 宏
  rx/tx/va macro，SoundWire master ×2（RX = `soundwire@3210000`、TX = `soundwire@33b0000`）。
* **巨大进展**：`dts/sm4450-xiaomi-sky.dts`（ROCKNIX SM4450 基础 + 我们迁移成完整文件）**已经
  包含** ADSP remoteproc+glink+gpr+q6apm/q6prm 节点、`lpass_tlmm` pinctrl、`lpass_rxmacro`
  (`codec@3200000`)、`swr_rx` (`soundwire@3210000`)、`lpass_txmacro` (`codec@3220000`)、
  `swr_tx` (`soundwire@33b0000`)、`lpass_vamacro` (`codec@33f0000`)、`wcd937x` codec 节点
  （supplies、`reset-gpios = <&tlmm 96 GPIO_ACTIVE_LOW>`、micbias、`qcom,rx-device`/
  `qcom,tx-device`、MBHC 阈值）、`wcd_default` pinctrl(gpio96) 以及 `&lpass_tlmm` 下的
  `rx_swr_active`/`tx_swr_active`/`lpi_i2s2_default` pinctrl。
* **缺的三块**：
  1. **内核配置全关**：当前 `.config` 是 `# CONFIG_SOUND is not set`（整个 sound 子系统、APR、
     SoundWire、LPASS pinctrl 全没开）。
  2. **没有 `sound` 机器节点**，且 machine 驱动 `sc8280xp.c` 的 compatible 表里没有 SM4450
     （只有 `qcom,qcm6490-idp-sndcard`、`qcom,sc8280xp-sndcard` 等）。
  3. **DTS 里几处时钟/属性与主线驱动期望不一致**（§3.3，需 Codex 改 dts）。
* **主线 7.3 驱动齐全**（`SND_SOC_SC8280XP` machine + `SND_SOC_WCD937X_SDW` +
  `SND_SOC_LPASS_{RX,TX,VA}_MACRO` + `SOUNDWIRE_QCOM` + `QCOM_APR` + `SND_SOC_QDSP6*`），
  上游 **`qcm6490-idp.dts` + `qcs6490-audioreach.dtsi`** 是同款 WCD9370 + rx/tx/va macro +
  SoundWire 的现成 DT 模板（见 §4.2）。
* **ADSP 固件已经在跑**（M6：remoteproc adsp + `qcom/sm4450/xiaomi-sky/adsp.mdt` 已部署/加载，
  pmic-glink/QRTR 正常）；音频 PD `avs/audio` / `msm/adsp/audio_pd` 由 ADSP 固件 + pd-mapper
  提供（ROCKNIX 0005 已加 sm4450 pd-mapper 支持）。**不需要另找 LPASS 固件**（除非实测 q6apm
  probe 报找不到 PD）。
* ROCKNIX SM4450 补丁集中**已经自带**以下音频相关补丁（构建时自动应用到缓存树）：
  0030 `sc8280xp: add MI2S clock and format support`、0031–0034 aw88166 改进、
  0039 `soundwire: qcom: use EE0 link manager`、0056 `wcd937x: fix HPHL/HPHR Volume dB scale`。
  （0031–0034 只对 aw88166 有效，本机是 aw87xxx，暂不相干。）

---

## 1. 硬件事实（来自原厂 Android 14 DT 与 dumpsys）

完整原厂音频节点摘录在 `docs/audio-handoff/vendor-audio-nodes.dts`。

### 1.1 声卡（vendor `sound` 节点，`/soc/spf_core_platform/sound`）

```
compatible = "qcom,waipio-asoc-snd";
qcom,model = "ravelin-qrd-snd-card";
asoc-codec = <&stub_codec>, <&lpass_cdc>, <&wcd937x_codec>, <&wsa881x_right>;
asoc-codec-names = "msm-stub-codec.1", "lpass-cdc", "wcd937x_codec", "wsa-codec1";
qcom,upd_backends_used = "wcd";
qcom,wsa-max-devs = <0x0>;          /* 不用 WSA 音箱功放 */
qcom,wsa881x-support = <0x1>;        /* wsa881x@21170213 okay，但 wsa-macro disabled */
qcom,msm-mbhc-hphl-swh = <1>; qcom,msm-mbhc-gnd-swh = <1>;
qcom,msm-mbhc-usbc-audio-supported = <0>;
qcom,cdc-dmic01/23/45-gpios = <...>;
qcom,mi2s-audio-intf = <1>; qcom,auxpcm-audio-intf = <1>; qcom,wcn-btfm = <1>;
qcom,afe-rxtx-lb = <0>; qcom,ext-disp-audio-rx = <0>;
clocks = <&lpass_audio_hw_vote>; clock-names = "lpass_audio_hw_vote";
fsa4480-i2c-handle = <&fsa4480>;     /* USB-C 模拟开关，耳机/充电复用，可选 */
audio-routing = "AMIC1","Analog Mic1", "AMIC1","MIC BIAS1",
                "AMIC2","Analog Mic2", "AMIC2","MIC BIAS2",
                "AMIC3","Analog Mic3", "AMIC3","MIC BIAS3",
                "TX DMIC0","Digital Mic0", ... "TX DMIC3","Digital Mic3",
                "IN1_HPHL","HPHL_OUT", "IN2_HPHR","HPHR_OUT", "IN3_AUX","AUX_OUT",
                "RX_TX DEC0_INP","TX DEC0 MUX", ... "RX_TX DEC3_INP","TX DEC3 MUX",
                "TX SWR_INPUT","WCD_TX_OUTPUT", "VA SWR_INPUT","VA_SWR_CLK",
                "VA SWR_INPUT","WCD_TX_OUTPUT", "VA_AIF1 CAP","VA_SWR_CLK", ...
```
（vendor 的 routing 里**没有** Spkr/WSA 条目；喇叭走 AW87xxx 模拟功放。）

### 1.2 原厂 LPASS/lpass-cdc 拓扑（`spf_core_platform/lpass-cdc`，`qcom,lpass-cdc`）

* `lpass-cdc-clk-rsc-mngr`：时钟名 `tx_core_clk, rx_core_clk, wsa_core_clk, va_core_clk,
  wsa2_core_clk, rx_tx_core_clk, wsa_tx_core_clk, wsa2_tx_core_clk`。
* `va-macro@33F0000`（okay）：`qcom,lpass-cdc-va-macro`，`va_swr_master`（`qcom,swr-mstr`,
  `swr_master_id=3`，`swrm-io-base=0x33b0000`，irq 0x1f0+0x208 [GIC SPI 496/520]，
  ports 1–3）→ `wcd937x-tx-slave`（reg `<0x0a 0x1170223>`，okay；`wcd938x-tx-slave` disabled）。
* `tx-macro@3220000`（okay）：`qcom,lpass-cdc-tx-macro`。
* `rx-macro@3200000`（okay）：`qcom,lpass-cdc-rx-macro`，`rx_swr_master`（`swr_master_id=2`，
  `swrm-io-base=0x3210000`，irq GIC SPI 155，ports 1–6）→ `wcd937x-rx-slave`
  （reg `<0x0a 0x1170224>`，okay）。
* `wsa-macro@3240000` / `wsa2-macro@31E0000`：**disabled**（所以 wsa883x/wsa881x 不用）。
* `wcd937x-codec`（okay）：compatible `qcom,wcd937x-codec`，`qcom,split-codec = <1>`，
  slave 引用 `qcom,rx-slave`/`qcom,tx-slave`，`qcom,wcd-rst-gpio-node =
  /soc/msm_cdc_pinctrl@54`；电源：`cdc-vdd-buck`（= pm6450? 1.8V，`0x1b7740`）、
  `cdc-vdd-rxtx` 1.8V、`cdc-vddpx` 1.8V、`cdc-vdd-mic-bias` 3.7V（`0x387520`）；
  micbias1/2/3 = 2700mV（0xa8c）；`qcom,tx_swr_ch_map` / `qcom,rx_swr_ch_map` 通道映射
  （见 vendor-audio-nodes.dts，主线 DT 不需要这些映射表）。
* `wcd938x-codec` disabled（同封装双版本，本机是 937x）。
* 模拟开关 `fsa4480`（I2C，vendor `fsa4480-i2c-handle` 在 sound 节点；原厂 fsa4480 节点需查
  vendor DT，主线有 `drivers/usb/typec/mux/fsa4480.c`，可后配）。
* `spkr_1_sd_n` / `spkr_2_sd_n` pinctrl（gpio）只给 WSA 用，本机 wsa-macro disabled → 不用。

### 1.3 喇叭 PA：AW87xxx（I2C1 `i2c@984000`）

* vendor 节点（在 `i2c@984000` = 我们 DTS 里的 **`i2c1: i2c@984000`** 下）：
  ```
  aw87xxx_pa@58 {
      compatible = "awinic,aw87xxx_pa";
      reg = <0x58>;
      status = "okay";
      aw-rx-port-id = <0x4000>;
      aw-rx-topo-id = <0x1000ff01>;
      dev_index = <0x0>;
  };
  fs15xx_pa@34 { compatible = "foursemi,fs15xx"; reg = <0x34>; status = "okay"; };
  ```
  （第二供应商 foursemi FS15xx 也在同一 I2C 总线上；我们板子实际用 AW87xxx，按 vendor 原厂
  `aw87xxx_pa@58` okay 为准。）
* AW87xxx 是**模拟输入智能功放**（取 WCD937x 的 HPH/AUX 模拟输出 → 驱动喇叭，带 ACD 保护 &
  I2C 控音量/模式）；原厂用户态/内核驱动是 out-of-tree 的 `aw87xxx`（Xiaomi 的 awinic 驱动，
  有 `aw87xxx_acf.bin` 调音文件——**本仓库 firmware/ 还没有这个文件**，需要从手机
  `/vendor/firmware/`（或 `/odm/firmware/`）拉，设备回 Android 时可直接 `adb pull`/`dd`，或用
  Magisk root 拷出来）。
* 主线只有 awinic 的 I2S 智能功放 `aw88166.c`/`aw88261.c`/`aw88399.c`（不是同一个芯片）。
  最小可用方案：写一个极小 I2C 驱动（probe / regmap / GPIO 或寄存器使能 + 可选 ACF 解析），
  或先只靠 I2C 写入使能序列（需要 vendor 寄存器表：可从 Xiaomi 开源源码/ aw87xxx out-of-tree
  驱动获取）。**Phase 3 再做**；Phase 1–2 先做耳机（WCD937x HPHL/HPHR + MBHC）与麦克风。

### 1.4 供电/GPIO/总线（映射到我们 DTS）

| 信号 | 原厂（vendor DT） | 主线 DTS（`dts/sm4450-xiaomi-sky.dts`，已存在） |
|---|---|---|
| WCD937x 复位 | `qcom,wcd-rst-gpio-node` = `/soc/msm_cdc_pinctrl@54` | `wcd937x: audio-codec` 节点 `reset-gpios = <&tlmm 96 GPIO_ACTIVE_LOW>`，`wcd_default` pinctrl（line 1652，gpio96 output-high drive 8） |
| codec buck | `cdc-vdd-buck` 1.8V | `vdd-buck-supply = <&vreg_l20b_1p7>`（1.7–1.9V，`regulator-initial-mode HPM`，line 402） |
| codec rxtx / vddpx | 1.8V | `vdd-rxtx-supply = <&vreg_l21b_1p8>`、`vdd-px-supply = <&vreg_l21b_1p8>`（line 408） |
| mic bias | 3.7V | `vdd-mic-bias-supply = <&vph_pwr>`（`regulator-vph-pwr` 3.7V fixed）；`qcom,micbias{1,2,3}-microvolt = <1800000>` |
| SWR RX 引脚 | LPI gpio 3(clk)/4,5(data) | `rx_swr_active` pinctrl（`&lpass_tlmm`，line 2331） |
| SWR TX 引脚 | LPI gpio 0(clk)/1,2,14(data) | `tx_swr_active` pinctrl（line 2349） |
| LPASS 宏基址 | rx 0x3200000 / tx 0x3220000 / va 0x33f0000；SWR io 0x3210000 / 0x33b0000；`lpass_tlmm` 0x3440000(+0x34d0000) | 同（已存在） |
| 喇叭 PA | I2C1 `i2c@984000` @0x58（+fs15xx@34） | `i2c1: i2c@984000` 已存在（line 1956），**还没有 aw87xxx 子节点** |

### 1.5 ADSP/固件

* ADSP remoteproc 已启用：`remoteproc_adsp: remoteproc@3000000`（`compatible =
  "qcom,sm4450-adsp-pas"`，line 695），固件 `qcom/sm4450/xiaomi-sky/adsp.mdt`（本地
  `firmware/qcom/sm4450/xiaomi-sky/adsp.*`，已装进 rootfs `/lib/firmware`，M6 起加载正常），
  `memory-region = <&adsp_mem>`，`qcom,qmp = <&aoss_qmp>`。
* `glink-edge`（`label = "lpass"`）下已有 `gpr` 节点（`qcom,gpr`、`qcom,glink-channels =
  "adsp_apps"`、`qcom,domain = <GPR_DOMAIN_ID_ADSP>`）→ `q6apm: service@1`
  （`qcom,q6apm`、`qcom,protection-domain = "avs/audio", "msm/adsp/audio_pd"`，
  子节点 `q6apmdai` = `qcom,q6apm-dais`、`q6apmbedai` = `qcom,q6apm-lpass-dais`）和
  `q6prm: service@2`（`qcom,q6prm` + `q6prmcc` = `qcom,q6prm-lpass-clocks`）。
* 结论：**ADSP 固件 + GPR 树已在 DT 里**，只差内核配置打开（GPR/q6apm 驱动）和 sound 节点。
* `aw87xxx_acf.bin`：不在仓库（`firmware/` 无此文件）→ Phase 3 时从 Android 拉取
  （记住：`firmware/` 在 .gitignore 里，不会进 git；需要时在 `firmware/SHA256SUMS` 记录）。

### 1.6 用户态现状

* Debian rootfs 已装 `bluez`、`NetworkManager`、`Xfce` 等（M9/M10）；**还没装 alsa-utils /
  pipewire**（本次已在 `tools/build-sky-debian.sh` 的包列表预先加入
  `alsa-utils,alsa-ucm-conf,pipewire,pipewire-pulse,pipewire-alsa,wireplumber,pavucontrol`。
  ⚠️ 新增包会改变 `pkg_id` → 下次 rootfs 构建会重新跑 mmdebstrap bootstrap（约 13 分钟），
  这是预期的一次性成本）。
* `alsa-ucm-conf` 里没有 SM4450 的 UCM；先 `aplay/amixer` 验证，之后可以写
  `/usr/share/alsa/ucm2/conf.d/...` 或直接 `alsactl` + 简单 UCM，或让 PipeWire 走 ALSA。

---

## 2. 当前内核状态与需要打开的配置

`out/sky-debian/kernel/.config`（`7.3.0-sky`）当前：**`# CONFIG_SOUND is not set`**，
`CONFIG_QCOM_APR=m`（无模块加载机制 → 必须 `=y`），`CONFIG_SOUNDWIRE` 未开，
`CONFIG_PINCTRL_SM8450_LPASS_LPI=m`（应 `=y`），`CONFIG_PINCTRL_LPASS_LPI=m`（应 `=y`）。
已有：`RPMSG=y`、`RPMSG_QCOM_GLINK_SMEM=y`、`CONFIG_QCOM_Q6V5_PAS=y`、`CONFIG_QRTR=y`、
`CONFIG_QCOM_PD_MAPPER=y`、`CONFIG_QCOM_PMIC_GLINK=y`、`CONFIG_COMMON_CLK=y`、
`CONFIG_QCOM_SMDUMP/RPROC` 相关、`CONFIG_MODULES=y`（但 rootfs 不装模块，全部要 `=y`）。

`tools/build-sky.sh` 的 `--enable` 列表与校验列表需加入（Codex 输出 diff 给 operator 也可，
但这是配置项，建议 operator 直接改）：

```
--enable SOUND --enable SND --enable SND_SOC \
--enable SND_SOC_QCOM --enable SND_SOC_QCOM_COMMON --enable SND_SOC_QCOM_SDW \
--enable QCOM_APR --enable SOUNDWIRE --enable SOUNDWIRE_QCOM \
--enable SND_SOC_SC8280XP \
--enable SND_SOC_WCD937X_SDW \
--enable SND_SOC_LPASS_RX_MACRO --enable SND_SOC_LPASS_TX_MACRO \
--enable SND_SOC_LPASS_VA_MACRO --enable SND_SOC_LPASS_MACRO_COMMON \
--enable PINCTRL_LPASS_LPI --enable PINCTRL_SM8450_LPASS_LPI
```

校验（`grep -qx CONFIG_$symbol=y`）建议：`SOUND SND_SOC SND_SOC_SC8280XP SND_SOC_WCD937X_SDW
SOUNDWIRE_QCOM SND_SOC_QDSP6 SND_SOC_LPASS_RX_MACRO SND_SOC_LPASS_TX_MACRO
SND_SOC_LPASS_VA_MACRO QCOM_APR PINCTRL_SM8450_LPASS_LPI`。
（`SND_SOC_SC8280XP` select `SND_SOC_QDSP6`，后者再 select QDSP6_COMMON/CORE/AFE/ADM/ASM/
APM/PRM/TOPOLOGY 等；`SND_SOC_WCD937X_SDW` select `SND_SOC_WCD937X`/`WCD_MBHC`/`WCD_COMMON`/
`WCD_CLASSH` 由 WCD937X select；`SOUNDWIRE_QCOM` 是 `qcom,soundwire` 驱动，symbol 名
`CONFIG_SOUNDWIRE_QCOM`。）
`SND_SOC_LPASS_WSA_MACRO` 可不加（DTS 没有 wsa macro；加了也无害）。

依赖确认：`SND_SOC_SC8280XP` 依赖 `QCOM_APR && SOUNDWIRE`；`QCOM_APR` 依赖 `RPMSG`（已 y）；
`SND_SOC_QDSP6` 依赖 `QCOM_APR && COMMON_CLK`（已 y）。

---

## 3. 需要写的代码/DT（Codex 任务，operator 验收）

### 3.1 机器驱动 compatible（内核补丁）

`sound/soc/qcom/sc8280xp.c` 的 `snd_sc8280xp_dt_match[]` 没有 SM4450。加一项：

```c
{ .compatible = "qcom,sm4450-sndcard", .data = &qcm6490_priv_data },
```
（`qcm6490_priv_data` = `.driver_name = "qcm6490"`, `sc8280xp_dapm_widgets`,
`.wcd_jack = true`，与 qcm6490-idp（同 WCD9370 + rx/tx/va macro）一致；也可以新增
`sm4450_priv_data` 照抄 `qcm6490_priv_data` 换 driver_name。）
补丁文件放 `kernel/patches-build/extra/0005-ASoC-qcom-sc8280xp-add-sm4450-sndcard.patch`
（`build-sky.sh` 会幂等应用到缓存树，且**不进 patch_id** → 增量重编，不会全量重建）。

### 3.2 `sound` 节点（DTS，`dts/sm4450-xiaomi-sky.dts`）

模板 = 上游 `arch/arm64/boot/dts/qcom/qcm6490-idp.dts` 的 `&sound`（§4.2，只有 WCD/VA 部分，
去掉 WSA 两条）：

```dts
/ {
    sound: sound {
        compatible = "qcom,sm4450-sndcard";
        model = "Xiaomi Redmi 12 5G";
        audio-routing = "IN1_HPHL", "HPHL_OUT",
                        "IN2_HPHR", "HPHR_OUT",
                        "AMIC1", "MIC BIAS1",
                        "AMIC2", "MIC BIAS2",
                        "AMIC3", "MIC BIAS3",
                        "TX DMIC0", "MIC BIAS3",
                        "TX DMIC1", "MIC BIAS3",
                        "TX DMIC2", "MIC BIAS1",
                        "TX DMIC3", "MIC BIAS1",
                        "TX SWR_ADC1", "ADC2_OUTPUT",
                        "VA DMIC0", "VA MIC BIAS3",
                        "VA DMIC1", "VA MIC BIAS3",
                        "VA DMIC2", "VA MIC BIAS1",
                        "VA DMIC3", "VA MIC BIAS1";

        wcd-playback-dai-link {
            link-name = "WCD Playback";
            codec    { sound-dai = <&wcd937x 0>, <&swr_rx 0>, <&lpass_rxmacro 0>; };
            cpu      { sound-dai = <&q6apmbedai RX_CODEC_DMA_RX_0>; };
            platform { sound-dai = <&q6apm>; };
        };

        wcd-capture-dai-link {
            link-name = "WCD Capture";
            codec    { sound-dai = <&wcd937x 1>, <&swr_tx 0>, <&lpass_txmacro 0>; };
            cpu      { sound-dai = <&q6apmbedai TX_CODEC_DMA_TX_3>; };
            platform { sound-dai = <&q6apm>; };
        };

        va-dai-link {
            link-name = "VA Capture";
            codec    { sound-dai = <&lpass_vamacro 0>; };
            cpu      { sound-dai = <&q6apmbedai VA_CODEC_DMA_TX_0>; };
            platform { sound-dai = <&q6apm>; };
        };
    };
};
```

注意：
* `qcom_snd_parse_of()` 解析 `sound` 节点：需要 `model`、子节点 `*-dai-link { link-name;
  codec { sound-dai = ... }; cpu { sound-dai = ... }; platform { sound-dai = ... }; }`。
* 宏 `RX_CODEC_DMA_RX_0` / `TX_CODEC_DMA_TX_3` / `VA_CODEC_DMA_TX_0` 已在
  `#include <dt-bindings/sound/qcom,q6dsp-lpass-ports.h>`（DTS line 64 已有）。
* 节点标签名必须是 `wcd937x` / `swr_rx` / `swr_tx` / `lpass_rxmacro` / `lpass_txmacro` /
  `lpass_vamacro` / `q6apm` / `q6apmbedai`（DTS 已用这些 label）。
* 上游 `qcm6490-idp.dts` 用的是 `wcd9370`（label 不同）与 `swr0`/`swr1`，我们 DTS 用 §上述
  label。

### 3.3 DTS 需要修正的既有节点（对齐主线驱动/绑定期望）

1. **`lpass_tlmm: pinctrl@3440000`（line 2162）** 缺 `core` 时钟：主线绑定
   `qcom,sm8450-lpass-lpi-pinctrl.yaml` 要求 `clocks` 两项、`clock-names = "core","audio"`：
   ```dts
   clocks = <&q6prmcc LPASS_HW_MACRO_VOTE LPASS_CLK_ATTRIBUTE_COUPLE_NO>,
            <&q6prmcc LPASS_HW_DCODEC_VOTE LPASS_CLK_ATTRIBUTE_COUPLE_NO>;
   clock-names = "core", "audio";
   ```
   （现在只有 `clocks = <&q6prmcc LPASS_HW_DCODEC_VOTE ...>; clock-names = "audio";`，
   驱动 `of_pm_clk_add_clks` 会按名字取，缺 core 会 probe 失败。）
   参考 `qcs6490-audioreach.dtsi` 的 `&lpass_tlmm`。
2. **`lpass_rxmacro`（line 2174）与 `lpass_txmacro`（line 2227）**：现在 `clocks` 第 3 项
   `macro` 写的是 `LPASS_HW_DCODEC_VOTE`，上游用法为 `LPASS_HW_MACRO_VOTE`（第 3 项 = macro，
   第 4 项 = dcodec）。对齐为：
   ```
   clocks = <&q6prmcc LPASS_CLK_ID_RX_CORE_TX_MCLK ...>,     /* mclk */
            <&q6prmcc LPASS_CLK_ID_RX_CORE_TX_2X_MCLK ...>,  /* npl  */
            <&q6prmcc LPASS_HW_MACRO_VOTE ...>,              /* macro */
            <&q6prmcc LPASS_HW_DCODEC_VOTE ...>,             /* dcodec */
            <&lpass_vamacro>;                                /* fsgen */
   clock-names = "mclk", "npl", "macro", "dcodec", "fsgen";
   ```
   tx: `LPASS_CLK_ID_TX_CORE_MCLK` / `LPASS_CLK_ID_TX_CORE_NPL_MCLK` 同理。
3. **`lpass_vamacro`（line 2282）**：主线 va-macro 绑定要求 `clock-names = "mclk","macro",
   "dcodec"`（`npl` 可选？按 `lpass-va-macro.yaml` 确认）：现在 4 项 `mclk,macro,dcodec,npl`
   且 `macro` 也写了 `DCODEC_VOTE` → `macro` 应为 `LPASS_HW_MACRO_VOTE`，`mclk` =
   `LPASS_CLK_ID_VA_CORE_MCLK`（现在写了 `TX_CORE_MCLK`？见 DTS line 2286：当前是
   `LPASS_CLK_ID_TX_CORE_MCLK`，上游 qcs6490 用 `LPASS_CLK_ID_VA_CORE_MCLK`），并按绑定精简
   时钟名。
4. （可选，Phase 3）`i2c1: i2c@984000`（line 1956）下加 AW87xxx 子节点（`awinic,aw87xxx_pa`
   reg 0x58；主线无驱动，先不用加，或加 `status = "disabled"` 占位）。
5. 其他原厂节点信息（`wcd937x` supplies、reset-gpios、micbias、mbhc 阈值、rx/tx device
   refs、`sdw20217010a00` 子节点 `wcd937x_rx`/`wcd937x_tx`、`swr_rx`/`swr_tx` 参数）已经
   在 DTS 里，先按现状测；如果 `wcd937x` probe 报 regulator/micbias 不对再对照 vendor 值微调
   （vendor: buck 1.8V；我们 `vreg_l20b_1p7` 范围 1.7–1.9V，驱动会 `regulator_set_voltage`
   到其期望值；micbias vendor 2.7V，我们 DTS 写 1.8V——注意主线 wcd937x 驱动的
   `qcom,micbiasN-microvolt` 取值限制，先看 probe log）。

### 3.4 可能的后续修补（Phase 2 视日志而定）

* `sound/soc/qcom/qdsp6` / `q6apm` 的 SM4450 兼容（大概率不用）。
* `wcd937x` MBHC 耳机检测（`qcom,wcd-rst-gpio-node` / jack 设置：`sc8280xp.c` 的
  `qcom_snd_wcd_jack_setup` 走 `wcd_jack` 路径；若 jack 不工作，看 `qcom_snd_wcd_jack_setup`
  需要的 DT `qcom,jack-*` 属性）。
* 喇叭 AW87xxx 驱动（Phase 3）：最小 I2C 驱动（probe、使能、音量寄存器、ACF 解析可选）。
* 主线 `wcd937x.c` 的 `qcom,micbias`/`vdd-buck` 校验、`q6apm` PD 名字（`avs/audio` +
  `msm/adsp/audio_pd`）不匹配时的修补。

---

## 4. 参考（主线源码/上游 DT）

### 4.1 关键源码位置（缓存树 `/root/sky-build/linux-7.3-2d2255712702`，7.3.0-sky）

| 作用 | 文件 |
|---|---|
| machine 驱动（兼容表/priv_data/DT 解析） | `sound/soc/qcom/sc8280xp.c`、`sound/soc/qcom/common.c`（`qcom_snd_parse_of`）、`sound/soc/qcom/sdw.c` |
| WCD937x codec | `sound/soc/codecs/wcd937x.c`（`qcom,wcd9370-codec` / `qcom,wcd9375-codec`）、`wcd937x-sdw.c`（`SDW_SLAVE_ENTRY(0x0217, 0x10a)`，device name `wcd9370-codec`） |
| LPASS 宏 | `sound/soc/codecs/lpass-rx-macro.c`、`lpass-tx-macro.c`、`lpass-va-macro.c`（`qcom,sc8280xp-lpass-*-macro` 都在兼容表里）、`lpass-macro-common.c` |
| QDSP6/AudioReach | `sound/soc/qcom/qdsp6/{q6apm.c,q6apm-dai.c,q6apm-lpass-dais.c,q6prm.c,q6prm-clocks.c,...}` |
| SoundWire master | `drivers/soundwire/qcom.c`（`qcom,soundwire-v1.7.0` → `swrm_v1_5_data`） |
| APR/GPR | `drivers/soc/qcom/apr.c`（`QCOM_APR`）、`sound/soc/qcom/qdsp6/topology.c` 依赖 |
| LPASS LPI pinctrl | `drivers/pinctrl/qcom/pinctrl-lpass-lpi.c`（`CONFIG_PINCTRL_SM8450_LPASS_LPI`） |
| 上游同款 DT 模板 | `arch/arm64/boot/dts/qcom/qcm6490-idp.dts`（`&sound`、`&swr0`、`&swr1`、`wcd9370`、`lpass_*_macro`、`&lpass_tlmm`）、`qcs6490-audioreach.dtsi`（时钟修正/宏节点） |
| Kconfig | `sound/soc/qcom/Kconfig`、`sound/soc/codecs/Kconfig`、`drivers/soundwire/Kconfig`、`drivers/soc/qcom/Kconfig` |
| 上游 DT 绑定 | `Documentation/devicetree/bindings/sound/qcom,wcd937x*.yaml`、`qcom,lpass-rx-macro.yaml`、`qcom,lpass-va-macro.yaml`、`qcom,lpass-tx-macro.yaml`、`Documentation/devicetree/bindings/pinctrl/qcom,sm8450-lpass-lpi-pinctrl.yaml` |
| ROCKNIX 已应用音频补丁 | `/root/sky-build/downloads/rocknix/projects/ROCKNIX/devices/SM4450/patches/linux/0030-*`、`0039-*`、`0056-*`（树里已含） |

### 4.2 上游 `qcm6490-idp.dts` 的 `&sound` + `&swr0`/`&swr1`（模板，节选）

```dts
&sound {
	compatible = "qcom,qcm6490-idp-sndcard";
	model = "QCM6490-IDP";
	audio-routing = "SpkrLeft IN", "WSA_SPK1 OUT", ... /* 去掉 WSA 两项 */
	wcd-playback-dai-link {
		link-name = "WCD Playback";
		codec { sound-dai = <&wcd9370 0>, <&swr0 0>, <&lpass_rx_macro 0>; };
		cpu { sound-dai = <&q6apmbedai RX_CODEC_DMA_RX_0>; };
		platform { sound-dai = <&q6apm>; };
	};
	wcd-capture-dai-link { link-name = "WCD Capture";
		codec { sound-dai = <&wcd9370 1>, <&swr1 0>, <&lpass_tx_macro 0>; };
		cpu { sound-dai = <&q6apmbedai TX_CODEC_DMA_TX_3>; };
		platform { sound-dai = <&q6apm>; }; };
	va-dai-link { link-name = "VA Capture";
		codec { sound-dai = <&lpass_va_macro 0>; };
		cpu { sound-dai = <&q6apmbedai VA_CODEC_DMA_TX_0>; };
		platform { sound-dai = <&q6apm>; }; };
};
&swr0 { status = "okay"; wcd937x_rx: codec@0,4 { compatible = "sdw20217010a00";
		reg = <0 4>; qcom,rx-port-mapping = <1 2 3 4 5>; }; };
&swr1 { status = "okay"; wcd937x_tx: codec@0,3 { compatible = "sdw20217010a00";
		reg = <0 3>; qcom,tx-port-mapping = <1 1 2 3>; }; };
```
（我们 DTS 已有 `swr_rx`/`swr_tx` 与两个 `sdw20217010a00` 子节点，参数一致。）

---

## 5. 分阶段计划与验收

**Phase 0（operator，先做）**：开配置（§2）+ 增量编内核 + 重编 rootfs（新包：alsa-utils 等；
⚠️ 新包导致 13 分钟 bootstrap）+ 部署 + `fastboot boot`。验收：`tools/audio-check.sh` 里
`qcom,q6apm`/`q6prm`/`lpass_*macro`/`soundwire`/`wcd937x` probe 日志出现（即使 sound 节点还
没加，宏和 SWR master 应能 probe；`wcd937x` 节点在 DTS 没有 status=disabled，会在有驱动时
probe）。

**Phase 1（Codex 补丁 → operator 构建/启动）**：§3.1 machine compatible 补丁 + §3.2 sound
节点 + §3.3 三处时钟修复。验收：`dmesg` 无 probe 失败；`/proc/asound/cards` 出现声卡
（名字来自 `model` 或 driver_name `qcm6490`）；`aplay -l` 列出 `WCD Playback` / `WCD Capture`
（`hw:0,0` 等）PCM；`/sys/bus/soundwire/devices/` 有 `wcd9370-codec` slave 且枚举成功。

**Phase 2（operator 测，必要时 Codex 再修）**：`amixer -c0 scontrols`（确认 kcontrols 存在）、
`speaker-test -D hw:0,0 -c2 -t sine -l1` / `aplay`（**耳机**，3.5mm）；`arecord -D hw:0,1 ...`
（板载麦克风）。收集 `dmesg`、`/sys/kernel/debug/asoc/*`（dapm 状态）、
`/proc/asound/card0/pcm*/sub0/hw_params`。

**Phase 3（Codex：AW87xxx 最小驱动；operator：拉取 ACF/测试）**：喇叭播放。需要
`aw87xxx_acf.bin`（从 Android `/vendor/firmware/` 或 `/odm/firmware/` 拉，放
`firmware/aw87xxx_acf.bin` 并让 build-sky-debian.sh 校验/安装）；I2C1 0x58 节点 + 驱动。
备选：如果 AW87xxx 寄存器表难搞，先只验证模拟通路（WCD937x HPH→PA 使能脚/固定寄存器）。

**Phase 4（operator）**：PipeWire/WirePlumber/UCM/桌面音量（pavucontrol、xfce4-pulseaudio-plugin
后续加）、BT A2DP（M9 蓝牙 + bluez 已就绪，需 pipewire 后测）。

---

## 6. 测试工具与命令

* 设备端探测脚本：`tools/audio-check.sh`（`ssh root@192.168.7.1 'sh /tmp/audio-check.sh'`，
  需先 scp；或直接 `ssh ... sh -s < tools/audio-check.sh`）。
* 常用验证：
  ```sh
  cat /proc/asound/cards; cat /proc/asound/devices; aplay -l; arecord -l
  amixer -c0 scontrols; amixer -c0 contents | head -40
  speaker-test -D hw:0,0 -c2 -t sine -l 1 -f 440     # 耳机（3.5mm）
  aplay -D hw:0,0 -f S16_LE -r 48000 -c 2 /usr/share/sounds/alsa/Front_Center.wav  # 需要示例 wav
  arecord -D hw:0,1 -d 3 -f S16_LE -r 48000 -c 2 /tmp/rec.wav && ls -l /tmp/rec.wav
  dmesg | grep -iE 'asoc|snd|audio|apr|q6apm|q6prm|lpass|swr|soundwire|wcd93|aw87'
  ls /sys/bus/soundwire/devices/; ls /sys/kernel/debug/asoc/ 2>/dev/null
  ```
* 构建/启动循环见 `docs/audio-handoff/WORKFLOW.md`。

---

## 7. 风险 / 已知坑

* **不要**读 `/sys/kernel/debug/gpio`、`gpioinfo`（TLMM XPU 保护会 hang，见 M10 文档/历史）；
  需要 GPIO 状态看 `/sys/kernel/debug/pinctrl/*/pins` 也要谨慎（未验证，尽量别碰）。
* **不要**删内核缓存树 `/root/sky-build/linux-7.3-2d2255712702`（只能增量）；新增内核代码
  补丁放 `kernel/patches-build/extra/`（不进 patch_id，不会触发全量重编）；不要动
  `kernel/patches-build/*.patch`（会改 patch_id）。
* **不要**刷 `boot_a/boot_b`；只 `fastboot boot out/sky-debian/sky-debian-boot-v4.img`。
  从 Linux 回 Android 用 `sky-reboot-android`（桌面菜单/SSH 均可）或
  `echo spi0.0 > /sys/bus/spi/drivers/nt36xxx-ml/unbind; echo 4 > /sys/class/graphics/fb0/blank;
  sleep 1; sync; reboot -f`。
* WSL 被 `wsl --terminate` 后 binfmt_misc 里的 qemu-aarch64 可能失效，重新注册：
  `echo -1 > /proc/sys/fs/binfmt_misc/qemu-aarch64; cat /usr/lib/binfmt.d/qemu-aarch64.conf >
  /proc/sys/fs/binfmt_misc/register`（mmdebstrap/chroot 前）。
* 每次部署 rootfs 后 SSH host key 会变 → `ssh-keygen -f /root/.ssh/known_hosts_sky -R
  192.168.7.1` 再连（`ssh-dev.sh` 假定无变更 key）。
* 改 rootfs 包列表 = 13 分钟 mmdebstrap 重来；M11 的包（alsa-utils/pipewire 等）已一次性
  加进 `tools/build-sky-debian.sh`。
* `CONFIG_SND_SOC_QDSP6` 等一堆符号被 select，校验列表只需查顶层（§2）。
* 声卡 probe 失败常见点：LPASS pinctrl 的 `core` clock 缺失（§3.3-1）、va-macro 的
  `mclk` 时钟 ID 写错（§3.3-3）、`qcom,protection-domain` 名字（`avs/audio` +
  `msm/adsp/audio_pd`）与 pd-mapper 不匹配、ADSP 未起（正常会起）、WCD 的 reset gpio 96 被
  别的 pinctrl 占用（wcd_default 在 line 1652）。
* 主线 `wcd937x` 的 SDW ID 是 `(0x0217, 0x10a)`，DTS 的 `compatible = "sdw20217010a00"`
  正是 2021:7010a00 → `(0x0217, 0x10a)` ✓。
* 现阶段没有 `fsa4480`/耳机插拔检测配置；3.5mm 插入检测靠 WCD937x MBHC（`qcom_snd_wcd_jack_setup`
  需要 sound 节点相关 `qcom,jack-*` / `wcd_jack`，Phase 2 再看）。
* 设备当前状态：Linux Xfce 桌面（横屏 2460×1080，Sky 用户 `sky`/`sky`），网络 usb0 SSH 可用，
  Wi-Fi 扫描正常但未连 AP（无凭据）；圆角遮罩 demo 进程（`/tmp/sky-corners.py`）还在跑，
  重启会消失（未持久化）。

---

## 8. 进展记录（2026-12-26 深夜，M11-02 已上机 + Phase 0/1）

**已并入的改动（未提交时的中间状态）**：
* `tools/build-sky.sh`：打开 §2 全部音频配置并加入校验列表（`SOUND SND_SOC SND_SOC_QCOM
  SND_SOC_SC8280XP SND_SOC_WCD937X_SDW SND_SOC_QDSP6 SND_SOC_LPASS_{RX,TX,VA}_MACRO
  SOUNDWIRE SOUNDWIRE_QCOM QCOM_APR PINCTRL_LPASS_LPI PINCTRL_SM8450_LPASS_LPI`）。
* Codex 第一轮（M11-02）：`kernel/patches-build/extra/0005-ASoC-qcom-sc8280xp-add-sm4450-sndcard.patch`
  （`sm4450_priv_data` driver_name `"sm4450"` + `qcom,sm4450-sndcard`）与
  `dts/sm4450-xiaomi-sky.dts`（`sound` 节点 WCD Playback / WCD Capture / VA Capture 三条
  dai-link、`lpass_tlmm` `core`+`audio` 时钟、rx/tx/va macro 时钟修正）。
* `tools/build-sky-debian.sh`：预加 `alsa-utils,alsa-ucm-conf,pipewire,pipewire-pulse,
  pipewire-alsa,wireplumber,pavucontrol`（新 `pkg_id` → 13.9 min mmdebstrap 一次）。
* `audio-topology/`：拷入上游 **linux-msm/audioreach-topology** 快照（commit
  `592149f12d1606ba905f4a70dfa4d436c3aac160`，无 `.git`/`build`，约 0.5 MB），WSL 已装
  `cmake/m4/alsa-utils(alsatplg)`，`cmake -B build && cmake --build build` 可离线编译所有
  参考 `-tplg.bin`（含 `qcm6490/QCM6490-IDP-tplg.bin`）。

**上机日志**（`docs/audio-handoff/logs/`）：
* `20261226-2305-phase0-kernel.txt`：开机 37 s。
* `20261226-2308-phase1-card.txt` / `...phase1-pcm-tests.txt`：临时装上参考拓扑并 bind 后。

**实测结果**：
1. ✅ ADSP + `msm/adsp/audio_pd` PDR、`qcom,q6apm`(2:1)/`q6prm`(2:2)、SoundWire master
   `3210000.soundwire`/`33b0000.soundwire`、WCD9370 SDW slave 绑定
   （`sdw:2:0:0217:010a:00:4`/`...:3:`）、`vreg_l20b_1p7`/`vreg_l21b_1p8` 全正常。
2. ❌ 缺拓扑：`tplg firmware loading qcom/sm4450/Xiaomi Redmi 12 5G-tplg.bin failed -2`
   → 卡注册失败（`kernel: qcom/<driver_name>/<card->name>-tplg.bin`，`driver_name="sm4450"`，
   `card->name` = `sound` 节点 `model`）。
3. ✅ 临时把 `audio-topology` 的 `QCM6490-IDP-tplg.bin` 放到
   `/lib/firmware/qcom/sm4450/Xiaomi Redmi 12 5G-tplg.bin` 并
   `echo sound > /sys/bus/platform/drivers/snd-sc8280xp/bind` 后：
   `card 0 [X5G]: sm4450 - Xiaomi Redmi 12 5G` 注册成功；PCM
   `MultiMedia1 Playback`(dev0) / `MultiMedia2 Capture`(dev1) / `MultiMedia3 Playback`(dev2) /
   `MultiMedia4 Capture`(dev3)；`Xiaomi Redmi 12 5G Headset Jack` input 出现；
   `amixer -c0 scontrols` 有全部 WCD937x 控件（HPHL/HPHR/EAR_PA/ADC/DMIC…）。
4. ❌ 所有 PCM open 都 `-22 (Invalid argument)`；dmesg：
   `MultiMedia1 Playback: ASoC: no backend DAIs enabled...`。原因对照参考拓扑
   `qcm6490/QCM6490-IDP.m4`：`MultiMedia1 Playback`(stream0) → `WSA_CODEC_DMA_RX_0`
   （本机没有 WSA 后端）；`MultiMedia3 Playback`→`RX_CODEC_DMA_RX_0`；
   `MultiMedia2 Capture`→`VA_CODEC_DMA_TX_0`；`MultiMedia4 Capture`→`TX_CODEC_DMA_TX_3`
   → 需要自建 sm4450-sky 拓扑把 playback 指到 RX_CODEC_DMA_RX_0。
5. ❌ `qcom-prm gprsvc:service:2:2: DSP returned error[100100f] 1` ×4 → 解码为
   `PRM_CMD_REQUEST_HW_RSC (0x0100100F)` 返回 `ADSP_EFAILED (1)`，即 ADSP 拒绝
   `q6prm_vote_lpass_core_hw()` 的 `LPASS_HW_MACRO_VOTE`/`LPASS_HW_DCODEC_VOTE` 投票
   → 4 个 `__pm_clk_enable ... error -22`（va_macro/tx_macro/rx_macro/lpass-lpi-pinctrl）。
6. 其它告警：`va_macro: supply vdd-micb not found, using dummy regulator`；soundwire
   `din/dout-ports` 与 controller 读数不一致（rx 应 1/6，tx 应 4）；WCD937x 静态通道映射
   告警；`APM_CMD_GET_SPF_STATE (0x0101021)` 开机一次 5 s 超时（之后仍能载 tplg/注册卡）。

**下一步**：`docs/audio-handoff/NEXT-PROMPT-codex.md` 已更新为第二轮（M11-03）：
自建 `audio-topology/sm4450/sm4450-sky.m4`（WCD RX/TX + VA，去 WSA）、DTS 小修
（`model = "sm4450-sky"`、`vdd-micb-supply`、swr din/dout ports）、以及针对
`PRM_CMD_REQUEST_HW_RSC` 被拒的 `0006-*.patch` 方案。

## 9. 进展记录（2026-12-26 23:2x，M11-03 第二轮已上机）

已并入 Codex 第二轮产物并验证：
* `audio-topology/sm4450/sm4450-sky.m4`（+`CMakeLists.txt` 目标 `topology_sm4450-sky`）：
  `cmake --build build --target topology_sm4450-sky` 产出
  `build/qcom/sm4450/sm4450-sky-tplg.bin`（16 KB），装到
  `firmware/qcom/sm4450/sm4450-sky-tplg.bin` 并进 rootfs（`build-sky-debian.sh` 校验列表已加）。
* `dts/sm4450-xiaomi-sky.dts`：`model = "sm4450-sky"`；`lpass_vamacro` `vdd-micb-supply =
  <&vreg_l21b_1p8>`；`swr_rx` `din-ports=1/dout-ports=6` + 7 项 ports 数组（`ports-sinterval`
  用 u16）；`swr_tx` `din-ports=4` + 4 项 ports 数组。
* `kernel/patches-build/extra/0006-ASoC-qcom-q6prm-handle-sky-core-vote-failure.patch`：
  q6prm 对 SM4450 的 `LPASS`/`DCODEC` core vote 被 ADSP 拒绝（status 1）时改为
  warn + 继续并跳过 unvote。

上机实测（日志 `logs/20261226-2328-round2-test.txt`、`...-2330-round2-mixer-test.txt`、
`...-2331-round2-mixer-test2.txt`）：
* 声卡 `card 0 [sm4450sky]: sm4450 - sm4450-sky` 注册成功（自己的拓扑）；PCM
  `MultiMedia1 Playback`(hw:0,0)、`MultiMedia2 Capture`(hw:0,1)、`MultiMedia3 Capture`(hw:0,2)；
  199 个 mixer 控件；`SoundWire din/dout mismatch` 与 `va_macro vdd-micb` 警告消失；
  `sky: core 1 vote rejected (status 1), continuing` 出现（0006 生效）；无 `DSP returned error`。
* **需要先设 mixer 开关**（AudioReach FE→BE DAPM 路由）：
  `amixer -c0 cset name='RX_CODEC_DMA_RX_0 Audio Mixer MultiMedia1' 1`；
  `amixer -c0 cset name='MultiMedia2 Mixer TX_CODEC_DMA_TX_3' 1`；
  `amixer -c0 cset name='MultiMedia3 Mixer VA_CODEC_DMA_TX_0' 1`。
  设置前 open 报 -22（`no backend DAIs enabled`），设置后 PCM open/hw_params/prepare 成功。
* ❌ 仍无数据流：`speaker-test -D hw:0,0` 首次 write 报 `-5 (EIO)`；
  `arecord hw:0,1`/`hw:0,2` 报 `pcm_read: read error -5`（只写出 44 字节 wav 头）。
  `-EIO` 来自 `sound/core/pcm_lib.c:2017-2027` 的等待超时（DSP 没有 period/position 更新）。
  播放/录音后 dmesg 无新增音频错误；`APM_CMD_GET_SPF_STATE`（0x0101021）开机仍 5 s 超时一次。

**下一步**：`NEXT-PROMPT-codex.md` 已更新为第三轮（M11-04）：让 PCM 真正有数据流
（分析 q6apm graph open/prepare/start、GPR/ACK 匹配、GET_SPF_STATE 超时、PRM core vote 的真实
处理、WCD937x/SoundWire prepare 等）。

## 10. 进展记录（2026-12-27 09:1x，Codex 第三轮 0007/0008/0009 已上机）

已并入并上机（`kernel/patches-build/extra/`）：
* `0007-ASoC-qcom-q6apm-defer-first-SPF-state-query.patch`：去掉 apm_probe 里在 APR
  callback 装好前的 `APM_CMD_GET_SPF_STATE` 同步查询（开机不再 5 s 超时）；
  `q6apm_is_adsp_ready()` 用 `> 0` 且查询失败不再返回 true。
* `0008-ASoC-qcom-q6prm-skip-only-sky-LPASS-core-vote.patch`：SM4450 上跳过未使用的
  LPASS core vote（core 1，DT 里 0x3bb），保留 DCODEC/LPR/频率请求的正常错误上报，
  删掉 0006 的 token/rejected 记账。开机日志：`sky: SPF ready, using DCODEC without LPASS core vote`。
* `0009-ASoC-qcom-trace-PCM-buffer-progress.patch`：q6apm-dai 增加模块参数
  `trace_apm_pcm`（`/sys/module/snd_q6apm/parameters/trace_apm_pcm`）打印 graph START/STOP、
  queued/done 计数与完成 opcode/bytes；q6apm_read() 出错返回；wcd937x-sdw 在
  `hw_params` 时若无活跃端口打告警 `no active RX/TX ports, check WCD mixer switches before open`。

实测（`docs/audio-handoff/logs/20261227-0916-round3-test.txt`）：
* 开机干净：无 CMD timeout、无 DSP error、声卡 `sm4450-sky` 正常。
* 设 FE↔BE mixer（3 条 `cset`）后 `speaker-test -D hw:0,0` / `arecord hw:0,1` / `hw:0,2`：
  trace 显示 **graph 0/113（playback）、1/120（TX capture）、2/110（VA）都 START 成功、buffer
  已 queued=4**；但 **done=0**：playback 只在 STOP 后回一个 `done op=0x5001004 bytes=48000`，
  capture `done op=0x5001005 bytes=0`；应用层仍 `-5 EIO`（`pcm_lib.c` 超时）。
* **直接原因**：`wcd9370-codec sdw:2:...: no active RX ports, check WCD mixer switches before open`
  与 `sdw:3:...: no active TX ports ...` —— `wcd937x-sdw.c` 的 `wcd937x_sdw_hw_params()` 中
  `port_config[i].ch_mask` 全 0（`active_ports==0`），即 **WCD937x 内部 DAPM 通路没被 mixer 打开**
  （`wcd937x_connect_port()` 未被触发；我们只设了 FE↔BE 的拓扑 kcontrol）。

**下一步**：`NEXT-PROMPT-codex.md` 已更新为第四轮（M11-05）：让 Codex 从
`wcd937x.c`/`wcd937x-sdw.c` 推出最小 amixer 序列（耳机 RX + ADC1 TX）激活端口，必要时继续
trace 分析或给 `0010-*.patch`。

## 11. 进展记录（2026-12-27 09:3x，Codex 第四轮已上机验收 — 数据流打通 🎉）

已并入并上机：
* `tools/m11-audio-mix.sh`（Codex 第四轮）：设备端 amixer 路由脚本
  （`all|playback|capture|headset|va|status`，带读回校验；playback 打开 RX HPH 通路：
  `RX HPH Mode=CLS_H_LOHIFI`、`RX_HPH PWR Mode=LOHIFI`、`RX_RX{0,1} Digital Volume=54`、
  `RX_MACRO RX{0,1} MUX=AIF1_PB`、`RX INT{0,1}_1 MIX1 INP0=RX{0,1}`、
  `RX INT{0,1} DEM MUX=CLSH_DSM_OUT`、`HPHL/HPHR_RDAC Switch=on`、`HPHL/HPHR Switch=on`；
  capture 打开 ADC1→TX：`ADC2 off`、`ADC1_MIXER on`、`ADC1 Switch on`、`TX SMIC MUX0=ADC0`、
  `TX DEC0 MUX=SWR_MIC`、`TX_DEC0 Volume=84`、`TX_AIF1_CAP Mixer DEC0 on`；
  VA：`VA DEC{0,1} MUX=VA_DMIC` 等）。
* `dts/sm4450-xiaomi-sky.dts`：`audio-routing` 增加 `"TX SWR_ADC0", "ADC1_OUTPUT"`（AMIC1 采集必需）。

实测（日志 `docs/audio-handoff/logs/20261227-0932-round4-mix.txt`、`...-round4-test.txt`、
`...-round4-wavcheck.txt`，`trace_apm_pcm=Y`）：
* **播放（耳机 HPH 通路）成功**：`speaker-test -D hw:0,0 -c 2 -t sine -f 440 -l 1` 完整播完
  （`period_size=12000 / buffer_size=48000`、`0 - Front Left`、`1 - Front Right`、
  `Time per period = 5.253272`，无 `Write error`）。trace：`graph 0 done op=0x5001004 bytes=48000`、
  `graph 0 before STOP queued=24 done=24`。无 `no active RX ports`。
* **采集（AMIC1→ADC1→TX SWR）成功**：`arecord -D hw:0,1 -d 2 ...` → **384044 字节** wav，
  样本非静音（max_abs=138，nonzero 1688/3781）；trace：`graph 1 done op=0x5001005 bytes=24960`、
  `graph 1 before STOP queued=21 done=18`。无 `no active TX ports`。
* 残留小告警：`wcd9370-codec ... Parity error detected`（播放开始一次）、
  `wcd937x_codec audio-codec: clk already disabled`（停止时）、`Static channel mapping...` ×2、`cxo_ref_clk_pin`（wlan，无关）。

**M11 阶段结论**：虚拟 PCM playback/capture 数据流已打通（3.5mm 耳机 HPH 通路 + 板载 AMIC1；
VA DMIC 脚本也已就绪）。**未完成**：喇叭（AW87xxx 智能 PA，I2C1 0x58，需 out-of-tree 驱动 +
可能 `aw87xxx_acf.bin`）、PipeWire/WirePlumber/UCM 自动路由与桌面音量、BT A2DP 实测；
以及可选的告警清理。`NEXT-PROMPT-codex.md` 已更新为第五轮（M11-06）。

## 12. 进展记录（2026-12-27 10:0x–10:4x，Codex 第五轮已上机验收 — 喇叭 PA + PipeWire/UCM 全通 🎉）

已并入 Codex 第五轮产物并上机：
* `kernel/patches-build/extra/0010-ASoC-qcom-sky-drive-AW87389-from-WCD9370-AUX.patch`：
  `CONFIG_SND_SOC_SKY_AW87389`（Kconfig default SND_SOC_SC8280XP，select CRYPTO_LIB_SHA256）+
  `sound/soc/codecs/sky-aw87389.c`（I2C `xiaomi,sky-aw87389`，probe 读 chipid 0x59、写 0xaa 同步、
  置 Off；"AW87389 Speaker Switch" 布尔 kcontrol + DAPM `Sky Speaker`；Music 需要并校验
  `aw87xxx_acf.bin` SHA256=258974bf…，写 22 对寄存器并读回 SYSCTRL=0xd；Off 写 SYSCTRL=0 读回 0）+
  `sc8280xp.c` `sky_add_amp()` 以 aux component 挂载 + 路由 `IN3_AUX←AUX_OUT`、`Sky Speaker←AUX`。
* `0011-ASoC-wcd937x-share-RX-clocks-through-DAPM.patch`：wcd937x 加 DAPM supply `WCD RX Clock`
  （RDAC1–4 共用），去掉 `rx_clk_cnt` 原子计数与 `clk already disabled` 告警。
* `dts/sm4450-xiaomi-sky.dts`：`&i2c1` 下加 `amplifier@58 { compatible = "xiaomi,sky-aw87389",
  "awinic,aw87389"; reg = <0x58>; };`。
* `tools/m11-audio-mix.sh`：新增 `speaker`/`off` 模式（`speaker` = 关耳放、`RX HPH Mode=CLS_H_ULP`、
  `RX_RX2 Digital Volume=48`、`RX_MACRO RX{0,1} MUX=AIF1_PB`、`RX INT2_1 MIX1 INP0=RX0/INP1=RX1`、
  `LO Switch=on`、`AUX_RDAC Switch=on`、`AW87389 Speaker Switch=on`）。
* rootfs 新增：`usr/share/alsa/ucm2/conf.d/sm4450/sm4450-sky.conf`（HiFi + 条件 Speaker 两个 verb）
  + `ucm2/Qualcomm/sm4450-sky/{HiFi,Speaker}.conf`（verb 配置 FE/BE/WCD/AUX/AW87389 路由 + Devices
  Headphones/Mic/Speaker）；`etc/wireplumber/wireplumber.conf.d/60-sm4450-sky.conf`（匹配
  `sm4450-sky`、use-ucm、period 2048×4、S16LE/48k）。
* operator 侧：
  * `firmware/aw87xxx_acf.bin`（1576 B，来自 Android `/vendor/firmware/`，sha256 258974bf…）
    进 rootfs `/lib/firmware/aw87xxx_acf.bin`（`build-sky-debian.sh` 校验清单已加）。
  * `tools/build-sky.sh`：`--enable SND_SOC_SKY_AW87389 CRYPTO_LIB_SHA256` 并加入 verify 列表。
  * `tools/build-sky-debian.sh`：包列表加 `dbus-user-session,libspa-0.2-bluetooth,pulseaudio-utils`
    （修掉下面 PipeWire 启动问题；新 pkg_id 触发一次 mmdebstrap 约 14 min）。
  * `rootfs/debian/etc/systemd/system/ssh.socket.d/10-sky-usb.conf`：`ListenStream=22`
    （原来只监听 `192.168.7.1:22`，改后 usb0/wlan0 都能 SSH；WiFi SSH root@192.168.1.186 可用）。

实测（日志 `docs/audio-handoff/logs/20261227-10*-round5-*.txt`）：
1. **AW87389 驱动** ✅：开机 `sky-aw87389 1-0058: AW87389 Off, SYSCTRL=0` / `AW87389 chip ID 0x59 ready`；
   `amixer -c0 cget name='AW87389 Speaker Switch'` 存在（numid=95，off）。
2. **ALSA 直测喇叭** ✅：`sh /tmp/m11-audio-mix.sh speaker` 后
   `speaker-test -D hw:0,0 -c 2 -r 48000 -F S16_LE -t sine -f 440 -l 1` 播完；
   dmesg：`AW87389 Music, SYSCTRL=0xd` → `graph 0 before STOP queued=24 done=24` → `AW87389 Off, SYSCTRL=0`；
   DAPM 全链路 On：gpr 流 → rx_macro（RX0/RX1→INT2_1→INT2_2→`AUX_OUT`）→ wcd937x
   （`IN3_AUX`→`RX3`→`RDAC4`→`AUX_RDAC`→`AUX PGA`→`AUX`）→ `Sky Speaker`。
   （是否实际发声需用户耳朵确认；DAPM/PA 寄存器/数据流均已确认，mic 回录检测无 440Hz 能量，
   可能是板载 mic 采集电平/通路问题，不能作反证。）
3. **UCM** ✅：`alsaucm -c hw:0 list _verbs` = `0: HiFi`（headphones+mic）、`1: Speaker`；
   `alsaucm dump text` 显示 Verb.Speaker{Device.Speaker,Mic} / Verb.HiFi{Device.Headphones,Mic}；
   batch 模式 `set _verb Speaker` + `set _enadev Speaker` 后 `AW87389 Speaker Switch=on`、
   `RX INT2_1 MIX1 INP0=RX0`、`AUX_RDAC=on`，speaker-test 正常，disable 后回到 off。
4. **PipeWire/WirePlumber** ✅（先踩坑后修好）：
   * 首版 rootfs 缺 `dbus-user-session` → 无 `/usr/lib/systemd/user/dbus.service` →
     `pipewire.socket: Failed to queue service startup job: Unit dbus.service not found` →
     pipewire.service/wireplumber.service 均为 dead，只有 pipewire-pulse 跑着（且无 session bus）。
   * 加 `dbus-user-session,libspa-0.2-bluetooth,pulseaudio-utils` 重建 rootfs 并部署后：
     dbus.service / pipewire.service / pipewire-pulse.service / wireplumber.service 全 active；
     `wpctl status`：Device `sm4450-sky [alsa]`，Sink `sm4450-sky Wired headphones`（HiFi verb），
     Source `sm4450-sky Internal microphone`；
     `pactl list short cards` = `alsa_card.platform-sound`；
     sinks = `alsa_output.platform-sound.HiFi__Headphones__sink`；
     sources = `alsa_input.platform-sound.HiFi__Mic__source`。
   * `pactl set-card-profile 48 Speaker` → sink `alsa_output.platform-sound.Speaker__Speaker__sink`；
     `speaker-test -D pipewire -c 2 -r 48000 -t sine -f 440 -l 1` 正常，dmesg `AW87389 Music, SYSCTRL=0xd`，
     停止后 `AW87389 Off, SYSCTRL=0`；`arecord -D pipewire -d 3 ... /tmp/pw.wav` → 576044 字节 ✓。
   * 切回 `HiFi` → sink `HiFi__Headphones__sink`，`speaker-test -D pipewire` 正常 ✓。
   * 注意：`wpctl status` 在 SSH 里需 `XDG_RUNTIME_DIR=/run/user/1000` +
     `DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/1000/bus`（用户在 XFCE 终端里自带）。
5. **蓝牙 A2DP**：`libspa-0.2-bluetooth`、`pulseaudio-utils(pactl)` 已装；`bluetoothctl show` =
   `Powered: yes`（Controller FC:5B:8C:CD:10:A7，Name sky）；无 BT 耳机可测，待用户有耳机时按
   Codex 步骤 `scan/pair/trust/connect` + `pactl set-card-profile <bt card> a2dp-sink` 验证。
6. 残留：`wcd9370-codec ... Static channel mapping not specified` ×2（warning）；
   `RX_MACRO_AIF1` 播放开始时偶发 `Parity error detected`（不影响数据流）；`rtkit` 未装 →
   pipewire 日志有 "RTKit does not give us …"（回退非实时，无害）。

**部署/网络注意**：
* 部署新 rootfs 会丢掉运行期存的 WiFi 凭据（NetworkManager profile）；`deploy-rootfs-wifi.sh`
  在 swap 后把旧 rootfs `/etc/NetworkManager/system-connections/TP-Link_FD895G.nmconnection`
  复制回新 rootfs（chmod 600），重启后 wlan0 自动连上，**WiFi SSH root@192.168.1.186 免 USB 即可用**。
* `scp`/sftp 在该设备上不可用（会挂住）；用 `ssh ... 'cat > /tmp/f && sh /tmp/f' < 本地脚本`
  或 `cat 本地 | ssh ... 'cat > /tmp/f'` 传输文本脚本；`ssh ... "cat > f" < file` 的红向形式在
  PowerShell→wsl 组合下也别用，统一写 WSL 脚本文件执行。
* `wsl.exe ... bash -c '...$VAR...'` 里变量可能被 PowerShell/wsl 吞掉 → 复杂命令一律写成
  `out/tmp/*.sh` 再 `wsl bash file`。

**M11 状态**：内核 + 拓扑 + WCD9376 耳机/麦克风 + AW87389 喇叭 + UCM + PipeWire/WirePlumber 全部就绪；
剩用户听感确认（耳机 / 喇叭）、BT 耳机 A2DP 实测、桌面音量图标可选（`xfce4-pulseaudio-plugin`
未装，需加包触发一次 bootstrap）。

## 13. 进展记录（2026-12-27 12:0x–12:3x，喇叭静音定位 + Debian 直接重启 fastboot）

### 13.1 听感确认
* 3.5mm 耳机：HiFi profile 下 `speaker-test -D pipewire` 两段 440 Hz 都清晰、左右声道正常
  （音量略小但可接受）。
* 喇叭（Speaker profile）：用户听不到 → 排查（见下）。

### 13.2 喇叭静音的寄存器级排查
抓了 `rx_macro`（`/sys/kernel/debug/regmap/3200000.codec-rx_macro/registers`）与
`wcd937x`（`sdw:3:0:0217:010a:00:3-wcd937x_csr`）在 HiFi vs Speaker 播放时的寄存器
（`logs/round5-*-regs-*.txt`、`logs/20261227-1157-round5-regdump.txt`）：
* rx_macro INT2(AUX) 路径确认正常：`0x580`(INT2 PATH_CTL)=`0x24`（CLK_EN+48k、PGA 未静音）、
  `0x5c0`(INT2 DSM_CTL) bit0=1（DSM_CLK_EN）、`0x190`(INT2_1 MIX1 CFG0)=`0x65`（INP0=RX0/INP1=RX1）。
* wcd937x AUX 链路也已上电：`0x3008`=0xcf（ANA_RX_SUPPLIES）、`0x3128`=0x90（AUX_AUXPA bit7+bit4）、
  `0x3408`=0x07、`0x3409`=0xfc、`0x344f`=0x01、`0x3467`=0x07。
* **发现**：`0x30b4`（`WCD937X_RX_PA_AUX_IN_CONN`）= 0x00 —— 对比主线 `wcd938x-sdw.c` /
  `wcd939x-sdw.c` 该寄存器默认值是 **0x01**，而 `wcd937x-sdw.c` 默认 0x00 且 `wcd937x.c`
  从不写它 → AUX PA 输入没连上 → 静音。
* 顺带发现/修复：插着 3.5mm 耳机时 RX SoundWire slave（无 regmap）会发中断，
  `wcd_interrupt_callback()` 没判空 → `regmap_read(NULL,...)` NULL deref（`0x1f4`）
  + SoundWire IRQ 线程崩、PipeWire 卡 D 状态（`logs/20261227-1202…1204`）。

### 13.3 新增内核补丁（operator 直接在设备上验证用，后续 Codex 可整理）
* `0012-ASoC-wcd937x-connect-AUX-PA-input.patch`：`wcd937x_codec_aux_dac_event`
  PRE_PMU 写 `WCD937X_RX_PA_AUX_IN_CONN` bit0=1，POST_PMD 清 0（对齐 WCD938x/WCD939x 默认值）。
* `0013-ASoC-wcd-sdw-skip-interrupt-read-without-regmap.patch`：`wcd-common.c`
  `wcd_interrupt_callback()` 对 `regmap == NULL` 的 slave（wcd937x RX）提前返回
  `IRQ_HANDLED`，避免 NULL deref（`wcd_update_status()` 早已有同样判空）。
* 重测（0012+0013，`logs/20261227-1208-round5-patch12-test.txt`）：播放时 `0x30b4`=**0x01** ✓、
  无 crash、speaker-test 正常、`AW87389 Music SYSCTRL=0xd` → `Off`。**喇叭是否出声待用户再听确认。**
* 若仍无声，下一步看 AW87389 侧（芯片已进 Music、SYSCTRL=0xd；可试 ACF 里其它 profile 或
  aux 模拟输入链路/音量）与 wcd937x AUX 输出级（`LO Switch` 等）。

### 13.4 Debian 直接重启进 fastboot（已可用）
* 详细研究与结论见 `docs/reboot-fastboot.md`：BCB `bootonce-bootloader` 在这台 ABL 上无效；
  实际机制是 **PMK8350 SDAM reboot-reason nvmem（`0x48`, bits<1 7>, 0x02=fastboot）**。
  主线 DT（`pmk8350.dtsi`）已带 `/reboot-mode` + `reboot_reason` cell，
  只要 `CONFIG_NVMEM_REBOOT_MODE=y` + `CONFIG_NVMEM_SPMI_SDAM=y`（已在 `build-sky.sh` 里
  `--enable` 并 verify），用户态 `systemctl --reboot-argument=bootloader reboot` 即可。
* 新增 `rootfs/debian/usr/local/sbin/sky-reboot-fastboot`（unbind touch + blank fb + sync +
  `systemctl --reboot-argument=bootloader reboot`），设备上已安装；两次实测：
  `systemctl --reboot-argument=bootloader reboot` 与 `sky-reboot-fastboot` 都把设备直接送进
  fastboot（`fastboot devices` 显示 `fca0f6c74737 fastboot`），`fastboot boot` 后 cell 读回 0x00
  （ABL 已清），普通重启仍回 Android。
* 备注：手机屏幕在关机/无 X 时会被 fbcon 内核日志刷屏（cmdline `loglevel=7 ignore_loglevel`，
  wlan 每 6 s 一条 `hdd_is_rcpi_applicable ... bssid connected`），属噪声。

## 14. 进展记录（2026-12-27 12:3x，喇叭只有 pop 无声 → 交 Codex 第六轮）

* 0012（`RX_PA_AUX_IN_CONN` bit0）+ 0013（`wcd_interrupt_callback` regmap NULL 判空）已编入并上机
  （Image 12:20，含 `CONFIG_NVMEM_REBOOT_MODE=y`、`CONFIG_NVMEM_SPMI_SDAM=y`）。
* 耳机（HiFi）听感确认 OK；喇叭在 Speaker profile 下（`speaker-test -D pipewire` 440/880 Hz）：
  **只有开播/停播两次爆音，无音调**。已试：CLS_H_LOHIFI+LOHIFI、LO Switch off、RX2 输入路线
  （最后一次 test 被 xrun -4 打断，无效）、`CLSH PA`/`DSD` switches 全 off（Speaker 基线）。
* 抓到的状态：
  - rx_macro INT2(AUX)：`0x190`=0x65（INP0=RX0/INP1=RX1）、`0x580`=0x24（CLK_EN、未静音）、`0x5c0`=1
    （DSM_CLK_EN）、`0x594`=0xdc（RX2 音量 -36 dB）；
  - wcd937x：`0x30b4`=0x01、`0x3008`=0xcf、`0x3128`=0x90、`0x3408`=0x07、`0x3409`=0x6c、`0x344f`=0x01、
    `0x3467`=0x07；DAPM：IN3_AUX/RX3/RDAC4/AUX_RDAC/AUX PGA/AUX 等全 On；SWR port 开关：LO=on 其余 off，
    播放时无 `no active RX ports` 警告（LO 端口算 active）；
  - AW87389：`Music SYSCTRL=0xd` ↔ `Off SYSCTRL=0` 正常，ACF Music 22 对寄存器核对无误。
* 上游较新补丁 **"ASoC: codecs: wcd937x: fix AUX PA sequencing and mixer controls"**
  （Ajay Kumar Nandam，2026-04-20，mainline `74c876bfd71b`）确认已在 7.3 树里
  （aux_dac_event 写 AUX_AUXPA bit4、enable_aux_pa 写 ANA_RX_SUPPLIES bit6/7、CLSH PA/DSD_L/DSD_R switches 存在）。
* `docs/audio-handoff/NEXT-PROMPT-codex.md` 已重写为第六轮（M11-07）：让 Codex 分析 WCD937x AUX/LO 通路
  （模拟 IN3_AUX→RX3→RDAC4 vs SoundWire LO port 数字路径、`RX_AUX_SW_CTL`/`AUX_INT_*`/AUX gain 寄存器、
  `CLSH PA`/`DSD` switches 的作用）与 AW87389 输入静音原因，并给出可验证的 amixer/补丁步骤。
  状态收集日志：`logs/20261227-speaker-status-collect.txt`、`logs/20261227-1235-speaker-switch-state.txt`、
  `logs/20261227-1231-speaker-retest.txt`、`logs/20261227-1233-speaker-exp2.txt`。

## 15. 进展记录（2026-12-27 13:0x，Codex 第六轮 0014 上机验收 — 喇叭出声 🎉）

已并入 Codex 第六轮产物并上机：
* `kernel/patches-build/extra/0014-ASoC-sky-clock-RX2-DSM-and-sequence-speaker.patch`：
  - `lpass-rx-macro.c`：2.5+ 版本 `rxn_reg_stride2 = 0xc`（RX2 的 SEC4..6 在 SEC3 与 SEC7 之间，
    **DSM_CTL 实际在 0x5cc、SEC7 在 0x5c0**，之前 DSM 时钟写到 0x5c0 被写错位置）；
    `rx_macro_config_classh()` INTERP_AUX 分支改用 `snd_soc_component_write_field`（参数错位修正）；
  - `drivers/soundwire/qcom.c` + `stream.c`：固定宽度端口（`p_params->bps == 0`）不写 BLOCKCTRL1；
  - `sky-aw87389.c`：开 Music 前 4 ms、之后 2 ms、Off 后 4 ms 延时（AUX 稳定 / 消除 pop），
    新增只读 sysfs `/sys/bus/i2c/devices/1-0058/speaker_regs`（持锁快照，便于核对写入）。
* `dts/sm4450-xiaomi-sky.dts`：`swr_rx` 的 `qcom,ports-sinterval` 第 4 项（DP4 = LO/AUX）
  0x03 → 0x07（48 kHz 帧每 8 slot），配合 bps=0 的固定宽度处理。
* `rootfs/.../Speaker.conf`：verb 里先把 `RX_RX2 Digital Volume` 压到 0（探测/PCM 打开时不漏音），
  Speaker device Enable 时再设 48 并 arm PA；Disable 时先 0、`usleep 5000` 再关 AW87389；
  同时选 `CLSH PA Switch=1` + `LO Switch=1`。
* `tools/m11-audio-mix.sh`：`speaker` 加 `CLSH PA Switch`、新增 `speaker-lo` 对照模式、`status` 增加
  rx_macro/wcd937x 关键寄存器 + `speaker_regs` 打印。

上机实测（`logs/20261227-1302-round6-speaker-test.txt`）：
* 播放中 rx_macro：`0x580`=0x24、`0x584`=0x18、`0x594`=0xdc、`0x5c0`=0x02（SEC7）、**`0x5cc`=0x01（DSM_CLK_EN）**；
  wcd937x：`0x30b4`=0x01、`0x3128`=0x90、`0x3008`=0xcf 等；`speaker_regs` 读回与 ACF Music 22 对完全一致
  （`01=0d`、`61=bb … 69=dd`、`70=80`）；dmesg `AW87389 Music, SYSCTRL=0xd`，无 Parity/无 `no active RX ports`。
* **用户听感确认：喇叭出声（04:02:29 440 Hz / 04:02:37 880 Hz），且没有爆音** ✅。
* 另外 `sky-reboot-fastboot` 流程也顺带复验：Debian → fastboot → `fastboot boot` 新镜像正常
  （这次 systemd 关机等待约 100 s，重启后 WiFi 也自动连回）。

**M11 结论**：耳机（HPH）✅ 出声清晰、喇叭（AW87389 + WCD937x AUX）✅ 出声无 pop、AMIC1 采集 ✅、
UCM HiFi/Speaker + PipeWire/WirePlumber ✅、BT A2DP 插件就绪（待耳机实测）。
