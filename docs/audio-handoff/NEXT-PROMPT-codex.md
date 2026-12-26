# 给 Codex 的任务书 — M11-02（第一轮编码）

> 粘贴下面整段给 Codex。背景资料在 `docs/audio-handoff/HANDOFF.md`（尤其 §1–§4）。
> 本轮交付：2 个补丁（一个内核补丁 + 一份 `dts/sm4450-xiaomi-sky.dts` 的 diff）。

---

## 目标

在 mainline 7.3（ROCKNIX SM4450 基础）上让小米 Redmi 12 5G（`sky`，SM4450）的
**WCD9370 codec + LPASS rx/tx/va macro + SoundWire（RX/TX）** 声卡能够 probe 出来
（先不要求出声；目标是 `sound` 节点 + machine compatible 生效、`aplay -l` 列出
"WCD Playback" / "WCD Capture" / "VA Capture" PCM）。

## 背景（只给必要事实）

* 内核版本：Linux 7.3.0-sky（源码树不在你这边，需要摘录的都在下面）。
* 已有 DTS 文件（仓库内，可直接编辑）`dts/sm4450-xiaomi-sky.dts`，已经包含：
  * `remoteproc_adsp: remoteproc@3000000`（line 695）→ `glink-edge` → `gpr` →
    `q6apm: service@1`（子节点 `q6apmdai` = `qcom,q6apm-dais`、`q6apmbedai` =
    `qcom,q6apm-lpass-dais`）与 `q6prm: service@2`（+ `q6prmcc` = `qcom,q6prm-lpass-clocks`）；
  * `lpass_tlmm: pinctrl@3440000`（line 2162，`compatible = "qcom,sm8450-lpass-lpi-pinctrl"`）；
  * `lpass_rxmacro: codec@3200000`（line 2174，`qcom,sc8280xp-lpass-rx-macro`）；
  * `swr_rx: soundwire@3210000`（line 2192，`qcom,soundwire-v1.7.0`，`wcd937x_rx: codec@0,4`
    `compatible = "sdw20217010a00"`，`qcom,rx-port-mapping = <1 2 3 4 5>`）；
  * `lpass_txmacro: codec@3220000`（line 2227，`qcom,sc8280xp-lpass-tx-macro`）；
  * `swr_tx: soundwire@33b0000`（line 2245，`qcom,soundwire-v1.7.0`，`wcd937x_tx: codec@0,3`
    `sdw20217010a00`，`qcom,tx-port-mapping = <1 1 2 3>`）；
  * `lpass_vamacro: codec@33f0000`（line 2282，`qcom,sc8280xp-lpass-va-macro`）；
  * `&lpass_tlmm` 下 pinctrl 状态 `lpi_i2s2_default`/`rx_swr_active`/`tx_swr_active`
    （lines 2300–2375）；
  * `wcd937x: audio-codec`（line 2379，`compatible = "qcom,wcd9370-codec"`，reset-gpios =
    `<&tlmm 96 GPIO_ACTIVE_LOW>`，supplies `vdd-buck`=`vreg_l20b_1p7`、`vdd-rxtx`/
    `vdd-px`=`vreg_l21b_1p8`、`vdd-mic-bias`=`vph_pwr`，micbias 1.8V，`qcom,rx-device =
    <&wcd937x_rx>`、`qcom,tx-device = <&wcd937x_tx>`，MBHC 阈值，`#sound-dai-cells = <1>`）；
  * `i2c1: i2c@984000`（line 1956）。
* 当前 DTS **没有** `sound` 节点，也**没有** AW87xxx PA 节点（本轮不用管 PA）。
* 上游同款模板（`qcm6490-idp.dts`，WCD9370 + rx/tx/va macro + swr0/swr1 + q6apm）的
  `&sound` / `&swr0` / `&swr1` 结构与 `audio-routing` 见 HANDOFF.md §4.2；宏
  `RX_CODEC_DMA_RX_0`/`TX_CODEC_DMA_TX_3`/`VA_CODEC_DMA_TX_0` 在
  `<dt-bindings/sound/qcom,q6dsp-lpass-ports.h>`（DTS 已有该 include）。
* 主线 machine 驱动 `sound/soc/qcom/sc8280xp.c`：`qcom_snd_parse_of()` 解析 `sound` 节点
  （`model` + 子节点 `*-dai-link { link-name; codec { sound-dai = ... }; cpu { sound-dai = ... };
  platform { sound-dai = ... }; }`）；其 `snd_sc8280xp_dt_match[]` 现有条目包括
  `{ .compatible = "qcom,qcm6490-idp-sndcard", .data = &qcm6490_priv_data }`、
  `{ .compatible = "qcom,sc8280xp-sndcard", .data = &sc8280xp_priv_data }` 等，**没有
  sm4450**。`qcm6490_priv_data` = `{ .driver_name = "qcm6490",
  .dapm_widgets = sc8280xp_dapm_widgets, .num_dapm_widgets = ARRAY_SIZE(...), .wcd_jack = true }`。
* 主线驱动兼容（已存在，无需新写）：`qcom,wcd9370-codec`（`wcd937x.c` + SDW `wcd937x-sdw.c`
  `SDW_SLAVE_ENTRY(0x0217, 0x10a)`）、`qcom,sc8280xp-lpass-{rx,tx,va}-macro`、
  `qcom,soundwire-v1.7.0`（`drivers/soundwire/qcom.c`）、`qcom,q6apm*`/`q6prm*`。

## 要改的文件

1. **内核补丁** → 输出文件
   `kernel/patches-build/extra/0005-ASoC-qcom-sc8280xp-add-sm4450-sndcard.patch`
   - 修改 `sound/soc/qcom/sc8280xp.c`：
     * 在 `snd_sc8280xp_dt_match[]` 增加 `{ .compatible = "qcom,sm4450-sndcard",
       .data = &qcm6490_priv_data },`（或新增 `sm4450_priv_data` 照抄 `qcm6490_priv_data`
       仅改 `.driver_name = "sm4450"`，二选一，说明理由）。
     * 不要改其他逻辑。
   - 补丁必须是标准 unified diff（`--- a/sound/soc/qcom/sc8280xp.c` /
     `+++ b/sound/soc/qcom/sc8280xp.c`，带 `Subject:` 头，`Signed-off-by:` 可留空由 operator 补）。
2. **DTS 修改** → 直接给出 `dts/sm4450-xiaomi-sky.dts` 的 unified diff：
   - 在根节点下添加 `sound` 节点（`compatible = "qcom,sm4450-sndcard"`，`model =
     "Xiaomi Redmi 12 5G"`，`audio-routing`，三个 dai-link：WCD Playback / WCD Capture /
     VA Capture；具体见 HANDOFF.md §3.2，label 用本 DTS 已有的 `wcd937x`、`swr_rx`、
     `swr_tx`、`lpass_rxmacro`、`lpass_txmacro`、`lpass_vamacro`、`q6apmbedai`、`q6apm`）。
   - 修正 `lpass_tlmm`（line 2162）：`clocks` 加一项并用 `clock-names = "core","audio"`
     （`LPASS_HW_MACRO_VOTE` + `LPASS_HW_DCODEC_VOTE`），对齐
     `Documentation/devicetree/bindings/pinctrl/qcom,sm8450-lpass-lpi-pinctrl.yaml`。
   - 修正 `lpass_rxmacro`/`lpass_txmacro`（lines 2174/2227）：第 3 个时钟 `macro` 用
     `LPASS_HW_MACRO_VOTE`，第 4 个 `dcodec` 用 `LPASS_HW_DCODEC_VOTE`（保持
     `clock-names = "mclk","npl","macro","dcodec","fsgen"`）。
   - 修正 `lpass_vamacro`（line 2282）：`mclk` 用 `LPASS_CLK_ID_VA_CORE_MCLK`，`macro` 用
     `LPASS_HW_MACRO_VOTE`，`dcodec` 用 `LPASS_HW_DCODEC_VOTE`，`clock-names` 按主线
     `qcom,lpass-va-macro.yaml` 调整（`mclk,macro,dcodec`，如仍需 `npl` 说明依据）。
   - 不要动其他节点/属性；不要改 swr/wcd 节点（已对齐上游）。

## 约束

* 只输出上述两个 diff（外加简短说明 + 自查清单）；不改无关代码；不引入新的内核 config
  依赖（需要新 config 就在说明里列出来，由 operator 加）。
* 不要删除/重排现有节点；DTS diff 用统一 `@@` 上下文（3 行）即可，operator 用 `git apply`
  或 `patch -p1` 应用。
* 如果你认为某个时钟/属性写法与主线绑定（yaml）不符，请在说明里列出依据（绑定文件名）。

## 验收标准（operator 在设备上查）

1. 内核编译通过（无新 warning/error）。
2. 启动后 `dmesg` 出现 `q6apm`/`q6prm`/`lpass_rxmacro`/`lpass_txmacro`/`lpass_vamacro`/
   `swr_rx`/`swr_tx`/`wcd937x` 相关 probe 成功日志（或指出具体失败点）。
3. `/proc/asound/cards` 出现声卡；`aplay -l` 列出 "WCD Playback"、"WCD Capture"、
   "VA Capture" 对应的 PCM 设备。
4. 如果失败，请根据 operator 回传的 `dmesg` 进行下一轮修复。

## 回传格式

```
Subject: [PATCH] ...
--- a/...
+++ b/...
...
--- 说明 ---
- 改动点 1：...
- 改动点 2：...
- 自查：编译/绑定/风险
```
