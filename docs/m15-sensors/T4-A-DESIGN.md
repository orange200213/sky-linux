# M15-T4-A · BU27030 环境光有限时长采样与明暗验证设计

- **基线**：M15-T3 验收通过，Linux `7.3.0-sky #93` + R1 临时 DT + `fastrpc.ko` + R5 干净初始化的 SSC 环境
- **本轮范围**：**仅处理 `ambient_light`（Rohm `rohm_bu27030`）**；磁场 `mag`（QMC630x）在 T4-B 单独进行
- **边界声明**：本轮不控制背光、不写阈值到固件、不修改校准或 Android persist、不动桌面/内核/DTS/rootfs/已有 T1–T3 工具；无参考照度计时**不宣称绝对照度精度**，仅验证协议通路、HAL 单位依据与相对明暗变化；不操作设备，不 `commit/push`。

---

## 1. 静态协议核证（出处、地址与字节级证据）

全部核自本机离线材料（Android 14 `V816.0.13.0.UMWJPXM` 的 `out/tmp/m15-android/{libsnsapi.so,libssc.so,sensors.ssc.so}`、本机 `out/tmp/m15-t1/adsp/adsp.b*` 及 R5 实机属性日志 `out/tmp/m15-t1-r5/review/{parallel,A-attrs}.txt`），**零猜包、零硬编码 SUID/端口**。

### 1.1 专用 ALS 事件 vs 通用 `SNS_STD_SENSOR_EVENT` 判定

- 检索 `libsnsapi.so` 全符号表：**不存在独立的 `sns_ambient_light_event` 消息类型**。
- 核对 `sensors.ssc.so` `ambient_light::handle_sns_std_sensor_event`（`@ 0x55280`）：直接实例化并解析通用 **`sns_std_sensor_event`**（`SNS_STD_SENSOR_MSGID_SNS_STD_SENSOR_EVENT = 1025 / 0x401`）。
- 结论：`rohm_bu27030`（`API = "sns_ambient_light.proto"`）直接复用通用 **`SNS_STD_ON_CHANGE_CONFIG (514)`** 请求与通用 **`SNS_STD_SENSOR_EVENT (1025)`** 事件，协议链完全闭合，无未证实缺口。

### 1.2 On-Change 订阅请求与属性门禁

1. **动态发现与属性门禁**（绝不沿用 BMA4xy 的 `PHYSICAL_SENSOR` 必填或 25 Hz 门禁）：
   - 运行时动态查询 `datatype="ambient_light"`，要求 **SUID 唯一（`count == 1`）**；
   - 发送单发只读 `SNS_STD_ATTR_REQ (1, register_updates=0)`，剥离 Qualcomm nanopb 字符串尾随 `0x00` 后核对：
     - `NAME` (attr `0`) == `"rohm_bu27030"`
     - `VENDOR` (attr `1`) == `"Rohm"`
     - `TYPE` (attr `2`) == `"ambient_light"`
     - `AVAILABLE` (attr `3`) == `true`
     - `STREAM_TYPE` (attr `16`) == `1` (`ON_CHANGE`)
     - `API` (attr `5`) == `"sns_ambient_light.proto"`
   - R5 实测确认 `rohm_bu27030` **未返回 `PHYSICAL_SENSOR` (attr `21`)**，因此本工具不要求该属性存在（若返回且显式为 `false` 才拒绝；缺失时记录 `physical_sensor=ABSENT` 并放行）。
   - 同时记录 `RANGES=[0, 65535]`、`RESOLUTIONS=0.0007`、`DRI=false`、`EVENT_SIZE=16`、`RIGID_BODY=0(DISPLAY)`。
2. **On-Change 订阅请求**（核自 `sensors.ssc.so` `ssc_sensor::create_sensor_config_request @ 0x46910–0x469c8` 与 `libsnsapi.so @ 0xbd430 / 0x1343a8`）：
   - 当 `STREAM_TYPE == ON_CHANGE (1)` 时，HAL 设置 `sns_client_request_msg.msg_id = 0x202`（**`514` = `SNS_STD_SENSOR_MSGID_SNS_STD_ON_CHANGE_CONFIG`**），并创建空的 `sns_std_request`（`payload` 置空，`0x469c4: strh wzr, [x8]`），**不发送 `sns_std_sensor_config` 固定采样率请求**。
   - 外层 QMI 沿用已实机验证的 `SNS_CLIENT_REQ_V01 (0x0020)`（`TLV 0x01` payload + `TLV 0x10` `use_jumbo_report=1`），支持 `REPORT_IND (0x0021)` 与 `JUMBO_REPORT_IND (0x0022)`，完整遍历批次内全部 `repeated events`。

### 1.3 照度字段、单位、状态与时间基准

| 维度 | 离线字节级核证 | 工具处理规则 |
|---|---|---|
| **事件字段布局** | `sensors.ssc.so @ 0x5533c–0x5560c` 与字符串 `@ 0x1a443`：<br>`ambient_light_event: filter out status = %d, lux = %lu, raw_data1=%lu, raw_data2=%lu`<br>检查 `data_size() > 2`（本机小米 BU27030 驱动发出 **3 个 float**：`data[0]=lux`、`data[1]=raw_data1`、`data[2]=raw_data2`） | 同时兼容 packed (`0x0a`) 与 unpacked (`0x0d`) `repeated float data`；接收 `1..8` 个 float 并在 CSV 记录 `data_count`、`lux_raw(data[0])`、`raw_data1(data[1])`、`raw_data2(data[2])`；`data_count == 0` 或 `> 8` 计入 `bad_len_events`；非有限值计入 `nonfinite_events` |
| **单位依据** | `sensors.ssc.so @ 0x555cc–0x55608` 直接 `ldr s0, [x8]` 透传至 Android `sensors_event_t.light`（标准单位 lux），**无任何缩放指令**；`adsp.b*` `sns_bu27030_hal_island.c` 在 DSP 侧已完成 `lx` 计算 | 标注 `unit_basis=HAL_DIRECT_LUX_NO_REF_METER`：证明 HAL 侧透传为 lux，但**无参考照度计时不宣称绝对校准精度** |
| **精度状态** | `sensors.ssc.so @ 0x5531c` (`cmp w8, #3`) 在 HAL 中过滤非 `3 (ACCURACY_HIGH)` 的事件 | CSV **保留全部状态 `0..3`** 以便诊断；摘要分列 `status_counts[0..3]` 与 `high_accuracy_events (status==3)`，若出现非 `status=3` 事件显式标注 |
| **时间基准** | 同 T2/T3：`sensors.ssc.so @ 0x3e864` 动态读 `cntfrq_el0`（SM4450 为 19.2 MHz QTimer），主机侧同步记录 `CLOCK_MONOTONIC` | AArch64 运行时动态读 `cntfrq_el0`，CSV 同时保留原始 `dsp_ts_ticks`、`dsp_rel_ms`、`host_mono_ns`、`host_rel_ms`；检查倒退/重复时间戳 |
| **初值与稳定静默** | `ON_CHANGE` 传感器订阅后应给出初值事件，随后**在稳定光照下长时间无新事件属于正常行为** | 1. 首事件设 `--first-timeout-ms`（默认 3000 ms），**绝不把 QMI RESP ACK 当成收到数据**；<br>2. 收到首事件后**不设固定流空闲超时，不按固定频率算“丢帧”**；仅受 `--duration-ms` 与 `--max-events` 有界约束，报告 `steady_silence_max_ms` |
| **取消与释放** | 同 T2/T3 双层核证：`SNS_CLIENT_MSGID_SNS_CLIENT_DISABLE_REQ (10)`（`txn=2`）+ 有界 ACK 等待 + 静默排空 + `QRTR_CMD_DEL_LOOKUP` + `close()` 触发 `QRTR_CMD_DEL_CLIENT` | 正常到期、`SIGINT`/`SIGTERM`、首帧超时或远端错误均执行完整释放并输出 `disable_sent/disable_ack/post_disable_trailing/del_lookup/sock_closed` |

---

## 2. 独立工具设计与独立 SSH 动作标记机制（`tools/m15-ssc-als/`）

1. **安全默认与有界运行**：
   - 无参数或 `--help` 仅输出帮助并退出 `0`（不触碰 QRTR）；仅显式 `--live` 执行实机动态发现与单路订阅。
   - `--duration-ms` (`1000..180000`, 默认 `5000`)、`--max-events` (`1..5000`, 默认 `2000`)、`--first-timeout-ms` (`200..10000`, 默认 `3000`)、`--disable-timeout-ms` (`100..5000`, 默认 `1000`)、`--drain-ms` (`0..2000`, 默认 `250`)，**无自动重试**。
2. **独立 SSH 写入明暗动作标记（`--marker-file <path>`）**：
   - 启动时创建/清空 `--marker-file`；主循环在 `--marker-file` 启用时将 `poll` 超时上限钳制在 `50 ms`，逐行读取新追加的标记（如独立 SSH 执行 `echo cover1 >> /tmp/m15-t4-a/markers.txt`、`echo uncover1 >> /tmp/m15-t4-a/markers.txt`）。
   - 读到标记立即以主机 `CLOCK_MONOTONIC` 打时间戳，实时打印 `MARKER` 行并直接写入同一份 CSV（`row_type=MARKER` vs `row_type=SAMPLE`），使单份 CSV 自包含全部传感器事件与动作标记。
3. **四层状态严格区分**：
   - 摘要显式拆分：`ack_ok`（收到 `QMI_RESP sns_res=0`）、`data_received`（收到有效 `SNS_STD_SENSOR_EVENT`）、`unit_hal_verified`（离线 HAL 透传依据，注明无参考照度计）、`relative_cycles_ok`（仅当离线分析完成明暗周期核验后才判定）。
4. **离线三轮明暗分析（`--analyze-cycles <csv>`）**：
   - 读取同一份 CSV 中的 `SAMPLE` 与 `MARKER` 行，配对每一轮 `cover*`/`dark*` 与 `uncover*`/`bright*`/`restore*`（默认要求 3 轮，`--min-cycles 3`）。
   - 计算每轮：遮挡前基线 lux、遮挡后最低 lux、下降幅度与下降比例（默认阈值 $\ge 30\%$）、遮挡响应延迟、恢复后最高 lux、恢复比例（相对遮挡前基线，默认 $\ge 60\%$）、恢复响应延迟、以及是否无响应（`NO_RESPONSE`）。
   - 报告中明确标注：**事件延迟包含人工动作与独立 SSH 输入标记误差，且无参考照度计时仅代表相对响应验证，不代表绝对照度精度**。

---

## 3. Operator 上机验收流程与停止条件

> 优先复用当前已初始化 SSC 现场（不重启 listener，不修改背光/校准/固件/桌面）；全程另开独立 SSH 监看 `dmesg -w`。上传 `out/tmp/m15-t4-a/m15-ssc-als` 至 `/tmp/m15-t4-a/m15-ssc-als` 并核对 SHA-256。

1. **现场核实**：运行 `/tmp/m15-r5-clean/m15-ssc-discovery --lookup ambient_light --attrs --timeout-ms 3000` 确认唯一 `rohm_bu27030` 在线。
2. **短测释放（5 秒静置）**：固定屏幕亮度与室内照明，运行 `--live --duration-ms 5000 --csv /tmp/m15-t4-a/short.csv`，核对初值到达、`ack_ok=1`、`data_received=1`、稳定期静默正常不报丢帧、`disable_ack=1`、`post_disable_trailing=0`、`rc=0`。
3. **三轮明暗遮挡与恢复（独立 SSH 打标）**：
   - 固定屏幕亮度与照明环境；终端 1 启动 `--live --duration-ms 60000 --marker-file /tmp/m15-t4-a/markers.txt --csv /tmp/m15-t4-a/cycles3.csv`；
   - 稳定获取初值后，依次执行 3 轮：终端 2 输入 `echo cover1 >> /tmp/m15-t4-a/markers.txt` 同时手掌遮挡顶部光感保持约 3 秒 -> 输入 `echo uncover1 >> /tmp/m15-t4-a/markers.txt` 同时移开手掌等待约 3 秒（重复 `cover2/uncover2`、`cover3/uncover3`）；完成后按 `Ctrl+C` 或等自然结束。
   - 运行 `--analyze-cycles /tmp/m15-t4-a/cycles3.csv --min-cycles 3` 输出每轮幅度、顺序、延迟与判定。
4. **立即停止条件**：出现任何新增 SMMU fault、ADSP 远端异常/重启、内核 `taint != 0`、`DISABLE_REQ`/释放失败，或未取得可靠读数时，立即停止并留存完整日志与 CSV，禁止自动重试或 `rmmod`。
