# M15-T1-R5 · 干净启动发现验收

2026-12-28 · 基线 d40107c · [设计](../../m15-sensors/T1-R5-DESIGN.md) · [T2 任务](../briefs/M15-T2-accel.md)

**T1 通过。** 单次干净启动对照中，原探针在 listener 活跃时连续三次得到同一 accel SUID，新工具读到 BMA4xy 与 QMC630x 的物理器件属性。这里只验证发现与属性，未订阅采样。正式镜像尚未集成。

## 实验过程

Operator 独立复编 host 与静态 AArch64，模拟测试 8/8，ELF 无 INTERP 或 DYNAMIC。R5 二进制 SHA-256 为 9e61d3ff906dc203de9a1529626984163ca4b89e5e00c62d23490868e15deb41。两轮同一 #93 内核、R1 设备树及模块、R4 listener、T1 probe 和只读配置。

- A 沿用 R3 被中断后跑过 R4 的启动。uptime 4150 秒复查，timer、registry 和 Rohm 光感均存在，accel、mag 为空。R5 矩阵 6/18 非空，0 错误。
- sync → reboot -f → Android。ADB 再次确认 HAL 列出 bma4xy、qmc630x 和 rohm_bu27030。adb reboot bootloader，核对 fastboot 序列号后仅 fastboot boot out/tmp/m15-t1-r1/boot-test.img，哈希与 [R1](M15-T1-r1-review.md) 一致。
- B 全新启动。ADSP 在 4.186 秒上线，16.76 秒手动加载 fastrpc.ko，三个 CB 组 12/13/14。/tmp 为 tmpfs，全新私有目录，未挂载 persist。暂存时手机时钟未同步，tar 报未来时间；所有工具和配置通过 SHA-256。时间线采用 /proc/uptime。
- 只跑原 R4 listener 一次，跳过 R3。正确参数为 --ro-sensors-dir。uptime 21.87 秒启动，52.14 秒完成。独立 SSH 监看新增内核日志并查询。未执行单独的 ADSP 重启。

| 时间点 | 矩阵非空 / 总数 | 原探针 |
|---|---|---|
| B 初始化前 | 3/18 | timer 有，registry、ambient_light、accel、mag 空 |
| B 运行中 | 15/18 | accel 三次均 1 项，耗时 1、2、2 ms；mag、光感、registry、timer 均 1 项 |
| 退出后 15 秒 | 15/18 | 五项均保持相同 SUID |
| 退出后 50 秒 | 15/18 | 五项均保持相同 SUID |

所有矩阵均无传输或解析错误。组生成后对 accel、mag 各观察更新 6 秒，第一次事件在各自请求后 2 ms 返回非空，各收到 1 个事件。三种器件 default_only=1 查询也均成功。运行中 15 个非空对象的属性请求全部成功。仍为空的三个查询名为 sar、accel_cal、remote_proc_state；sar_sensor 非空。

## 器件与边界

| datatype | NAME / VENDOR | AVAILABLE | PHYSICAL_SENSOR | SUID high / low |
|---|---|---|---|---|
| accel | bma4xy / BOSCH | true | true | 424d9ff8d50e42b6 / e8118510b84e37ce |
| mag | qmc630x / QST | true | true | eeaaf8b398a70a83 / 6c4276983194eb92 |
| ambient_light | rohm_bu27030 / Rohm | true | 未返回 | e4ccdbe22a2aa3a2 / e9113fb7147aee96 |

表中省略工具对不可打印尾字节显示的问号。BMA4xy 报 STREAMING、DRI=true、RIGID_BODY=DISPLAY，支持 12.5、25、50、100、200、400 Hz。当前 SELECTED_RANGE 为 [-16,16]，不能据此推断事件的数值单位。

R4 进程退出码 0，1888 次请求，读取 116617 B，243 次提交，182 个非空组共 52838 B，关键组 7/8，仍无 sensors_registry。组名集合与上轮相同。首次非零状态是版本文件初始缺失，随后创建成功。两次额外策略拒绝分别为 lsm6dst_normal.so 和 lsm6dst.so 的只读打开，rc=13。未加载这些库，无需扩大白名单。

本次结果支持启动时序或先前失败状态影响发现。B 同时跳过 R3、提前启动 listener、改变运行时长和观察顺序；无法独立归因，也未测出启动截止时间。建议后续先复用 B 的启动顺序。

## 运行环境

系统、ADSP、WPSS、Wi-Fi SSH 正常，taint=0，无新增 SMMU 故障或 SSR。内核有既有 USB altmode 与时钟延迟探测提示。ALSA 枚举和 GStreamer 静音播放通过，播放时有 SoundWire bus clash 日志。电池 98% 且 Not charging，未测充电电流与听感。

R4 已退出，已清除暂存配置与易失 Registry，uptime 128.66 秒仍查到相同 accel SUID。保留 /tmp/m15-r2/probe、/tmp/m15-r5-clean/m15-ssc-discovery 与已加载模块。重启会丢失这些条件。日志位于 out/tmp/m15-t1-r5/review/，本地备份 backup/m15/t1-r5-clean/ 已验 SHA256SUMS，无厂商配置内容。
