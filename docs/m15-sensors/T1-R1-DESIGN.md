# M15-T1-R1：SSC 物理传感器未枚举原因分析与首个单变量实验设计

> 状态：离线分析与候选实验方案已完成（基线 `#93`，提交 `dfe3fa0` / 内核树 `7.3.0-sky #93`）。本轮未操作设备，未修改内核缓存树、正式补丁序列、仓库 DTS、镜像或 rootfs。
>
> **关键边界重申**：
> 1. QRTR 服务 `66` 实例 `74`（`msm/adsp/sensor_pd`）仅作 `pd-mapper` 表项旁证，**不代表 `registry` 或传感器驱动已就绪**。
> 2. **不要先假定 `registry` 必须通过 `SNS_CLIENT_SVC` 对外可见**；核心判据仍是物理传感器（`accel`、`mag`、`ambient_light`）是否发布非空 SUID。
> 3. **仅有 `/dev/fastrpc*` 设备节点不算通过 T1-R1**；必须区分“创建节点 → 附着 `sensors_pd` → 实际提供文件/条件服务”三个阶段，仅当 `accel` 连续三次返回非空 SUID 且音频、充电、Wi-Fi 与 ADSP 健康正常时，才进入 T2。

---

## 1. 核心结论与根因置信度

| 结论项 | 判定 | 置信度 | 性质（事实 / 推断） |
|---|---|---|---|
| ADSP `sensors_pd` 核心已启动且 QMI/QRTR 通道正常 | `400 v1 inst 0`（`node=5 port=13`）、`suid`、`timer`、`async_com_port` 均返回有效响应 | **已证实** | `#93` 实机事实（`out/tmp/m15-t1/matrix.txt`, `late.txt`） |
| **第一缺口**：`sns_registry_sensor` 阻塞在等待 FastRPC 守护进程注册（`SSCRPCD UP Signal`）及 FastRPC reverse RPC（`apps_std`）文件服务 | 固件 `adsp.b20`/`adsp.b22` 明确存在 `Error registering for daemon status`、`Received : SSCRPCD UP Signal` → `Successfully initialized registry`；而 `#93` 无 FastRPC DT 节点、无 `fastrpc.ko`、无 `/dev/fastrpc*`、无用户态 listener | **高（~90%）** | 固件符号事实 + 因果推断（待 Stage 1→2→3 实机验证） |
| 物理传感器（`bma4xy`/`bu27030`/`qmc630x`）与 `interrupt` 均内置于 ADSP 固件，启动前必须读取 `registry` 组 | `adsp.b20/b21/b22/b28` 内置驱动且均请求 `*_0_platform.config` / `sns_irq`；在 `registry` 未初始化前不会探测 I2C 芯片或发布 SUID | **已证实（代码路径） / 高（因果）** | 固件字符串事实 + 驱动初始化依赖推断 |
| **第二隐藏缺口**：主线 `qcom-socinfo` 与当前 Linux DT 缺少 `sns_reg_config` 读取的条件文件 | 缓存 `.config` 为 `CONFIG_QCOM_SOCINFO=m`；且主线 `drivers/soc/qcom/socinfo.c` 不在 `/sys/devices/soc0/` 暴露 `hw_platform`（仅放 debugfs 且为 u32 整数）；当前 `dts/sm4450-xiaomi-sky.dts` 亦缺少 `/project-info/boardid`（本机原厂实为 `S88029JA1`） | **已证实（代码与 DT）** | 离线源码与 DT 事实；将在 Stage 3 直接影响板型过滤 |
| `dae` 为空属 SM4450 平台预期 | `out/tmp/m15-android/sensors/config/sns_dae.json` 的 `soc_id` 白名单不含 `568` | **已证实** | 离线配置事实 |
| SM4450 `sky` 的 ADSP FastRPC DT 资源可由本机原厂 DT 完整证明 | `out/tmp/android-live.dts` 包含本机完整 `qcom,msm_fastrpc`（SID `0x1003..0x1005`、`shared-cb=4`、`VMID 0x16/0x25`、`adsp_heap_region` 12 MiB CMA、`fastrpcglink-apps-dsp`），无需从其他 SoC 照抄任何参数 | **已证实（离线 DT）** | 本机原厂运行时 DT 事实（仍待实机 Stage 1 检验） |

---

## 2. 从 SSC 初始化到 BMA4xy 发布 `accel` SUID 的全链路追踪

### 2.1 ADSP 固件分段结构（`out/tmp/m15-t1/adsp/adsp.mdt`）

通过 `readelf -h -l out/tmp/m15-t1/adsp/adsp.mdt` 确认 `adsp.mdt` 共 42 个 Program Header（`adsp.b00`～`adsp.b41`），与传感器/FastRPC 直接相关的关键分段如下：

| 分段 | PHDR | VirtAddr | PhysAddr | FileSiz | 权限 | 角色（离线证据） |
|---|---|---|---|---|---|---|
| `adsp.b08` | 8 | `0xf0104000` | `0x87484000` | `0x2177ac` | `R E` | **ADSP Root PD** `.text`/`.rodata`（`fastrpc_port_s.c`、`fastrpcglink-apps-dsp`、`fastrpc_kprocess.c`、`adsp_process_group_create_staticpd`、`audiopd`） |
| `adsp.b20` | 20 | `0xb2100000` | `0x87d80000` | `0x19bea4` | `R E` | **`sensors_pd`（`msm/adsp/sensor_pd`）`.text`/`.rodata`**（`sns_registry_osa.c`、`sns_registry_parser.c`、`sns_registry_sensor.c`、`sns_suid_sensor.c`、`fastrpc_sprocess.c`、`platform_fs.c`、`apps_std`、`bma4_0_platform.*`、`bu27030_0_platform.*`） |
| `adsp.b21` | 21 | `0xb229c000` | `0x87f1c000` | `0x47004` | `RW` | **`sensors_pd` `.data`**（已初始化可写全局区：`/vendor/etc/sensors/config` @ `0x041e68`、`/vendor/etc/sensors/sns_reg_config` @ `0x041f30`、`sx933x_0*`、`lis2hh12_0*`） |
| `adsp.b22` | 22 | `0xb250d000` | `0x8818d000` | `0x2e274` | `R` | **`sensors_pd` QSR/Diag 压缩日志表**（`sns_registry_sensor.c:...`、`sns_interrupt_sensor.c:...`、`sns_bma4xy_sensor.c:...`、`sns_bu27030_sensor.c:...`、`sns_qmc630x_sensor.c:...`、`sns_lis2hh12_sensor.c:...`、`sns_mmc56x3x_sensor.c:...`） |
| `adsp.b28` | 28 | `0xe0a81000` | `0x88211000` | `0x2f000` | `R` | **`sensors_pd` PDR（PD Restart）只读数据备份区**：与 `adsp.b21` 在相同相对偏移处保存完全一致的 `/vendor/etc/sensors/config`（`0x017908`）与 `/vendor/etc/sensors/sns_reg_config`（`0x0179d0`，差值恒为 `0xc8`）及 `lis2hh12_0*`（差值恒为 `0x960`） |
| `adsp.b29` | 29 | `0xb0100000` | `0x88240000` | `0x648a30` | `R E` | **Audio PD（`msm/adsp/audio_pd`）** `.text`/`.rodata`（`fastrpc_dsp_process_static_pd.c`、`/frpc/AudioPD`、`fastrpc_uprocess.c`） |

### 2.2 四类候选机制甄别

| 候选机制 | 角色判定 | 离线证据 | 结论 |
|---|---|---|---|
| **1. 固件内置** | **驱动代码内置，但板级参数外置** | `adsp.b20/b21/b22/b28` 内置 `sns_registry_sensor`、`sns_bma4xy`、`sns_lis2hh12`、`sns_bu27030`、`sns_qmc630x`、`sns_mmc56x3x`、`sns_sx933x`、`sns_interrupt`、`sns_suid`。`ravelin_qrd_dynamic_sensors.json` 仅列一个动态库 `lsm6dst_normal.so`（`detected=0`，本机并非 LSM6DST）。 | BMA4xy 驱动**无需**动态 `.so` 加载，但它**不内置**板级总线/地址/IRQ/电源配置，必须从 `registry` 读取 `bma4_0_platform.config`。 |
| **2. QMI/QRTR 远端文件服务（RFS）** | **不适用（排除）** | 遍历全部 `adsp.b*` 未发现 `sns_file_service` 或 QMI 传感器文件客户端；Android `out/tmp/m15-android/qrtr.txt` 中仅有 Modem EFS（`21 v1`）与 SSC（`400 v1`），无任何传感器 RFS/Registry QMI 服务。 | `sensors_pd` **不是**通过 QMI/QRTR 读取配置文件。 |
| **3. FastRPC Reverse RPC（`adsp_default_listener` + `apps_std` + `libsns_registry_skel.so`）** | **主机制（核心阻塞点）** | 见 §2.3～§2.5：`sns_registry_sensor` 等待 `SSCRPCD UP Signal`；`sns_registry_osa.c` 通过 `platform_fs.c` → `apps_std`（FastRPC reverse RPC）执行全部 POSIX 文件/目录调用；`libsns_registry_skel.so` 提供 `sns_registry_get_property`（调用 Android `property_get`）；Android `sscrpcd.rc` 以 `early_hal` 启动 `/vendor/bin/sscrpcd sensorspd`。 | **当前最直接、有强证据支撑的第一缺口**。 |
| **4. 其他可能机制（Linux `socinfo`/DT 条件、硬件总线/电源轨、SUID 可见性）** | **次级缺口 / 需分层排除** | ① 主线 `socinfo` 缺 `/sys/devices/soc0/hw_platform`，当前 DT 缺 `/project-info/boardid`（§2.6 已离线证实）；② I2C 总线/电源轨（`/pmic/client/sensor_vddio`）在 `registry` 就绪后才会被 `bma4xy` 实际访问，暂未触发；③ `registry` SUID 可能不对外部 `SNS_CLIENT_SVC` 暴露（§2.7）。 | ① 为已证实的第二缺口，须在 Stage 3 解决；②③ 须在 Stage 3 实机复测时观察反证。 |

### 2.3 Registry 初始化顺序与守护进程门控（`sns_registry_sensor.c`）

依据 `adsp.b20`（`0x16ca40..0x16ce87`）与 `adsp.b22`（`0x010478..0x0104b8`）：

1. `sensors_pd` 启动后，框架初始化 `sns_suid_sensor`、`sns_timer_sensor`、`sns_async_com_port_sensor`（三者均不依赖外部文件，因此在 `#93` 上已可立即查到非空 SUID）。
2. `sns_registry_sensor` 创建独立工作线程（`adsp.b20:0x16cc0b` `Error creating registry thread` → `0x16cc2a` `Received : THREAD UP Signal`），并向 FastRPC 框架注册守护进程状态回调（`adsp.b22:0x010478` `sns_registry_sensor.c:Error registering for daemon status rc=%d`）。
3. `sns_registry_sensor` 监听 **`SSCRPCD UP Signal`**（`adsp.b20:0x16cc9e`）与 **`SSCRPCD DN Signal`**（`0x16cc63`）：
   - 当 AP 侧 FastRPC 守护进程附着到 `sensors_pd` 并注册默认反向 RPC 监听（`adsp.b20:0x15d733` `adsp_default_listener_register` / `0x15daa8` `file:///libadsp_default_listener1_skel.so?adsp_default_listener1_skel_handle_invoke&_modver=1.0`）后，ADSP 触发 `SSCRPCD UP Signal`。
   - 收到 `SSCRPCD UP Signal` 后才执行 `REG INIT START...`（`0x16bfcc`）→ `REG INIT DONE...`（`0x16c231`）→ `Successfully initialized registry`（`0x16ccbb`）；若失败则打印 `Error initializing registry rc=%d`（`adsp.b22:0x0104b8`）。
4. 在 `#93` 上，内核既未加载 `fastrpc.ko` 也无 `fastrpc` DT 节点，AP 侧没有任何进程附着 `sensors_pd`，因此 `SSCRPCD UP Signal` **永远不会到来**，`sns_registry_sensor` 停留在等待状态，不会读取任何 JSON，也不会向其他传感器发布 `registry` 可用状态。

### 2.4 文件与属性读取机制（`apps_std` vs `libsns_registry_skel.so`）

- **文件/目录 I/O（`apps_std` reverse RPC）**：
  - `sns_registry_osa.c`（`adsp.b20:0x16bd3b..0x16bf03`）封装了 `fopen`、`fread`、`fwrite`、`fclose`、`opendir`、`readdir`、`closedir`、`stat`、`mkdir`、`rename`、`unlink`（带重试计数 `tries=%d/%d`）。
  - 这些 POSIX 调用落到 ADSP `platform_fs.c`（`adsp.b20:0x15f941..0x15fbe7`：`FS sys stat/opendir/readdir/mkdir/rename/remove/close...`），底层通过 FastRPC 反向调用（`fastrpc_listener_read_request` / `fastrpc_listener_update_request` @ `0x15e905..0x15e94a`、`remote_handle_open` / `remote_handle_invoke` @ `0x15ea97..0x15ebf2`）发送到 AP 侧守护进程实现的 **`apps_std`**（`adsp.b20:0x18c0f8`、`adsp.b08:0x1e9992`）。
- **Android 属性读取（`libsns_registry_skel.so`）**：
  - `out/tmp/m15-android/sensors/sns_reg_config` 包含两条 `property=` 项：
    ```text
    property=persist.vendor.sensors.enable.property=/mnt/vendor/persist/sensors/registry/file1
    property=persist.vendor.sensors.enable.property1=/mnt/vendor/persist/sensors/registry/file2
    ```
  - 离线检查 `out/tmp/m15-android/libsns_registry_skel.so`（AArch64 ELF，14,912 字节）：仅导出 `sns_registry_get_property` 与 `sns_registry_skel_invoke`（模块名 `sns_registry_slim`），外部依赖仅调用 `property_get`（`libcutils.so`），**不包含任何文件 I/O**。
  - 对应 `sns_registry_parser.c` 中的字符串：`0x16c016: persist.vendor.`、`0x16c026: skip loading properties file '%s'`、`0x16c5b8: Android Prop: '%s' '%s'`。
  - **离线全量扫描结论**：检查 `out/tmp/m15-android/sensors/config/` 下全部 **60** 个 JSON 文件的 `"config"` 条件块，用到的键**只有 3 个**：`hw_platform`、`soc_id`、`board_id`，**没有任何 JSON 的 `"config"` 条件块依赖 `property` 或 `persist.vendor.*`**。但是，解析 `sns_reg_config` 时 `sns_registry_parser.c` 是否会先尝试调用 `sns_registry_get_property` 或直接 `skip loading properties file`，属于**待验证推断**（若 Linux 侧 `sns_reg_config` 省略或留空该属性，或 listener 对 `sns_registry_get_property` 返回空值/未设置，需在 Stage 3 实测确认）。

### 2.5 `/system/etc/sensors` 与 `/vendor/etc/sensors` 路径差异解释

离线对比 `adsp.mdt` 分段与 `adsp.b20`/`b21`/`b28` 字符串后，路径差异得到完整解释：

| 位置 | ELF 分段属性 | 字符串内容 | 语义 |
|---|---|---|---|
| `adsp.b21:0x041e68`、`0x041f30` | `sensors_pd` `.data`（`RW`） | `/vendor/etc/sensors/config`、`/vendor/etc/sensors/sns_reg_config` | **主路径（初始默认值）**，保存在可写全局字符数组中（适配 Android Treble `/vendor` 分区） |
| `adsp.b28:0x017908`、`0x0179d0` | `sensors_pd` PDR 备份（`R`） | `/vendor/etc/sensors/config`、`/vendor/etc/sensors/sns_reg_config` | PD 重启恢复 `.data` 时使用的原值镜像（相对偏移与 `adsp.b21` 完全一致） |
| `adsp.b20:0x16bf61`、`0x16bf7c` | `sensors_pd` `.rodata`（`R E`） | `/system/etc/sensors/config`、`/system/etc/sensors/sns_reg_config` | **回退路径**。紧邻日志（`0x16bf3c` `registry config file '%s' is present`、`0x16bfde` `registry config file '%s' is not present`、`0x16bf9f` `Updated registry config file '%s' & Dir '%s'`）表明：`sns_registry_parser.c` 启动时先检查默认主路径 `/vendor/etc/sensors/sns_reg_config`，若不存在则改写全局缓冲并回退检查 `/system/etc/sensors/sns_reg_config` |

**对 Linux 侧的工程含义**：只要用户态 `apps_std` listener 按 `/vendor/etc/sensors/sns_reg_config` 与 `/vendor/etc/sensors/config/` 响应（或在映射表同时支持 `/vendor/etc/sensors` 与 `/system/etc/sensors`），即可与固件路径探测逻辑完全兼容，**无需修改固件**。

### 2.6 板型选择条件核对与 Linux `socinfo`/DT 缺口

`out/tmp/m15-android/sensors/sns_reg_config`（`version=2`）声明了 7 个条件输入文件和 1 个输出目录：

| `sns_reg_config` 键 | 原厂路径 | `sky` 真实硬件值（离线证据） | 当前 Linux `#93` 状态（离线核对） |
|---|---|---|---|
| `soc_id` | `/sys/devices/soc0/soc_id` | **`568`**（SM4450 / Ravelin，`drivers/soc/qcom/socinfo.c` L514 `qcom_board_id(SM4450)`） | **缺口 A**：`.config` 中 `CONFIG_QCOM_SOCINFO=m`，`#93` 无 `/lib/modules`，未加载 `socinfo.ko` 时整个 `/sys/devices/soc0/` 不存在 |
| `hw_platform` | `/sys/devices/soc0/hw_platform` | **`QRD`**（`out/tmp/android-live.dts` L10 `qcom,board-id = <0x1000b 0x600>`，低 16 位 `0x0b = 11 = QRD`） | **缺口 B**：即使加载 `socinfo.ko`，主线 `drivers/soc/qcom/socinfo.c`（L836-842, L912-935）**不在 `/sys/devices/soc0/` 创建 `hw_platform`**，而是把数值 `11` 暴露在 `/sys/kernel/debug/qcom_socinfo/hardware_platform` |
| `board_id` | `/sys/firmware/devicetree/base/project-info/boardid` | **`S88029JA1`**（`out/tmp/android-live.dts` L12-16：`hwid = "Japan"`, `boardid = "S88029JA1"`，对应 **WITH-NFC** 日版机型） | **缺口 C**：`dts/sm4450-xiaomi-sky.dts` 当前不含 `/project-info` 节点（`docs/wifi-handoff/FINDINGS-qcacld-device-test-2026-11-04.md` 亦记录此缺口） |
| `platform_subtype` / `platform_subtype_id` / `platform_version` | `/sys/devices/soc0/platform_subtype*`, `platform_version` | 未在 60 个 JSON 的 `"config"` 块中使用；原厂实值待 Android 只读核对 | 主线 `socinfo.c` 仅在 debugfs 暴露 `hardware_platform_subtype` / `platform_version`（均非 sysfs） |
| `revision` | `/sys/devices/soc0/revision` | 未在 60 个 JSON 中过滤；加载 `socinfo.ko` 后由主线直接提供 | 加载 `socinfo.ko` 后可用 |
| `output` | `/mnt/vendor/persist/sensors/registry/registry` | Android 持久化解析后 registry 组目录 | **安全约束**：Linux 绝对**不得**挂载写入真实 Android `persist` 分区；Stage 3 必须在 Linux 用户态 `apps_std` listener 中将其重定向到易失目录（如 `/tmp/m15-reg-out` 或 `/run/m15-sensors/registry`） |

**60 个离线 JSON 对本机条件（`hw_platform=QRD`, `soc_id=568`, `board_id=S88029JA1`）的匹配结果**（由 `tools/m15-ssc-registry-check.py` 复现：38 匹配 / 22 不匹配 / 0 解析错误；未显式传入 `soc_id` 时，2 个无条件文件匹配、5 个明确不匹配、53 个因 `soc_id=UNKNOWN` 保持未知）：

- **平台基础组**（均匹配 `QRD` + `568`）：
  - `ravelin_default_sensors.json`（`default_sensors`, owner=`suid`）
  - `ravelin_irq.json`（`sns_irq`, owner=`sns_irq`）
  - `ravelin_power_0.json`（`power`, `.mcps`, owner=`power_manager`）
  - `ravelin_qrd_dynamic_sensors.json`（`sns_dynamic_libraries`, owner=`dynamic_sensor`）
  - `sensor_devinfo.json`（`sensor_devinfo`, owner=`NA`）
- **物理传感器配置（`sky_*`）**：
  - `sky_bma4xy_first_0.json`（`QRD` + `568`，**不依赖 `board_id`**）：`bma4_0` / `bma4_0_platform` → I2C `bus_instance=1`, `slave_config=24`（`0x18`）, `dri_irq_num=61`, `vddio_rail=/pmic/client/sensor_vddio`（与 `out/tmp/m15-android/bma4.config` 及 `hal.txt` 实装 **BOSCH bma4xy** 完全一致）。
  - `sky_lis2hh12_second_0.json`（`QRD` + `568`，**不依赖 `board_id`**）：二供加速度计配置（I2C `bus_instance=1`, `slave_config=30` = `0x1e`）；加载后由固件探测 WHO-AM-I 自动淘汰，仅物理存在的 BMA4xy 注册成功。
  - `sky_bu27030_0.json`（`QRD` + `568`，**不依赖 `board_id`**）：`bu27030_0` / `bu27030_0_platform` → I2C `bus_instance=2`, `slave_config=56`（`0x38`）, `dri_irq_num=120`（与 `bu27030.config` 及 `hal.txt` 实装 **Rohm bu27030** 一致）。
  - `sky_qmc630x_0_WITH-NFC.json`（`QRD` + `568` + `board_id` 含 **`S88029JA1`**）：`qmc630x_0` / `qmc630x_0_platform` → I2C `bus_instance=2`, `slave_config=44`（`0x2c`）, `dri_irq_num=113`（与 `qmc630x.config` 及 `hal.txt` 实装 **QST qmc630x** 一致）。若缺 `board_id`，`sky_qmc630x_0_WITH-NFC.json` 与 `__NO-NFC.json` 均不匹配，磁力计将无法加载！
  - `sky_mmc56x3x_0_WITH-NFC.json`（`QRD` + `568` + `S88029JA1`）：二供磁力计，WHO-AM-I 自动淘汰。
  - `sky_sx933x_0_final.json`（`QRD` + `568`）：SAR 传感器（`bus_instance=2`, `slave_config=40` = `0x28`）。
- **明确不匹配的代表配置**：
  - 全部 `parrot_*.json`（仅 `soc_id` `537/583/613`）、`ravelin_dynamic_sensors.json`（不含 `QRD`）、`sky_*__NO-NFC.json`（`board_id` 不含 `S88029JA1`）、`sns_dae.json`（不含 `568`）、`sns_ccd_*`（不含 `568`）。

### 2.7 BMA4xy 注册链路与 `registry` / `interrupt` 可见性

1. **BMA4xy 注册链路**：
   - `adsp.b20:0x16f27c..0x16f356` 列出 BMA4xy 请求的全部 registry 组：`bma4_0.accel.config`、`bma4_0.temp.config`、`bma4_0.md.config`、`bma4_0_platform.config`、`bma4_0_platform.placement`、`bma4_0_platform.orient`、`bma4_0_platform.accel.fac_cal`、`bma4_0_platform.temp.fac_cal`、`bma4_0_platform.md.config`。
   - `sns_bma4xy_sensor.c`（`adsp.b22:0x017f64..0x0189cc`）初始化时先向 `suid` 订阅 `registry` SUID；拿到 `registry` SUID 后发出 `SNS_REGISTRY_MSGID_SNS_REGISTRY_READ_REQ` 读取 `bma4_0_platform.config`；仅当获得 I2C 总线编号、从机地址、电源轨和 IRQ 参数后，才会打开 `sync_com_port` 上电探测 WHO-AM-I，并在成功识别芯片后调用 `sns_publish_attribute(..., SNS_STD_SENSOR_ATTRID_AVAILABLE = true)` 发布 `accel` SUID。
   - **同理解释 `interrupt` 为空**：`sns_interrupt_sensor.c`（`adsp.b22:0x00cd84..0x00cf54`）同样解析来自 `registry` 的 `sns_irq`（`ravelin_irq.json`）配置。
2. **关于 `registry` 对外可见性**：
   - 固件 `adsp.b20:0x16ce87` 中其数据类型字符串为 `sns_registry`（`sns_registry.proto`），同时客户端有时查询 `registry`。在 Qualcomm SEE 框架中，部分内部平台传感器（如 `registry`/`interrupt`）可能只在内部框架可见，或由 `sns_client_manager` 过滤，**也可能**在初始化完成后才向 `suid` 发布 `AVAILABLE=true`。
   - 因此，**不能把“外部查 `registry` 非空”当作硬前提，也不能仅凭“外部查 `registry` 为空”就断定它一定是权限过滤**；真实判据是：当 FastRPC + `apps_std` 就绪后，观察 `accel`、`ambient_light`、`mag`（这些在 Android `hal.txt` 中明确对外发布的传感器）是否从 `count=0` 变为 `count>=1`！

### 2.8 证据、推断与反证对照表

| 编号 | 假设 / 推断 | 离线证据位置 | 反证方法（如何推翻） |
|---|---|---|---|
| H1 | `sns_registry_sensor` 因缺少 FastRPC 守护进程附着（未收到 `SSCRPCD UP Signal`）而未启动 `REG INIT` | `adsp.b20:0x16cc63..0x16ccdd`, `adsp.b22:0x010478..0x0104b8`, `late.txt`（无 `fastrpc` driver/of_node） | 若 Stage 1→2→3 全部就绪、守护进程确认收到并成功响应了 `apps_std` 对 `/vendor/etc/sensors/sns_reg_config` 和 `sky_bma4xy_first_0.json` 的读取，但 `accel`/`ambient_light`/`mag` 仍全为空，则说明除 registry 外另存在总线/电源轨/硬件门控阻塞。 |
| H2 | 仅添加 DT 节点并加载 `fastrpc.ko`（无用户态守护进程）**不足以**让 `accel` 出现 | `drivers/misc/fastrpc.c` 不主动发起 `INIT_ATTACH_SNS` 或监听 reverse RPC；`adsp.b20:0x16cc9e` 等待用户态 `SSCRPCD UP Signal` | **Stage 1 直接可反证**：若仅加 DT + `insmod fastrpc.ko` 后 `accel` 立刻非空，则推翻 H2（说明内核通道本身即可唤醒固件内置回退）。 |
| H3 | `sensors_pd` 附着使用 `FASTRPC_IOCTL_INIT_ATTACH_SNS`（`SENSORS_PD = 2`），而非 `INIT_CREATE_STATIC` | `adsp.b20` 使用 `fastrpc_sprocess.c` / `fastrpc_kprocess_createk`（非 `adsp.b29` AudioPD 的 `fastrpc_dsp_process_static_pd.c` / `fastrpc_uprocess.c`） | ① Android 只读反查 `/vendor/bin/sscrpcd` 与 `libadsprpc.so`；② Stage 2 实机调用 `FASTRPC_IOCTL_INIT_ATTACH_SNS`：若返回错误而 `INIT_CREATE_STATIC("sensorspd")` 成功，则推翻 H3 并切换至 `INIT_CREATE_STATIC`。 |
| H4 | `hw_platform=QRD` 与 `board_id=S88029JA1` 在主线 Linux 下无法由原生 `/sys/devices/soc0/hw_platform` 和 `/sys/firmware/devicetree/base/project-info/boardid` 直接提供 | `drivers/soc/qcom/socinfo.c` L817-935；`dts/sm4450-xiaomi-sky.dts` 无 `project-info` | Stage 3 日志：若 `apps_std` 收到 `fopen("/sys/devices/soc0/hw_platform")` 返回 `ENOENT`，可立刻在 listener 日志中直接证实；若固件读取了 `hw_platform=QRD` & `soc_id=568` 但缺 `board_id`，则 `accel`/`ambient_light` 应上线而 `mag` 仍为空（精准区分 `board_id` 的独立作用！）。 |
| H5 | `sns_reg_config` 中的 `property=persist.vendor.sensors.enable.property*` 不是 `sky_*.json` 过滤的必需条件 | 全部 60 个 JSON `"config"` 块均不含 `property` 键；`adsp.b20:0x16c026` 有 `skip loading properties file` | Stage 3 实机测试：若 `apps_std` 未实现 `libsns_registry_skel` 属性调用但 `REG INIT` 完成且 `accel` 上线，则证实 H5；若 listener 收到对 `sns_registry_slim` 的反向调用并卡死，则推翻 H5 并补齐最小只读属性响应（返回空字符串）。 |

---

## 3. 主线内核 FastRPC、DT Binding 与 SM4450 实机 DT 审计

审计基线：
- 内核树（只读）：`/root/sky-build/linux-7.3-2d2255712702`
  - `drivers/misc/fastrpc.c`（2817 行）
  - `include/uapi/misc/fastrpc.h`（172 行）
  - `Documentation/devicetree/bindings/misc/qcom,fastrpc.yaml`
  - `include/dt-bindings/firmware/qcom,scm.h`
  - `arch/arm64/boot/dts/qcom/sm4450.dtsi`（702 行，无 `remoteproc_adsp` 与 `fastrpc`）
- 仓库与原厂 DT：
  - `dts/sm4450-xiaomi-sky.dts`（3477 行，`remoteproc_adsp` 位于 L698-781，`glink-edge` 无 `fastrpc` 子节点）
  - `out/tmp/android-live.dts`（24677 行，本机 Redmi 12 5G `sky` 运行时反编译原厂 DT）

### 3.1 逐项技术核对（全部源自本机资料，零跨 SoC 照抄）

| 核对维度 | 主线 `drivers/misc/fastrpc.c` / Binding 要求 | 本机 `out/tmp/android-live.dts` 实证 | 当前 `#93` 状态与差距 |
|---|---|---|---|
| **RPMSG 通道匹配** | `fastrpc_driver`（L2777-2785）**仅设置 `.of_match_table`**（`qcom,fastrpc` / `qcom,kaanapali-fastrpc`），**没有** `rpmsg_device_id id_table`。必须由 `glink-edge` 下存在匹配 `qcom,glink-channels = "fastrpcglink-apps-dsp"` 且 `compatible = "qcom,fastrpc"` 的 DT 子节点，GLINK 才会给 rpmsg 设备挂上 `of_node` 并触发 probe。 | L7983-7987：`remoteproc-adsp@03000000/glink-edge/qcom,msm_fastrpc_rpmsg` 中 `qcom,glink-channels = "fastrpcglink-apps-dsp"`。 | `#93` 已有 `MODALIAS=rpmsg:fastrpcglink-apps-dsp`，但因 `dts/sm4450-xiaomi-sky.dts` 缺 `fastrpc` 节点，导致 `of_node` 缺失，即使加载 `fastrpc.ko` 也无法绑定。 |
| **Domain（`label`）** | `fastrpc_rpmsg_probe`（L2548-2559）必须读取字符串属性 `label`，映射：`adsp` → `ADSP_DOMAIN_ID (0)`，`sdsp` → `SDSP_DOMAIN_ID (2)`。SM4450 无独立 SDSP，`sensors_pd` 位于 ADSP 内，因此**必须为 `label = "adsp"`**。 | L7973 `glink-edge` `label = "adsp"`；L7761-7763 `qcom,adsp-remoteheap-vmid`、`qcom,fastrpc-adsp-sensors-pdr`；`adsp.b20:0x14f9d2` `msm/adsp/sensor_pd`。 | 缺失，需填 `label = "adsp"`。 |
| **Context Banks 与 IOMMU SID** | 子节点匹配 `compatible = "qcom,fastrpc-compute-cb"`（`fastrpc_cb_probe` L2366-2420）。`reg` 存入 `sess->sid`，`default_soc_data.sid_pos = 32`（L2508），`fastrpc_buf_alloc`（L521-522）将 `(u64)sess->sid << 32` 叠加到 DMA 地址高位供 DSP 选择 SMMU context bank；`qcom,nsessions` 指定共享会话数。 | L7769-7795 + L783（phandle `0x2f` = `apps_smmu@15000000`）：<br>• `cb1`: `iommus = <&apps_smmu 0x1003 0x0>; dma-coherent;` → `reg = <3>`<br>• `cb2`: `iommus = <&apps_smmu 0x1004 0x0>; dma-coherent;` → `reg = <4>`<br>• `cb3`: `iommus = <&apps_smmu 0x1005 0x0>; dma-coherent; shared-cb = <0x04>;` → `reg = <5>; qcom,nsessions = <4>;` | `dts/sm4450-xiaomi-sky.dts` 中 `apps_smmu` 已配置 `#iommu-cells = <2>`，且 `q6apmdai`（`0x1001 0x0`）已成功挂入 `iommu group 11`（`base.txt`）。仅缺 `compute-cb@3/4/5` 节点（共提供 `1+1+4 = 6` 个并发 session）。 |
| **保留内存与 VMID** | `fastrpc_rpmsg_probe`（L2561-2581）通过 `memory-region` 初始化远端堆 CMA（`of_reserved_mem_device_init_by_idx`），读取 `qcom,vmids` 并在 `INIT_CREATE_STATIC` 路径（L1496）调用 `qcom_scm_assign_mem`（需 `qcom_scm_is_available()`，本机 `scm` 已就绪）。对 `ADSP_DOMAIN_ID`，probe 阶段**不**调用 `qcom_scm_assign_mem`（仅 `SDSP_DOMAIN_ID` 在 L2583 调用）。 | L304-311：`adsp_heap_region`（`shared-dma-pool`, `alloc-ranges = <0 0 0 0xffffffff>`, `reusable`, `alignment = <0 0x400000>`, `size = <0 0xc00000>` = 12 MiB）；L7748-7752 `qcom,msm-adsprpc-mem` 引用它；L7761 `qcom,adsp-remoteheap-vmid = <0x16 0x25>`（对应主线 `QCOM_SCM_VMID_LPASS=0x16`、`QCOM_SCM_VMID_ADSP_HEAP=0x25`）。 | 当前 `dts/sm4450-xiaomi-sky.dts` 的 `&reserved_memory` 未定义 `adsp_heap_mem`。因属性为 `reusable`，不永久占用 RAM 且不与任何 `no-map` 区域冲突。 |
| **安全域与权限（`qcom,non-secure-domain`）** | `fastrpc.c` L2599-2614：对 `ADSP_DOMAIN_ID`，驱动**只创建一个** misc 设备节点：`qcom,non-secure-domain` 存在时创建 **`/dev/fastrpc-adsp`**（`secure=false`），省略时创建 **`/dev/fastrpc-adsp-secure`**（`secure=true`）。两种情况下均有 `fdev->secure == cctx->secure`，故 `is_session_rejected()`（L1433-1449）**均不拒绝**。miscdev 默认权限为 root `0600`。 | Android `sscrpcd` 以 `user system` 打开 `/dev/adsprpc-smd-secure`（Android 下游驱动同时建两个节点并通过 SELinux 限制）。主线 `kodiak.dtsi`/`hamoa.dtsi`/`sm8550.dtsi`/`sm6350.dtsi` 的 ADSP 节点统一声明 `qcom,non-secure-domain;` 创建 `/dev/fastrpc-adsp`（开源 `fastrpcd` 兼容 `/dev/fastrpc-adsp` 与 `-secure`）。 | 候选 DTS 采用主线标准 `qcom,non-secure-domain;`（节点名 `/dev/fastrpc-adsp`，root 权限访问）。若后续用户态工具硬编码 `-secure`，只需移除该单行布尔属性或建符号链接验证，不涉及 SID/内存变更。 |
| **内核模块** | `CONFIG_QCOM_FASTRPC=m`（缓存内核树已编译出 `/root/sky-build/linux-7.3-2d2255712702/drivers/misc/fastrpc.ko`，48,328 字节；另有 `drivers/soc/qcom/socinfo.ko`，39,880 字节）。 | — | `#93` rootfs 无 `/lib/modules`；Stage 1 实验可直接把 `#93` 同源 `fastrpc.ko` 放到 `/tmp/` 执行 `insmod`，**无需重编内核 `Image` 或改 rootfs**。 |
| **用户态 Listener 与 Attach 协议** | UAPI 提供 `FASTRPC_IOCTL_INIT_ATTACH`（`ROOT_PD=0`）、`FASTRPC_IOCTL_INIT_ATTACH_SNS`（`SENSORS_PD=2`，`_IO('R', 8)`）、`FASTRPC_IOCTL_INIT_CREATE_STATIC`（`USER_PD=1`）、`FASTRPC_IOCTL_INVOKE`（`_IOWR('R', 3, ...)`）。反向 RPC 并非内核主动推送，而是由用户态守护进程循环调用 `FASTRPC_IOCTL_INVOKE`（面向 `adsp_default_listener` 静态句柄）阻塞拉取 DSP 的 `apps_std` 请求并回写结果。 | `adsp.b20`：`fastrpc_sprocess.c` + `fastrpc_kprocess_createk` + `adsp_default_listener_register` + `apps_std`；`sensors.ssc.so` 另含 `createstaticpd:sensorspd&_dom=adsp`（见 §2.8 H3）。 | `#93` 当前无任何 FastRPC 守护进程。 |

### 3.2 三阶段严格分离（禁止混为一谈）

| 阶段 | 目标 | 引入的单一变量 | 预期可观测结果 | 是否预期 `accel` 非空 |
|---|---|---|---|---|
| **Stage 1（创建节点）** | 验证内核 `fastrpc` 驱动绑定 `fastrpcglink-apps-dsp`、挂载 `compute-cb@3/4/5` IOMMU 组并创建 `/dev/fastrpc-adsp` | 仅增加隔离测试 DTB 中的 `fastrpc` + `adsp-heap` 节点，并 `insmod /tmp/fastrpc.ko` | `/sys/bus/rpmsg/devices/*fastrpc*/driver` 与 `of_node` 存在；`/dev/fastrpc-adsp` 出现；`dmesg` 无 SMMU fault / ADSP 异常；音频、充电、Wi-Fi 正常 | **否**（预期 `timer=1`, `accel=0`；**仅有 `/dev/fastrpc*` 节点不算通过 T1-R1**） |
| **Stage 2（附着 `sensors_pd`）** | 验证用户态可打开 `/dev/fastrpc-adsp` 并成功附着 `sensors_pd`（验证 `INIT_ATTACH_SNS` vs `INIT_CREATE_STATIC("sensorspd")`） | 在 Stage 1 基础上运行最小只读附着测试程序（不提供文件服务，不写 persist） | `ioctl(FASTRPC_IOCTL_INIT_ATTACH_SNS)`（或确认后的静态 PD ioctl）返回 `0`；ADSP 不崩溃、不触发 SSR/PDR、无 SMMU fault | **否**（尚无 `apps_std` 文件服务，registry 无法读入 `sns_reg_config`） |
| **Stage 3（提供文件/条件服务）** | 运行开源/最小 Linux `apps_std` listener（如 `qcom/fastrpc` 的 `sensorspd` 或精简 reverse-RPC 守护进程），提供只读 `/vendor/etc/sensors/*`、真实硬件来源的 `soc_id=568`/`hw_platform=QRD`/`board_id=S88029JA1` 与隔离临时 `output` 目录（如 `/tmp/m15-reg-out`，**绝不写 Android persist**） | 在 Stage 2 基础上启动 `apps_std` reverse-RPC 监听并提供配置/条件文件 | Listener 日志观察到 DSP 读取 `sns_reg_config` 与 `sky_bma4xy_first_0.json` 等；原探针 `m15-ssc-probe` 复测 **`accel` 连续三次返回非空 SUID**，同时检查 `mag`、`ambient_light`、`registry`、`timer` | **是**（满足此项且基线健康全过，才进入 T2） |

---

## 4. 最小 Android 只读采集清单（按需补充）

本机 `out/tmp/android-live.dts` 已完整覆盖 Stage 1 所需的全部 SM4450 FastRPC DT 参数，因此 **Stage 1 不被任何缺口阻塞**。仅在进入 **Stage 2 / Stage 3 前**，建议 Operator 在原厂 Android 下执行以下 **4 条只读命令**，一次消解 H3/H4/H5 三个剩余小疑问（均不修改分区、不读取/复制工厂校准数值）：

1. **确认原厂 `sscrpcd` 的附着方式（验证 H3：`INIT_ATTACH_SNS` vs `INIT_CREATE_STATIC`）**：
   ```sh
   adb shell "su -c 'strings /vendor/bin/sscrpcd | grep -iE \"sensorspd|fastrpc|adsprpc|attach|static|listener\" | head -n 60'"
   ```
2. **确认原厂 `/sys/devices/soc0/*` 实际返回文本格式（验证 H4）**：
   ```sh
   adb shell "for f in hw_platform platform_subtype platform_subtype_id platform_version soc_id revision; do echo ===\$f===; cat /sys/devices/soc0/\$f 2>&1; done"
   ```
3. **确认原厂是否设置了 `sns_reg_config` 中的两条 `property=`（验证 H5）**：
   ```sh
   adb shell "getprop | grep -i 'persist.vendor.sensors'"
   ```
4. **仅列文件名确认原厂已生成的 registry 组清单（严禁 `cat`/复制校准文件内容）**：
   ```sh
   adb shell "su -c 'ls -1 /mnt/vendor/persist/sensors/registry/registry'"
   ```

---

## 5. 首个最小单变量 A/B 实验方案（Stage 1：隔离 DTB + `fastrpc.ko`）

### 5.1 候选 DTS Diff 与隔离离线编译验证

因本机 `out/tmp/android-live.dts` 已完整证明全部 SM4450 FastRPC DT 参数，已生成独立候选 diff（**未修改仓库 `dts/sm4450-xiaomi-sky.dts`、内核树、补丁或镜像**）：

- 候选 diff：`out/tmp/m15-t1-r1/sm4450-xiaomi-sky-fastrpc.diff`（1,930 字节）
- 变更内容（仅 3 处）：
  1. `#include <dt-bindings/firmware/qcom,scm.h>`
  2. `&reserved_memory` 内新增 `adsp_heap_mem: adsp-heap`（12 MiB `reusable` `shared-dma-pool`，对齐 `0x400000`，范围 `<0 0 0 0xffffffff>`，与 `out/tmp/android-live.dts` L304-311 一致）
  3. `&remoteproc_adsp/glink-edge` 内新增 `fastrpc`（`compatible = "qcom,fastrpc"`、`qcom,glink-channels = "fastrpcglink-apps-dsp"`、`label = "adsp"`、`memory-region = <&adsp_heap_mem>`、`qcom,vmids = <QCOM_SCM_VMID_LPASS QCOM_SCM_VMID_ADSP_HEAP>`、`qcom,non-secure-domain;` 及 `compute-cb@3/4/5` 对应 `0x1003`/`0x1004`/`0x1005` + `qcom,nsessions = <4>` + `dma-coherent`，与 `out/tmp/android-live.dts` L7759-7796 & L7983-7987 一致）
- 离线隔离验证结果（在 `out/tmp/m15-t1-r1/` 副本上执行 `KDIR=/root/sky-build/linux-7.3-2d2255712702 tools/dtsbuild.sh`）：
  - 基线副本 `sm4450-xiaomi-sky.orig.dtb`：65,258 字节，2 条既有 `graph_child_address` 告警；
  - 候选副本 `sm4450-xiaomi-sky-fastrpc-candidate.dtb`：66,020 字节，**0 错误、0 新增告警**；
  - `dtc -I dtb -O dts` 反编译核对确认 `memory-region`、`qcom,vmids = <0x16 0x25>` 与 `compute-cb@3/4/5` 的 `apps_smmu` phandle 与 SID 全部正确解析。

### 5.2 前置条件

1. 基线 A（`#93` 原版 boot 镜像与 DTB，无 `fastrpc` 节点、无 `fastrpc.ko`）数据已存档于 `out/tmp/m15-t1/{base,matrix,late}.txt`。
2. 核对 `/root/sky-build/linux-7.3-2d2255712702/drivers/misc/fastrpc.ko` 的 `vermagic` 与 `#93` 实机 `uname -r`（`7.3.0-sky`）及 `utsrelease` 完全匹配（`modinfo` 核对）。
3. 使用 `#93` 原版内核 `Image` + `out/tmp/m15-t1-r1/sm4450-xiaomi-sky-fastrpc-candidate.dtb` 打包**临时测试** boot 镜像（`out/tmp/m15-t1-r1/boot-fastrpc-test.img`），**仅通过 `fastboot boot` 临时引导，严禁 `fastboot flash` 刷入分区，严禁修改 rootfs 或挂载 Android `persist`**。

### 5.3 实验执行命令（Operator 上机步骤）

#### 步骤 1：临时打包并临时引导（WSL / 主机侧）
```bash
# 仅核对 vermagic 一致性（不修改内核树）
modinfo /root/sky-build/linux-7.3-2d2255712702/drivers/misc/fastrpc.ko | grep -E 'vermagic|depends'

# 使用与 #93 相同的 mkbootimg 流程，仅替换 DTB 为 out/tmp/m15-t1-r1/sm4450-xiaomi-sky-fastrpc-candidate.dtb
# 输出到 out/tmp/m15-t1-r1/boot-fastrpc-test.img（不覆盖正式 boot 镜像）
# 随后通过 fastboot boot 临时引导：
fastboot boot out/tmp/m15-t1-r1/boot-fastrpc-test.img
```

#### 步骤 2：开机后基线检查与加载 `fastrpc.ko`（设备侧，全在 `/tmp`）
```bash
# 1) 推送同源 fastrpc.ko 到 /tmp（不写 /lib/modules）
# scp /root/sky-build/linux-7.3-2d2255712702/drivers/misc/fastrpc.ko <device>:/tmp/

# 2) 加载前确认 DT 已生效且 rpmsg 设备已挂上 of_node
ls -la /sys/bus/rpmsg/devices/*fastrpc*
ls -la /sys/bus/rpmsg/devices/*fastrpc*/of_node
cat /sys/bus/rpmsg/devices/*fastrpc*/of_node/compatible /sys/bus/rpmsg/devices/*fastrpc*/of_node/label; echo
cat /sys/class/remoteproc/remoteproc0/state

# 3) 加载 fastrpc.ko 并采集内核日志与设备节点
sudo insmod /tmp/fastrpc.ko
dmesg | grep -iE 'fastrpc|iommu|smmu|adsp|remoteproc|glink' | tail -n 80
ls -la /sys/bus/rpmsg/devices/*fastrpc*/driver
ls -la /dev/fastrpc*
```

#### 步骤 3：使用原探针复测与基线健康回归检查
```bash
# 1) 原探针 m15-ssc-probe 复测（确认 Stage 1 是否影响 SUID，检验 H2）
for dt in timer registry sns_registry accel mag ambient_light; do
    echo "=== $dt ==="
    /tmp/m15-ssc-probe "$dt" || echo "rc=$?"
done

# 2) 音频 / 充电 / Wi-Fi / ADSP 健康基线检查
cat /sys/class/remoteproc/remoteproc0/state /sys/class/remoteproc/remoteproc1/state
aplay -l
cat /sys/class/power_supply/*/status 2>/dev/null || true
ip -br link show wlan0
```

### 5.4 成功条件与停止条件

- **Stage 1 成功条件**（解锁 Stage 2 的前置验收，**不等于进入 T2**）：
  1. `/sys/bus/rpmsg/devices/*fastrpc*/of_node` 与 `/sys/bus/rpmsg/devices/*fastrpc*/driver` 均存在；
  2. `/dev/fastrpc-adsp` 节点成功创建，且 `dmesg` 显示 3 个 `compute-cb`（`0x1003`/`0x1004`/`0x1005`）正常加入 IOMMU 组、无 `arm-smmu` fault、无 `fastrpc` probe 错误；
  3. ADSP（`remoteproc0`）与 WPSS（`remoteproc1`）保持 `running`，`aplay -l`、充电状态与 `wlan0` 均无回归；
  4. 原探针 `timer` 仍返回 1 个 SUID（验证 QMI/QRTR 通道不受 FastRPC 绑定干扰）。若 `accel` 仍为空，则进一步证实 H2，顺理进入 Stage 2；若 `accel` 意外非空，连测三次记录现象。
- **停止 / 中止条件**（满足任一条立即中止并回退）：
  1. `insmod fastrpc.ko` 引发 kernel oops、panic、hang 或 `arm-smmu` unhandled context fault；
  2. `remoteproc0`（ADSP）发生 crash / fatal / wdog / SSR 重启；
  3. 音频（`aplay -l` 丢失）、充电状态异常、Wi-Fi 断连或 `timer` SUID 丢失。

### 5.5 回退步骤（零持久改动）

1. Operator 实核 #93 未启用 CONFIG_MODULE_UNLOAD，不能 rmmod。删除模块文件也不会解除绑定。
2. 正常回退时 sync、reboot -f 回 Android，adb reboot bootloader，确认设备后 fastboot boot out/sky-debian/sky-debian-boot-v4.img。若内核崩溃或挂死，禁止先进入 Android，依 Operator 手册 §6 保全 pstore。

### 5.6 后续单变量递进路线（待 Stage 1 与 §4 Android 只读信息确认后展开）

- **Stage 2（单变量：用户态最小附着探针）**：在 Stage 1 通过的环境中，仅运行极简 C 探针调用 `open("/dev/fastrpc-adsp")` + `ioctl(FASTRPC_IOCTL_INIT_ATTACH_SNS)`（或按 §4 核对结果测试 `INIT_CREATE_STATIC("sensorspd")`），验证附着返回 `0` 且无 SMMU/ADSP 异常。
- **Stage 3（单变量：最小 `apps_std` reverse-RPC listener）**：在 Stage 2 通过后，运行开源 `qcom/fastrpc`（`sensorspd`）或最小用户态 `apps_std` listener，仅映射只读配置文件（`/vendor/etc/sensors/{sns_reg_config,config/*.json}`）、真实硬件推导的只读条件文件（`soc_id=568`, `hw_platform=QRD`, `board_id=S88029JA1`，绝不伪造）和临时可写输出目录（`/tmp/m15-reg-out`，绝不触碰 Android `persist`）。使用原探针连续三次验证 `accel` 非空，同时核对 `mag`、`ambient_light`、`registry`、`timer` 与系统健康，达标后方可进入 T2。
