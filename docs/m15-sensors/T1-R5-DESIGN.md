# M15-T1-R5 · Registry 就绪后定位 accel 与 mag 空列表诊断设计

- **基线**：`36a343b`（M15-T1-R4 已验收）、Linux `7.3.0-sky #93` + R1 临时 DT + `fastrpc.ko` + R4 隔离 listener（`tools/m15-ssc-listener/`）+ T1 原探针（`tools/m15-ssc-probe.c`）
- **优先对象**：BMA4xy 加速度（`accel`），以 QMC630x 磁场（`mag`）与 R4 已可见的 `ambient_light` SUID 交叉验证
- **边界声明**：本轮为纯离线分析与只读诊断工具交付，不触碰设备、GPIO、AP 总线、真实 Android `persist`、内核树、DTS、rootfs 或 M14；不分发厂商配置或固件；不订阅持续传感器数据流；不修改 Registry；不伪造校准文件；不 `commit/push`。

---

## 1. R4 实测证据核对（离线已证实事实）

核对 `out/tmp/m15-t1-r4/review/` 全部日志（`listener.log`、`parallel.txt`、`late.txt`、`health.txt`、`delayed.txt`、`final-names.txt`、`group-diff.txt`）、`docs/workflow/reviews/M15-T1-r4-review.md`、`out/tmp/m15-t1-r1/registry-names.txt`、`out/tmp/m15-android/sensors/config/` 与本机 `out/tmp/m15-t1/adsp/adsp.b*` 分段，可确认以下客观事实：

### 1.1 运行上下文与时间线

| 阶段 / 证据文件 | `uptime` (s) | 关键实测事实 |
|---|---:|---|
| R3 失败残留 | ~1550 | 同一次启动内，此前 R3 运行曾产生 1778 次 `temp.json` 策略拒绝（`rc=39`），ADSP 未重启 |
| R4 基线（启动前） | < 2798.57 | `timer=1`，`registry=0`，`accel=0`；无 Android persist 挂载（`NO_PERSIST_MOUNT`） |
| R4 listener 运行 | 2798.57–2823.77 | `--run-live --duration-s 25`，`attach=1.669ms`、`init2=0.701ms`、`open=1.569ms`、`register=0.660ms`；总请求 1886（`remotectl=1`、`apps_std=1885`、`unknown=0`）；`ro_cfg_opens=61`、`virt_id_opens=7`、读取 `116617 B`；`policy_denials=0`、`os_errors=0`、`bad_requests=0` |
| 组生成速度（`listener.log` + `parallel.txt`） | 2798.6–2799.6 | 第 `30.652 ms` 起 `remotectl_open(apps_std)`；第 `39.342 ms` 首次 `stat(sns_reg_version)` 触发唯一去重错误 `ALLOWLIST_ENOENT rc=2`（共 10 次至 `41.635 ms`，随后 `w` 创建 10 B 成功）；第 `446.121 ms` 触发日志条数上限（`log_emitted=384, log_suppressed=1503`），**1 秒内即完成 243 次 `temp.json -> registry/<group>` 重命名并稳定在 182 个非空组（`52838 B`，0 空组，0 残留 temp）**，`elapsed=1..8` 逐秒均为 `groups=182` |
| 运行中并行探测（`parallel.txt`） | 2806.77–2808.82 | `timer` PASS (`count=1`)、`registry` PASS (`count=1`)、`ambient_light` PASS (`count=1`)；`accel` 连续 3 次 EMPTY (`count=0, rc=7`)、`mag` EMPTY (`count=0, rc=7`) |
| 第 19 秒复查（`late.txt`） | 2818.01 | `ambient_light` PASS (`count=1`)；`accel`、`mag`、`interrupt`、`accel_cal` 均 EMPTY (`count=0, rc=7`)；关键组文件大小非零（`bma4_0_platform.config=860`、`bma4_0.accel=81`、`bma4_0.accel.config=229`、`bu27030_0_platform.config=867`、`qmc630x_0_platform.config=914`、`sx933x_0_platform.config=910`） |
| 退出后健康与扩展扫描（`health.txt`） | 2837.65 | 退出后约 14 s：`timer`、`registry`、`ambient_light`、`async_com_port` **4 项 PASS**；`accel`、`mag`、`interrupt`、`dae`、`sar`、`accel_cal`、`mag_cal`、`device_orient` **8 项 EMPTY**；ADSP/WPSS/systemd/Wi-Fi/ALSA 正常，历史 SMMU 故障维持 5 条不变 |
| 退出后延迟复查（`delayed.txt`） | 2877.50 | 退出后约 54 s：`registry`、`ambient_light`、`timer` 仍为同一 SUID；`accel`、`mag` 仍为空；`taint=0` |

### 1.2 R4 实测可见 SUID 与空列表对照

| Datatype | R4 实测结果 | SUID (`high / low`) | 备考 |
|---|---|---|---|
| `timer` | PASS (`count=1`) | `0xd708b9787c3bb68a / 0x316563ee7e3ba813` | R4 启动前已存在 |
| `registry` | PASS (`count=1`) | `0xe12754a7007f2759 / 0x5e2541b4701e2275` | R4 首次上线，退出后保持 |
| `async_com_port` | PASS (`count=1`) | `0x738a8c910fd127c5 / 0x46670b152915b0a9` | R4 退出后 `health.txt` 实测可见（证明 SSC 异步串口/I2C 通道服务已注册） |
| `ambient_light` | PASS (`count=1`) | `0xe4ccdbe22a2aa3a2 / 0xe9113fb7147aee96` | **当前仅证明 SUID 存在，尚未读取其 `NAME`/`VENDOR`/`AVAILABLE`/`PHYSICAL_SENSOR` 属性，也未采样** |
| `accel`, `mag`, `interrupt`, `dae`, `sar`, `accel_cal`, `mag_cal`, `device_orient` | EMPTY (`count=0, rc=7`) | 无 | 均为协议有效的 `SNS_SUID_EVENT(count=0)`，非传输失败或超时 |

### 1.3 `7/8` 关键组、`181` 同名项与差异文件核实

核对 `out/tmp/m15-t1-r4/review/group-diff.txt`（`android 187, R4 182, nonempty 182, bytes 52838, shared 181`）与 `out/tmp/m15-t1-r1/registry-names.txt`、`out/tmp/m15-android/sensors/config/`、`adsp.b*`：

1. **为什么仅 R4 有 `.mcps`（R4 only `['.mcps']`）？**
   - `out/tmp/m15-android/sensors/config/ravelin_power_0.json` 中显式定义了顶层组 `".mcps"`（`owner: "power_manager"`, `low_svs_d1/low_svs/svs/nominal/turbo`），因此 `sns_registry` 正常生成了隐藏文件 `.mcps`。
   - 原厂 Android 同样存在该文件（M15-T1-R2 采集的 `sscrpcd` 日志已直接记录访问 `/mnt/vendor/persist/sensors/registry/registry/.mcps`）；仅因 R1 生成 `registry-names.txt` 时未使用显示点文件的方式，导致 `.mcps` 未出现在 187 项列表中。**`.mcps` 不是异常，反而证明 `ravelin_power_0.json` 已被正确解析。**

2. **为什么 R4 关键组为 `7/8`（缺 `sensors_registry`）？**
   - `adsp.b20` 字符串中存在 `sensors_registry` 与 `sns_reg_config`、`temp.json` 邻接，属于旧版或辅助注册表文件名；R4 在不具备 `sensors_registry` 的情况下，已经完整解析全部 60 个 JSON（包括按虚拟身份 `hw_platform=QRD`、`soc_id=568`、`board_id=S88019BP1` 精确匹配 `sky_qmc630x_0_WITH-NFC.json` 并跳过 `__NO-NFC.json`），且 `registry` SUID 与 `ambient_light` SUID 均正常上线。
   - **结论**：`sensors_registry` 缺失没有阻塞 `sns_registry` 启动；但不能仅凭此断定其对所有子模块零影响，仍需在干净启动中保持真实生成行为，不得伪造。

3. **Android 独有的 5 个校准/持久化文件是否阻塞 `accel` / `mag` 发现？**
   - `bma4_0_platform.accel.fac_cal.bias_default`
   - `bu27030_0_platform.ambient_light.fac_cal_default`
   - `bu27030_0_platform.ambient_light.fac_leak_cal_default`
   - `sns_mag_cal_persist_s0c0`、`sns_mag_cal_persist_s0c0.bias`
   - **离线证据**：
     1. 检索全部 `adsp.b*` 分段，**`bias_default` 命中次数为 0**；`sensor_devinfo.json` 映射的校准路径为 `bma4_0_platform.accel.fac_cal.bias`、`bu27030_0_platform.ambient_light.fac_cal`、`bu27030_0_platform.ambient_light.fac_leak_cal`（这三者在 R4 的 182 个非空组中已全部生成），并不引用 `*_default`。
     2. **`bu27030_0_platform.ambient_light.fac_cal_default` 与 `fac_leak_cal_default` 同样缺失，但 `ambient_light` SUID 仍在 R4 成功上线**，这构成强反证：缺 `*_default` 文件并不必然阻塞物理驱动发布 SUID。
     3. `sns_mag_cal_persist_s0c0*` 由算法 `sns_mag_cal` 在磁力计上线后运行期按模板 `sns_mag_cal_persist_s%dc%d` 持久化写出，属于“果”而非“因”。
   - **硬性纪律**：**禁止用伪造校准文件或空壳文件补齐 Android 的 187 项文件数**。

4. **`7/8` 与 `181` 同名项的本质局限**：
   - `group-diff.txt` 与 `final-names.txt` 仅核对了**文件名集合与总字节数**（`182` 文件、`52838 B`），**既未比对序列化内容是否被各驱动成功解码，也未证明 `bma4` / `qmc630x` 在 R4 期间确实收到了 `SNS_REGISTRY_READ_EVENT` 并完成了硬件探测**。
   - 此外，R4 仅执行在 R3（1778 次 `temp.json` 拒绝）之后的**同一次 ADSP 生命周期**内（`uptime=2798s`，距 R3 已过约 20 分钟），`sns_registry` 首次就绪时间极晚，无法排除 R3 残留状态或 ADSP 启动初期探测/重试窗口已过的影响。

---

## 2. `tools/m15-ssc-probe.c` 与 `ravelin_default_sensors.json` 审计

### 2.1 `tools/m15-ssc-probe.c` 协议与行为审计

逐行核查 `tools/m15-ssc-probe.c`（L1–L1399）：

| 审计项 | 当前实现 | 离线判定 |
|---|---|---|
| `datatype` 编码 | `sns_suid_req` field `1`（tag `0x0a`），按 CLI 原样发送精确字符串 | 无拼写或截断缺陷；但 `sx933x` 在固件中另有字符串 `sar_sensor`（除 `sar` 外），`bma4` 还有同芯片伴生类型 `motion_detect`、`sensor_temperature`，`bu27030` 另有 `ambient_light_cal_strm`，R4 仅查询了子集 |
| `register_updates` | 固定编码 field `2` = `0` (`false`) | **单次快照语义**：收到首个 `SNS_SUID_EVENT`（哪怕 `count=0`）即刻退出，**无法在同一次会话中捕获延迟异步注册事件** |
| `default_only` | 固定编码 field `3` = `0` (`false`) | 已请求全量非默认过滤列表，不会被 `default_sensors` 过滤误伤；但也缺少与 `default_only=1` 的对照能力 |
| 空事件处理 | 当 `SNS_SUID_EVENT` 中 `suid` 数量为 0 时打印 `EMPTY ... count=0` 并返回 `SSC_EXIT_EMPTY_LIST = 7` | 语义严格且正确；R4 中的 `rc=7` 证明 ADSP `sns_suid_sensor` 明确回复了有效空列表，**排除了 QMI/QRTR 传输失败、协议解析错包或把 ACK 当结果的问题** |
| 异步时序与清理 | 等待 `QMI_RESP` 后继续在 `timeout-ms` 内等待 `SNS_SUID_EVENT`；退出前发 `DEL_LOOKUP` 并 `close()` | 单次查询可靠；但缺乏“先注册监听再跨多秒观察事件到达时间戳”及“对可见 SUID 读取 `SNS_STD_ATTR` 属性”的能力 |

### 2.2 `ravelin_default_sensors.json` 筛选差异与硬件配置交叉对照

核对 `out/tmp/m15-android/sensors/config/ravelin_default_sensors.json`（结合下节从 `libsnsapi.so` 核实的 `SNS_STD_SENSOR_ATTRID` 编号表）：

| Datatype | `ravelin_default_sensors.json` 筛选条件 | 属性含义 | 对 `default_only=0` 查询的影响 |
|---|---|---|---|
| `accel`、`mag`、`motion_detect`、`accel_cal`、`mag_cal` | `attr_0: id=19, val=0` | `SNS_STD_SENSOR_ATTRID_RIGID_BODY == 0` (`DISPLAY`) | **仅在 `default_only=1` 时生效**；`m15-ssc-probe` 发送 `default_only=0`，故空列表**不是** `ravelin_default_sensors.json` 过滤掉已有 SUID 所致 |
| `sensor_temperature` | `attr_0: id=19, val=0`；`attr_1: id=0, val="lsm6dst"` | `RIGID_BODY == DISPLAY` 且 `NAME == "lsm6dst"` | 若 `bma4` 发布温度传感器，`default_only=1` 会因 `NAME != "lsm6dst"` 被滤掉，但 `default_only=0` 仍应可见 |
| `ambient_light`、`proximity` | `attr_0: id=16, val=1` | `SNS_STD_SENSOR_ATTRID_STREAM_TYPE == 1` (`ON_CHANGE`) | 仅影响 `default_only=1` |
| `sar` | `attr_0: id=16, val=1`；`attr_1: id=19, val=0` | `STREAM_TYPE == ON_CHANGE` 且 `RIGID_BODY == DISPLAY` | 同上；同时需补查 `sar_sensor` |

### 2.3 四颗物理器件的 SSC 平台配置与固件线索横向对照

数据全部来自 `out/tmp/m15-android/sensors/config/sky_*.json` 与 `out/tmp/m15-t1/adsp/adsp.b*`：

| 参数 / 特征 | `bma4_0`（优先：`accel`） | `qmc630x_0`（对照：`mag`） | `bu27030_0`（对照：`ambient_light`） | `sx933x_0`（补充：`sar`/`sar_sensor`） |
|---|---|---|---|---|
| R4 SUID 状态 | EMPTY (`count=0`) | EMPTY (`count=0`) | **PASS (`count=1`，属性未证)** | `sar` EMPTY（`sar_sensor` 未查） |
| `bus_type` | `0` (I2C) | `0` (I2C) | `0` (I2C) | `0` (I2C) |
| **SSC `bus_instance`（注意：非 AP Linux 总线号）** | **`1`** | **`2`** | **`2`** | **`2`** |
| `slave_config` / `i3c_address` | `24` (`0x18`) / 无 | `44` (`0x2c`) / **`i3c_address=50`** | `56` (`0x38`) / 无 | `40` (`0x28`) / 无 |
| `min/max_bus_speed_khz` / `reg_addr_type` | `400/400` / `0` (8-bit) | `400/400` / `0` (8-bit) | `400/400` / `0` (8-bit) | `400/400` / `1` (16-bit) |
| `is_dri`（驱动配置） | **`1`** | `0` | `0` | `0` |
| `dri_irq_num` / `is_chip_pin` / `pull` / `trig` | `61` / `1` / `2` / `0` | `113` / `1` / `2` / `0` | `120` / `1` / `2` / `1` | `57` / `1` / `0` / `1` |
| `num_rail` / `rail_on_state` | **`2`** / `2` | `1` / `2` | `1` / `2` | `1` / `1` |
| 供电轨配置键 | `vddio_rail="/pmic/client/sensor_vddio"`（无 `vdd_rail` 键） | `vddio_rail="/pmic/client/sensor_vddio"` | `vddio_rail="/pmic/client/sensor_vddio"` | `vddio_rail="/pmic/client/sensor_vddio"`, `vdd_rail=""` |
| `rigid_body_type` | `0` (`DISPLAY`) | `0` (`DISPLAY`) | `0` (`DISPLAY`) | `0` (`DISPLAY`) |
| 伴生 datatype（配置/固件） | `accel`、`motion_detect`、`sensor_temperature` | `mag` | `ambient_light`、`ambient_light_cal_strm` | `sar` / `sar_sensor` |
| 固件关键日志线索（`adsp.b*`） | `sns_bma4xy_sensor.c`、`sbus_read err`、`async_com_req send failure` | `Failed Open port`、`Failed to enter I3C mode.`、`Read WHO-AM-I error`、`Wrong Chip ID %02x` | `rohm_bu27030`、`bu27030_get_who_am_i ID=0x%x`、`BU27030 HW absent`、`bu27030_publish_available` | `semtech_sx933x_0`、`sar_sensor` |

> **关键警示（避免常见误判）**：
> 1. **SSC `bus_instance` ≠ AP Linux I2C 总线号**：`bma4_0` 的 `bus_instance=1` 与 `qmc630x_0` / `bu27030_0` / `sx933x_0` 的 `bus_instance=2` 均属于 ADSP/SSC 内部 QUP/SE 实例编号，绝不能直接映射到 Linux AP 侧的 `/dev/i2c-1` 或 `/dev/i2c-2`，更不可在 AP 侧去扫描或修改总线。
> 2. **`interrupt` 查询为空 ≠ IRQ 子系统故障**：`sns_interrupt` 是 SEE 内部框架传感器，向 APSS QMI 客户端不暴露公开 SUID 属正常可能；并且 `qmc630x` 配置为 `is_dri=0`（轮询模式）依然为空，说明**不能把 `accel`/`mag` 为空草率归因于 IRQ**。

---

## 3. 假设矩阵（支持证据、反证与最小区分实验）

遵循“先排除状态/时序/可见性，再区分依赖服务、SSC 供电与 SSC 总线探测；不提前归因于硬件、校准或 IRQ”的原则，列出 6 条可检验假设：

| 编号与分类 | 假设内容 | 支持证据 | 反证 / 局限 | 最小区分实验（仅只读/对照） |
|---|---|---|---|---|
| **H1 · 启动时序与 R3 残留状态（最高优先验证）** | R4 运行在 R3（1778 次拒绝）之后的同一次启动且 `uptime=2798s` 才首次令 `sns_registry` 就绪。ADSP 启动期存在超时清理逻辑（`adsp.b22`: `sns_suid_sensor.c:Suid timer fired, set signal to cleanup instances`），`bma4` / `qmc630x` / `sx933x` 可能在早期 registry 缺失窗口内放弃或进入不可恢复状态，而 `bu27030` 保持了持续监听或重入路径。 | 1. R4 明确沿用 R3 后的同一次启动，无干净重启；<br>2. `adsp.b22` 确有 `Suid timer fired, set signal to cleanup instances`；<br>3. `registry` 直到 `uptime=2798s` 才首次上线，远晚于正常开机时间。 | 1. `bu27030` 同样等到 `uptime=2798s` 才获得 Registry，却成功发布了 `ambient_light` SUID；<br>2. 仅靠离线分析无法证明 `bma4`/`qmc630x` 与 `bu27030` 在启动超时上行为不同。 | **干净启动对照**：同一 R1 DT + 同一 `fastrpc.ko` + 同一 R4 listener + 全新空 tmpfs，**跳过 R3**，在开机早期直接运行 R4 listener，比较启动前/组生成后/运行中/退出后的 `accel`/`mag`/`ambient_light`。若干净启动后 `accel`/`mag` 出现，直接证实 H1。 |
| **H2 · `ambient_light` 真实器件身份未验证（基线校验）** | R4 仅拿到 `ambient_light` SUID，尚未证实其就是物理驱动 `rohm_bu27030` 且 `PHYSICAL_SENSOR=true`、`AVAILABLE=true`；若其只是软件/默认占位传感器，则不能据此推出 SSC `bus_instance=2` 与 `sensor_vddio` 已通。 | R4 只运行了 `m15-ssc-probe --lookup ambient_light`，从未发出 `SNS_STD_ATTR_REQ`；离线无法判定该 SUID 背后的 `NAME`/`VENDOR`。 | `adsp.b*` 中 `sns_bu27030_sensor.c` 明确有 `bu27030_get_who_am_i ID=0x%x` -> `BU27030 HW absent` / `bu27030_publish_available` 流程，若为 `rohm_bu27030` 则强烈暗示物理探测已过。 | **只读属性查询（当前启动即可先做）**：用新工具 `m15-ssc-discovery --attrs-suid` 或 `--lookup ambient_light --attrs`（同步对照 `registry`/`timer`/`async_com_port`），检查 `NAME`、`VENDOR`、`TYPE`、`AVAILABLE`、`PHYSICAL_SENSOR`、`STREAM_TYPE`、`RIGID_BODY`、`DRI`。 |
| **H3 · 注册/可用性过滤、延迟事件与命名差异** | (a) 部分传感器可能在 listener 启动后延迟注册，单次 `register_updates=0` 探针错过窗口；(b) `default_only=1` 与 `default_only=0` 行为差异需实证；(c) 某些驱动发布的是伴生名或别名（如 `sar_sensor`、`motion_detect`、`sensor_temperature`、`ambient_light_cal_strm`）。 | 1. `m15-ssc-probe.c` 固定 `register_updates=0`、`default_only=0`；<br>2. 固件中明确存在 `sar_sensor`、`ambient_light_cal_strm`，`bma4` 配置含 `.md`/`.temp`；<br>3. `ravelin_default_sensors.json` 对 `accel`/`mag` 筛 `id=19=0`，对 `ambient_light` 筛 `id=16=1`。 | 1. R4 在第 8 s、第 19 s、退出后 14 s、退出后 54 s 多次重查 `accel`/`mag` 仍空，说明不太可能是短暂数秒延迟；<br>2. `default_only=0` 理论上不受 `default_sensors` 过滤。 | 用 `m15-ssc-discovery` 执行：(1) `--lookup accel --register-updates --wait-ms 5000`（干净启动期间并行）；(2) 对 `ambient_light` 对比 `--default-only` 0 vs 1；(3) `--matrix` 一次补查 `motion_detect`、`sensor_temperature`、`sar_sensor`、`ambient_light_cal_strm`、`resampler`、`remote_proc_state`、`device_mode`。 |
| **H4 · 依赖服务缺失或未就绪** | `bma4`/`qmc630x` 依赖的 SEE 内部服务未就绪（例如 `dae`、`interrupt`、`async_com_port`、`timer`、`registry`、`device_mode`、`remote_proc_state`）。 | `health.txt` 中 `interrupt`、`dae` 返回空；`bma4` 配置 `is_dri=1`（使用中断），`qmc630x` 固件含 `device mode event` 解码。 | 1. `timer`、`registry`、`async_com_port` 在 R4 均已 PASS；<br>2. 固件 `adsp.b20` 无 `sns_dae.proto`，且 `sky` 未生成 DAE 组，说明本机固件不依赖 `dae`；<br>3. `qmc630x` 配置 `is_dri=0` 仍为空，故不能仅用 `interrupt` 为空解释 `accel` 和 `mag` 同时缺失。 | 通过 `--matrix` 查明 `device_mode`、`remote_proc_state`、`resampler` 等框架服务是否可见，并结合干净启动日志确认 `sns_registry` 是否持续服务所有驱动读请求。 |
| **H5 · SSC 侧供电轨差异或开机后电源门控** | (a) `bma4_0` 配置 `num_rail=2`（其余三者为 `num_rail=1`），可能依赖第二路传感器供电（如 `/pmic/client/sensor_vdd`）；(b) Linux `#93` 长时间启动后（`uptime=2798s`）某些启动默认打开但 AP 侧无消费者的 regulator 可能已被内核 `regulator_init_complete` 关闭，或 RPMh 投票未覆盖对应供电轨。 | 1. `bma4_0_platform.config` 明确为 `num_rail=2`，而 `bu27030_0` 为 `num_rail=1`；<br>2. R4 实测发生在 `uptime=2798s`，远超内核 30 s 清理窗口。 | `qmc630x_0` 配置同样是 `num_rail=1` + `/pmic/client/sensor_vddio`（与 `bu27030_0` 完全一致），却依然为空——单靠 `num_rail=2` 无法同时解释 `qmc630x` 为空（除非硬件上 QMC630x 实际共享另一未列出的 VDD 轨，或 `qmc630x` 失败原因独立于 `bma4`）。 | 若 H2 证实 `ambient_light` 是真硬件 `rohm_bu27030`（证明 `sensor_vddio` 已通）且 H1 干净启动后 `accel`/`mag` 仍空，则下一轮再通过只读方式核对板级供电轨与 `sensor_vdd` 状态（本轮不改 DT/regulator）。 |
| **H6 · SSC 侧总线实例与协议探测差异（`bus_instance=1` vs `2` / I3C）** | `bma4_0` 位于 SSC `bus_instance=1`（独立于 `bu27030` 所在的 `bus_instance=2`），而 `qmc630x_0` 虽同在 `bus_instance=2` 但配置了 `i3c_address=50`（`adsp.b22` 有 `Failed to enter I3C mode.` / `Wrong Chip ID %02x`）；两条总线/协议路径在 SSC 侧可能分别受阻（例如 `bus_instance=1` 的 SSC QUP 路由/引脚/时钟，或 `qmc630x` 的 I3C 地址/总线竞争）。 | 1. `bma4_0`（及备选 `lis2hh12_0`）独占 `bus_instance=1`；<br>2. `bu27030_0`、`qmc630x_0`、`sx933x_0` 共用 `bus_instance=2`；<br>3. `qmc630x_0` 是唯一带 `i3c_address=50` 的器件之一（另一为备选 `mmc56x3x_0`）。 | 离线无法看到 ADSP 内部 `sbus_read err` 或 `Failed Open port` 日志；且尚未确认 `bus_instance=2` 上的 `bu27030` 与 `sx933x` (`sar_sensor`) 实际状态。 | 交叉矩阵判决：<br>- 若 `ambient_light` 确证 `rohm_bu27030` 且 `sar_sensor` 可见，但 `accel`/`motion_detect`/`sensor_temperature` 全空 -> 重点分离 `bus_instance=1` / `bma4` 独立路径与 `qmc630x` I3C 路径；<br>- 若 `bus_instance=2` 仅 `bu27030` 可见、`sar_sensor` 与 `mag` 均空 -> 需进一步区分器件级初始化/供电/协议而非单一总线实例。 |

---

## 4. 只读标准属性请求协议核证（禁止猜包）

为在不对设备做任何写入或持续订阅的前提下验证 `ambient_light`（及 `registry`、`timer`、`async_com_port`）的器件身份，本轮直接从本机提取的厂商用户态库 `out/tmp/m15-android/libsnsapi.so` 与 `out/tmp/m15-android/libsns_api.so` 字节级核证了 `SNS_STD_ATTR_REQ` / `SNS_STD_ATTR_EVENT` 线协议：

### 4.1 复用 T1 已验证外层协议

完全复用 `tools/m15-ssc-probe.c` 已在实机验证的传输栈：
- **QRTR 服务**：`SNS_CLIENT_SVC` (`service = 0x190`, `version = 1`)
- **QMI 控制帧**：`SNS_CLIENT_REQ_V01` (`msg_id = 0x0020`, TLV `0x01` 承载 `sns_client_request_msg`，可选 TLV `0x10` `use_jumbo_report = 1` 以避免长属性事件被拆截)；响应 `0x0020`（TLV `0x02` result、TLV `0x10` client_id、TLV `0x11` sns_result）；事件指示支持 **`SNS_CLIENT_REPORT_IND_V01 (0x0021)`** 与 **`SNS_CLIENT_JUMBO_REPORT_IND_V01 (0x0022)`**（`jumbo` 的 payload TLV 长度字段为 2 字节，承载同一个 `sns_client_event_msg` protobuf）。

### 4.2 `sns_std_msgid` 与 `sns_std_attr_*` 字节级核证结果

| 结构 / 枚举 | 核证来源（离线二进制） | 精确值 / 线编码 |
|---|---|---|
| `SNS_STD_MSGID_SNS_STD_ATTR_REQ` | `libsnsapi.so` `sns_std_msgid` 枚举表 (`@ 0x1350e0`) 与 `IsValid` (`@ 0xf08c4`) | **`1`** |
| `SNS_STD_MSGID_SNS_STD_ATTR_EVENT` | 同上 | **`128` (`0x80`)** |
| `SNS_STD_MSGID_SNS_STD_ERROR_EVENT` | 同上（T1 已实机验证） | **`130` (`0x82`)** |
| `sns_std_attr_req` | `libsnsapi.so` `MergePartialFromCodedStream` + `libsns_api.so` nanopb 描述符 | field `2`（tag `0x10`, varint bool）= `register_updates`；**只读单次查询严格编码为 `0` (`false`)**（或空消息，显式写 `0x10 0x00` 保证不订阅持续更新） |
| `sns_std_attr_event` | 同上 | field `1`（tag `0x0a`, repeated LEN submsg）= `attributes` (`sns_std_attr`) |
| `sns_std_attr` | 同上 | field `1`（tag `0x08`, varint int32）= `attr_id`；field `2`（tag `0x12`, LEN submsg）= `value` (`sns_std_attr_value`) |
| `sns_std_attr_value` | 同上 | field `1`（tag `0x0a`, repeated LEN submsg）= `values` (`sns_std_attr_value_data`) |
| `sns_std_attr_value_data` | `libsnsapi.so` `MergePartialFromCodedStream` 比较 tag `#0x0a/#0x12/#0x1d/#0x21/#0x28` 及 `libsns_api.so @ 0x5be7` 描述符 | - field `1`（tag **`0x0a`**, LEN）= `subtype` (`sns_std_attr_value`)<br>- field `2`（tag **`0x12`**, LEN string）= `str`<br>- field `3`（tag **`0x1d`**, fixed32 IEEE-754 float）= `flt`<br>- field `4`（tag **`0x21`**, **wire type 1 = `sfixed64` 8 字节小端有符号整数，非 varint！**）= `sint`<br>- field `5`（tag **`0x28`**, varint bool）= `boolean` |

### 4.3 `SNS_STD_SENSOR_ATTRID` 编号表（核自 `libsnsapi.so @ 0x5871b`）

关键属性 ID 与含义（完整表 0–28 已编入 `tools/m15-ssc-discovery/m15_ssc_proto.c`）：
- `0=NAME`、`1=VENDOR`、`2=TYPE`、`3=AVAILABLE`、`4=VERSION`、`5=API`
- `6=RATES`、`7=RESOLUTIONS`、`8=FIFO_SIZE`、`11=RANGES`、`12=OP_MODES`
- `13=DRI`、`14=STREAM_SYNC`、`16=STREAM_TYPE`（`0=STREAMING, 1=ON_CHANGE, 2=SINGLE_OUTPUT`）
- `17=DYNAMIC`、`18=HW_ID`、`19=RIGID_BODY`（`0=DISPLAY, 1=KEYBOARD, 2=EXTERNAL`）
- `21=PHYSICAL_SENSOR`、`22=PHYSICAL_SENSOR_TESTS`、`23=SELECTED_RESOLUTION`、`24=SELECTED_RANGE`

> **安全边界**：`m15-ssc-discovery` 仅允许向已知 SUID 发送 `SNS_SUID_REQ (512)` 与 `SNS_STD_ATTR_REQ (1, register_updates=false)`，**绝对不发送任何 `SNS_STD_SENSOR_MSGID_SNS_STD_SENSOR_CONFIG (513)` 或采样/流控请求**，不改变传感器运行状态，不触发任何 Registry 写入。

---

## 5. 独立只读诊断工具设计（`tools/m15-ssc-discovery/`）

保留已验收的 `tools/m15-ssc-listener/` 与原 `tools/m15-ssc-probe.c` 原封不动，新增独立 C11 工具 `tools/m15-ssc-discovery/`（构建产物全部输出到 `out/tmp/m15-t1-r5/`）：

- **`m15_ssc_proto.h` / `m15_ssc_proto.c`**：
  - 完整封装 QRTR 发现（含 `NEW_LOOKUP`/`DEL_LOOKUP`/`NEW_SERVER`/`DEL_SERVER`）、QMI `SNS_CLIENT_SVC` 编解码（支持 `0x0020` REQ/RESP、`0x0021` REPORT_IND、`0x0022` JUMBO_REPORT_IND）、`SNS_SUID_REQ`/`EVENT`（支持 `default_only` 与 `register_updates` 开关）、`SNS_STD_ATTR_REQ (1, register_updates=0)` / `SNS_STD_ATTR_EVENT (128)`（支持全部 5 种 `sns_std_attr_value_data` 字段含 `sfixed64` 与嵌套 `subtype`）、`SNS_STD_ERROR_EVENT (130)`。
  - 抽象可注入的 `m15_ssc_transport` 传输接口，便于零设备依赖的确定性单测。
  - 严格隔离机制：过滤无关 QRTR 节点/端口、无关 QMI 事务号、`client_id` 不匹配、无关 `msg_id`、无关 `datatype` 的事件；**绝不把 `QMI_RESP` ACK 当成发现成功**；收到 `DEL_SERVER` 明确报服务端下线；退出前无条件发送 `DEL_LOOKUP` 并关闭套接字。
- **`m15_ssc_discovery.c`**（有界只读 CLI）：
  - `--list [--timeout-ms N]`：列出 QRTR 在线服务；
  - `--lookup <datatype> [--default-only] [--register-updates] [--wait-ms N] [--timeout-ms N] [--attrs]`：
    - 默认单次查询；启用 `--register-updates --wait-ms N`（上限 30000 ms）时，记录**首次与每一次后续 `SNS_SUID_EVENT`** 的单调时钟毫秒数、事件序号、`datatype`、全部 SUID 与最终返回码，窗口结束即发送 `DEL_LOOKUP` 退出；
    - 附加 `--attrs` 时，对发现的每个 SUID 追加一次单发只读 `SNS_STD_ATTR_REQ(register_updates=false)` 并格式化输出解码属性；
  - `--attrs-suid <high_hex>:<low_hex> [--timeout-ms N]`：对指定 SUID 执行单发只读属性查询；
  - `--matrix [--default-only] [--register-updates] [--wait-ms N] [--timeout-ms N] [--attrs]`：有界扫描 R5 精选诊断矩阵（18 项：`timer`, `registry`, `async_com_port`, `ambient_light`, `ambient_light_cal_strm`, `accel`, `motion_detect`, `sensor_temperature`, `mag`, `sar`, `sar_sensor`, `interrupt`, `accel_cal`, `mag_cal`, `device_orient`, `resampler`, `remote_proc_state`, `device_mode`），每项独立会话、独立计时与清理。
- **`m15_ssc_discovery_test.c`**：覆盖非空 SUID（`default_only=0/1` 线字节校验）、有效空列表（`rc=7`）、`register_updates=true` 延迟出现（先空后非空，核验全部事件与时间戳）、双类超时（无 RESP 超时 + 仅收 ACK 无 SUID 事件超时，证实不把 ACK 当结果）、无关事件/端点/`client_id`/`datatype`/`DEL_SERVER`/`SNS_STD_ERROR_EVENT (130)` 过滤、`SNS_STD_ATTR_EVENT` 常规帧与 `JUMBO_REPORT_IND (0x0022)` 帧全类型解码（`str`/`flt`/`sint` 正负 `sfixed64`/`boolean`/`subtype`）与畸形包拒绝，以及 `DEL_LOOKUP` + `close` 退出清理。

---

## 6. 离线推断与待 Operator 上机验证的严格边界

| 类别 | 具体条目 |
|---|---|
| **离线已证实事实** | 1. R4 策略拒绝为 0，1 秒内生成 182 个非空组（52838 B），虚拟身份准确匹配 `QRD`/`568`/`S88019BP1`；<br>2. `.mcps` 来自 `ravelin_power_0.json`，Android 同样存在；<br>3. 固件中无 `bias_default` 引用，`bu27030` 在缺少两个 `*_default` 文件下仍上线；<br>4. `m15-ssc-probe.c` 发送 `default_only=0, register_updates=0`，R4 的 `rc=7` 是协议有效空列表，非 `ravelin_default_sensors.json` 误筛；<br>5. 平台配置差异：`bma4_0` 为 SSC `bus_instance=1, num_rail=2, is_dri=1`；`qmc630x_0` 为 SSC `bus_instance=2, i3c_address=50, num_rail=1, is_dri=0`；`bu27030_0` 为 SSC `bus_instance=2, num_rail=1, is_dri=0`；`sx933x_0` 为 SSC `bus_instance=2, num_rail=1, is_dri=0` 且固件存在 `sar_sensor`；<br>6. `SNS_STD_ATTR_REQ (1)` / `SNS_STD_ATTR_EVENT (128)` / `sfixed64` (`0x21`) 线协议已从 `libsnsapi.so` 与 `libsns_api.so` 字节核证。 |
| **离线推断（未实机证实）** | 1. R3 残留状态与 2798 秒极晚启动可能已导致 `bma4`/`qmc630x` 错过启动期初始化窗口（H1）；<br>2. `ambient_light` SUID 很可能是物理驱动 `rohm_bu27030`（H2），但必须等实机属性读回确认；<br>3. 若干净启动仍仅光感上线，则问题将收窄到 SSC `bus_instance=1` / `bma4` `num_rail=2` 与 `qmc630x` I3C 探测差异（H5/H6）。 |
| **待 Operator 上机验证** | 1. 当前启动中 `ambient_light` / `registry` / `timer` / `async_com_port` 的真实 `SNS_STD_ATTR` 属性（是否 `NAME=rohm_bu27030`, `PHYSICAL_SENSOR=true`, `AVAILABLE=true`）；<br>2. 当前启动中扩展矩阵（`sar_sensor`, `motion_detect`, `sensor_temperature`, `ambient_light_cal_strm`, `resampler`, `remote_proc_state`, `device_mode`）与 `default_only=1` 对照结果；<br>3. **干净启动对照实验**（跳过 R3）中基线、组生成后、运行中、退出后四个时点的原探针与新诊断对比结果。 |

---

## 7. Operator 上机执行方案与停止条件

> **原则**：只使用本机已有 R1 临时 DT、同一 `fastrpc.ko`、已验收的 R4 `m15-ssc-listener`（SHA-256 `0d6f09af...`）、原 `m15-ssc-probe` 与本轮新编译静态 AArch64 `m15-ssc-discovery`。**不挂载真实 Android persist，不修改 DT/内核/rootfs，不自动重试，不单独重启 ADSP。**

### 阶段 A：先复查当前启动残留（不重启，基线取证）

1. **复查原探针状态**：使用原 `/tmp/m15-r2/probe`（或相同基线原探针）复核 `timer`、`registry`、`ambient_light`、`accel`、`mag` 当前返回。
2. **只读属性核验（关键检验 H2）**：上传静态 AArch64 `m15-ssc-discovery` 到 `/tmp/m15-r5/m15-ssc-discovery`（`chmod +x`，先校验 SHA-256），执行：
   - `./m15-ssc-discovery --lookup ambient_light --attrs --timeout-ms 3000`
   - `./m15-ssc-discovery --lookup ambient_light --default-only --timeout-ms 3000`
   - `./m15-ssc-discovery --lookup registry --attrs --timeout-ms 3000`
   - `./m15-ssc-discovery --lookup timer --attrs --timeout-ms 3000`
   - `./m15-ssc-discovery --lookup async_com_port --attrs --timeout-ms 3000`
3. **当前启动扩展矩阵（检验 H3/H4/H6）**：
   - `./m15-ssc-discovery --matrix --timeout-ms 3000`（不加 `--attrs` 或仅对非空项加 `--attrs`）
   - 特别留意 `sar_sensor`、`motion_detect`、`sensor_temperature`、`ambient_light_cal_strm`、`device_mode`、`remote_proc_state`、`resampler` 是否非空。

### 阶段 B：干净启动对照（核心检验 H1，单变量跳过 R3）

1. **完整重启手机**进入同一 Linux `7.3.0-sky #93` + 同一 R1 临时 DT，加载同一 `fastrpc.ko`，准备**全新空 tmpfs**（例如 `/tmp/m15-r5-clean/{ro/sensors,volatile}`，只读拷入同一份 `sns_reg_config` 与 60 个 JSON，确认 `volatile` 初始 0 文件，确认无 persist 挂载）。**严格跳过 R3**。
2. **四个固定检查点（原探针 + 新诊断双轨对照）**：
   - **检查点 1（基线，listener 启动前）**：记录 `uptime`、内核日志基准、SMMU 计数；运行原探针查 `timer`、`registry`、`ambient_light`、`accel`、`mag`，再运行 `m15-ssc-discovery --matrix --timeout-ms 2000`。
   - **检查点 2（启动 R4 listener 后、组生成完成即查）**：启动同一 R4 listener（`--run-live --duration-s 30` 或 `25`，沿用默认拒绝上限 `32/128`），在独立 SSH 中：
     - 先用 `m15-ssc-discovery --lookup accel --register-updates --wait-ms 6000 --timeout-ms 3000` 与 `mag` 观察是否存在延迟注册事件（单次 6 秒有界观察）；
     - 同时统计 `volatile/registry` 非空组数量达到 `182` 的时间点。
   - **检查点 3（listener 运行中）**：
     - 连续 3 次运行**原探针** `m15-ssc-probe --lookup accel --timeout-ms 3000`（记录全部返回码、SUID、`elapsed_ms` 与组数）；
     - 运行原探针查 `mag`、`ambient_light`、`registry`、`timer`；
     - 运行 `m15-ssc-discovery --matrix --attrs --timeout-ms 3000`（仅对非空 SUID 读只读属性，确认 `accel`/`mag`/`ambient_light` 的 `NAME`/`VENDOR`/`PHYSICAL_SENSOR`/`AVAILABLE`）。
   - **检查点 4（listener 正常退出后 15 s 与 ~50 s）**：
     - 核对 listener 退出码、`policy_denials=0`、`final_nonempty_groups=182`、`temp_residual=0`；
     - 用原探针与 `m15-ssc-discovery --matrix --timeout-ms 3000` 复查 `timer`、`registry`、`ambient_light`、`accel`、`mag`；
     - 核对系统健康：内核日志增量、SMMU 故障计数、ADSP/WPSS/systemd/Wi-Fi/ALSA、`taint=0`。

### 判定与立即停止条件

- **进入 T2 评估门槛**：必须同时满足——(1) **原探针** `m15-ssc-probe --lookup accel --timeout-ms 3000` **连续 3 次非空**；(2) `m15-ssc-discovery --lookup accel --attrs` 证实器件身份与 `AVAILABLE=true`；(3) listener 策略拒绝为 0 且全系统健康无新增异常。
- **若干净启动后 `accel` 仍为空**：不要自动重试，不要单独重启 ADSP；根据 `ambient_light` 属性结果与 `motion_detect`/`sar_sensor`/`mag` 矩阵，直接按第 3 节假设矩阵收窄至 H5/H6 供下一轮离线定案。
- **立即停止并留证**：若出现任何 ADSP 重启/崩溃、新增 SMMU 故障、`fastrpc` 错误、listener 非零退出/异常拒绝、内核 `taint` 非 0、或 Wi-Fi/音频异常，立即中止实验，保存 `dmesg`、listener 日志与诊断输出。
