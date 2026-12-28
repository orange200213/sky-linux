# M15-T4-B · QST QMC630x 三轴磁场采样与旋转验证设计

- **基线**：M15-T1 至 T3、T4-A 及 T4-A-R1 验收通过；Linux `7.3.0-sky #93` + R1 临时 DT + `fastrpc.ko` + R5 干净初始化的 SSC 环境。
- **本轮范围**：**仅订阅物理磁力计 `datatype="mag"`（QST `qmc630x`）**，验证 20 Hz 稳定三轴采样、静置噪声、原地水平旋转 + 绕长短边倾转 + 回初始姿态的相对三轴可重复变化，并核证协议、单位依据与校准边界。
- **边界声明**：本轮**不订阅** `mag_cal`、`accel` 或其他传感器流；不计算或宣称准确航向/电子罗盘；不融合；不写入或加载 Android persist 工厂校准；不动既有 T1–T4-A 工具、证据目录、内核、DTS、rootfs、系统服务或桌面；不操作设备，不 `commit/push`。

---

## 1. 离线协议核证（本机二进制符号、地址、字节样例与置信度）

全部协议常数、消息结构、HAL 数学处理与配置项均核自本机离线材料（Android 14 `V816.0.13.0.UMWJPXM` 提取的 `out/tmp/m15-android/{hal.txt,qmc630x.config,sensors/config/sky_qmc630x_0_*.json,sensors/config/sns_mag_cal.json,libsnsapi.so,libssc.so,sensors.ssc.so}`、`out/tmp/m15-t1/adsp/adsp.b*` 以及只读实机属性 `out/tmp/m15-t4-a-r1/review/mag-attrs.txt` 与 `out/tmp/m15-t1-r5/review/parallel.txt`），**无猜包、无硬编码节点/端口/SUID/Android handle**。

### 1.1 目标器件属性门禁（对比 T2/T4-A 差异）

依据最新实机只读属性 `out/tmp/m15-t4-a-r1/review/mag-attrs.txt`（与 R5 干净启动 `parallel.txt` 一致），每次 `--live` 启动先动态查询 `SNS_CLIENT_SVC (0x190, ver 1)` 与 `datatype="mag"`（要求 **SUID 唯一 `count == 1`**），再发单发只读 `SNS_STD_ATTR_REQ (1, register_updates=0)` 逐项校验（剥离 nanopb 字符串尾随 `0x00`）：

| 属性 ID | 实测期望值 | 门禁规则 |
|---|---|---|
| `0 (NAME)` | `"qmc630x"` | 必须精确匹配 |
| `1 (VENDOR)` | `"QST"` | 必须精确匹配 |
| `2 (TYPE)` | `"mag"` | 必须精确匹配 |
| `3 (AVAILABLE)` | `true` | 必须为 `true` |
| `5 (API)` | `"sns_mag.proto"` | 必须精确匹配 |
| `16 (STREAM_TYPE)` | `0 (STREAMING)` | 必须为 `STREAMING`（不同于光感 `ON_CHANGE`） |
| `21 (PHYSICAL_SENSOR)` | `true` | 必须存在且为 `true` |
| `6 (RATES)` | `10, 20, 50, 100` Hz | 必须包含当前请求的采样率（默认 **`20 Hz`**；绝不沿用 T2 的 `25 Hz`） |

同步记录供诊断（不作为校准依据）：`RANGES=[-3000, 3000]`、`RESOLUTIONS=0.1`、`SELECTED_RANGE=[-3000, 3000]`、`SELECTED_RESOLUTION=0.1`、`DRI=false`、`FIFO_SIZE=0`、`EVENT_SIZE=16`、`RIGID_BODY=0(DISPLAY)`、`OP_MODES="NORMAL"`、`VERSION=131329`。

### 1.2 请求、事件、状态与 `mag` / `mag_uncal` / `mag_cal` 严格区分

1. **物理 `mag` 订阅请求与事件消息（直接复用标准流式传感器协议，置信度：高 / 指令级核证）**：
   - 检索 `libsnsapi.so` 全符号表：**无独立 `sns_mag_event` 类型**。
   - `sensors.ssc.so` `magnetometer::activate() @ 0x5e0d0–0x5e1a8` 调用基类 `ssc_sensor::activate()`，对 `STREAM_TYPE=0` 发送 **`SNS_STD_SENSOR_MSGID_SNS_STD_SENSOR_CONFIG = 513 (0x201)`**（`libsnsapi.so @ 0xbd430 / 0x1343a8`）。
   - `sensors.ssc.so` `magnetometer::handle_sns_client_event() @ 0x5e4a4–0x5e558` 直接检查 `cmp w8, #0x401`（**`SNS_STD_SENSOR_MSGID_SNS_STD_SENSOR_EVENT = 1025`**），并调用 `sns_std_sensor_event::ParseFromString()` 解析通用三轴事件。
   - **20 Hz 订阅内层 Protobuf 字节样例**（`sns_std_request` 内嵌 `sns_std_sensor_config { sample_rate = 20.0f }`，`20.0f` IEEE-754 LE = `00 00 a0 41`）：
     - `sns_std_sensor_config`（5 字节）：`0d 00 00 a0 41`（field `1`, wire type `5` fixed32）
     - `sns_std_request`（7 字节）：`12 05 0d 00 00 a0 41`（field `2` `payload`, LEN=5；省略 `batching`）
     - 外层 `sns_client_request_msg`：`0a 12 <suid>` + `15 01 02 00 00`（`msg_id = 513`）+ `1a 04 08 00 10 00`（`susp_config: proc=APSS, delivery=WAKEUP`）+ `22 07 12 05 0d 00 00 a0 41`，再封装为 QMI `SNS_CLIENT_REQ_V01 (0x0020)`（TLV `0x01` payload + TLV `0x10` `use_jumbo_report=1`）。
   - **取消订阅请求**（同 T2/T4-A）：`SNS_CLIENT_MSGID_SNS_CLIENT_DISABLE_REQ = 10 (0x0a)`（`libsnsapi.so @ 0xf95b0`，`libssc.so @ 0x19584`），内层 `15 0a 00 00 00` + 空 `22 00`（`txn=2`）。
2. **`mag`、未校准输出、偏置与 `mag_cal` 校准事件的严格区别（指令级核证）**：
   - `sensors.ssc.so` `magnetometer::magnetometer() @ 0x5d8cc–0x5dd20` 仅根据 `sensor_cal_type` 区分两个 Android 传感器：
     - `android.sensor.magnetic_field (type=2, handle 0x15)`：校准态；HAL 另开连接订阅 **`datatype="mag_cal"`**（`start_magcal() @ 0x5e178`，`magcal_conn_event_cb() @ 0x60478`），接收 **`SNS_CAL_MSGID_SNS_CAL_EVENT = 1022 (0x3fe)`**（`libsnsapi.so` `sns_cal_msgid_IsValid @ 0xe1a50` 核证仅 `0x200 (512)` 与 `0x3fe (1022)` 合法）。
     - `sns_cal_event`（`libsnsapi.so` `MergePartialFromCodedStream @ 0xe1db8–0xe225c`）：field `1` (`0x0a`/`0x0d`) `repeated float bias`、field `2` (`0x12`/`0x15`) `scale_factor`、field `3` (`0x1a`/`0x1d`) `comp_matrix`、field `4` (`0x20`) `status (0..3)`、field `5` (`0x2d`) `cal_id`。
     - 在 `handle_sns_client_event @ 0x5ea50–0x5ebb8`：
       - 对已校准类型（`cal_type == 1`）：HAL 仅用 `fsub` 从 `mag` 样本中减去 `mag_cal` 偏置 `(s14, s15, s13)`，并将输出精度取 `min(magcal_status, mag_event_status)`；
       - 对未校准类型 `android.sensor.magnetic_field_uncalibrated (type=14, handle 0x8d)`（`@ 0x5eabc–0x5ead4`）：HAL 直接把 `mag` 原始 `data[0..2]` 写入 `uncalibrated_magnetic.{x,y,z}_uncalib`，把 `mag_cal` 偏置写入 `{x,y,z}_bias`。
     - 可选软件平滑：`magnetometer::magnetometer @ 0x5db8c` 读取系统属性 `persist.vendor.sensors.enable.mag_filter`（`@ 0x1fc22`）；未开启时（`@ 0x5e8b0–0x5e914`）直接 `ldr s8,[x8]` / `ldr s0,[x8,#4]` / `ldr s0,[x8,#8]` 原样透传。
   - **本轮约束**：我们**只订阅物理 `mag`（绝不订阅 `mag_cal`）**，因此所获样本本质是物理驱动直接输出的原始/出厂配置态磁场事件，**不含运行期动态硬铁偏置估计（`mag_cal` bias）**。

### 1.3 单位、坐标轴与校准边界（置信度与诚实声明）

| 维度 | 本机离线证据 | 结论与置信度 |
|---|---|---|
| **HAL 单位与缩放** | 1. `sensors.ssc.so @ 0x5e8b0–0x5e914` 与 `@ 0x5ea5c–0x5ead0` 对 `sns_std_sensor_event.data[0..2]` **零乘除缩放**，直接写入 Android `sensors_event_t.magnetic` / `uncalibrated_magnetic`（Android 标准单位 **µT**）；<br>2. `ssc_sensor::set_sensor_info() @ 0x4358c` 亦无磁力计单位缩放；<br>3. `mag-attrs.txt` 报告 `RANGES=[-3000, 3000]`、`RESOLUTIONS=0.1`（吻合 QMC630x ±30 Gauss = ±3000 µT、0.1 µT/LSB）。 | **中高置信度（HAL 透传 µT 依据）**：工具保留原始浮点值不做缩放，标注 `unit_basis=HAL_DIRECT_UT_NO_REF_MAG`；但**无标准参考磁场/磁力计时不宣称绝对微特斯拉标定精度**。 |
| **坐标轴映射** | `sky_qmc630x_0__NO-NFC.json` 与 `WITH-NFC.json` 中 `qmc630x_0_platform.orient` 均为 `x="+y", y="+x", z="-z"`；`sensors.ssc.so` **无任何轴交换/符号翻转**（矩阵已由 ADSP `sns_qmc630x_sensor.c` 侧读取 registry 应用）。 | **工具原样保留传感器上报的 `(data0, data1, data2)`**，禁止重复套用 `(+y,+x,-z)` 变换。 |
| **校准状态** | `sky_qmc630x_0_*.json` 中 `fac_cal.corr_mat` 为板型相关软铁矩阵（`NO-NFC` 与 `WITH-NFC` 不同），`fac_cal.bias` 全 `0.0`；当前 Linux 现场未挂载 Android persist 工厂校准，且本工具**未订阅 `mag_cal`**。 | **校准结论一律报告 `UNKNOWN (NO_MAG_CAL_NO_PERSIST)`**。禁止凭 `AVAILABLE`、`status==3` 或地磁模长 `|B|` 推论“已校准”，禁止宣称准确航向。 |
| **状态枚举 `status`** | `libsnsapi.so` `sns_std_sensor_sample_status @ 0x130354 / 0x134408`：`0=UNRELIABLE`、`1=ACCURACY_LOW`、`2=ACCURACY_MEDIUM`、`3=ACCURACY_HIGH`；`sensors.ssc.so @ 0x5ea98–0x5ebb4` 对 `mag` 与 `mag_cal` 取较小状态。 | CSV 与诊断摘要**保留全部 `0..3` 样本**；离线统计与旋转判定默认要求 **`status >= 1`（`--min-status 1`，支持设 `1..3`，绝不允许 `0=UNRELIABLE` 参与通过判定）**，并分列 `status_counts[0..3]` 与 `reliable_samples`。 |
| **时间基准** | 同 T2/T4-A：`sensors.ssc.so @ 0x3e864` 动态读 `cntfrq_el0`（SM4450 为 19.2 MHz QTimer），主机侧同步记录 `CLOCK_MONOTONIC`。 | AArch64 运行时动态读 `cntfrq_el0`；同时报告 `observed_tick_hz` 与 `cntfrq_el0` 偏差。 |

---

## 2. 工具设计（`tools/m15-ssc-mag/` -> `out/tmp/m15-t4-b/`）

### 2.1 单路有界采集与严格释放门禁

- **安全默认**：无参数或 `--help` 仅输出帮助并退出 `0`；仅显式 `--live` 打开 `AF_QIPCRTR`。
- **有界参数**（无自动重试）：
  - `--rate F`：仅允许 `{10, 20, 50, 100}` Hz（默认 **`20`** Hz），且启动前动态核实存在于当前 `RATES` 属性中。
  - `--duration-ms N`：`1000..180000`（默认 `5000`；可覆盖 5s 短测、30s 静置、90–150s 人工确认旋转倾转会话）。
  - `--max-events N`：`1..10000`（默认 `5000`；20 Hz × 180s = 3600 样本，固定堆上限）。
  - `--first-timeout-ms N`：`100..10000`（默认 `3000`）。
  - `--idle-timeout-ms N`：`200..10000`（默认 `2000`，流式传感器中途断流保护）。
  - `--disable-timeout-ms N`：`100..10000`（默认 `1000`）；`--drain-ms N`：`0..2000`（默认 `250`）。
- **异常与完整释放**：
  - 处理批量 `repeated events`、无关包/错 SUID/错 client_id、畸形/截断 QMI/Protobuf、`data_count < 3` 或 `> 8`（`bad_len_events`）、全长 `0..data_count-1` 任一非有限值（`nonfinite_events`）、DSP/主机时间戳倒退与重复、长间隙（`> 2.5 × T_expected`）、`ERROR_EVENT (130)`、`DEL_SERVER` 与 `SIGINT`/`SIGTERM`。
  - **释放失败绝不报成功**：所有已发送订阅请求的退出路径均执行 `DISABLE_REQ (10)` + 有界 ACK 等待 + 静默排空 + `DEL_LOOKUP` + `close()` 并逐项打印结果；若在未发生 `DEL_SERVER` 情况下释放任一环节失败（如未收到 `DISABLE ACK`、`qmi_res/sns_res != 0`、`DEL_LOOKUP` 未发送或 `close()` 失败），即使采集已完成亦强制返回非零退出码 **`M15M_RC_RELEASE_FAIL (11)`**。

### 2.2 版本化 CSV v1、Marker 捕获时机与落盘时机

- **CSV 格式（`# m15-ssc-mag csv v1`，20 列）**：
  - 元数据头包含：`# m15-ssc-mag csv v1`、`# source=LIVE|SIMULATED`、`# suid=... name=... vendor=... stream_type=STREAMING rate_hz=... resolution=...`、`# unit_basis=... tick_hz=... tick_hz_source=... ack_ok=...`。
  - 列名：`row_type,seq,batch_seq,batch_idx,batch_len,dsp_ts_ticks,dsp_rel_ms,host_mono_ns,host_rel_ms,status,data_count,data0,data1,data2,data3,data4,data5,data6,data7,marker_label`。
  - **严格字段区分**：
    - `data0..data7` 以 `%.9g` 无损输出实测浮点（**未知尾项 `data3..data7` 仅按索引记录，绝不命名为 bias/cal**）；
    - 未发送槽位（`k >= data_count`）写 `NA`；已记录的真实零写 `0`；仅 `k >= 3` 且未记录时允许 `UNRECORDED`；
    - **`data0..data2` 三轴任一缺失、`NA` 或 `UNRECORDED` 在解析时直接判 `bad_csv_lines++` 并返回 `PARSE_ERROR (6)`**（吸取 T4-A-R1 复审教训，杜绝缺轴被当成结构初值零）。
- **Marker 捕获时机**：启用 `--marker-file <path>` 时，主循环 `poll()` 超时钳制在 **`<= 50 ms`**，在循环首、收包后、超时后与退出 `cleanup` 前读取新增行，立即以主机 **`CLOCK_MONOTONIC`** 打戳并实时打印 `MARKER` 行。
- **CSV 落盘时机**：运行期所有 `SAMPLE` 与 `MARKER` 保存在有界内存数组中；循环结束（含 `SIGINT`/`SIGTERM`、到期、超限、超时或远端错误）并完成完整释放后，按 `host_mono_ns` 顺序归并写出完整 CSV 并 `fclose()` 刷盘；`SIGKILL` 强杀不会落盘。

### 2.3 离线静置统计（`--replay-csv`）与旋转倾转分段分析（`--analyze-rotation`）

- **预先声明的稳态窗口、最少样本数与自适应阈值（避免单点毛刺、简单非零或固定地磁模长）**：
  1. **稳态窗口与过渡段剔除**：用户在每个姿态稳放确认后，独立 SSH 追加对应标签（`flat_0`、`flat_90`、`flat_180`、`flat_270`、`flat_ret`、`tilt_long`、`tilt_short`、`final_ret`；另支持 `move*`/`trans*`/`end` 显式截断上一段）。每段取 **`[t_marker + trim_start_ms, min(t_marker + trim_start_ms + stable_win_ms, t_next - trim_end_ms)]`**，默认：
     - `--trim-start-ms 300`（剔除打标后 0.3 s 轮询与微颤）；
     - `--stable-win-ms 2500`（取打标后 0.3–2.8 s 的 2.5 s 稳态窗，天然避开后续 3–5 s 之后人工转动的过渡段）；
     - `--trim-end-ms 500`（若两标记间隔较紧，同样至少保留距下一标记 0.5 s 安全余量）；
     - `--min-seg-samples 20`（20 Hz 下每稳态段至少 20 条 `status >= min_status` 可靠样本）。
  2. **抗单点毛刺统计**：各段三轴代表值采用**中位数（median）**，同次初始静置段 `flat_0` 的稳健噪声估计采用 `sigma_a = 1.4826 * MAD_a`（若因量化导致 `MAD_a == 0` 则退回样本标准差 `std_a`，同时逐段打印 `std` 供诊断）。单个极端毛刺既无法移动 `>= 20` 样本的中位数，也不会撑爆噪声门限。
  3. **自适应显著变化阈值**：对每轴 $a \in \{0, 1, 2\}$：
     $$\Delta_{\text{thr}, a} = \max\big(k_{\sigma} \cdot \sigma_a(\text{flat\_0}),\; k_{\text{res}} \cdot \text{resolution}\big)$$
     默认 $k_{\sigma} = 10.0$（10 倍同次静置噪声）、$k_{\text{res}} = 20.0$（20 倍分辨率 `0.1` 即 `2.0` 原始单位）。不以固定地磁模长（如 `25–65 µT`）作为通过门禁，因为室内钢构与未标定硬铁偏置会改变绝对模长；模长 `|B|` 如实逐段输出供诊断。
  4. **四项分段通过条件**（全部满足且无任何坏行/非有限/时间倒退才判 `relative_3axis_ok=1`）：
     - **完整性**：8 个姿态段齐全、顺序正确、每段可靠样本数 $\ge 20$、无坏行/缺轴/非有限/时间戳倒退；
     - **水平旋转平面响应**：`{flat_0, flat_90, flat_180, flat_270}` 内至少 **2 个轴**的跨度 $\ge \Delta_{\text{thr}, a}$；
     - **倾转补验第三轴**：在全姿态中**全部 3 个轴**跨度均 $\ge \Delta_{\text{thr}, a}$，且水平旋转中跨度最小的那一轴（面法向轴 $z_{\text{idx}}$）在 `{flat_0, tilt_long, tilt_short}` 中的跨度 $\ge \Delta_{\text{thr}, z_{\text{idx}}}$；
     - **回初始姿态可重复性**：`flat_ret` 与 `final_ret` 相对 `flat_0` 的三维向量误差 $\|\mathbf{m}_{\text{ret}} - \mathbf{m}_0\|_2$ 均 $\le \max(0.30 \cdot S_{3\text{D}}, 10\sigma_{3\text{D}}, 5.0)$（允许人工复位角度误差，同时拒绝单向漂移或卡死在旋转位），且严格小于最大旋转偏离。
  5. **四层独立结论**：所有输出严格拆分 `ack`（`LIVE_OBSERVED_*` / `CSV_HEADER_CLAIMED_*` / `UNVERIFIED`）、`data_received / reliable_received`、`unit_meta`、`calibration=UNKNOWN_NO_MAG_CAL_NO_PERSIST` 与 `relative_3axis_ok`。

---

## 3. Operator 后续实机流程与停止条件（Gemini 不执行）

> 复用已初始化的 `#93` 现场，不重启 ADSP、不卸载模块、不挂载 persist、禁止使用外加磁铁刺激；手机远离磁吸配件、大块金属与扬声器；另开独立 SSH 持续监看 `dmesg -w`。

1. **前置只读核查与上传**：
   - 运行 `/tmp/m15-r5-clean/m15-ssc-discovery --lookup mag --attrs --timeout-ms 3000` 确认唯一 `QST qmc630x` 在线且 `RATES` 含 `20`。
   - 上传 `out/tmp/m15-t4-b/m15-ssc-mag` 至 `/tmp/m15-t4-b/m15-ssc-mag` 并核对 SHA-256。
2. **20 Hz 短采 5 秒（验证首帧、字段、状态与完整释放）**：
   ```sh
   /tmp/m15-t4-b/m15-ssc-mag --live --rate 20 --duration-ms 5000 --csv /tmp/m15-t4-b/short5s.csv
   ```
   核对 `rc=0`、`ack=LIVE_OBSERVED_YES`、`data_count`、`status`、`release_ok=1`（`disable_ack=1`、`post_disable_trailing=0`、`del_lookup=1`、`sock_closed=1`）。
3. **20 Hz 静置 30 秒基线**：
   ```sh
   /tmp/m15-t4-b/m15-ssc-mag --live --rate 20 --duration-ms 30000 --csv /tmp/m15-t4-b/static30s.csv
   /tmp/m15-t4-b/m15-ssc-mag --replay-csv /tmp/m15-t4-b/static30s.csv
   ```
   核对实测速率 ~20 Hz、间隙分布、三轴中位数/噪声/模长、时间单调与释放。
4. **人工配合旋转与倾转有界会话（150 秒有界，支持随时 `Ctrl+C` 安全停止并落盘）**：
   - **终端 1（启动采样）**：
     ```sh
     /tmp/m15-t4-b/m15-ssc-mag --live --rate 20 --duration-ms 150000 \
       --marker-file /tmp/m15-t4-b/markers.txt --csv /tmp/m15-t4-b/rotation.csv
     ```
   - **终端 2（每步先由用户稳放确认后立即打标，保持静止 3–5 秒再转下一姿态）**：
     ```sh
     # 1) 屏朝上平放，听筒朝固定参考方向，稳放后打标，保持 4 秒
     echo flat_0     >> /tmp/m15-t4-b/markers.txt
     # 2) 原地水平转 90°，稳放后打标，保持 4 秒
     echo flat_90    >> /tmp/m15-t4-b/markers.txt
     # 3) 原地水平转 180°，稳放后打标，保持 4 秒
     echo flat_180   >> /tmp/m15-t4-b/markers.txt
     # 4) 原地水平转 270°，稳放后打标，保持 4 秒
     echo flat_270   >> /tmp/m15-t4-b/markers.txt
     # 5) 水平转回初始参考方向，稳放后打标，保持 4 秒
     echo flat_ret   >> /tmp/m15-t4-b/markers.txt
     # 6) 绕长边倾转（如立起约 60°–90°），稳放后打标，保持 4 秒
     echo tilt_long  >> /tmp/m15-t4-b/markers.txt
     # 7) 绕短边倾转（如竖起约 60°–90°），稳放后打标，保持 4 秒
     echo tilt_short >> /tmp/m15-t4-b/markers.txt
     # 8) 放回初始平放参考姿态，稳放后打标，保持 4 秒
     echo final_ret  >> /tmp/m15-t4-b/markers.txt
     # 9) 等待 4 秒后，可选写 end 并对终端 1 按 Ctrl+C 安全停止释放
     echo end        >> /tmp/m15-t4-b/markers.txt
     ```
5. **独立离线回放与分段验证**（设备与宿主机均复核）：
   ```sh
   /tmp/m15-t4-b/m15-ssc-mag --replay-csv /tmp/m15-t4-b/rotation.csv
   /tmp/m15-t4-b/m15-ssc-mag --analyze-rotation /tmp/m15-t4-b/rotation.csv
   ```
6. **立即停止条件**：任何新增 SMMU fault、Oops、ADSP 远端错误或重启、`taint != 0`、`release_ok=0` 或释放失败，立即停止并留存完整日志与 CSV，禁止自动重试、重启 ADSP 或 `rmmod`。
