# M15-T1 · SSC 发现与 accel SUID 探针设计

2026-12-28 · 基线 `3e68bd5`，Linux `7.3.0-sky #93`（SM4450 Redmi 12 5G / sky），Debian trixie arm64。本阶段保持内核、DTB、固件与 rootfs 原样，仅交付离线可复现的最小静态探测工具 [tools/m15-ssc-probe.c](../../tools/m15-ssc-probe.c)，待 Operator 在 `#93` 上机实测。

---

## 1. 现有代码、内核缓存树与 DTB 审查

### 1.1 `tools/qrtrls.c` 与 `net/qrtr/ns.c`
- **内核命名服务实现**（缓存树 `/root/sky-build/linux-7.3-2d2255712702/net/qrtr/ns.c`）：
  - `ctrl_cmd_new_lookup()`（L536–582）仅接受本地节点请求（`from->sq_node == qrtr_ns.local_node`），遍历所有已注册节点/服务，按 `server_match()` 发送 `QRTR_TYPE_NEW_SERVER (4)`，枚举完毕后调用 `lookup_notify(from, NULL, true)`（L579）发送**结束标记**。
  - `lookup_notify()`（L186–213）在 `srv == NULL` 时填充 `pkt.cmd = cpu_to_le32(QRTR_TYPE_NEW_SERVER)`（`4`），其余 `service / instance / node / port` 全部为 `0`（总长 `sizeof(struct qrtr_ctrl_pkt) = 20` 字节）。
  - 服务消失时，`server_del()`（L297–328）向订阅者发送 `QRTR_TYPE_DEL_SERVER (5)`；节点下线时广播 `QRTR_TYPE_BYE (3)`。
- **`tools/qrtrls.c` 的已知局限**（按要求保留原文件供交叉核对，不做修改）：
  1. L84 以 `!r.service && !r.instance && !r.node && !r.port && !r.cmd` 判断结束标记，但内核实际发送 `r.cmd == 4`，导致 `qrtrls` 把结束包当普通行打印（`0x0 0 0 0x0`），随后等待 2 秒直至 `SO_RCVTIMEO` 报 `EAGAIN` 才打印 `(end)`，**混淆了内核结束标记与接收超时**。
  2. 直接打印原始 32 位 `r.instance`，未拆分为 QMI version 与 instance ID；且硬编码目标节点 `QRTR_NODE_CTRL = 1`（而非从 `getsockname()` 取得的实际 `local_node`）。
  3. 仅支持服务列表，不包含 QMI 请求或异步事件处理。

### 1.2 `qcom_pd_mapper.c`、`.config` 与实测 DTB 审查
- **内核 `.config`**（`/root/sky-build/linux-7.3-2d2255712702/.config`）：
  - `CONFIG_QRTR=y`、`CONFIG_QRTR_SMD=y`、`CONFIG_QCOM_Q6V5_PAS=y`、`CONFIG_QCOM_PD_MAPPER=y`、`CONFIG_IIO=y` 均为内建；
  - `CONFIG_QCOM_FASTRPC=m` 为模块；`CONFIG_QCOM_Q6V5_ADSP=m`（实际 DTB 使用 PAS 驱动 `qcom,sm4450-adsp-pas`）。
- **`drivers/soc/qcom/qcom_pd_mapper.c`**：
  - `sm4450_domains`（L541–548）绑定 `compatible = "qcom,sm4450"`（L663），包含 `adsp_audio_pd`、`adsp_root_pd`、`adsp_charger_pd`、`adsp_sensor_pd`（L289–293：`domain = "msm/adsp/sensor_pd"`, `instance_id = 74`）和 `mpss_root_pd_gps`。
- **实际编译 DTB**（`out/sky-debian/kernel/sm4450-xiaomi-sky.dtb` 反编译核对）：
  - 根节点 `compatible = "anbernic,rg55g1", "qcom,sm4450"`，能匹配 `qcom_pd_mapper.c` 的 `qcom,sm4450`。
  - ADSP 节点 `compatible = "qcom,sm4450-adsp-pas"`，固件路径 `qcom/sm4450/xiaomi-sky/adsp.mdt`，保留内存 `adsp@87300000`（`0x2900000` = 41 MiB）。
  - `glink-edge`（`label = "lpass"`, `qcom,remote-pid = <2>`）下存在 `ipcrtr`（`qcom,glink-channels = "IPCRTR"`）、`pmic_rtr` 和 `gpr`（`qcom,protection-domain = "avs/audio", "msm/adsp/audio_pd"`）。
  - **全 DTB 不含任何 `fastrpc` 节点**（`grep -i fastrpc` 为空）。

### 1.3 FastRPC、PD、Registry 的证据边界

| 环节 | 离线已有证据 | 仍待 `#93` 上机验证 |
| --- | --- | --- |
| ADSP 启动与 GLINK `IPCRTR` | DTB 有 `qcom,sm4450-adsp-pas` + `ipcrtr`，`#93` 音频/充电已工作 | `remoteproc` 实际状态、开机后 `AF_QIPCRTR` 是否可见 node 5 / 服务 66(inst 74) 与服务 400 |
| `qcom_pd_mapper` | `.config` 内建 `CONFIG_QCOM_PD_MAPPER=y`，`sm4450_domains` 含 `msm/adsp/sensor_pd` (id=74) | Linux 下是否向 ADSP 提供有效 PD 映射、sensor PD 是否自启并注册 `0x190` |
| FastRPC / `sscrpcd` | Android `sscrpcd.rc` 以 `early_hal` 启动 `/vendor/bin/sscrpcd sensorspd`（打开 `/dev/adsprpc-smd-secure`）；当前 DTB 无 `fastrpc` 节点，`CONFIG_QCOM_FASTRPC=m` | Linux 下 `0x190` 是否依赖 FastRPC/用户态守护进程才上线；如 `0x190` 缺席，先记录 66/74 与内核日志，不预设必须引入 FastRPC |
| Registry / 校准数据 | Android 存在 `/vendor/etc/sensors/config`（含 `sky_bma4xy_first_0.json` 等）、`sns_reg_config` 与 `/mnt/vendor/persist/sensors/registry` | ADSP 内 `SNS_CLIENT_SVC` 响应 SUID 查询时，是否因缺少 Linux 侧 registry/文件服务而返回空列表 |

---

## 2. 协议与线格式依据

本节所有协议号、TLV 与 Protobuf 字段号均从以下两类来源交叉核验（离线分析仅作核对，**绝不打包或提交任何厂商 ELF、JSON 或校准文件**）：
1. Linux 7.3 内核源码：`include/uapi/linux/qrtr.h`、`net/qrtr/ns.c`、`include/linux/soc/qcom/qmi.h`、`drivers/soc/qcom/qmi_interface.c`（GPL-2.0 / Linux-syscall-note）。
2. 本机 Android 离线库（`out/tmp/m15-android/`，git 忽略）：`libsns_api.so`（QMI IDL 表与 nanopb 描述符）、`libsnsapi.so`（Protobuf 序列化/枚举表）、`libssc.so`（`suid_lookup::request_suid`、`ssc_qmi_connection::send_request`）、`qrtr.txt`。

### 2.1 QRTR 服务号与 `instance` / `version` 拆分
- **目标服务号**：`SNS_CLIENT_SVC_ID = 400`（`0x0190`），来自 `libsns_api.so` `SNS_CLIENT_SVC_qmi_idl_service_object_v01`（`@ 0x7020`：`library_version=6`, `idl_version=1.3`, `service_id=400`, `max_msg_len=62016`）与 Android `qrtr.txt`（`Service=400, Version=1, Instance=0`）。
- **原始 `instance` 拆分规则**（`drivers/soc/qcom/qmi_interface.c` L52–53）：
  - `version = raw_instance & 0xff`（低 8 位）
  - `instance_id = raw_instance >> 8`（高 24 位）
  - 例：`400 v1 inst 0` → `raw_instance = 0x00000001`；`66 v1 inst 74` → `raw_instance = (74 << 8) | 1 = 0x00004a01`。
- **命名查询地址**：发往 `{ AF_QIPCRTR, local_addr.sq_node, QRTR_PORT_CTRL (0xfffffffe) }`，避免硬编码节点号 `1`。

### 2.2 QMI 帧头与 `SNS_CLIENT_SVC` 消息格式
- **QMI 公共帧头（7 字节小端，见 `include/linux/soc/qcom/qmi.h`）**：
  - `u8 type`：`0x00` (`QMI_REQUEST`)、`0x02` (`QMI_RESPONSE`)、`0x04` (`QMI_INDICATION`)
  - `le16 txn_id`：非零事务号（响应须严格匹配请求 `txn_id`）
  - `le16 msg_id`
  - `le16 msg_len`：后续 TLV 区域总字节数（必须等于实际包长减 7）
- **QMI TLV 编码**：`u8 type` + `le16 len` + `u8 value[len]`。
- **`SNS_CLIENT_SVC` 消息表**（核验自 `libsns_api.so` `p_req=0x244a`, `p_resp=0x245c`, `p_ind=0x246e`, `p_tt=0x5d78`）：

| QMI `msg_id` | 类型 | 方向 | 关键 TLV（小端） | 最大长 |
| --- | --- | --- | --- | ---: |
| `0x0020` (`SNS_CLIENT_REQ_V01`) | `REQ (0x00)` | AP → SSC | `0x01`（必选 `payload`）：`le16 payload_len`（≤ 1000）+ `u8 payload[payload_len]`；`0x10`（可选 `use_jumbo_report`）：`u8`（`1`，与 `libssc.so` 一致） | 1009 B |
| `0x0020` (`SNS_CLIENT_RESP_V01`) | `RESP (0x02)` | SSC → AP | `0x02`（必选 `resp`，4 B）：`le16 qmi_result` + `le16 qmi_error`；`0x10`（可选 `client_id`，8 B `le64`）；`0x11`（可选 `result`，4 B `le32` `sns_std_error`） | 25 B |
| `0x0021` (`SNS_CLIENT_REPORT_IND_V01`) | `IND (0x04)` | SSC → AP | `0x01`（必选 `client_id`，8 B `le64`）；`0x02`（必选 `payload`）：`le16 payload_len`（≤ 1000）+ `u8 payload[payload_len]` | 1016 B |
| `0x0022` (`SNS_CLIENT_JUMBO_REPORT_IND_V01`) | `IND (0x04)` | SSC → AP | `0x01`（必选 `client_id`，8 B `le64`）；`0x02`（必选 `payload`）：`le16 payload_len`（≤ 62000）+ `u8 payload[payload_len]` | 62016 B |

### 2.3 SSC Protobuf 线格式（SUID 只读查询与事件）
以下字段号、线型与枚举常量均在 `libsns_api.so` nanopb 表与 `libsnsapi.so` / `libssc.so` 反汇编中逐一核验：

- **Well-known SUID Lookup Sensor SUID**（`libsns_api.so` `0x2438`/`0x2440`）：
  - `suid_low = 0xababababababababULL`，`suid_high = 0xababababababababULL`。
- **请求封装 `sns_client_request_msg`**（`sns_client.proto`）：
  - `1` (`suid`, `sns_std_suid`, wire type `2` LEN, tag `0x0a`)：`1`: `fixed64 suid_low` (`0x09`), `2`: `fixed64 suid_high` (`0x11`)
  - `2` (`msg_id`, `fixed32`, wire type `5` I32, tag `0x15`)：`512`（`0x0200` = `SNS_SUID_MSGID_SNS_SUID_REQ`，核验自 `sns_suid_msgid_IsValid`）
  - `3` (`susp_config`, `suspend_config`, wire type `2` LEN, tag `0x1a`)：
    - `1` (`client_proc_type`, enum varint, tag `0x08`)：`1` (`SNS_STD_CLIENT_PROCESSOR_APSS`)
    - `2` (`delivery_type`, enum varint, tag `0x10`)：`0` (`SNS_CLIENT_DELIVERY_WAKEUP`)
  - `4` (`request`, `sns_std_request`, wire type `2` LEN, tag `0x22`)：
    - `2` (`payload`, bytes, wire type `2` LEN, tag `0x12`)：序列化后的 `sns_suid_req`
- **内层请求 `sns_suid_req`**（`sns_suid.proto`）：
  - `1` (`data_type`, string, wire type `2` LEN, tag `0x0a`)：如 `"accel"`
  - `2` (`register_updates`, bool varint, tag `0x10`)：`0`（`false`，**单次只读查询，不注册持续更新**）
  - `3` (`default_only`, bool varint, tag `0x18`)：`0`（`false`，返回全部匹配 SUID）
- **异步事件 `sns_client_event_msg`**（`sns_client.proto`）：
  - `1` (`suid`, `sns_std_suid`, LEN)
  - `2` (`events`, repeated `sns_client_event`, LEN)：
    - `1` (`msg_id`, `fixed32` I32)：`768`（`0x0300` = `SNS_SUID_MSGID_SNS_SUID_EVENT`）或 `130`（`0x0082` = `SNS_STD_MSGID_SNS_STD_ERROR_EVENT`，核验自 `sns_std_msgid_Name` 表）
    - `2` (`timestamp`, `fixed64` I64)
    - `3` (`payload`, bytes LEN)
- **内层事件 `sns_suid_event`**（`sns_suid.proto`）：
  - `1` (`data_type`, string LEN)：须与查询的 `<datatype>` 精确一致；其他 `data_type` 或无关 `msg_id` 视为无关通知跳过
  - `2` (`suid`, repeated `sns_std_suid` LEN)：逐条解析 `suid_low` (`1`, `fixed64`) 与 `suid_high` (`2`, `fixed64`)
- **标准错误事件 `sns_std_error_event`**（`sns_std.proto`）：
  - `1` (`error`, enum varint)：`0=NO_ERROR, 1=FAILED, 2=NOT_SUPPORTED, 3=INVALID_TYPE, 4=INVALID_STATE, 5=INVALID_VALUE, 6=NOT_AVAILABLE, 7=POLICY`

---

## 3. 开源方案对比与技术选型

| 方案 | 授权 | 运行时/构建依赖 | 适用性评估 |
| --- | --- | --- | --- |
| `postmarketOS/libssc` | GPL-3.0-or-later | GLib/GIO、`libqrtr-glib`、`libqmi-glib`、`protobuf-c`、meson | T2–T5 长期集成可参考或复用，但 Debian trixie 仓库无 `libssc` 包，且当前 `#93` rootfs 未安装 `libqrtr-glib`/`libqmi-glib`，不符合 T1“不改 rootfs、零外部依赖离线静态探测”的约束 |
| `qrtr-tools` (`qrtr-lookup`) | BSD-3-Clause | `libqrtr` | 仅覆盖 QRTR 列表，不含 `SNS_CLIENT_SVC` QMI/Protobuf 查询 |
| Android `libssc.so` / `libsnsapi.so` | 专有 / BSD-3-Clause | Bionic libc、`libqmi_cci.so` | 禁止在 Debian 加载或分发 Android 厂商库 |
| **最小独立静态 C 探针（选定）** | MIT/GPL 兼容自研单文件 | 仅 glibc/Linux UAPI (`AF_QIPCRTR`, `poll`, `clock_gettime`)，无第三方库 | 可用 `aarch64-linux-gnu-gcc -O2 -static` 编成单二进制直接推送 `#93` `/tmp/` 执行；完全掌控包界检查、错误分类、单调时钟超时与离线模拟单测 |

---

## 4. `m15-ssc-probe` 接口与退出码设计

- **命令形式**：
  - `./m15-ssc-probe --list [--timeout-ms N]`：只做 QRTR 命名服务发现，打印全部端点（`service`、`raw_inst`、`ver`、`inst`、`node`、`port`）、目标 `0x190` 计数，并明确区分内核结束标记（`cmd=4` 且四元组全 0）、超时与系统错误。
  - `./m15-ssc-probe --lookup <datatype> [--timeout-ms N]`：先自动发现 `0x190` v1（优先 `instance_id=0`），只对匹配端点发送单次只读 `SNS_SUID_REQ`，在同一个 `CLOCK_MONOTONIC` 期限内等待同步 `RESP` 与异步 `REPORT_IND`/`JUMBO_REPORT_IND`，核对来源 `(node, port)`、`txn_id`、`client_id`、`data_type` 并打印全部 SUID 的 `high`/`low` 64 位。仅当获得有效非空 SUID 列表时打印 `PASS`。无无限重试、无常驻。
- **退出码定义**：

| 退出码 | 宏名 | 含义 |
| ---: | --- | --- |
| `0` | `EXIT_OK` | `--list` 正常收到内核结束标记；或 `--lookup` 获得有效非空 SUID 列表（打印 `PASS`） |
| `1` | `EXIT_USAGE` | 参数错误 |
| `2` | `EXIT_NO_SERVICE` | QRTR 枚举完成但未找到 `0x190` v1 服务，或等待期间目标服务通过 `DEL_SERVER`/`BYE` 消失 |
| `3` | `EXIT_TRANSPORT` | `socket`/`bind`/`getsockname`/`sendto`/`recvfrom`/`poll` 系统调用错误 |
| `4` | `EXIT_TIMEOUT` | 超过 `--timeout-ms` 单调期限（日志明确区分：发现阶段超时 / 等待 QMI RESP 超时 / 仅收到 RESP ACK 但未收到 SUID 异步事件超时） |
| `5` | `EXIT_REMOTE_REJECT` | QMI `RESP` 返回非零 `qmi_result`/`qmi_error`/`sns_result`，或收到 `SNS_STD_ERROR_EVENT (130)` |
| `6` | `EXIT_PARSE_ERROR` | 截断包、长度越界、非法 TLV、超长/溢出 varint、非法 wire type 或缺少必选字段 |
| `7` | `EXIT_EMPTY_LIST` | 收到有效 `SNS_SUID_EVENT` 且 `data_type` 匹配，但 SUID 列表为空（**不打印 `PASS`**） |
