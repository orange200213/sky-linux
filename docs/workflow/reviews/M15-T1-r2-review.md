# M15-T1-R2 · FastRPC Stage 2 实机验收

2026-12-28 · 8352363 · [任务](../briefs/M15-T1-r2-attach.md) · [设计](../../m15-sensors/T1-R2-DESIGN.md) · [下一轮 R3](../briefs/M15-T1-r3-listener.md)

**Stage 2 单次附着通过。** 探针随即关闭，未启动 listener。关闭后物理传感器仍未枚举，不能推断附着期间的 SUID，也不能据此确定唯一根因。T1 未闭环。

## 恢复现场与复编

手机已在 fastboot。核对 [R1](M15-T1-r1-review.md) 的 boot-test.img SHA-256 后，fastboot boot 临时启动原 #93 Image 和候选 DT。严格校验 SSH 主机密钥。在 /tmp/m15-r2 核对 fastrpc.ko、probe、attach 哈希并手动 insmod。节点 /dev/fastrpc-adsp 为 root:root 0600、10:257，三个 CB 组为 12/13/14。未刷写或持久化模块。

从缓存内核复制匹配的 misc/fastrpc.h 到临时 include 目录。host 程序、测试、静态 AArch64 以 -std=c11 -O2 -Wall -Wextra -Werror 复编。6/6 套模拟测试通过，readelf 确认 AArch64 EXEC，无 INTERP 或 DYNAMIC。复编与设备端 attach 的 SHA-256 均为 82716d863fe9d692b33b80dc84f6834a2ffd0f2be4040cf28f0fa84db6fd13dc。

## 结果

独立 SSH 采集 dmesg。先测对照，复核内核增量和 timer 后只附着一次。两次 hold_ms 均为 0，无重试。

| uptime | 命令 | open | ioctl | close | 总计 | 退出码 |
|---|---|---|---|---|---|---|
| 65.50 s | ./attach --open-only | 0.038 ms | 未调用 | 2.200 ms | 2.346 ms | 0 |
| 77.47 s | ./attach --attach-sns | 0.031 ms | 0x5208，raw_rc=0，errno=0，1.848 ms | 1.652 ms | 3.662 ms | 0 |

两次 close 均 raw_rc=0、timeout_suspect=0。主线 fastrpc_device_release 忽略内部 RELEASE 返回值，不能从 close 推断远端确认，也没有实测 DMA 地址。此次无需 CREATE_STATIC。

- 前后 timer SUID 一致，附着关闭后连续三次 accel 返回有效空事件，registry、mag、ambient_light 也为空。ADSP、WPSS 和 systemd 均 running，wlan0 与 SSH 正常，内核 taint=0。
- 启动 0.636–0.637 秒已有 5 条 SMMU fault，SID 为 0x800/0xc00，匹配显示控制器 0x800 mask 0x402。历史 M14 日志也有同类记录。ADSP 于 4.316 秒上线，FastRPC 于 48.180 秒绑定，之后未见新增 SMMU fault 或远端重启。
- 前后 ALSA 枚举及 GStreamer 静音播放通过。首次基线播放有 SoundWire parity 和 bus clash 日志，发生于探针之前。未验证实际听感。电池 98%，前后均 Not charging，未验证充电电流。

本机 out/tmp/m15-t1-r2/ 保存 baseline.txt、open-only.txt、attach-sns.txt、post.txt 和 stage2-kernel.log。设备保留临时 DT 及已加载模块。#93 不支持 rmmod。重启后按 R1 恢复，若崩溃先按 Operator 手册保全 pstore。
