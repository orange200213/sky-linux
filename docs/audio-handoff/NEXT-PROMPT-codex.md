# 给 Codex 的任务书 — M11-06（第五轮：喇叭 AW87xxx PA + 用户态 UCM/PipeWire 收尾）

> 第四轮产物（`tools/m11-audio-mix.sh` + DTS `"TX SWR_ADC0","ADC1_OUTPUT"`）已上机验收通过：
> 播放与采集都已有真实数据流。日志：
> `docs/audio-handoff/logs/20261227-0932-round4-mix.txt`、`...-round4-test.txt`、`...-round4-wavcheck.txt`。

---

## 第四轮验收结果（已完成 ✅）

* **播放（WCD937x HPH 耳机通路）**：按 `tools/m11-audio-mix.sh playback` 设好 mixer 后，
  `speaker-test -D hw:0,0 -c 2 -t sine -f 440 -l 1` 完整播完无报错
  （`was set period_size = 12000 / buffer_size = 48000`、`0 - Front Left`、`1 - Front Right`、
  `Time per period = 5.253272`）；trace：`graph 0 done op=0x5001004 ... bytes=48000`、
  `graph 0 before STOP queued=24 done=24`。无 `no active RX ports` 告警。
* **采集（AMIC1 → ADC1 → TX SWR）**：`tools/m11-audio-mix.sh capture` 后
  `arecord -D hw:0,1 -d 2 -f S16_LE -r 48000 -c 2 /tmp/rec-tx.wav` 得到 **384044 字节** wav，
  样本非静音（max_abs=138，nonzero 1688/3781）；trace：`graph 1 done op=0x5001005 ... bytes=24960`、
  `graph 1 before STOP queued=21 done=18`。无 `no active TX ports` 告警。
* `tools/m11-audio-mix.sh` 的 `all/playback/capture/headset/va/status` 均可用（readback 校验通过）。
* 残留小告警（不阻塞）：
  `wcd9370-codec sdw:2:0:0217:010a:00:4: Parity error detected`（播放开始时一次）；
  `wcd937x_codec audio-codec: clk already disabled`（流停止时）；
  `wcd9370-codec ... Static channel mapping not specified using device channel maps`（×2）；
  `Failed to get optional clock cxo_ref_clk_pin, err = -2` 与音频无关（wlan）。

## 本轮目标

1. **喇叭出声（AW87xxx 智能 PA）** —— 主要任务；
2. **用户态音频栈**（PipeWire/WirePlumber + UCM / 自动 mixer 路由）与 BT A2DP 验证准备；
3. （可选）清理上面几条告警。

## 1. 喇叭 AW87xxx（I2C1 `i2c@984000` 地址 0x58）

已知事实（`docs/audio-handoff/HANDOFF.md` §1.3、`docs/audio-handoff/vendor-audio-nodes.dts`）：
* vendor DT（在 `i2c@984000` = 我们 `i2c1` 下）：
  ```
  aw87xxx_pa@58 { compatible = "awinic,aw87xxx_pa"; reg = <0x58>;
      aw-rx-port-id = <0x4000>; aw-rx-topo-id = <0x1000ff01>; dev_index = <0x0>; };
  fs15xx_pa@34 { compatible = "foursemi,fs15xx"; reg = <0x34>; };  /* 第二供应商 */
  ```
* 主线**没有** aw87xxx 驱动（有 aw88166/aw88261/aw88399 等 I2S 智能功放，不是同一颗）。
* 调音文件 `aw87xxx_acf.bin` 目前不在仓库（`firmware/` 里没有）——operator 会在设备回 Android
  时从 `/vendor/firmware/`（或 `/odm/firmware/`、vendor 分区）拉；若驱动可先不依赖 acf 出声
  （最小 I2C 初始化/使能 + 默认音量），优先做最小可用版。
* 需要你查清 / 决定的：
  * **模拟信号通路**：喇叭由 AW87xxx 从 WCD937x 的哪个输出取信号（vendor routing 里
    `IN3_AUX`/`AUX_OUT`、`EAR_PA`/`EAR_RDAC`、`HPHL/HPHR` 等；vendor DT 的 `aw-rx-port-id=0x4000`、
    `topo-id=0x1000ff01` 含义；Xiaomi 原厂 aw87xxx out-of-tree 驱动（`awinic,aw87xxx_pa`）的
    初始化/使能序列、寄存器表、ACF 文件格式与解析方式——可参考公开的 Xiaomi/awinic 驱动源码）。
    给出 WCD937x 侧需要打开的混音/开关（在 `tools/m11-audio-mix.sh` 里加 `speaker` 模式）。
  * 最小内核驱动（`kernel/patches-build/extra/0010-*.patch`）：建议 I2C 驱动
    （`sound/soc/codecs/aw87xxx.c` 或 `drivers/misc/`，说明理由），可先不接 ASoC DAI，
    只提供 `probe`（i2c 读写、必要时读 acf 固件、上电/使能）+ sysfs/debugfs 或 ALSA kcontrol
    让 operator 能 `echo 1 > ...` 或 `amixer cset` 打开 PA；
  * DT：`dts/sm4450-xiaomi-sky.dts` 的 `i2c1: i2c@984000` 下加 aw87xxx 节点（不要动其它节点），
    如需要 enable GPIO/电源请先查 vendor DT（vendor aw87xxx 节点没有 gpio 属性，说明靠 I2C）。
* **验收**：
  * dmesg 出现驱动 probe 成功；I2C 通信正常（可读回 chip id 或寄存器）；
  * `tools/m11-audio-mix.sh speaker` 后 `speaker-test -D hw:0,0 -c 2 -t sine -f 440 -l 1`
    能在喇叭上听到（operator 会请用户确认；若听不到，trace/amixer 输出给下一轮）。

## 2. 用户态：PipeWire / UCM / 自动路由

* rootfs 已预装 `alsa-utils, alsa-ucm-conf, pipewire, pipewire-pulse, pipewire-alsa, wireplumber,
  pavucontrol`（`tools/build-sky-debian.sh`）。
* 交付建议：
  * 把 `tools/m11-audio-mix.sh` 的 mixer 路由做成 UCM 配置（`/usr/share/alsa/ucm2/...`）或
    一个小脚本（`rootfs/debian/usr/local/sbin/sky-audio-mix` + systemd/autostart），
    保证每次开机/播放前自动设置（说明挂载挂点）；
  * PipeWire/WirePlumber 的配置（如 `/etc/pipewire/pipewire.conf.d/`、`wireplumber` 规则），
    让 `wpctl status` / `pactl list sinks` 能看到 `sm4450-sky` 的 playback/capture；
  * 说明里给出 `wpctl set-default`、`pactl`/`aplay` 等验证命令；
  * 可选：`xfce4-pulseaudio-plugin`（桌面音量图标）——但包列表变动会触发 13 分钟 rootfs bootstrap，
    由 operator 决定是否加。
* BT 音频（A2DP）：M9 蓝牙 + bluez 就绪；给出用 PipeWire 测试 A2DP 的步骤（需要 BT 耳机/音箱）。

## 3. 可选清理

* `Parity error detected`（wcd937x-sdw 中断状态的哪一位、要不要清/忽略）；
* `clk already disabled`（wcd937x 的时钟 enable/disable 配对）；
* `Static channel mapping not specified ...`（是否需在 wcd9370 SDW 节点加 `qcom,rx/tx-port-mapping`）。

## 约束 / 交付

* 内核补丁：`kernel/patches-build/extra/0010-<slug>.patch`（unified diff；按需 0011…）；
* DTS：`dts/sm4450-xiaomi-sky.dts` 的 diff；
* 用户态：`tools/m11-audio-mix.sh`（加 speaker 模式）或 `rootfs/debian/...` 新文件（说明是否要进 rootfs）；
* 说明：根因/依据/风险、operator 需要在设备上执行的命令（含需要的 acf 文件路径）。

## 验收（operator 在设备上）

1. 驱动 probe 成功、I2C 通信 OK；`speaker` 模式 + `speaker-test` 后喇叭出声（用户确认）；
2. PipeWire：`wpctl status`/`pactl list sinks` 能看到播放/录音设备并能 `pactl set-default`；
3. 若未出声，operator 回传 dmesg + trace + amixer + `status` 输出。
