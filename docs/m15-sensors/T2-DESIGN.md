# M15-T2 · BMA4xy 加速度计有限时长采样与六面方向验证设计

- **基线**：M15-T1（R5 干净启动对照）正式验收通过，Linux `7.3.0-sky #93` + R1 临时 DT + `fastrpc.ko` + R4 隔离 listener（已退出后 SUID 仍持续可见）
- **目标器件**：BOSCH `bma4xy`（`datatype="accel"`，R5 实测 `AVAILABLE=true`、`PHYSICAL_SENSOR=true`、`STREAM_TYPE=0(STREAMING)`、`DRI=true`、`RIGID_BODY=0(DISPLAY)`、支持 `12.5/25/50/100/200/400 Hz`）
- **边界声明**：本轮仅处理 `accel`（25 Hz 有限时长采样、静置重力核验与离线六面方向分析）；不设桌面旋转、不碰背光或校准、不订阅其他传感器；保留 T1/R4/R5 工具行为不变；不操作设备、不读 Android persist、不动内核/DTS/rootfs/M14、不分发厂商材料、不 `commit/push`。

---

## 1. 离线协议核证（出处、版本与字节级证据）

所有线协议常量、字段号、类型、时钟换算与释放机制均直接核自本机离线材料（Redmi 12 5G `river_jp` Android 14 `V816.0.13.0.UMWJPXM` 提取的 `out/tmp/m15-android/{libsnsapi.so,libsns_api.so,libssc.so,sensors.ssc.so}`、本机 `out/tmp/m15-t1/adsp/adsp.b*` 及 R5 实机复核日志 `out/tmp/m15-t1-r5/review/{parallel.txt,post-all.txt}`），**无任何猜测包或硬编码 SUID/端口/轴映射**。

### 1.1 外层传输与服务发现（复用 T1/R5 已实机核验协议）

- **QRTR 服务**：`SNS_CLIENT_SVC`（`service = 0x190 (400)`，`version = 1`），运行时通过 `QRTR_CMD_NEW_LOOKUP` 动态获取当前 `node`/`port`，禁止硬编码。
- **QMI 帧**：`SNS_CLIENT_REQ_V01 (0x0020)`（TLV `0x01` payload + TLV `0x10` `use_jumbo_report = 1`）、`SNS_CLIENT_RESP_V01 (0x0020)`（TLV `0x02` result、`0x10` client_id、`0x11` sns_result）、`SNS_CLIENT_REPORT_IND_V01 (0x0021)` 与 `SNS_CLIENT_JUMBO_REPORT_IND_V01 (0x0022)`。
- **前置动态发现与核验**：每次实机启动必须先动态查询 `accel` SUID（要求 `count == 1`，不唯一即停止），再发一次单发只读 `SNS_STD_ATTR_REQ (1, register_updates=0)` 核对：
  - `NAME` (attr `0`) == `"bma4xy"`、`VENDOR` (attr `1`) == `"BOSCH"`、`TYPE` (attr `2`) == `"accel"`（**注**：R5 实测发现 Qualcomm nanopb 编码的 `str` 属性末尾带 `0x00` 字节，导致 R5 输出显示 `"bma4xy?"`；本工具解码字符串属性时显式剥离尾随 NUL 字节，保持严格精确匹配）；
  - `AVAILABLE` (attr `3`) == `true`、`PHYSICAL_SENSOR` (attr `21`) == `true`、`RATES` (attr `6`) 包含 `25 Hz`。
  - 任一项不符立即报错退出，**不发送任何采样配置请求**。

### 1.2 消息 ID 与状态枚举（核自 `libsnsapi.so`）

| 枚举 / 常量 | 离线核证位置 | 精确数值 |
|---|---|---:|
| `SNS_CLIENT_MSGID_SNS_CLIENT_DISABLE_REQ` | `libsnsapi.so` `IsValid @ 0xf95b0` (`cmp w0, #0xa`), `EnumEntry @ 0x135188`; `libssc.so` `ssc_qmi::is_disable_stream_request @ 0x19584` (`cmp w8, #0xa`) | **`10` (`0x0a`)** |
| `SNS_STD_MSGID_SNS_STD_ATTR_REQ` / `ATTR_EVENT` / `ERROR_EVENT` | R5 已核证（`libsnsapi.so @ 0x1350e0`） | **`1` / `128` / `130`** |
| `SNS_STD_SENSOR_MSGID_SNS_STD_SENSOR_CONFIG` | `libsnsapi.so` `IsValid @ 0xbd430`, `EnumEntry @ 0x1343a8` | **`513` (`0x201`)** |
| `SNS_STD_SENSOR_MSGID_SNS_STD_ON_CHANGE_CONFIG` | 同上 | **`514` (`0x202`)** |
| `SNS_STD_SENSOR_MSGID_SNS_STD_SENSOR_PHYSICAL_CONFIG_EVENT` | 同上 | **`768` (`0x300`)** |
| `SNS_STD_SENSOR_MSGID_SNS_STD_SENSOR_EVENT` | 同上；`sensors.ssc.so` `accelerometer::handle_sns_client_event @ 0x51600` (`cmp w8, #0x401`) | **`1025` (`0x401`)** |
| `SNS_STD_SENSOR_SAMPLE_STATUS_UNRELIABLE` | `libsnsapi.so` `IsValid @ 0xbd5f4` (`cmp w0, #4`), `EnumEntry @ 0x134408` | **`0`** |
| `SNS_STD_SENSOR_SAMPLE_STATUS_ACCURACY_LOW` | 同上 | **`1`** |
| `SNS_STD_SENSOR_SAMPLE_STATUS_ACCURACY_MEDIUM` | 同上 | **`2`** |
| `SNS_STD_SENSOR_SAMPLE_STATUS_ACCURACY_HIGH` | 同上 | **`3`** |

### 1.3 Protobuf 线格式（核自 `libsnsapi.so` `MergePartialFromCodedStream` 与 `SerializeWithCachedSizes`）

1. **`sns_std_request`**（`libsnsapi.so @ 0xf1d4c / 0xf2294`）：
   - field `1` (tag `0x0a`, LEN): `batching` (`sns_std_request_batch_spec`：`1: batch_period u32`, `2: flush_period u32`, `3: flush_only bool`, `4: max_batch bool`) — T2 实时采样省略 `batching`（立即送达）。
   - field `2` (tag `0x12`, LEN): `payload`（内嵌 `sns_std_sensor_config`）。
   - field `3` (tag `0x18`, varint bool): `is_passive`（省略）。
2. **`sns_std_sensor_config`**（`libsnsapi.so @ 0xbde1c / 0xbe0ec`）：
   - field `1` (tag **`0x0d`**, wire type `5` = IEEE-754 little-endian `float`): `sample_rate`（T2 **严格限制仅允许 `25.0f` Hz**）。
3. **`sns_std_sensor_physical_config_event`**（`msg_id = 768`, `libsnsapi.so @ 0xc0978 / 0xc1408`）：
   - field `1` (`0x0d`, float): `sample_rate`
   - field `2` (`0x10`, uint32): `water_mark`
   - field `3` (`0x1a` packed 或 `0x1d` unpacked, repeated float): `range`（如 `[-16, 16]`）
   - field `4` (`0x25`, float): `resolution`
   - field `5` (`0x2a`, LEN string): `operation_mode`（如 `"NORMAL"` / `"LPM"`）
   - field `6` (`0x30`, uint32): `active_current`
   - field `7` (`0x38`, bool): `stream_is_synchronous`
   - field `8` (`0x40`, bool): `dri_enabled`
   - field `9` (`0x48`, uint32): `DAE_watermark`
   - field `10` (`0x50`, uint64): `sync_ts_anchor`
4. **`sns_std_sensor_event`**（`msg_id = 1025`, `libsnsapi.so @ 0xbe9a8 / 0xbf094`）：
   - field `1` (**同时支持** tag **`0x0a` packed LEN** 与 tag **`0x0d` unpacked fixed32**, repeated `float`): `data`（加速度有效三轴要求长度严格为 3，异常长度单独计数并拒绝参与统计；同时检查 `isfinite()` 过滤 `NaN`/`Inf`）。
   - field `2` (tag **`0x10`**, varint enum `0..3`): `status`（`sns_std_sensor_sample_status`）。
5. **批量事件（`sns_client_event_msg`）**：
   - 单个 QMI indication（`0x0021` 或 `0x0022`）内的 `sns_client_event_msg` 可包含多个 `repeated sns_client_event events = 2`（例如 `PHYSICAL_CONFIG_EVENT` + 多帧 `SENSOR_EVENT`）。工具按顺序完整遍历批次内每一个事件，CSV 同时记录**批次送达主机时间**（`host_mono_ns` + `batch_seq`/`batch_idx`/`batch_len`）与**逐样本原始 DSP 时间戳**（`dsp_ts_ticks`），明确区分“批量送达时刻”与“DSP 采样时刻”。

### 1.4 时间基准、单位与坐标轴证据

1. **DSP 时间基准（`cntfrq_el0` / QTimer ticks）**：
   - 核自 `sensors.ssc.so @ 0x3e864–0x3e8bc`（`sensors_timeutil`）：HAL 直接执行 `mrs x8, cntfrq_el0` 读取 ARM64 架构计数器频率，并用 `ns = ticks * (1e9 / cntfrq_el0)` 换算时间。
   - 与 R5 实测交叉验证：`out/tmp/m15-t1-r5/review/parallel.txt`（`uptime=36.17s`, `dsp_ts=1222077484`）到 `post-all.txt`（`uptime=67.19s`, `dsp_ts=1818898637`），31.02 s 内增量 `596,821,153` ticks，折算 `19.24 MHz`，与 Qualcomm SM4450 19.2 MHz QTimer 一致。
   - **实现纪律**：AArch64 目标机上**运行时读取 `cntfrq_el0`**（不硬编码）；摘要中同时报告观测到的 `observed_tick_hz = delta_dsp_ticks / delta_host_s` 与 `cntfrq_el0` 偏差百分比，便于实机交叉校验。
2. **数值单位与坐标轴**：
   - 核自 `sensors.ssc.so @ 0x51844–0x51890`（`accelerometer::handle_sns_client_event`）：HAL 直接将 `sns_std_sensor_event.data[0..2]`（未校准时减去 0.0，无任何乘除缩放、无任何轴交换/符号翻转矩阵）写入 Android `sensors_event_t.acceleration`（Android HAL 标准单位为 $\text{m/s}^2$）。
   - R5 属性中 `SELECTED_RANGE = [-16, 16]` 在 BMA4xy 驱动中沿用了量程档位描述（g），**不得仅凭该属性断言事件单位**，亦不预先套用 `bma4_0_platform.orient`（避免与 SSC 内部已应用的方向矩阵重复变换）。
   - 工具原样记录原始 `(ax, ay, az)`，摘要按实测模长 $|\mathbf{a}|$ 自动核验是否落在 $9\text{–}11\text{ m/s}^2$（若接近 $1.0$ 则显式告警可能为 $g$ 单位，**绝不静默乘以 9.80665**）。

### 1.5 客户端取消订阅与资源释放机制（双层核证与可观察边界）

1. **第一层（带内显式停止请求）**：正常结束、超时、流中错误或收到 `SIGINT`/`SIGTERM` 时，在同一 QRTR 套接字上发送 `SNS_CLIENT_MSGID_SNS_CLIENT_DISABLE_REQ (10)`（使用新 `txn_id = 2`），有界等待（默认 1000 ms）其 `QMI_RESP (0x0020)`，记录 `disable_qmi_res` 与 `disable_sns_res`；随后执行短暂有界静默排空（默认 250 ms），统计停止后残留/在途事件数并确认流静默。
2. **第二层（传输层断开释放）**：核自 `sensors.ssc.so @ 0x455b8`（`ssc_sensor::deactivate`）-> `libssc.so @ 0x10174`（`qmi_client_release`）与 `adsp.b*` `sns_client_manager_qmi.c:Client disconnected: cm_instance(0x%x) client_connect_id=%d`：发送 `QRTR_CMD_DEL_LOOKUP` 并 `close()` 本客户端专用 `AF_QIPCRTR` 套接字后，内核 `net/qrtr` 向 ADSP `sns_client_manager` 发送 `QRTR_CMD_DEL_CLIENT`，ADSP 侧立即回收该 `client_connect_id` 的流资源，**不影响其他客户端，也不重启 ADSP**。
3. **可观察证据与诚实局限**：
   - **用户态可直接观察**：(a) `DISABLE_REQ` 的 QMI ACK（`qmi_result=0, sns_result=0`）；(b) 停止后排空窗口内事件流归于静默；(c) `DEL_LOOKUP` 与 `close()` 返回 0；(d) 退出后原探针与连续 3 次独立启停采样均正常且 `dmesg`/SMMU/ADSP 无新增异常。
   - **诚实局限**：未开启 ADSP Diag 日志时，用户态无法直接读取 ADSP 内部 `cm_instance` 堆/引用计数，因此不能仅凭进程退出宣称 DSP 零泄漏，必须结合上述 (a)(b)(d) 多项证据综合判定。

---

## 2. 工具设计（`tools/m15-ssc-accel/`）

独立模块化 C11 工具（复用 `tools/m15-ssc-discovery/` 已核验的 QRTR/QMI/Protobuf 解析模式，**不修改 T1/R4/R5 源码**），编译产物输出至 `out/tmp/m15-t2/`：

- **默认安全模式**：不带参数默认输出帮助并退出（`rc=0`）；**仅当显式传入 `--live`** 才访问 `AF_QIPCRTR` 执行动态发现与 25 Hz 采样。
- **严格有界参数**：
  - `--rate 25`（仅允许 `25` Hz，其他值直接返回 `USAGE=1`）
  - `--duration-ms N`（范围 `500..120000`，默认 `5000`）
  - `--max-samples N`（范围 `1..10000`，默认 `2000`，固定堆内存上限）
  - `--first-timeout-ms N`（范围 `200..10000`，默认 `2000`）
  - `--idle-timeout-ms N`（范围 `200..10000`，默认 `1500`）
  - `--disable-timeout-ms N`（范围 `100..5000`，默认 `1000`）
  - `--drain-ms N`（范围 `0..2000`，默认 `250`）
  - `--csv <path>`（可选写出完整原始 CSV，含 `#` 元数据头）
- **离线回放与六面方向分析**：
  - `--replay-csv <path> [--tick-hz N]`：零设备依赖复算全部统计摘要。
  - `--analyze-sixface --face-up <f> --face-down <f> --face-left <f> --face-right <f> --face-top <f> --face-bottom <f> [--trim-ms 500] [--min-stable-ms 4500]`：
    - 每面切除首尾 `--trim-ms` 换面缓冲，核验稳定段时长、有效样本数、重力模长 `9.0..11.0 m/s²`、主轴及符号、主轴占比（$\ge 0.90$）、三组正反配对同轴反号且三组覆盖正交 `{X, Y, Z}`。
    - 六面实测前不得宣布方向验收通过；模拟数据在 CSV 与测试输出中明确标记 `SIMULATED`。

---

## 3. Operator 上机验收流程与停止条件

> 优先复用当前 R5 干净启动后的既有现场（不重启 listener，不挂载 persist，不自动重试，不 `rmmod`）。若设备曾重启导致 `accel` 消失，先按 R5-B 流程恢复现场再执行。

1. **现场核实与独立内核监看**：
   - 先运行 `/tmp/m15-r2/probe --lookup accel --timeout-ms 3000` 与 `/tmp/m15-r5-clean/m15-ssc-discovery --lookup accel --attrs --timeout-ms 3000` 核实 `bma4xy` 在线。
   - 另开 SSH 持续监看 `dmesg -w`（重点关注 SMMU fault、`fastrpc`、ADSP/remoteproc、taint）。
   - 上传 `out/tmp/m15-t2/m15-ssc-accel` 至 `/tmp/m15-t2/m15-ssc-accel` 并核对 SHA-256。
2. **步骤 1（单次短测，验证首帧、物理配置与双层释放）**：
   - `--live --duration-ms 3000 --csv /tmp/m15-t2/short.csv`，核对 `PHYSICAL_CONFIG_EVENT`、`first_frame_ms`、25 Hz 有效速率、模长、`DISABLE_REQ` ACK 与 `post_disable_trailing=0`、进程退出码 `0`。
3. **步骤 2（30 秒静置测试）**：
   - 手机平放静置，运行 `--live --duration-ms 30000 --max-samples 2000 --csv /tmp/m15-t2/static30s.csv`，核验有效样本数（约 750 帧）、无时间倒退/重复、间隔分布、缺帧统计、模长 $9\text{–}11\text{ m/s}^2$、时钟偏差（`observed_tick_hz` vs `cntfrq_el0`）。
4. **步骤 3（三次独立启停与残留核验）**：
   - 连续 3 次独立执行 `--live --duration-ms 4000 --csv /tmp/m15-t2/cycle{1,2,3}.csv`，每次间隔 2 秒，核验每次均正常收到首帧、`DISABLE_REQ` ACK=0 且退出后原探针与系统健康正常。
5. **步骤 4（用户配合六面测试）**：
   - 按 `face_up`（屏幕朝上）、`face_down`（屏幕朝下）、`face_left`（左长边朝上）、`face_right`（右长边朝上）、`face_top`（顶边朝上）、`face_bottom`（底边朝上）逐面稳定放置，每面采集 7 秒（含前后各 ~1 秒缓冲，稳定段 $\ge 5$ 秒）：`--live --duration-ms 7000 --csv /tmp/m15-t2/face_<name>.csv`。
   - 用 `--analyze-sixface --trim-ms 1000 --min-stable-ms 4500 ...` 输出六面重力模长、正反配对、主轴与符号判定。
6. **立即停止条件**：任何新增 SMMU fault、ADSP 远端异常/重启、内核 `taint != 0`、`DISABLE_REQ`/退出异常、Wi-Fi/音频明显回归，立即停止实验并留证（`dmesg`、CSV 与工具标准输出），禁止循环重试或 `rmmod`。
