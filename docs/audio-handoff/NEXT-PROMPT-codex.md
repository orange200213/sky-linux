# 给 Codex 的任务书 — M11-03（第二轮：自建 sm4450-sky 拓扑 + PRM vote 时钟）

> 粘贴整段给 Codex。上一轮（M11-02）的补丁/DTS 已由 operator 应用并上机，结果见
> `docs/audio-handoff/logs/20261226-2305-phase0-kernel.txt` 与
> `docs/audio-handoff/logs/20261226-2308-phase1-*.txt`。

---

## 背景 / 第一轮上机结果

已应用并生效：内核音频配置（`SOUND/SND_SND_SOC/QCOM_APR/SOUNDWIRE_QCOM/`
`SND_SOC_SC8280XP/SND_SOC_WCD937X_SDW/LPASS_{RX,TX,VA}_MACRO/PINCTRL_SM8450_LPASS_LPI`
全 `=y`）、你的 `0005-ASoC-qcom-sc8280xp-add-sm4450-sndcard.patch`（`sm4450_priv_data`
`.driver_name="sm4450"` + `qcom,sm4450-sndcard`）、`dts/sm4450-xiaomi-sky.dts` 的
`sound` 节点与时钟修正。

实测（uptime 37 s，`docs/audio-handoff/logs/...phase0...`）：

1. ✅ ADSP 起、`PDR: msm/adsp/audio_pd` 收到；`gprsvc:service:2:1`(q6apm)/`2:2`(q6prm) probe；
   SoundWire `3210000.soundwire`/`33b0000.soundwire` probe；WCD9370 SDW slave 枚举绑定：
   `wcd937x_codec audio-codec: bound sdw:2:0:0217:010a:00:4`、`sdw:3:0:0217:010a:00:3`；
   regulators `vreg_l20b_1p7=1.8V`、`vreg_l21b_1p8=1.8V` 已开。
2. ❌ 首次 probe：`qcom-apm ... tplg firmware loading qcom/sm4450/Xiaomi Redmi 12 5G-tplg.bin failed -2`
   → `snd-sc8280xp sound: ASoC: failed to instantiate card -2`（**缺 AudioReach 拓扑文件**）。
3. operator 临时把上游参考拓扑 `audio-topology/qcm6490/QCM6490-IDP-tplg.bin`（本仓库
   `audio-topology/` 已拷入上游 linux-msm/audioreach-topology 快照 commit
   `592149f12d1606ba905f4a70dfa4d436c3aac160`）拷成
   `/lib/firmware/qcom/sm4450/Xiaomi Redmi 12 5G-tplg.bin`，再
   `echo sound > /sys/bus/platform/drivers/snd-sc8280xp/bind`：
   - ✅ 声卡注册：`card 0 [X5G]: sm4450 - Xiaomi Redmi 12 5G`；
     PCM：`MultiMedia1 Playback`(dev0)、`MultiMedia2 Capture`(dev1)、
     `MultiMedia3 Playback`(dev2)、`MultiMedia4 Capture`(dev3)；
     `input: Xiaomi Redmi 12 5G Headset Jack` (card0/input2)；
     `amixer -c0 scontrols` 有 WCD937x 控件（`HPHL/HPHR/EAR_PA/ADC1-3/DMIC0-5/...`）；
   - ❌ 所有 PCM 打不开：`speaker-test -D hw:0,0` → `Playback open error: -22`；
     `aplay -D hw:0,2`、`arecord -D hw:0,1`、`arecord -D hw:0,3` 全部
     `audio open error: Invalid argument`；dmesg 只有
     `MultiMedia1 Playback: ASoC: no backend DAIs enabled for MultiMedia1 Playback,
     possibly missing ALSA mixer-based routing or UCM profile`。
   - 原因（见 §参考）参考拓扑里 `MultiMedia1 Playback`(stream0) 路由到 **WSA_CODEC_DMA_RX_0**
     （WSA 音箱后端，本机没有），`MultiMedia3 Playback`→`RX_CODEC_DMA_RX_0`（WCD），
     `MultiMedia2 Capture`→`VA_CODEC_DMA_TX_0`、`MultiMedia4 Capture`→`TX_CODEC_DMA_TX_3`。
4. ❌ 每次宏/声卡 pm_runtime 使能时钟时报：
   `qcom-prm gprsvc:service:2:2: DSP returned error[100100f] 1` ×4 →
   `va_macro/tx_macro/rx_macro/lpass-lpi-pinctrl: __pm_clk_enable: failed to enable clk ..., error -22`。
   已解码：`0x0100100F = PRM_CMD_REQUEST_HW_RSC`（`q6prm.c`），`status 1 = ADSP_EFAILED`
   → **ADSP 拒绝了 `q6prm_vote_lpass_core_hw()`（`LPASS_HW_MACRO_VOTE` /
   `LPASS_HW_DCODEC_VOTE` 的 vote 请求；`q6prm-clocks.c` 里 `Q6DSP_VOTE_CLK(...,
   Q6PRM_HW_CORE_ID_LPASS/DCODEC)`）**。
5. 其他：
   - `qcom-apm gprsvc:service:2:1: CMD timeout for [1001021] opcode`（= `APM_CMD_GET_SPF_STATE`，
     开机一次，5 s timeout；之后 tplg 加载/声卡注册仍成功）；
   - `va_macro 33f0000.codec: supply vdd-micb not found, using dummy regulator`；
   - `qcom-soundwire 3210000.soundwire: din-ports (0) mismatch with controller (1)`、
     `dout-ports (5) mismatch with controller (6)`；
     `qcom-soundwire 33b0000.soundwire: din-ports (3) mismatch with controller (4)`；
   - `wcd9370-codec sdw:...: Static channel mapping not specified using device channel maps`（×2）；
   - `ALSA: Control name 'stream0.vol_ctrl0 MultiMedia1 Playback Volume' truncated...`。

## 本轮目标

1. **自建 `sm4450-sky` 拓扑**（m4 源 → `-tplg.bin`），让 WCD9370 RX（HPHL/HPHR 耳机）播放、
   WCD9370 TX（麦克风）采集、VA 采集可用，不再用含 WSA 的 qcm6490-idp 拓扑。
2. **解决 ADSP 拒绝 `PRM_CMD_REQUEST_HW_RSC`（0x0100100F，ADSP_EFAILED）** 造成的 LPASS vote
   时钟 -22（否则 stream 启动/runtime PM 仍会失败）。
3. 清理 DT 告警/命名：`vdd-micb-supply`、soundwire din/dout-ports、`model` 与 tplg 文件名。

## 可改文件与交付

### A. 拓扑（`audio-topology/`，已在仓库里，本机可 `cmake -B build && cmake --build build`）
- 参考：`audio-topology/qcm6490/QCM6490-IDP.m4`（85 行，结构：
  `STREAM_SG_PCM_ADD(..., FRONTEND_DAI_MULTIMEDIA1, ...)` 播放/捕获流、
  `DEVICE_SG_ADD(...WSA_CODEC_DMA_RX_0...)`/`RX_CODEC_DMA_RX_0`/`TX_CODEC_DMA_TX_3` 设备子图、
  `STREAM_DEVICE_PLAYBACK_MIXER/ROUTE(...)` 等），辅助宏在 `audioreach/`、`util/`。
- 新增 `sm4450/sm4450-sky.m4`（或放 `qcm6490/` 亦可，说明里写清），并在 `CMakeLists.txt`
  的 `TPLGS` 列表加目标，输出文件建议 `qcom/sm4450/sm4450-sky-tplg.bin`。
- 要求：
  - 去掉 WSA 设备子图/流；`MultiMedia1 Playback`(stream0) → `RX_CODEC_DMA_RX_0`（WCD playback，
    `WCD Playback` dai-link）；`MultiMedia2 Capture`(stream1) → `TX_CODEC_DMA_TX_3`
    （`WCD Capture`）；VA capture（`VA_CODEC_DMA_TX_0` / `VA Capture`）保留；
  - stream/DAPM widget 与 DTS `sound` 节点的 dai-link `link-name` 对应关系写清楚；
  - 如 `alsatplg` 编译有 "undefined sink/source widget" 告警，请确认是否可忽略/如何修；
  - 输出文件名与 DTS `model` 的关系（kernel：`qcom/<driver_name>/<card->name>-tplg.bin`，
    `driver_name="sm4450"`，`card->name` = `sound` 节点 `model`）。

### B. `dts/sm4450-xiaomi-sky.dts`（unified diff）
- `sound` 节点：`model = "sm4450-sky"`（去空格；与 tplg 文件名一致，tplg 应为
  `qcom/sm4450/sm4450-sky-tplg.bin`）。
- `lpass_vamacro`（约 line 2282）：补缺失的 supply（按
  `Documentation/devicetree/bindings/sound/qcom,lpass-va-macro.yaml`，参考 upstream dts
  的 `vdd-micb-supply` 写法；用哪个 rail 请说明依据，如无强依据可用 `vreg_l21b_1p8` 1.8V 或
  说明先占位）。
- `swr_rx: soundwire@3210000`：`qcom,din-ports = <1>; qcom,dout-ports = <6>;`；
  `swr_tx: soundwire@33b0000`：`qcom,din-ports = <4>; qcom,dout-ports = <0>;`
  （对齐 controller 读数，消除 mismatch 警告）。
- 可选：WCD937x `qcom,rx-port-mapping`/`qcom,tx-port-mapping`（静态通道映射告警，按
  `qcom,wcd937x-sdw.yaml`）。

### C. 内核补丁（如需要 → `kernel/patches-build/extra/0006-<slug>.patch`，unified diff）
- 针对 `PRM_CMD_REQUEST_HW_RSC` 被 ADSP 拒绝（`status=1 ADSP_EFAILED`）：
  分析 `sound/soc/qcom/qdsp6/q6prm.c`（`q6prm_vote_lpass_core_hw()` /
  `q6prm_set_hw_core_req()` / `PRM_CMD_REQUEST_HW_RSC=0x0100100F`）、`q6prm-clocks.c`
  （`Q6DSP_VOTE_CLK(LPASS_HW_MACRO_VOTE, Q6PRM_HW_CORE_ID_LPASS, ...)`、
  `LPASS_HW_DCODEC_VOTE → Q6PRM_HW_CORE_ID_DCODEC`）、`q6dsp-lpass-clocks.c`
  （`clk_vote_q6dsp_block`）。可选方向（选一，说明依据/风险）：
  (a) 在 q6prm 层对该错误降级为 warning 并让 clock prepare 继续成功（避免 runtime PM 被 -22
      挡住；注明音频时钟实际由 macro/mclk 时钟与 DSP 图管理）；
  (b) 依据固件实际支持的 hw_block_id / 命令（可参考 vendor DT 与 ADSP 版本）改 ID；
  (c) 改 DTS 时钟（避开 vote clock，换其它 clock 源）。
- 若判断 `APM_CMD_GET_SPF_STATE`（0x01001021）5 s 超时也有影响，请一并分析
  （`audioreach.c` `audioreach_...` wait 5s；`q6apm.c` probe）。
- tplg 的安装路径/命令由 operator 做：请在说明里给出 **构建命令** 与 **文件最终路径**。

## 约束

- 只输出：`audio-topology/` 相关新增/修改（m4 + CMakeLists）、`dts/sm4450-xiaomi-sky.dts` 的
  diff、必要的 `0006-*.patch`（unified diff，`--- a/...` `+++ b/...`）、以及简短说明
  （依据/风险/不确定点）。
- 不改无关代码；不引入新 config 依赖（需要就列出来）。
- 拓扑以 `audio-topology/qcm6490/QCM6490-IDP.m4` 为蓝本，保持与内核 7.3 的
  `snd_ar_tokens.h` / `topology.c` 兼容（本机 `alsatplg` 1.2.14 可编译通过）。

## 验收（operator 会在设备上跑）

1. `cmake -B build && cmake --build build` 产出 `qcom/sm4450/sm4450-sky-tplg.bin`（或你指定的名字）；
   内核/DT 增量编译通过。
2. 启动后 dmesg：无 `tplg ... failed -2`；无（或已按说明降级）`DSP returned error[100100f]`；
   声卡注册、PCM 列表出现。
3. `speaker-test -D hw:0,0 -c2 -t sine`（或按 tplg 的 PCM 编号）**不再 -22**；
   `arecord -D hw:0,1 ...` 能开始录音；若失败，operator 会回传新日志。
4. 3.5mm 耳机插入后 `amixer`/`Headset Jack` 状态变化能被记录（无耳机时只验证通路不报错）。

## 回传格式

```
=== 文件 1：audio-topology/...（新增 m4 + CMakeLists diff）===
...
=== 文件 2：dts/sm4450-xiaomi-sky.dts diff ===
...
=== 文件 3（如需）：kernel/patches-build/extra/0006-*.patch ===
...
--- 说明 ---
- 改动依据 / 风险 / 不确定点
- tplg 构建命令 & 预期输出路径
```
