# Android 侧 AW87xxx (AW87389) 抓取结果（2026-12-27，给 M11 第五轮 Codex）

设备：Redmi 12 5G（`ro.product.device=river`，Android 14 / HyperOS，`UKQ1.230917.001`），
adb 序列号 `fca0f6c74737`，Magisk root（`su`）。抓取脚本：`out/tmp/android-aw87*.sh`，
原始输出：`docs/audio-handoff/logs/20261227-android-aw87xxx.txt`、`...-aw87xxx-2.txt`。

抓回的文件在 `docs/audio-handoff/firmware/`（**被 `.gitignore` 的 `firmware/` 规则忽略、未提交**，
只在本机；需要进 git 可 `git add -f`）：

```
docs/audio-handoff/firmware/
├── firmware/aw87xxx_acf.bin                 1576 B   sha256 258974bff0bd626934df8c2339f2a8ed267663029573fdedeef7999d4691a6fb
├── modules/aw87xxx_dlkm.ko                168608 B   sha256 8d0189860d96ace1eeb333ccc8ce978c93d9d1b100dc77dd624ed2f220242514
├── modules/aw87xxx_dlkm.strings.txt        (strings -n 4 的输出)
└── etc_audio_sku_ravelin/                  （整个 /vendor/etc/audio/sku_ravelin/）
    ├── audio_effects.conf / audio_effects.xml
    ├── audio_policy_configuration.xml
    ├── mixer_paths_ravelin_idp.xml / mixer_paths_ravelin_qrd.xml
    ├── resourcemanager_ravelin_idp.xml / resourcemanager_ravelin_qrd.xml / resourcemanager_upd.xml
```

## (a) /vendor/firmware 里的 AW87xxx 文件

`ls /vendor/firmware/` 中与 aw87 相关的**只有一个文件**（没有 `aw87xxx_pid*.bin`）：

```
-rw-r--r-- 1 root root     1576 2009-01-01 09:00 aw87xxx_acf.bin
```
`find /vendor /odm /system /product -iname '*aw87*'` 也只命中它：
`/vendor/firmware/aw87xxx_acf.bin`（SELinux label `u:object_r:vendor_firmware_file:s0`）。

另外在 `/vendor/lib/modules/` 发现原厂 out-of-tree 驱动模块
`/vendor/lib/modules/aw87xxx_dlkm.ko`（168608 B，`u:object_r:vendor_file:s0`），也已拉回。

其它 vendor 音频模块（供参考）：`wcd937x_slave_dlkm.ko`、`wsa881x_dlkm.ko`、`wsa883x_dlkm.ko`、
`swr_dlkm.ko`、`swr_ctrl_dlkm.ko`、`lpass_cdc_dlkm.ko`、`swr_haptics_dlkm.ko`。

## (b) /vendor/etc：mixer_paths / audio_platform_info / aw87 行

**本机没有 `/vendor/etc/mixer_paths*.xml` 与 `/vendor/etc/audio_platform_info*.xml`**
（Android 14 AudioReach 平台，配置在 `/vendor/etc/audio/sku_ravelin/` 下）。其中与
AW87xxx / 喇叭相关的行（`mixer_paths_ravelin_qrd.xml`）：

```xml
<!-- line 331 -->
    <path name="speaker">
        <ctl name="RX_MACRO RX2 MUX" value="AIF2_PB" />
        <ctl name="RX INT2_1 MIX1 INP0" value="RX2" />
        <ctl name="AUX_RDAC Switch" value="1" />
        <ctl name="RX_RX2 Digital Volume" value="80" />
    </path>

<!-- line 342 -->
    <path name="speaker-ata">
        <ctl name="aw87xxx_sence_switch_0" value="0" />
        <ctl name="FSM_Scene" value="6" />
        <ctl name="RX_MACRO RX2 MUX" value="AIF2_PB" />
        <ctl name="RX INT2_1 MIX1 INP0" value="RX2" />
        <ctl name="AUX_RDAC Switch" value="1" />
    </path>

<!-- line 350 -->
    <path name="speaker-mono-ata">
        <ctl name="aw87xxx_sence_switch_0" value="0" />
        <ctl name="FSM_Scene" value="6" />
        <ctl name="RX_MACRO RX2 MUX" value="AIF2_PB" />
        <ctl name="RX INT2_1 MIX1 INP0" value="RX2" />
        <ctl name="AUX_RDAC Switch" value="1" />
        <ctl name="RX_RX2 Digital Volume" value="80" />
    </path>

<!-- line 360: 听筒（receiver）走 WCD937x EAR -->
    <path name="receiver-ata">
        <ctl name="RX_MACRO RX4 MUX" value="AIF3_PB" />
        <ctl name="RX INT0_1 MIX1 INP0" value="RX4" />
        <ctl name="RX INT0 DEM MUX" value="CLSH_DSM_OUT" />
        <ctl name="EAR_RDAC Switch" value="1" />
        <ctl name="RDAC3_MUX" value="RX1" />
        <ctl name="RX_EAR Mode" value="ON" />
    </path>
```

* `grep -rn aw87 etc_audio_sku_ravelin/` 只命中两处：`mixer_paths_ravelin_qrd.xml:343`、`:351`
  —— 都是 `aw87xxx_sence_switch_0`（Xiaomi 原厂给 aw87xxx 的 kcontrol / 场景开关）。
* **通路结论**：喇叭走 **WCD937x 的 RX2 → AUX（`AUX_RDAC`，AIF2_PB）** 模拟输出 → **AW87xxx PA**；
  听筒走 RX4 → `EAR_RDAC`（`RX_EAR Mode=ON`、`RDAC3_MUX=RX1`）。
  最小复现：在 `m11-audio-mix.sh` 里加一路类似
  `RX_MACRO RX2 MUX=AIF2_PB`、`RX INT2_1 MIX1 INP0=RX2`、`AUX_RDAC Switch=on`（可选
  `RX_RX2 Digital Volume=80`），再让 AW87xxx 进 Music(4)/使能即可出声。
* `FSM_Scene=6` 是原厂 Xiaomi 音频场景控制（非主线），暂不需要；`vendor.audio.feature.spkr_prot.enable=true`。

## (c) i2c 设备与 dmesg

平台：`/sys/bus/i2c/devices/i2c-1 -> /sys/devices/platform/soc/984000.i2c/i2c-1`（Geni-I2C，400 kHz）。

```
i2c-0  980000.i2c   0-0028  sn-nci
i2c-1  984000.i2c   1-0034  fs15xx          (foursemi,fs15xx 第二供应商 PA)
                    1-0036  ktd3136         (ktd,ktd3136 背光)
                    1-003e  ocp2131_bias    (qcom,ocp2131_bias)
                    1-0058  aw87xxx_pa      (awinic,aw87xxx_pa)  <-- AW87xxx
i2c-2  a8c000.i2c   2-0008/9/0c/0d pm8010 pmic, 2-0042 fsa4480-i2c
```

`/sys/bus/i2c/devices/1-0058/` 属性：`awrw, drv_ver, esd_enable, hwen, profile, reg, vbat, vmax`
（driver -> `aw87xxx_pa`，module `aw87xxx_dlkm`）。

dmesg（Android 启动，关键行）：

```
[    2.765751] i2c_geni 984000.i2c: Bus frequency is set to 400000Hz.
[    2.779572] i2c_geni 984000.i2c: I2C probed
[    3.128577] modprobe: Loading module /vendor/lib/modules/aw87xxx_dlkm.ko with args ''
[    3.178982] [Awinic] aw87xxx_pa_init:driver version: v2.9.0
[    3.183803] [Awinic] [1-0058]aw87xxx_dtsi_parse: parse dev_index=[0]
[    3.183815] [Awinic] [1-0058]aw87xxx_dtsi_parse: no reset gpio provided, hardware reset unavailable
[    3.183820] [Awinic] [1-0058]aw87xxx_dtsi_parse: voltage_min parse failed, user default[0x00]
[    3.183825] [Awinic] [1-0058]aw87xxx_device_parse_port_id_dt: rx-port-id: 0x4000
[    3.183832] [Awinic] [1-0058]aw87xxx_device_parse_topo_id_dt: rx-topo-id: 0x1000ff01
[    3.186012] [Awinic] [1-0058]aw87xxx_dev_get_chipid: read chipid[0x59] succeed
[    3.186032] [Awinic] [1-0058]aw_dev_chip_init: product is pid_59_3x9 class
[    3.186293] [Awinic] [1-0058]aw_monitor_dtsi_parse: esd_enable parse failed, user default[disable]
[    3.186314] [Awinic] [1-0058]aw87xxx_i2c_probe: succeed, dev_index=[0], g_aw87xxx_dev_cnt= [1]
[    6.396400] aw87xxx_pa 1-0058: Direct firmware load for aw87xxx_acf.bin failed with error -2
[    6.396426] aw87xxx_pa 1-0058: Falling back to sysfs fallback for: aw87xxx_acf.bin
[    6.408698] [Awinic] [1-0058]aw_check_product_name_v_1_0_0_0: bin_dev_name:aw87389
...
[   31.044501] [Awinic] [1-0058]aw87xxx_monitor_start: esd_enable:0, monitor_switch:1, ...
```

* **芯片 = AW87389**（chipid 读取 `0x59` → `pid_59_3x9` class；ACF `bin_dev_name: aw87389`）。
* 驱动：AWINIC `aw87xxx` v2.9.0（out-of-tree，`/vendor/lib/modules/aw87xxx_dlkm.ko`，
  已 in-tree 模块字符串见 `modules/aw87xxx_dlkm.strings.txt`：包含 `aw87xxx_acf_parse`、
  `aw87xxx_acf_get_profile_count`、`aw_dev_chip_init`、`aw87xxx_monitor_*`、`aw87389`、
  `aw87xxx_acf.bin`、profile 解析（`profile name parse succeed`、`profile[%s] has already load`）等）。
* 设备 owner 通过 sysfs：`hwen`（硬件使能）、`profile`（profile 名：bypass/FM/Off/Music 等）、
  `reg`/`awrw`（寄存器读写）、`vbat`/`vmax`（电池/最大电压，用于 ACD）、`esd_enable`、
  `drv_ver`。
* vendor DT 节点属性：`aw-rx-port-id = <0x4000>`、`aw-rx-topo-id = <0x1000ff01>`、`dev_index = <0>`，
  无 reset/enable GPIO（全靠 I2C）。
* 注意 Android 启动时 i2c_geni 984000.i2c 有若干 `i2c error :-107`（ENOTCONN/-107 = 传输时 NACK），
  出现在 aw87xxx 加载后（可能另一个设备地址探测，非致命）。

## 主线 DTS 对应位置

`dts/sm4450-xiaomi-sky.dts` 的 `i2c1: i2c@984000`（line 1956）目前**没有子节点**（status okay，
400 kHz）。第五轮需要在其下加 `aw87xxx_pa@58 { compatible = "awinic,aw87xxx_pa"; reg = <0x58>;
aw-rx-port-id = <0x4000>; aw-rx-topo-id = <0x1000ff01>; dev_index = <0>; };` 之类节点
（主线无此驱动，需 Codex 写最小驱动 `kernel/patches-build/extra/0010-*.patch`）。
