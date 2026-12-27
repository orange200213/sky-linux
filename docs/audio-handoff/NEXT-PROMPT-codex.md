# 给 Codex 的任务书 — M11-07（第六轮：喇叭只有"爆音"没有音频 —— 查 WCD937x AUX / AW87389 通路）

> 给 Codex：请阅读本文件 + `docs/audio-handoff/HANDOFF.md` §12–§13 + `docs/reboot-fastboot.md`。
> 所有日志在 `docs/audio-handoff/logs/`，寄存器 dump 在 `docs/audio-handoff/logs/round5-*-regs-*.txt`。
> 另：`docs/reboot-fastboot.md` 是另一件事的成果（Debian 直进 fastboot，已成功），本轮不用管。

---

## 1. 一句话现状

* **耳机**（3.5mm，HiFi profile / WCD937x HPH 通路）听感确认：清晰、左右声道正常、音量略小 ✅。
* **喇叭**（AW87389，Speaker profile）：**只有两次"爆音"（开始/结束时的 pop），听不到任何 440/880 Hz 音调** ❌。
  功放本身已上电（`AW87389 Music, SYSCTRL=0xd` → `Off, SYSCTRL=0`），说明 PA 开关动作正常，
  但模拟输入没有信号（或信号在 WCD937x 内被 mute / 未接通 / 选错源）。

## 2. 已经在这台设备上验证过的东西（全部为实测）

### 2.1 软件/驱动状态
* 内核 7.3 + 补丁 0005–0013（`kernel/patches-build/extra/`）。与喇叭相关的新增：
  * `0010`（Codex）：`sky-aw87389` 驱动（I2C 0x58，chipid 0x59，ACF Music 22 对寄存器，Off，DAPM `Sky Speaker`，
    `sc8280xp` aux component + 路由 `IN3_AUX←AUX_OUT`、`Sky Speaker←AUX`）。
  * `0011`（Codex）：wcd937x `WCD RX Clock` DAPM supply。
  * **`0012`（operator，本轮新）**：`wcd937x_codec_aux_dac_event` 里设 `WCD937X_RX_PA_AUX_IN_CONN`
    （**0x30B4**，bit0，默认 0x00；对照 wcd938x-sdw/wcd939x-sdw 默认是 0x01）——
    PRE_PMU 置 1，POST_PMD 清 0。实测播放时 **0x30b4 = 0x01**，仍然无声。
  * **`0013`（operator，本轮新）**：`wcd-common.c` `wcd_interrupt_callback()` 对 `dev_get_regmap()==NULL`
    的 slave（wcd937x 的 RX SoundWire slave 没有 regmap）提前返回，修掉插 3.5mm 耳机时
    MBHC/RX 中断触发的 NULL deref（`regmap_read(NULL)` @ 0x1f4，见 `logs/20261227-1204-patch12-oops.txt`）。
* 上游已有补丁 **"ASoC: codecs: wcd937x: fix AUX PA sequencing and mixer controls"**
  （Ajay Kumar Nandam，2026-04，已进 mainline 7.1：`74c876bfd71b`）**已在本树里**：
  * `wcd937x_codec_aux_dac_event`：PRE_PMU 写 `WCD937X_AUX_AUXPA`(0x3128) bit4，POST_PMD 清；
  * `wcd937x_codec_enable_aux_pa`：POST_PMU 写 `WCD937X_ANA_RX_SUPPLIES`(0x3008) bit6/bit7，PRE_PMD 清；
  * 控件里有 `CLSH PA Switch` / `DSD_L Switch` / `DSD_R Switch`。
  → 所以"主线缺 AUX PA sequencing"这一条已经不是原因。
* UCM `Speaker.conf`（`rootfs/debian/usr/share/alsa/ucm2/Qualcomm/sm4450-sky/Speaker.conf`）与
  `tools/m11-audio-mix.sh speaker` 当前做的设置：
  `AW87389 Speaker Switch=1`、`RX HPH Mode=CLS_H_ULP`、`RX_MACRO RX0/RX1 MUX=AIF1_PB`、
  `RX INT2_1 MIX1 INP0=RX0 / INP1=RX1`、`RX_RX2 Digital Volume=48`、`LO Switch=1`、`AUX_RDAC Switch=1`。

### 2.2 播放时抓到的寄存器 / DAPM / 控件（Speaker profile 播放 440Hz）

**rx_macro（`/sys/kernel/debug/regmap/3200000.codec-rx_macro/registers`，HiFi vs Speaker 对比见
`logs/round5-rxmacro-regs-{hifi,spk}.txt`）** —— INT2(AUX) 路径确认在跑：
```
0x190 (INT2_1 MIX1 CFG0) = 0x65   -> INP0=RX0(5), INP1=RX1(6)
0x580 (INT2 PATH_CTL)    = 0x24   -> bit5 CLK_EN=1, bit4 PGA_MUTE=0, rate=48k
0x588 (INT2 CFG1)        = 0x60
0x58c (INT2 CFG2)        = 0x8f
0x594 (RX2 VOL_CTL)      = 0xdc   (= -36 dB；HiFi 时 0xfc=-4 dB)
0x5c0 (INT2 DSM_CTL)     = 0x01   -> DSM_CLK_EN=1
```
DAPM On（rx_macro）：`RX AIF1 PB`, `RX_MACRO_AIF1 Playback`, `RX_MACRO RX0/RX1 MUX`,
`RX_RX0`, `RX_RX1`, `RX INT2_1 MIX1 INP0/1`, `RX INT2_1 MIX1`, `RX INT2_1 INTERP`,
`RX INT2 SEC MIX`, `RX INT2 MIX2`, `AUX_OUT`, `RX_MCLK`。

**wcd937x（`sdw:3:0:0217:010a:00:3-wcd937x_csr`，`logs/round5-wcd-regs-{hifi,spk}.txt`）**：
```
0x30b4 (RX_PA_AUX_IN_CONN) = 0x01  (0012 生效)
0x3008 (ANA_RX_SUPPLIES)   = 0xcf  (bit7/6/3/2/1/0)
0x3128 (AUX_AUXPA)         = 0x90  (bit7=PA 使能, bit4=AUXPA_CLK_EN)
0x3408 (CDC_ANA_CLK_CTL)   = 0x07  (bit2 = AUX clock)
0x3409 (CDC_DIG_CLK_CTL)   = 0x6c
0x344f (CDC_AUX_GAIN_CTL)  = 0x01  (bit0 = AUX_EN)
0x3467 (PDM_WD_CTL2)       = 0x07  (AUX PA watchdog)
0x30b3 (RX_AUX_SW_CTL)     = 0x00  (从未写过；wcd938x/939x 默认也是 0x00)
```
DAPM On（wcd937x）：`IN3_AUX`, `RX3`, `RDAC4`, `AUX_RDAC`, `AUX PGA`, `AUX`, `CLS_H_PORT`,
`VDD_BUCK`, `WCD RX Clock`。

**SWR port 开关（`clk switches`，Speaker profile 下）**：
`LO Switch=on`，`CLSH PA Switch=off`，`DSD_L/R=off`，`HPHL/HPHR=off`；播放时
**没有**新的 `no active RX ports` 警告（说明 LO 这个 SoundWire RX port 已被 `wcd937x_sdw_hw_params`
统计为 active）。（`no active RX ports` 只在切 profile/关流时出现 2 次，见 `logs/20261227-1235-speaker-switch-state.txt`。）

**AW87389（`sky-aw87389 1-0058`）**：
`AW87389 Music, SYSCTRL=0xd`（开播）→ `AW87389 Off, SYSCTRL=0`（停播）正常；
ACF `Music` 22 对寄存器已核对（ACF 文件 0x4f4 起：count=0x16，最后一对 `01 0d` 在 0x520）。

### 2.3 试过但都只有 pop、没有声音的组合（都在 Speaker profile 下用 PipeWire `speaker-test -D pipewire`）
1. 基线 Speaker profile（`RX HPH Mode=CLS_H_ULP`，`LO Switch=on`，RX0/RX1→INT2）：无声，仅 pop。
2. `RX HPH Mode=CLS_H_LOHIFI` + `RX_HPH PWR Mode=LOHIFI`：无声，仅 pop。
3. 上述 + `LO Switch=off`：无声。
4. `RX2` 输入（vendor 路线：`RX_MACRO RX2 MUX=AIF1_PB`、`RX INT2_1 MIX1 INP0=RX2`、`INP1=ZERO`、
   `RX_RX2 Digital Volume=80`）：那次 `speaker-test` 被中断（xrun -4），**不能算有效结果**，可重试。
（日志：`logs/20261227-1233-speaker-exp2.txt`、`logs/20261227-1231-speaker-retest.txt`、
`logs/20261227-1208-round5-patch12-test.txt`。）

### 2.4 已排除 / 已确认
* 数据流：`graph 0 queued=24 done=24`（AudioReach 图正常），`speaker-test` 正常播完。
* 功放 I2C：chipid=0x59、Off/Music 读写回都正常。
* 耳机（HiFi）走 `rx_macro HPHL/HPHR_OUT → wcd937x IN1_HPHL/IN2_HPHR → RX1/RX2 → RDAC1/2 →
  HPHL_RDAC/HPHR_RDAC → HPHL/HPHR PGA → HPHL/HPHR` 正常出声；此路径与 AUX 路径（IN3_AUX→RX3→RDAC4→
  AUX_RDAC→AUX PGA→AUX）在 DAPM 上对称、都 On。

## 3. 想请 Codex 分析/修复的方向

1. **WCD937x AUX/LO 路径到底缺什么**：
   * 对比 `wcd938x.c`（同门，AUX 在别的板子上可用）的 aux 事件/寄存器序列 vs `wcd937x.c`；
     关注 `WCD937X_RX_AUX_SW_CTL`(0x30b3)、`WCD937X_AUX_INT_*`(0x31bd–0x31c4)、
     `WCD937X_RX_BIAS_AUX_DAC/AMP`(0x30c0/0x30c1)、`WCD937X_DIGITAL_CDC_AUX_GAIN_CTL`(0x344f)
     其它 bit（增益？）、`WCD937X_AUX_AUXPA`(0x3128) 其它 bit、`WCD937X_DIGITAL_CDC_AUX_DSM_*` 等；
   * 判断 AUX 输出是"模拟输入 IN3_AUX 经 RX3/RDAC4"还是"SoundWire 数字 LO port 进内部 DAC"，
     两者在 mainline DAPM 里哪个是真的数据通道（耳机时是哪条在出声？若不确定，可以设计一个
     一次性的验证实验给 operator：例如 HiFi 播放时把 rx_macro INT0 断开或把 HPHL/HPHR SWR 开关关掉，
     让用户听耳机是否还有声）。
   * 如果要走 SoundWire LO port（数字）：`LO Switch` 已 on，但 DAPM/路由是否需要把 LO port 接到
     RDAC4/DSM（比如某个 DAPM 路由或 mixer 开关缺失）？`CLSH PA Switch`/`DSD_L/R Switch` 是否
     才是 AUX 播放要开的（上游 patch 加它们说"so AUX playback can be routed from userspace"）？
     可让 operator 试 `CLSH PA Switch=1`、`DSD_L/R=1` 等组合。
2. **AW87389 侧**：
   * 只听到 pop → 输入静音。核对 ACF Music 22 对寄存器是否有"输入选择/增益/mute"位没被正确解析
     （对照 ACF dump：0x70=0x80, 0x01=0x00, 0x02=0x0c, 0x03=0x08, 0x04=0x05, 0x05=0x0a, 0x06=0x0f,
     0x07=0x4e, 0x08=0x09, 0x09=0x08, 0x0a=0x4b, 0x61=0xbb, 0x62=0x80, 0x63=0x29, 0x64=0x58,
     0x65=0xcd, 0x66=0x3c, 0x67=0x3b, 0x68=0x39, 0x69=0xdd, 0x01=0x0d；ACF 在
     `docs/audio-handoff/firmware/firmware/aw87xxx_acf.bin`，vendor 模块 strings 在
     `docs/audio-handoff/firmware/modules/aw87xxx_dlkm.strings.txt`）。
   * vendor 是否在 Music 之外还要写 `hwen`/monitor 或延时（vendor dmesg：`aw87xxx_monitor_start ...`）；
     可让 operator 读 AW87389 全寄存器（现在驱动没有 dump；可加一个 debugfs/sysfs 读寄存器接口，
     或直接用 i2cget 从 root shell 读 0x00–0x7f 对照 ACF 值）。
3. **给 operator 的验证步骤**（amixer 命令 / 需要的补丁 / 要听的组合），一次给出，operator 在设备上跑。

## 4. 约束 / 交付
* 内核补丁放 `kernel/patches-build/extra/0014-*.patch`（unified diff，能 `patch -p1` 应用到 7.3 缓存树）；
* UCM / 脚本改动给 diff（`rootfs/debian/usr/share/alsa/ucm2/Qualcomm/sm4450-sky/Speaker.conf`、
  `tools/m11-audio-mix.sh`）；
* 说明里写清：根因判断、依据、operator 要执行的命令与预期听到的结果。
* 设备当前状态：Linux（WiFi SSH `root@192.168.1.186`，USB 未接），音频停在 HiFi profile，
  耳机未插；`sky-reboot-fastboot` 可在 Debian 直接重启进 fastboot（`docs/reboot-fastboot.md`）。
