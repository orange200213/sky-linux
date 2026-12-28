# M15-T4-A · BU27030 环境光有限时长采样与明暗验证设计（含 R1 修订）

- **基线**：M15-T3 验收通过，Linux `7.3.0-sky #93` + R1 临时 DT + `fastrpc.ko` + R5 干净初始化的 SSC 环境；M15-T4-A 真机 3/3 遮挡恢复已实测通过，本 R1 修订修复复审指出的全字段保留与离线状态门禁问题。
- **本轮范围**：**仅处理 `ambient_light`（Rohm `rohm_bu27030`）**；磁场 `mag`（QMC630x）在 T4-B 单独进行。
- **边界声明**：本轮不控制背光、不写阈值到固件、不修改校准或 Android persist、不动桌面/内核/DTS/rootfs/已有 T1–T3 工具；无参考照度计时**不宣称绝对照度精度**，仅验证协议通路、HAL 单位依据与相对明暗变化；不修改既有 `out/tmp/m15-t4-a/review/` 与 `backup/m15/t4-a-als/` 证据目录；不操作设备，不 `commit/push`。

---

## 1. 静态协议核证与实机字段观察（出处、地址与实测证据）

静态依据核自本机离线材料（Android 14 `V816.0.13.0.UMWJPXM` 的 `out/tmp/m15-android/{libsnsapi.so,libssc.so,sensors.ssc.so}`、本机 `out/tmp/m15-t1/adsp/adsp.b*`、R5 实机属性日志 `out/tmp/m15-t1-r5/review/{parallel,A-attrs}.txt`），并结合 T4-A `#93` 真机复审实测证据 `out/tmp/m15-t4-a/review/{fields.txt,cycles3.csv}`，**零猜包、零硬编码 SUID/端口**。

### 1.1 专用 ALS 事件 vs 通用 `SNS_STD_SENSOR_EVENT` 判定

- 检索 `libsnsapi.so` 全符号表：**不存在独立的 `sns_ambient_light_event` 消息类型**。
- 核对 `sensors.ssc.so` `ambient_light::handle_sns_std_sensor_event`（`@ 0x55280`）：直接实例化并解析通用 **`sns_std_sensor_event`**（`SNS_STD_SENSOR_MSGID_SNS_STD_SENSOR_EVENT = 1025 / 0x401`）。
- 结论：`rohm_bu27030`（`API = "sns_ambient_light.proto"`）直接复用通用 **`SNS_STD_ON_CHANGE_CONFIG (514)`** 请求与通用 **`SNS_STD_SENSOR_EVENT (1025)`** 事件，协议链完全闭合。

### 1.2 On-Change 订阅请求与属性门禁

1. **动态发现与属性门禁**（不沿用 BMA4xy 的 `PHYSICAL_SENSOR` 必填或 25 Hz 门禁）：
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
   - 当 `STREAM_TYPE == ON_CHANGE (1)` 时，HAL 设置 `sns_client_request_msg.msg_id = 0x202`（**`514` = `SNS_STD_SENSOR_MSGID_SNS_STD_ON_CHANGE_CONFIG`**），并创建空的 `sns_std_request`（`payload` 置空，`0x469c4: strh wzr, [x8]`），**不发送固定采样率请求**。
   - 外层 QMI 沿用已实机验证的 `SNS_CLIENT_REQ_V01 (0x0020)`（`TLV 0x01` payload + `TLV 0x10` `use_jumbo_report=1`），支持 `REPORT_IND (0x0021)` 与 `JUMBO_REPORT_IND (0x0022)`，完整遍历批次内全部 `repeated events`。

### 1.3 事件全字段（实机 6 float）、单位、状态与时间基准

| 维度 | 离线核证 + 真机实测证据 | 工具处理规则（R1 修订） |
|---|---|---|
| **事件字段布局（R1 修正）** | 1. `sensors.ssc.so @ 0x5533c–0x5560c` 检查 `data_size() > 2`，这仅证明**至少 3 个 float**（HAL 读取 `data[0]=lux`、`data[1]=raw_data1`、`data[2]=raw_data2`），**不能推出“只有 3 个 float”**；<br>2. `#93` 真机全部 919 条实采事件与诊断抓取（`out/tmp/m15-t4-a/review/fields.txt`）均实测返回 **`data_count = 6`**（例如 `37 40 15 0 0 0`）；<br>3. `data[3..5]` 语义在离线材料中未经证实，**禁止臆测命名**，仅按索引记录。 | 1. 同时兼容 packed (`0x0a`) 与 unpacked (`0x0d`) `repeated float data`，接收 `1..8` 个 float；`data_count == 0` 或 `> 8` 计入 `bad_len_events`；<br>2. 对**全部 `0..data_count-1`** 执行 `isfinite()` 校验（尾部 `NaN`/`Inf` 同样拒收并计入 `nonfinite_events`）；<br>3. 在内存与 **CSV v2** 中完整保存 `data0..data7`，使用 `%.9g` 无损往返 float 精度，严格区分**真实测得 `0`**、**未发出槽位 `NA`**（`k >= data_count`）与 **历史 v1 未记录尾部 `UNRECORDED`**；<br>4. 兼容读取历史 **CSV v1**（15 列）：当 v1 行 `data_count > 3` 时仅标记 `data0..data2` 有效，`unrecorded_tail_events++`，**绝不补零伪造 `data3..data5`**。 |
| **单位依据** | `sensors.ssc.so @ 0x555cc–0x55608` 直接 `ldr s0, [x8]` 透传至 Android `sensors_event_t.light`（标准单位 lux），**无任何缩放指令**；`adsp.b*` `sns_bu27030_hal_island.c` 在 DSP 侧已完成 `lx` 计算 | 标注 `unit_basis=HAL_DIRECT_LUX_NO_REF_METER`：证明 HAL 侧透传为 lux，但**无参考照度计时不宣称绝对校准精度** |
| **精度状态（R1 收紧）** | `sensors.ssc.so @ 0x5531c` (`cmp w8, #3`) 在 HAL 中过滤非 `3 (ACCURACY_HIGH)` 的事件 | 1. CSV 与摘要**保留全部状态 `0..3`** 以供诊断（`status_counts[0..3]`）；<br>2. 离线 `--analyze-cycles` 中**仅 `status == 3` 样本**可作为遮挡前基线、遮挡下降或恢复证据；全 `status=0` 或仅靠非 `status=3` 产生的下降/恢复必须返回非零退出码 `FAIL (10)`；<br>3. 遮挡前基线必须严格来自 `host_mono_ns <= t_cov` 的 `status == 3` 样本，**禁止借用遮挡后的未来样本**。 |
| **时间基准与完整性** | `sensors.ssc.so @ 0x3e864` 动态读 `cntfrq_el0`（SM4450 为 19.2 MHz QTimer），主机侧同步记录 `CLOCK_MONOTONIC` | AArch64 动态读 `cntfrq_el0`；CSV 保留 `dsp_ts_ticks`、`dsp_rel_ms`、`host_mono_ns`、`host_rel_ms`。离线 `--replay-csv` 与 `--analyze-cycles` 对坏行、`status > 3`、`data_count` 越界、非有限值、DSP/主机时间戳倒退、零有效样本或缺失/乱序 marker **一律返回非零错误码，绝不静默 PASS**。 |
| **初值与稳定静默** | `ON_CHANGE` 传感器订阅后给出初值事件，随后**在稳定光照下长时间无新事件属于正常行为** | 首事件设 `--first-timeout-ms`（默认 3000 ms），**绝不把 QMI RESP ACK 当成收到数据**；收到首事件后不设固定流空闲超时、不按固定频率算“丢帧”；当 `min_lux <= 0` 时**移除 `999x` 假占位值**，如实输出 `ratio=N/A(min_lux<=0)`。 |
| **取消与释放** | `SNS_CLIENT_MSGID_SNS_CLIENT_DISABLE_REQ (10)`（`txn=2`）+ 有界 ACK 等待 + 静默排空 + `QRTR_CMD_DEL_LOOKUP` + `close()` 触发 `QRTR_CMD_DEL_CLIENT` | 正常到期、`SIGINT`/`SIGTERM`、首帧超时或远端错误均执行完整释放并输出 `disable_sent/disable_ack/post_disable_trailing/del_lookup/sock_closed` |

---

## 2. 独立工具设计与 R1 行为契约（`tools/m15-ssc-als/`）

1. **安全默认与有界运行**：
   - 无参数或 `--help` 仅输出帮助并退出 `0`（不触碰 QRTR）；仅显式 `--live` 执行实机动态发现与单路订阅。
   - `--duration-ms` (`1000..180000`, 默认 `5000`)、`--max-events` (`1..5000`, 默认 `2000`)、`--first-timeout-ms` (`100..10000`, 默认 `3000`)、`--disable-timeout-ms` (`100..10000`, 默认 `1000`)、`--drain-ms` (`0..2000`, 默认 `250`)，**无自动重试**。
2. **Marker 捕获时机与 CSV 落盘时机（R1 明确说明）**：
   - **Marker 捕获时机**：启用 `--marker-file <path>` 时，主循环将 `poll()` 超时上限钳制在 **`<= 50 ms`**，并在每次循环迭代、事件到达、`poll` 超时以及退出 `cleanup` 前执行 `poll_marker_file()`，逐行读取追加的新标记并立即以主机 **`CLOCK_MONOTONIC`** 打时间戳（`host_mono_ns`），实时输出 `MARKER` 行。因此 marker 时间戳误差包含人工操作 + 独立 SSH 写入 + 至多 `50 ms` 轮询窗口。
   - **CSV 落盘时机**：实时采集期间所有 `SAMPLE` 与 `MARKER` 缓存在有界内存数组（`max_events <= 5000`、`M15A_MAX_MARKERS = 128`）中；在采集循环退出（包括正常到期、达到事件上限、收到 `SIGINT`/`SIGTERM`、超时或远端错误）并完成 **`DISABLE_REQ` + 排空 + `DEL_LOOKUP` + `close()`** 释放后，统一按 `host_mono_ns` 时间顺序归并写出完整 **CSV v2** 文件并 `fclose()` 刷盘。若进程被 `SIGKILL` 强杀则不会落盘。
3. **诚实的元数据分层（禁止伪造核验）**：
   - 实时采集与离线回放/分析严格区分状态标签：
     - 实时实测观测：`LIVE_OBSERVED_YES` / `LIVE_OBSERVED_NO`；
     - 仅来自 CSV 注释头声明：`CSV_HEADER_CLAIMED_YES` / `CSV_HEADER_CLAIMED_NO`；
     - 缺失注释头或无法确认：`UNVERIFIED`。
   - 摘要与周期报告分列 `source`（`LIVE`/`SIMULATED`/`UNKNOWN_UNVERIFIED`）、`csv_v`（`1`/`2`）、`ack`、`data_received`、`high_acc_received`、`unit_meta`、`relative_cycles_ok`，**绝不把离线文件头宣称为实时已核验**。
4. **CSV v2 格式与 v1 兼容**：
   - 头行 `# m15-ssc-als csv v2`，列为：`row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,data0,data1,data2,data3,data4,data5,data6,data7,marker_label`（共 20 列）。
   - `data0..data7` 以 `%.9g` 无损格式输出 float；`k >= data_count` 写 `NA`；来自历史 v1 且 `data_count > 3` 的未记录尾槽记为未呈现（写出时写 `UNRECORDED`，绝不补 `0`）。
   - `--replay-csv` 与 `--analyze-cycles` 同时兼容读取历史 15 列 CSV v1（如既有 `#93` 实采 `cycles3.csv`）与新版 20 列 CSV v2。
   - 仅允许历史 v1 转存时将 `data3` 至 `data_count-1` 整段标为 `UNRECORDED`。缺失照度或部分字段缺失均按坏行拒绝，避免把未记录值当成实测零。

---

## 3. Operator R1 上机最小验收流程与停止条件

> T4-A 实机 3/3 遮挡恢复已由 `cycles3.csv` 验收通过，且本次 R1 未改动 live 订阅/发现/释放协议链；因此 R1 实机**只需做一次 3–5 秒短采与离线回放核验**（验证 6 列全字段 CSV v2 与干净释放即可，无需重复 3 轮遮挡操作）。优先复用当前已初始化 SSC 现场，全程另开独立 SSH 监看 `dmesg -w`。

1. **上传并核对 SHA-256**：上传 `out/tmp/m15-t4-a/m15-ssc-als` 至设备 `/tmp/m15-t4-a/m15-ssc-als-r1`，确认可执行权限与 SHA-256 一致。
2. **一次 5 秒短采（验证 CSV v2 6 列全字段与释放）**：
   ```sh
   /tmp/m15-t4-a/m15-ssc-als-r1 --live --duration-ms 5000 --csv /tmp/m15-t4-a/r1-short-v2.csv
   ```
   核对：`rc=0`、`ack=LIVE_OBSERVED_YES`、`data_received=1`、`high_acc_received=1`、`data_count=[6..6]`、`disable_ack=1`、`post_disable_trailing=0`、`del_lookup=1`、`sock_closed=1`；查看 CSV 头与前几行确认 `# m15-ssc-als csv v2` 及 `data0..data5` 实值、`data6..data7` 为 `NA`。
3. **离线回放核验**：
   ```sh
   /tmp/m15-t4-a/m15-ssc-als-r1 --replay-csv /tmp/m15-t4-a/r1-short-v2.csv
   ```
   核对：`rc=0`、`csv_v=2`、`bad_csv=0`、`nonfinite=0`、`unrecorded_tail=0`、`data_count=[6..6]`。
4. **立即停止条件**：出现任何新增 SMMU fault、ADSP 远端异常/重启、内核 `taint != 0`、`DISABLE_REQ`/释放失败，或未取得可靠读数时，立即停止并留存完整日志与 CSV，禁止自动重试或 `rmmod`。
