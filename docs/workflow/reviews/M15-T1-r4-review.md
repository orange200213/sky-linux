# M15-T1-R4 · Registry 与光感 SUID 实机验收

2026-12-28 · 基线 36a343b · [设计](../../m15-sensors/T1-R4-DESIGN.md) · [下一轮 R5](../briefs/M15-T1-r5-accel-discovery.md)

**接受 R4 文件服务修复。T1 部分通过。** 首次取得 registry 与 ambient_light 的非空 SUID。没有订阅光感或测量 lux。accel、mag 仍返回有效空事件，暂不进入 T2。

## 环境与方法

- 沿用 R3 同一次启动的 Linux 7.3.0-sky #93、R1 临时 DT、已加载的 fastrpc.ko 和 R2 目录内原 probe。没有重启 ADSP。运行前 timer=1，registry、accel 为空。
- 使用 #93 UAPI 在独立 review 目录复编，模拟与真实配置离线测试 7/7。静态 AArch64 listener 和手机实测 SHA-256 均为 0d6f09afd43f2eaaf352dd8d9b3f936899cb19c602b3c2c6db457d8b1981c2cb。
- 新建 /tmp/m15-r4 私有 tmpfs 目录，校验 sns_reg_config 和 60 个 JSON，输入只读。干跑通过，输出目录初始为 0 个文件。未挂载 Android persist。
- 只启动一次 listener，--run-live --duration-s 25，采用默认拒绝上限 32/128。uptime 2798.57–2823.77 秒。独立 SSH 监看内核，逐秒统计非空组，前 8 秒每次均为 182。第 8 秒起以 /tmp/m15-r2/probe --lookup <名称> --timeout-ms 3000 并行复查，逐次确认进程存活和组数。第 19 秒再查一次。

## 五项结果

| 项 | 判定 | 实测 |
|---|---|---|
| 1 附着与注册 | 通过 | attach、init2、open、register 返回 0，分别 1.669、0.701、1.569、0.660 ms |
| 2 DSP 请求 | 通过 | 1886 次，其中 remotectl 1、apps_std 1885、未知模块 0 |
| 3 配置服务 | 通过 | ro_cfg_opens=61，virt_id_opens=7，读取 116617 B |
| 4 Registry 生成 | 通过 | temp 到组重命名 243 次，最终 182 个非空组共 52838 B，0 空组，无临时文件残留。另有 10 B 版本文件 |
| 5 accel SUID | 未通过 | 运行中连续 3 次 count=0、rc=7，第 19 秒及退出后仍空。mag 同样为空 |

首个且唯一去重错误是启动第 39.342 ms 查询未创建的 sns_reg_version，ALLOWLIST_ENOENT rc=2 共 10 次，随后成功创建。策略拒绝、OS 错误、坏请求均为 0。没有重现 R3 的 rc=39。进程按时退出，listener_rc=0，abort_reason=NONE，stop_signal=0，close=2.645 ms。

| 数据类型 | 运行中与退出后 high / low |
|---|---|
| timer | 0xd708b9787c3bb68a / 0x316563ee7e3ba813 |
| registry | 0xe12754a7007f2759 / 0x5e2541b4701e2275 |
| ambient_light | 0xe4ccdbe22a2aa3a2 / 0xe9113fb7147aee96 |

退出约 54 秒后上述三项仍为同一 SUID。interrupt、accel_cal 等名称返回空，不能据此断定底层中断不可用。

## 组名差异与边界

R4 关键组 7/8，缺 sensors_registry。Android 187 个文件名与 Linux 182 个组名共有 181 项。仅 Android 有 bma4_0_platform.accel.fac_cal.bias_default、bu27030_0_platform.ambient_light.fac_cal_default、bu27030_0_platform.ambient_light.fac_leak_cal_default、sensors_registry、sns_mag_cal_persist_s0c0 及其 .bias。仅 Linux 有 .mcps。仅比对文件名与大小，未读取组内容或复制校准。组名齐全不能保证器件初始化或配置值正确。

内核日志运行前后字节一致，历史 SMMU 故障保持 5 条。ADSP、WPSS、systemd、SSH、Wi-Fi、ALSA 枚举及静音播放正常，taint=0。电池 98% Not charging，未验证充电电流。已清理 R4 暂存。out/tmp/m15-t1-r4/review/ 和 backup/m15/t1-r4-registry/ 留有日志、文件名与大小、组名差异、二进制，备份 SHA256SUMS 已核对。
