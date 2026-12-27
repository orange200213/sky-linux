# 给 Codex 的任务书 — M11-05（第四轮：WCD937x 的 DAPM/mixer 通路未开，SoundWire 端口未激活 → 仍无数据流）

> 第三轮（0007/0008/0009）已由 operator 编译上机并抓了 trace，日志：
> `docs/audio-handoff/logs/20261227-0916-round3-test.txt`。

---

## 第三轮上机结果（事实）

已应用并上机 0007 / 0008 / 0009（内核增量编过，`fastboot boot` 新镜像）：
* **0007** ✓：开机不再有 `qcom-apm ... CMD timeout for [1001021]`。
* **0008** ✓：只打印 `qcom-prm gprsvc:service:2:2: sky: SPF ready, using DCODEC without LPASS core vote`；
  无 `DSP returned error` / 无 `__pm_clk_enable -22`；声卡 `card 0 [sm4450sky]: sm4450 - sm4450-sky` 正常。
* **0009** ✓：`/sys/module/snd_q6apm/parameters/trace_apm_pcm` 存在（默认 N，operator 置 Y 抓日志）；
  `wcd937x-sdw.c` 的新告警有输出。

测试（operator 先设 FE↔BE 路由，再 playback/capture，`trace_apm_pcm=Y`）：
```
amixer -c0 cset name='RX_CODEC_DMA_RX_0 Audio Mixer MultiMedia1' 1
amixer -c0 cset name='MultiMedia2 Mixer TX_CODEC_DMA_TX_3' 1
amixer -c0 cset name='MultiMedia3 Mixer VA_CODEC_DMA_TX_0' 1
```
* `speaker-test -D hw:0,0 -c 2 -t sine -f 440 -l 1`：PCM open/hw_params/prepare 成功，
  首次 write 仍 `Write error: -5, Input/output error`（`pcm_lib.c` 等待超时，DSP 没有 buffer 完成）。
* `arecord -D hw:0,1`（TX）/`hw:0,2`（VA）：能开始，`pcm_read: read error: Input/output error`，
  wav 只有 44 字节头。
* **trace 关键行**（`docs/audio-handoff/logs/20261227-0916-round3-test.txt` line 45–89）：
  ```
  wcd9370-codec sdw:2:0:0217:010a:00:4: no active RX ports, check WCD mixer switches before open
  q6apm-dai ...: graph 0 START ack port=0x10000000 shm=0x6001 link=0x0->0x0
  q6apm-dai ...: graph 0 queued op=0x400100a token=0xbb800000 bytes=48000 map=0xb08747b8
  q6apm-lpass-dais ...bedais: graph 113 START ack port=0x10000001 shm=0x0 link=0x6006->0x6110
  q6apm-dai ...: graph 0 before STOP queued=4 done=0
  q6apm-dai ...: graph 0 done op=0x5001004 token=0xbb800000 bytes=48000     <- 只在 STOP 后才回一个 done
  ...
  wcd9370-codec sdw:3:0:0217:010a:00:3: no active TX ports, check WCD mixer switches before open
  q6apm-dai ...: graph 1 START ack port=0x10000003 shm=0x6024 link=0x6131->0x6020
  q6apm-dai ...: graph 1 queued op=0x400100b token=0x0 bytes=24960 map=0xb0874808
  q6apm-lpass-dais ...: graph 120 START ack port=0x10000002 shm=0x0 link=0x0->0x0
  q6apm-dai ...: graph 1 before STOP queued=4 done=0
  q6apm-dai ...: graph 1 done op=0x5001005 token=0x0 bytes=0                 <- 0 字节
  q6apm-dai ...: graph 2 START ack port=0x10000005 shm=0x6044 link=0x6081->0x6040
  q6apm-dai ...: graph 2 queued op=0x400100b token=0x0 bytes=49920 map=0xb0874858
  q6apm-lpass-dais ...: graph 110 START ack port=0x10000004 shm=0x0 link=0x0->0x0
  q6apm-dai ...: graph 2 before STOP queued=4 done=0
  q6apm-dai ...: graph 2 done op=0x5001005 token=0x0 bytes=0
  ```
  → **FE/BE graph 都 START 成功、buffer 也提交了（queued=4），但 DSP 没有完成事件（done=0）**；
  同时 codec 侧直接给出原因：`wcd937x_sdw_hw_params()` 里 `port_config[i].ch_mask` 全 0 →
  `active_ports == 0` → `sdw_stream_add_slave(..., &port_config[0], 0, ...)`（RX 与 TX 都是），
  即 **WCD937x 内部 DAPM 通路（RX→HPHL/HPHR、ADC→TX）没有被 mixer/kcontrol 打开**，
  我们目前只打开了 FE↔BE 的拓扑 kcontrol（`RX_CODEC_DMA_RX_0 Audio Mixer MultiMedia1` 等）。
  另：`rx_macro 3200000.codec: Driver needs fixing: Unsorted reg_defaults...`、`Static channel mapping...` 均无害。

## 本轮目标

把 WCD937x 的 RX（耳机 HPHL/HPHR）与 TX（ADC1 麦克风）通路通过 mixer/DAPM 打开
（使 `wcd937x_connect_port()` 被调用、`port_config[i].ch_mask` 非 0），让 DSP 有数据流：
playback 能播完/position 前进、capture 能读到 >44 字节数据。

## 任务

1. **推导最小 amixer 序列**（主要任务）：
   读主线 `sound/soc/codecs/wcd937x.c`：
   * DAPM widgets/routes（`SND_SOC_DAPM_MUX/MIXER/ADC/DAC/PGA_E`，如 `RX_MACRO RX0 MUX`、
     `RX INT0_1 MIX1 INP0/1`、`RX INT0 DEM MUX`、`RX_RX0 Digital`、`RX_RX0 Mix Digital`、
     `HPHL`/`HPHR`/`HPH Type`、`RX HPH Mode`、`CLSH PA`、`RDAC1`、`EAR_PA` 等；
     `ADC1`/`ADC1_MIXER`/`ADC2 MUX`/`DEC0 MUX`/`DEC0 MODE`/`TX_SWR_ADC` 等）与 controls
     （`snd_soc_add_kcontrol`/`SOC_*` 定义的名字）；
   * `wcd937x_connect_port()`（wcd937x.c:1202）被哪些 DAPM event 调起（`wcd937x_codec_enable_*`），
     找出打开哪些 mixer/开关（例如 `RX INT0_1 MIX1 INP0`→`RX0`、`RX INT0 DEM MUX`→…、
     `HPHL`/`HPHL_RDAC`、`DEC0 MUX`→`ADC1`、`ADC1_MIXER`、`TX_*` 等）会调它；
   * `wcd937x-sdw.c`：`ch_info[]`/`ch_mask` 表（哪个 port/ch 对应哪个 widget）、`wcd937x_sdw_hw_params()`；
   * 结合设备上 `amixer -c0 controls` 的实际控件名（199 个；可以让 operator 抓
     `amixer -c0 controls` 完整输出或 `cget` 特定控件），给出 **按顺序可执行的 amixer 命令**
     （playback 耳机 + capture 麦克风，各一组）。
   * 交付：写成仓库文件 `tools/m11-audio-mix.sh`（或 `rootfs/debian/usr/local/sbin/sky-audio-mix`），
     或 UCM 片段（说明用法），并在说明里列出每个控件 → DAPM widget → 触发哪个 `connect_port`。
2. 如果打开 DAPM 后仍无数据流：结合 trace 继续分析：
   * `q6apm-dai.c` / `q6apm.c`：`graph X done ... bytes=` 与 `queued/done` 计数、`apm_...`
     `WR/RD_SH_MEM_EP_DATA_BUFFER` 完成事件（`event_handler`、`q6apm_dai_ack`、`q6apm_dai_pointer`）；
   * WCD937x/SoundWire：`sdw_stream_add_slave()` 后 `wcd937x_sdw_hw_params` 的端口数/ch_count、
     SoundWire `sdw_prepare/enable` 是否成功（`qcom_snd_sdw_prepare`）、`wcd937x` 的
     `qcom,mbhc`/`micbias` 是否影响；
   * 必要时给 `kernel/patches-build/extra/0010-<slug>.patch`。
3. 列出需要 operator 在设备上确认/抓取的命令（如 `amixer -c0 cget ...`、
   `/sys/kernel/debug/asoc/.../dapm` 状态、`dmesg` 过滤关键字等）。

## 约束
* 内核补丁 → `kernel/patches-build/extra/0010-*.patch`（unified diff）；用户态脚本 → `tools/` 或
  `rootfs/debian/...`（说明里写清要不要进 rootfs）。
* 不要动 0006→0008 的 vote 逻辑、0007/0009 的行为；不改无关代码。

## 验收（operator 在设备上跑）
1. 按你的 amixer 序列设置后，dmesg **不再**出现 `no active RX ports` / `no active TX ports`。
2. `speaker-test -D hw:0,0 -c 2 -t sine -f 440 -l 1` 播完无 `Write error: -5`（trace 中
   `graph 0 done ... bytes=48000` 多次出现、queued/done 计数递增；如插耳机能听到更好）；
   `arecord -D hw:0,1 -d 2 ... /tmp/rec-tx.wav` 得到 >44 字节 wav 且无 `read error: -5`。
3. 若仍失败，operator 回传新 dmesg + trace + amixer 输出。
