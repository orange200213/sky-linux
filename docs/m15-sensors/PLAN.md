# M15 · Redmi 12 5G 的传感器与屏幕方向

2026-12-29 · Linux 7.3.0-sky #93，Debian arm64。**T1 至 T3 通过。T4-A 光感明暗实测 3/3，R1 六字段采样和离线判定已通过。T4-B 通过 20 Hz 采样和八姿态磁场响应，校准未知。T5 的 Xfce 联动方案暂停，下一步先评估 niri 与 niri-tablet。** 仍需 R1 临时 DT + fastrpc.ko + R4 listener 手动初始化。[T1](../workflow/reviews/M15-T1-review.md) · [R1](../workflow/reviews/M15-T1-r1-review.md) · [R2](../workflow/reviews/M15-T1-r2-review.md) · [R3](../workflow/reviews/M15-T1-r3-review.md) · [R4](../workflow/reviews/M15-T1-r4-review.md) · [R5](../workflow/reviews/M15-T1-r5-review.md) · [T2](../workflow/reviews/M15-T2-review.md) · [T3](../workflow/reviews/M15-T3-review.md) · [T4-A](../workflow/reviews/M15-T4-A-review.md) · [T4-A-R1](../workflow/reviews/M15-T4-A-r1-review.md) · [T4-B](../workflow/reviews/M15-T4-B-review.md) · [测试包](README.md) · [交接 prompt](HANDOFF.md)

## 1. 目标和优先级

先让 Debian 上的普通应用可靠取得屏幕方向和环境光。优先交付加速度与四向旋转，再做光感和磁场。保留 Xfce 和未来 niri 平板方案的选择，传感器采集、方向判断、桌面输出与触控映射分开测试。现阶段沿用 #93 和现有 rootfs，所有探针临时运行。

## 2. 本机实测

ADB 报告 Redmi 23076RA4BR，river_jp / river，Android 14 V816.0.13.0.UMWJPXM，ro.board.platform=parrot，soc_id=568。仓库机型名 sky。厂商同时提供 parrot、ravelin 和多个 sky BOM 配置，不能据文件名选择器件。

[dumpsys sensorservice 摘录](android-hal.txt) 中 HAL 报 33 项，含唤醒变体和算法，另有 AOSP 合成项。下表把 Android 报告名称与当前 persist registry 的平台配置交叉核对。三个数字依次为 bus_instance / slave_config / dri_irq_num，均为 SSC 配置的十进制原值，**不可当作 Linux AP 总线、地址与 GPIO 直接使用**。

| 功能 | 本机枚举 | registry 与方向 | 计划 |
|---|---|---|---|
| 加速度 | BOSCH bma4xy 0x0b，1–400 Hz | bma4_0，1/24/61，(+x,−y,+z) | P0，先测 25 Hz 和重力方向 |
| 环境光 | Rohm BU27030 0x33/34，变化上报 | bu27030_0，2/56/120 | P1，遮挡与恢复 |
| 磁场 | QST qmc630x 0x15，1–100 Hz | qmc630x_0，2/44/113，(+y,+x,−z) | P2，先验三轴，航向另测 |
| SAR | Semtech sx933x_0 0x47f | sx933x_0，2/40/57 | 仅记录，不介入射频策略 |
| 接近 | Xiaomi Virtual Proximity Sensor 0x01000001 | 算法输入待查 | 独立选做，禁止直接映射 SAR |
| 陀螺仪 | Xiaomi virtual_gyroscope 0x29 | 未见独立硬件陀螺仪证据 | 不承诺硬件角速度 |

另有 QTI Device Orientation 0x10f/110，可与加速度推算方向对照。未见 LIS2HH12、MMC56x3x 在 HAL 中生效。表内方向来自 *_platform.orient，SSC 可能已应用，先实测再决定是否变换。Android handle 不能代替 SSC SUID。此轮未做六面翻转、遮光或磁场动态标定。

### 启动链和诊断依据

- /vendor/etc/sensors/hals.conf 列出 sensors.ssc.so、sensors.touch.so。multihal 进程映射 libssc.so、libsnsapi.so、libqmi_cci.so。libssc.so 依赖 libsnsapi.so，导入 SNS_CLIENT_SVC_get_service_object_internal_v01 和 qmi_client_init。
- 两次 root 执行 /vendor/bin/qrtr-lookup，均有下列行。libsnsapi.so 的 SNS_CLIENT_SVC_qmi_idl_service_object_v01 位于 0x13d658，前四个小端 u32 为 6、1、400、62016；libsns_api.so 的 0x7020 一致。结合注册表，优先查 **400 / 0x190**。端口与节点只代表本次启动。

~~~text
Service Version Instance Node Port
    400       1        0    5   18  <unknown>
     66       1       74    5    3  Service registry notification service
~~~

- Android init 的 vendor.sensors 以 early_hal 启动 /vendor/bin/sscrpcd sensorspd。该进程打开 /dev/adsprpc-smd-secure，映射 libadsprpc.so。存在 libsns_registry_skel.so、/vendor/etc/sensors/config 及 /mnt/vendor/persist/sensors/registry/registry。以上能证明 Android 使用了这些组件，Linux 对 FastRPC、文件服务及校准数据的依赖程度仍待验证。
- WSL 缓存 .config 含 QRTR、QRTR_SMD、QCOM_Q6V5_PAS、QCOM_PD_MAPPER 内建，QCOM_FASTRPC=m。drivers/soc/qcom/qcom_pd_mapper.c 的 sm4450_domains 包含 msm/adsp/sensor_pd，instance_id=74。缓存 sm4450-xiaomi-sky.dtb 有 ADSP IPCRTR，未搜到 fastrpc。PD 映射、运行中的 PD、可用的 SSC 数据流须分别验证。服务 66 实例 74 只作旁证。
- 本机离线材料在 out/tmp/m15-android/（忽略入库），含 qrtr.txt、hal.txt、sscrpcd.rc、sensors/config、四个 *.config 及分析用 vendor ELF。只用于本机核对，不发布、不随镜像分发。未复制工厂校准目录。复查用 adb shell dumpsys sensorservice、adb shell "su -c /vendor/bin/qrtr-lookup" 和 readelf -Ws。旧路线图提到的 firmware/jp-2024/sensors/ 当前工作区不存在。

## 3. 实施与验收

| 阶段 | 工作 | 通过条件 |
|---|---|---|
| T0 | Android 只读盘点 | 本文与 HAL 摘录，已完成 |
| T1 | #93 原样启动，动态发现 0x190，QMI 查询 accel SUID | 记录服务表、有效响应、非空 SUID，退出重试三次。仅枚举到服务只算部分完成 |
| T1-R（按需） | 依据下表逐项排障 | 单次只改变一个条件，复测 T1；涉及 DTS、内核或固件时另发任务包 |
| T2 | 只订阅 accel，识别单位、坐标、时间基准及取消订阅 | 25 Hz 请求，静置 30 秒与六面各 5 秒，报告实测速率、间隙、重力模长和符号；换算后静态模长约 9–11 m/s²，时间单调；启停三轮无残留 |
| T3 | 方向服务与离线回放 | 四边朝上各重复三次，稳定约 0.5–1 秒后仅切换一次；平放、边界抖动及旋转锁定保持原方向；服务重启可恢复 |
| T4 | BU27030，其后 QMC630x | 分开订阅。固定屏幕亮度，明暗往返三次，记录单位、延迟和方向；磁场旋转验证三轴变化，记录校准状态。不得直接控制背光 |
| T5 | 桌面接口和触控 | [Xfce 原任务](../workflow/briefs/M15-T5-desktop-rotation.md) 暂停。先评估 niri 基线和 niri-tablet 补丁兼容性，再决定方向接口与桌面适配。保留四向显示、四角触控、锁定和注销恢复的验收目标 |
| T6 | 集成与回归 | 冷启动三次、s2idle 唤醒十次、30 分钟持续采样，无 ADSP 重启或积压；比较空闲 CPU、唤醒次数，复测音频、充电、Wi-Fi/SSH、触控、VP9。通过后由 Operator 决定是否固化 |

### T1 结果如何决定下一步

1. QRTR 全空或调用错误，先查本地 socket、权限、remoteproc、GLINK/IPCRTR 与工具返回值。同步检查原有音频和充电。
2. 其他 ADSP 服务正常但 400 缺席，对比 66/74、启动时序、实际 DT、模块、固件与 Android sensorspd。先找缺失环节，再决定是否需要 FastRPC；不直接搬 Android 守护进程。
3. 400 存在但无有效回复，逐层核对版本、QMI result、事务号、indication、protobuf 与超时。有效返回空列表才进一步查 registry、板型选择、驱动初始化；不向 persist 写入。
4. accel 有 SUID 则进入 T2。即使有 SUID，仍要以实际三轴事件为准。光感或磁场单独缺失不阻塞旋转。

## 4. 操作边界

按 [Operator 手册](../workflow/OPERATOR-HANDOFF.md) 分工。Gemini 离线开发，Operator 负责设备和验收。后续从 Android 仅用 adb reboot bootloader → fastboot boot 配对的 #93 镜像。禁刷分区、禁读 debug GPIO/gpioinfo、禁 AP 扫总线、禁重启共享 ADSP、禁改 persist/校准。若出现远端崩溃立即停止，按手册保全 pstore。后续验收记录放 docs/workflow/reviews/。
