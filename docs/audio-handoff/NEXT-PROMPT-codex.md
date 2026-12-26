# 给 Codex 的任务书 — M11-04（第三轮：PCM 能打开但无数据流、写/读超时 -EIO）

> 第二轮（M11-02）的产物已由 operator 编译、上机并测过；日志见
> `docs/audio-handoff/logs/20261226-2328-round2-test.txt`、
> `...-2330-round2-mixer-test.txt`、`...-2331-round2-mixer-test2.txt`。

---

## 第二轮实测结果（事实）

已应用并生效：
* 你的 `0006-ASoC-qcom-q6prm-handle-sky-core-vote-failure.patch`：开机与流启动时只有
  `qcom-prm gprsvc:service:2:2: sky: core 1 vote rejected (status 1), continuing`（一次），
  不再有 `DSP returned error[100100f]` / `__pm_clk_enable ... -22`。
* 你的 DTS 修改：`model = "sm4450-sky"`、`lpass_vamacro` 加了
  `vdd-micb-supply = <&vreg_l21b_1p8>`、`swr_rx`/`swr_tx` 的 `din/dout-ports` 与
  `ports-*` 数组（并改用 `qcom,ports-sinterval` u16）。上机后 SoundWire `din/dout-ports`
  mismatch 与 `va_macro: supply vdd-micb not found` 警告消失；仍剩
  `wcd9370-codec ... Static channel mapping not specified using device channel maps` ×2（warning）。
* 你的拓扑 `audio-topology/sm4450/sm4450-sky.m4` + CMakeLists 目标：operator 用
  `cmake -B build && cmake --build build --target topology_sm4450-sky` 编译出
  `build/qcom/sm4450/sm4450-sky-tplg.bin`（16 KB；3 条
  `ALSA lib dapm.c ... undefined sink/source widget/stream 'RX_CODEC_DMA_RX_0 Playback' /`
  `'TX_CODEC_DMA_TX_3 Capture' / 'VA_CODEC_DMA_TX_0 Capture'` —— 与上游 QCM6490-IDP
  编译时完全同样的告警，判定无害）；已装进 rootfs
  `/lib/firmware/qcom/sm4450/sm4450-sky-tplg.bin`。

上机（新内核+DTS+rootfs，开机 36 s 检查）：
* **声卡注册成功**：`card 0 [sm4450sky]: sm4450 - sm4450-sky`；
  PCM：`00-00 MultiMedia1 Playback`、`00-01 MultiMedia2 Capture`、`00-02 MultiMedia3 Capture`；
  `amixer -c0 scontrols` 共 **199** 个控件（WCD937x：HPHL/HPHR/EAR_PA/ADC/DMIC…；
  拓扑：`RX_CODEC_DMA_RX_0 Audio Mixer MultiMedia1`、`MultiMedia2 Mixer TX_CODEC_DMA_TX_3`、
  `MultiMedia3 Mixer VA_CODEC_DMA_TX_0`、`stream0.vol_ctrl0 MultiMedia1 Playback Volu` 等）。
* **必须先用 mixer kcontrol 接通 FE→BE DAPM 路由**，否则 open 报 -22
  （`MultiMedia1 Playback: ASoC: no backend DAIs enabled...`）。operator 手动执行：
  ```
  amixer -c0 cset name='RX_CODEC_DMA_RX_0 Audio Mixer MultiMedia1' 1
  amixer -c0 cset name='MultiMedia2 Mixer TX_CODEC_DMA_TX_3' 1
  amixer -c0 cset name='MultiMedia3 Mixer VA_CODEC_DMA_TX_0' 1
  ```
  之后：
  * `speaker-test -D hw:0,0 -c 2 -t sine -f 440 -l 1`：
    PCM **open / hw_params / prepare 成功**（`was set period_size = 12000`、`buffer_size = 48000`、
    打印 `0 - Front Left`），随后 `Write error: -5, Input/output error` +
    `xrun_recovery failed: -5` + `Transfer failed: Input/output error`。
  * `arecord -D hw:0,1 -d 2 -f S16_LE -r 48000 -c 2 /tmp/rec-tx.wav`：
    能开始（打印 `Recording WAVE ...`）→ `arecord: pcm_read:2272: read error: Input/output error`，
    文件只有 44 字节 wav 头；`arecord -D hw:0,2 -c 4`（VA）同样结果。
  * 这些操作后 dmesg **没有任何新音频错误行**（没有 `DSP returned error`、没有
    `Error (...) Processing 0x... cmd`、没有 soundwire `err read underflow`/`err write overflow`），
    仅有流启动时一次的 `sky: core 1 vote rejected (status 1), continuing`。
* **`-EIO` 来源已定位**：`sound/core/pcm_lib.c:2017-2027`
  （`snd_pcm_lib_write1()` 等待循环 `if (!tout) { pcm_dbg("%s timeout (DMA or IRQ trouble?)"); err = -EIO; }`）
  → **PCM 已打开并 prepare，但没有任何 period/position 更新（DSP 没在消费/填充 buffer，
  或 stream 没真正跑起来）**，等超时后返回 -EIO。因为本内核没开 `CONFIG_DYNAMIC_DEBUG`，
  `pcm_dbg` 那句不会出现在 dmesg。
* 其它：`qcom-apm gprsvc:service:2:1: CMD timeout for [1001021] opcode`
  （`APM_CMD_GET_SPF_STATE`，5 s 超时，每次开机一次；之后 tplg 加载/卡注册正常）；
  `rx_macro 3200000.codec: Driver needs fixing: Unsorted reg_defaults, sorting the copy`（无害）；
  `amixer sset HPHL_RDAC 1` 报 `Invalid command!`（`sget HPHL_RDAC` 可读、pswitch 状态
  `Playback [off]`；HPHL/HPHR 是 volume+pswitch 且 Playback [off]）。

## 本轮目标

让 PCM **真正有数据流**（playback position 前进/播完无 -EIO，capture 能读到 >44 字节数据），
并在此过程中把 PRM core vote 被拒（core 1）与 `APM_CMD_GET_SPF_STATE` 超时搞清楚。

## 建议分析路径

1. **为什么 graph 没跑**（重点）：
   * `sound/soc/qcom/qdsp6/q6apm-dai.c`：`q6apm_dai_open()` → `q6apm_graph_open()`；
     `q6apm_dai_prepare()` → `q6apm_graph_prepare()` / `q6apm_graph_start()`（看 prepare 后半段）；
     `q6apm_dai_trigger()`（START 只 `break`，不启动 graph）；`q6apm_dai_pointer()` /
     `q6apm_dai_ack()` / event_handler（DSP 事件是否到达、buffer 地址匹配 `WR BUFF Unexpected addr` 等）。
   * `q6apm.c` / `audioreach.c`：`APM_CMD_GRAPH_OPEN/PREPARE/START` 走 GPR 的收发与 ACK 匹配
     （`result->opcode`、`rsp_opcode`、`APM_CMD_RSP_*`），以及 `q6apm_is_adsp_ready()` /
     `q6apm_is_graph_in_push_pull_mode()` / `q6apm_graph_stop()`。
   * `qcom-apm ... CMD timeout for [1001021] (APM_CMD_GET_SPF_STATE)` 可能是 ADSP 固件
     （Android 14 的 `adsp.mdt`）与主线 AudioReach 协议不一致的线索：查它在 q6apm 哪里发、
     超时是否导致 GPR 包序列/等待错位，以及是否需要为 SM4450 固件调整
     （例如 GET_SPF_STATE 的响应 opcode/格式，或跳过该查询）。
   * 对照参考拓扑（`qcm6490/QCM6490-IDP.m4` 在各上游板上可用）确认我们 m4 的
     graph/subgraph/container/module 参数（实例 ID、buffer 大小、DMA 类型等）没问题。
2. **PRM core vote 被拒（core 1，status 1）**：你的 0006 只是“继续”，但被拒的 LPASS 硬件
   资源可能实际没上电/没起时钟，导致 DSP 不跑数据。请找真正原因或可靠替代：
   * `sound/soc/qcom/qdsp6/q6prm.c`（`PRM_CMD_REQUEST_HW_RSC=0x0100100F`、
     `q6prm_set_hw_core_req()`、`q6prm_request_lpass_clock()`→`PARAM_ID_RSC_AUDIO_HW_CLK`）、
     `q6prm.h`（`Q6PRM_HW_CORE_ID_*`、`Q6PRM_CLK_ID_*`）、`q6prm-clocks.c`
     （`LPASS_HW_MACRO_VOTE→Q6PRM_HW_CORE_ID_LPASS`、`LPASS_HW_DCODEC_VOTE→..._DCODEC`）、
     `q6dsp-lpass-clocks.c`。
   * 对比 vendor DT/驱动：vendor 有独立的 `lpass_audio_hw_vote` / `lpass_core_hw_vote`
     时钟控制器 + `qcom,lpass-cdc-clk-rsc-mngr`；看看 SM4450 固件是否期望别的 hw_block_id
     或根本不用这个命令。
   * 也可考虑避免依赖该 vote（DT 换时钟方案 / q6prm 对不支持的情况做正确处理），但需说明依据。
3. WCD937x / SoundWire 侧：
   * 播放通路需要打开 HPHL/HPHR（`amixer` 的 Playback [off]），以及 `HPH Type`、`RX_MACRO RX0 MUX`
     等 DAPM 路由；若 `q6apm_graph_start` 已经成功但 DSP 不写数据，也要检查 SoundWire
     时钟/stream prepare 是否正常（`qcom_snd_sdw_prepare`、`wcd937x` hw_params）。
   * 若需要 operator 在设备上做额外 amixer 设置或抓取，请在说明里列出确切命令。

## 交付

* `kernel/patches-build/extra/0007-<slug>.patch`（必要时 0008…，unified diff）；
* 如拓扑/DTS 需改：`audio-topology/sm4450/sm4450-sky.m4`（或 DTS）diff；
* 简短说明：根因、依据、风险、operator 端需要执行的命令。

## 验收（operator 在设备上跑）

1. 声卡注册不变；按说明设置 mixer 后：
   * `speaker-test -D hw:0,0 -c 2 -t sine -f 440 -l 1` 不再 `Write error: -5`（能播完或 position 前进）；
   * `arecord -D hw:0,1 -d 2 ... /tmp/rec-tx.wav` 得到 >44 字节且无 `read error: -5`。
2. dmesg 无 `DSP returned error` / `__pm_clk_enable -22`；PRM vote / GET_SPF_STATE 有明确结论。
3. 若仍失败，operator 回传新的 dmesg 与命令输出。
